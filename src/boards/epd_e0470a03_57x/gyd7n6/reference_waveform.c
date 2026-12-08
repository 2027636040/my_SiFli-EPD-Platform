/* SPDX-License-Identifier: Apache-2.0
 * E0470A03 only. 28 C is the validated table setting, not a sensor reading.
 */
#include <stdbool.h>
#include <rtthread.h>
#include "mem_map.h"
#include "mem_section.h"
#include "../epd_waveform.h"
#include "reference_waveform.h"
#include "epd_waveform_bin_reader.h"

#define TEXT_MAX_FRAMES 64
#define TEXT_ERASE_FRAMES 30
#define GL29_WHITE_SHIFT_MAX 6u
#define FAST_ERASE_MAX_FRAMES 64u
/* Strictly zero-DC bipolar fast defaults (W->B net == -(B->W net)):
 *   DU_FAST:  12B (+12) vs 2B+14W (-12) -> cycle net DC = 0
 *   A2_ULTRA:  4B (+4)  vs 3B+7W  (-4)  -> cycle net DC = 0 */
#define FAST_DU_B_DEFAULT 12u
#define FAST_DU_W_DEFAULT 14u
#define FAST_DU_PRE_DEFAULT 2u
#define FAST_A2_B_DEFAULT 4u
#define FAST_A2_W_DEFAULT 7u
#define FAST_A2_PRE_DEFAULT 3u
#define FAST_DRIVE_MIN 3u
#define FAST_DRIVE_MAX 22u
#define FAST_PRE_MAX 6u

#if defined(__GNUC__) && !defined(__clang__)
#define WAVE_HOT __attribute__((optimize("O2")))
#else
#define WAVE_HOT
#endif

typedef struct
{
    uint8_t start;
    uint8_t white_start;
} erase_pulse_t;

static int ready;
static int selected_mode = 3;
static int wave_temp_c = 28;
static uint8_t du_b_cfg = FAST_DU_B_DEFAULT;
static uint8_t du_w_cfg = FAST_DU_W_DEFAULT;
static uint8_t du_pre_cfg = FAST_DU_PRE_DEFAULT;
static uint8_t a2_b_cfg = FAST_A2_B_DEFAULT;
static uint8_t a2_w_cfg = FAST_A2_W_DEFAULT;
static uint8_t a2_pre_cfg = FAST_A2_PRE_DEFAULT;
static uint8_t active_fast_b, active_fast_w, active_fast_pre, active_fast_frames;
static uint8_t full_extra_w, full_extra_b;
static uint8_t full_lel = EPD_WAVE_LEL_FULL_DEFAULT;
static uint8_t active_rail_extra;
static uint32_t active_base_frames;
static uint8_t erase_white_end, fast_white_end, fast_erase0_net;
static bool gl_fast_bw_preshake = true;
/* Prepared before HV; four two-bit drive codes share each cached byte. */
static uint8_t text_luts[TEXT_MAX_FRAMES][256 / 4];
static uint32_t text_frames;
L2_RET_BSS_SECT_BEGIN(epd_gl16)
static uint8_t gray_repaint[256] L2_RET_BSS_SECT(epd_gl16);
static uint8_t gray_repaint_slot[15] L2_RET_BSS_SECT(epd_gl16);
static erase_pulse_t erase[15] L2_RET_BSS_SECT(epd_gl16);
static erase_pulse_t fast_erase[15] L2_RET_BSS_SECT(epd_gl16);
static uint64_t fast_draw_hold[15] L2_RET_BSS_SECT(epd_gl16);
static uint64_t fast_draw_dark[15] L2_RET_BSS_SECT(epd_gl16);
/* Keep calibration scratch off lcd_task's 2 KB stack (Cortex-M33 STKOF guard). */
static uint32_t wave_raw_scratch[256] L2_RET_BSS_SECT(epd_gl16);
static uint16_t wave_eq_mask[15][15] L2_RET_BSS_SECT(epd_gl16);
static uint64_t fast_prewhite_scratch[15] L2_RET_BSS_SECT(epd_gl16);
static uint64_t fast_cand_hold[15] L2_RET_BSS_SECT(epd_gl16);
static uint64_t fast_cand_draw[15] L2_RET_BSS_SECT(epd_gl16);
static erase_pulse_t fast_cand_erase[15] L2_RET_BSS_SECT(epd_gl16);
L2_RET_BSS_SECT_END
static bool fast_partial_ready, gray_repaint_ready, erase_ready, fast_erase_ready;
static int erase_cal_zone = -1, erase_cal_mode = -1;
static int repaint_cal_zone = -1, fast_cal_zone = -1;
static int polish_cal_zone = -1;
static uint8_t polish_half_cached = 18u;

static int temp_zone_index(int temp_c)
{
    static const int8_t upper[13] = {0, 3, 6, 9, 12, 15, 18, 21, 24, 27, 30, 33, 38};
    for (int zone = 0; zone < 13; ++zone)
        if (temp_c < upper[zone]) return zone;
    return 13;
}

static void update_fast_erase_bw(void)
{
    if (!fast_erase0_net || !fast_white_end) return;
    unsigned net = fast_erase0_net;
    if (gl_fast_bw_preshake)
    {
        unsigned white_count = (fast_white_end - 1u + net) / 2u;
        fast_erase[0].white_start = (uint8_t)(fast_white_end - white_count);
        fast_erase[0].start = (uint8_t)(fast_erase[0].white_start - (white_count - net));
    }
    else
    {
        /* Keep the exact same net erase impulse for B->W without the leading B
         * pre-shake so pure B/W GL16_FAST frames skip leading HOLD phases. */
        fast_erase[0].white_start = (uint8_t)(fast_white_end - net);
        fast_erase[0].start = fast_erase[0].white_start;
    }
}

static uint8_t scale_fast_drive(uint8_t base, int temp_c)
{
    /* Below 10 C electrophoretic viscosity is too high for ultra-short pulses. */
    if (temp_c < 10) return 0u;
    unsigned d = base;
    if (temp_c < 18)
    {
        d = (base * 135u + 50u) / 100u;
        if (d > FAST_DRIVE_MAX) d = FAST_DRIVE_MAX;
    }
    else if (temp_c >= 36)
    {
        d = (base * 85u + 50u) / 100u;
        if (d < 4u) d = 4u;
    }
    return (uint8_t)d;
}

static bool prepare_gray_repaint(int temp_c)
{
    uint32_t frames = waveform_bin_reader_get_frames(temp_c, WAVE_MODE_PARTIAL);
    if (!frames) return false;
    for (unsigned gray = 0; gray < 15u; ++gray)
    {
        for (unsigned a = 0; a < 15u; ++a)
        {
            uint16_t mask = 0u;
            if (a != gray)
            {
                for (unsigned b = a + 1u; b < 15u; ++b)
                    if (b != gray) mask |= (uint16_t)(1u << b);
            }
            wave_eq_mask[gray][a] = mask;
        }
    }
    for (uint32_t frame = 0; frame < frames; ++frame)
    {
        waveform_bin_reader_fill_lut(wave_raw_scratch, frame);
        for (unsigned gray = 0; gray < 15u; ++gray)
        {
            uint8_t codes[15];
            for (unsigned s = 0; s < 15u; ++s)
                codes[s] = (uint8_t)((wave_raw_scratch[(s << 4) | gray] >> 3) & 3u);
            for (unsigned a = 0; a < 14u; ++a)
            {
                uint16_t mask = wave_eq_mask[gray][a];
                if (!mask) continue;
                uint8_t ca = codes[a];
                for (unsigned b = a + 1u; b < 15u; ++b)
                    if ((mask & (uint16_t)(1u << b)) && codes[b] != ca)
                        mask &= (uint16_t)~(1u << b);
                wave_eq_mask[gray][a] = mask;
            }
        }
    }
    for (unsigned i = 0; i < 256u; ++i) gray_repaint[i] = (uint8_t)i;
    for (unsigned gray = 0; gray < 15u; ++gray)
    {
        /* Prefer the classic (6,7) / (4,5) pairs when identical in this zone. */
        unsigned pref_a = (gray == 6u || gray == 7u) ? 4u : 6u;
        unsigned pref_b = pref_a + 1u;
        unsigned chosen_a = 15u, chosen_b = 15u;
        if (wave_eq_mask[gray][pref_a] & (uint16_t)(1u << pref_b))
        {
            chosen_a = pref_a;
            chosen_b = pref_b;
        }
        else
        {
            for (unsigned a = 0; a < 14u && chosen_a == 15u; ++a)
            {
                uint16_t mask = wave_eq_mask[gray][a];
                if (!mask) continue;
                for (unsigned b = a + 1u; b < 15u; ++b)
                    if (mask & (uint16_t)(1u << b)) { chosen_a = a; chosen_b = b; break; }
            }
        }
        if (chosen_a == 15u) return false;
        uint8_t slot = (uint8_t)((chosen_b << 4) | gray);
        gray_repaint_slot[gray] = slot;
        gray_repaint[slot] = (uint8_t)((chosen_a << 4) | gray);
        gray_repaint[gray * 17u] = slot;
    }
    return true;
}

static bool prepare_balanced_erase(int temp_c, int mode)
{
    uint32_t frames = waveform_bin_reader_get_frames(temp_c, (WAVE_TABLE_MODE_T)mode);
    if (frames < 10u || frames > 255u) return false;
    uint32_t white_end = frames - 2u; /* Preserve 2 trailing 0 V discharge HOLD phases. */
    uint16_t dark[15] = {0}, white[15] = {0};
    for (uint32_t frame = 0; frame < frames; ++frame)
    {
        waveform_bin_reader_fill_lut(wave_raw_scratch, frame);
        for (unsigned gray = 0; gray < 15u; ++gray)
        {
            unsigned code = (wave_raw_scratch[(gray << 4) | 15u] >> 3) & 3u;
            if (code == 3u || (code && frame >= white_end)) return false;
            dark[gray] += (uint16_t)(code == 1u);
            white[gray] += (uint16_t)(code == 2u);
        }
    }
    unsigned net[15];
    for (unsigned gray = 0; gray < 15u; ++gray)
    {
        if (white[gray] <= dark[gray]) return false;
        net[gray] = (unsigned)(white[gray] - dark[gray]);
    }
    /* Extend both polarities equally over unused leading/trailing HOLD slots
     * while preserving each gray's exact vendor net white drive (strict 0 DC). */
    unsigned max_dark0 = (white_end - net[0]) / 2u;
    unsigned target_dark0 = (net[0] * 2u + 1u) / 3u;
    if (max_dark0 > target_dark0) max_dark0 = target_dark0;
    for (unsigned gray = 0; gray < 15u; ++gray)
    {
        unsigned extra = (max_dark0 * (20u - gray) + 10u) / 20u;
        if (gray == 14u && extra > max_dark0 / 4u)
            extra = max_dark0 / 4u;
        else if (gray >= 12u && extra > max_dark0 / 3u)
            extra = max_dark0 / 3u;
        unsigned d = (unsigned)dark[gray] + extra;
        unsigned limit = (white_end - net[gray]) / 2u;
        if (d > limit) d = limit;
        unsigned w = d + net[gray];
        erase[gray].white_start = (uint8_t)(white_end - w);
        erase[gray].start = (uint8_t)(erase[gray].white_start - d);
    }
    erase_white_end = (uint8_t)white_end;
    return true;
}

static bool prepare_fast_erase(int temp_c)
{
    uint32_t frames = waveform_bin_reader_get_frames(temp_c, (WAVE_TABLE_MODE_T)EPD_WAVE_GL16_FAST);
    if (frames < 8u || frames > FAST_ERASE_MAX_FRAMES) return false;

    uint8_t dark[15] = {0}, white[15] = {0};
    uint8_t draw_start[15];
    uint32_t last_e = 0u;
    for (unsigned gray = 0; gray < 15u; ++gray)
    {
        draw_start[gray] = (uint8_t)frames;
        fast_prewhite_scratch[gray] = 0u;
    }
    for (uint32_t frame = 0; frame < frames; ++frame)
    {
        waveform_bin_reader_fill_lut(wave_raw_scratch, frame);
        for (unsigned gray = 0; gray < 15u; ++gray)
        {
            unsigned code = (wave_raw_scratch[(gray << 4) | 15u] >> 3) & 3u;
            if (code == 3u) return false;
            if (code) last_e = frame;
            dark[gray] += (uint8_t)(code == 1u);
            white[gray] += (uint8_t)(code == 2u);

            code = (wave_raw_scratch[0xf0u | gray] >> 3) & 3u;
            if (draw_start[gray] != frames) continue;
            if (code == 1u) draw_start[gray] = (uint8_t)frame;
            else if (code == 2u) fast_prewhite_scratch[gray] |= 1ull << frame;
            else if (code == 3u) return false;
        }
    }
    uint32_t white_end = (last_e + 2u < frames) ? (frames - 2u) : (frames - 1u);
    if (last_e >= white_end) return false;

    /* Shift the white endpoint by the same constant across all 15 grays on
     * entry and departure so every closed gray cycle keeps exact zero DC. */
    for (int shift = (int)GL29_WHITE_SHIFT_MAX; shift >= 0; --shift)
    {
        bool ok = true;
        for (unsigned gray = 0; gray < 15u; ++gray)
        {
            fast_cand_hold[gray] = 0u;
            fast_cand_draw[gray] = 0u;
            if (white[gray] <= dark[gray]) { ok = false; break; }
            unsigned net = (unsigned)(white[gray] - dark[gray]) + (unsigned)shift;
            unsigned lead_hold = gray < 7u ? 1u : 0u;
            unsigned white_count = (white_end - lead_hold + net) / 2u;
            unsigned cap = net + 8u;
            if (cap < white[gray]) cap = white[gray];
            if (gray >= 9u && white_count > cap) white_count = cap;
            if (white_count < white[gray])
            {
                white_count = (white_end + net) / 2u;
                if (gray >= 9u && white_count > cap) white_count = cap;
            }
            if (white_count < white[gray] || net > white_count ||
                2u * white_count - net > white_end)
            {
                ok = false;
                break;
            }
            fast_cand_erase[gray].white_start = (uint8_t)(white_end - white_count);
            fast_cand_erase[gray].start = (uint8_t)(fast_cand_erase[gray].white_start - (white_count - net));

            if (shift > 0)
            {
                if (draw_start[gray] >= white_end) { ok = false; break; }
                unsigned remaining = (unsigned)shift;
                uint64_t hold = 0u, draw = 0u;
                for (unsigned frame = draw_start[gray]; frame-- > 0 && remaining;)
                {
                    uint64_t bit = 1ull << frame;
                    if (!(fast_prewhite_scratch[gray] & bit)) continue;
                    hold |= bit;
                    --remaining;
                }
                for (unsigned frame = draw_start[gray]; frame-- > 1 && remaining;)
                {
                    uint64_t bit = 1ull << frame;
                    if ((fast_prewhite_scratch[gray] & bit) && !(hold & bit)) continue;
                    draw |= bit;
                    --remaining;
                }
                if (remaining) { ok = false; break; }
                fast_cand_hold[gray] = hold;
                fast_cand_draw[gray] = draw;
            }
        }
        if (ok)
        {
            for (unsigned gray = 0; gray < 15u; ++gray)
            {
                fast_erase[gray] = fast_cand_erase[gray];
                fast_draw_hold[gray] = fast_cand_hold[gray];
                fast_draw_dark[gray] = fast_cand_draw[gray];
            }
            fast_white_end = (uint8_t)white_end;
            fast_erase0_net = (uint8_t)((unsigned)(white[0] - dark[0]) + (unsigned)shift);
            update_fast_erase_bw();
            return true;
        }
    }
    return false;
}

static void apply_erase(uint32_t *lut, uint32_t frame, unsigned end, const erase_pulse_t *pulses)
{
    if (frame >= end) return;
    for (unsigned gray = 0; gray < 15; ++gray)
    {
        const erase_pulse_t *pulse = &pulses[gray];
        unsigned code = 0;
        if (frame >= pulse->start)
            code = frame < pulse->white_start ? 1u : 2u;
        lut[(gray << 4) | 15u] = code << 3;
    }
}

const uint8_t *epd_wave_gray_repaint_indices(void)
{
    return selected_mode == WAVE_MODE_PARTIAL && gray_repaint_ready &&
           repaint_cal_zone == temp_zone_index(wave_temp_c) ?
           gray_repaint : NULL;
}

static void text_lut_set(uint32_t frame, unsigned index, unsigned code)
{
    unsigned shift = (index & 3u) * 2u;
    uint8_t *packed = &text_luts[frame][index >> 2];
    *packed = (uint8_t)((*packed & ~(3u << shift)) | ((code & 3u) << shift));
}

static int prepare_text(void)
{
    uint32_t gray_frames, du_frames, f, i;
    unsigned white_count[16] = {0}, black_count = 0;
    uint8_t white_code = 0, black_code = 0;
    int white_done = 0, black_done = 0;

    if (text_frames) return 0;
    gray_frames = waveform_bin_reader_get_frames(28, WAVE_MODE_PARTIAL);
    if (gray_frames < TEXT_ERASE_FRAMES + 2 || gray_frames > TEXT_MAX_FRAMES)
        return -RT_ERROR;
    for (f = 0; f < gray_frames; ++f)
    {
        waveform_bin_reader_fill_lut(wave_raw_scratch, f);
        for (i = 0; i < 256; ++i)
        {
            unsigned old = i >> 4, next = i & 15;
            text_lut_set(f, i, old == next || next == 0 || next == 15
                              ? 0 : ((wave_raw_scratch[i] >> 3) & 3));
        }
    }

    du_frames = waveform_bin_reader_get_frames(28, (WAVE_TABLE_MODE_T)1);
    if (!du_frames || du_frames > gray_frames) return -RT_ERROR;
    for (f = 0; f < du_frames; ++f)
    {
        uint8_t white, black;
        waveform_bin_reader_fill_lut(wave_raw_scratch, f);
        white = (wave_raw_scratch[0x0f] >> 3) & 3;
        black = (wave_raw_scratch[0xf0] >> 3) & 3;
        if (!f)
        {
            white_code = white; black_code = black;
            if (!white || !black || white == 3 || black == 3 || white == black)
                return -RT_ERROR;
        }
        /* The fitted pulse assumes a single leading DU pulse, then neutral. */
        if ((white && white_done) || (black && black_done)) return -RT_ERROR;
        if (!white) white_done = 1;
        if (!black) black_done = 1;
        if (black) ++black_count;
        for (i = 0; i < 16; ++i)
        {
            unsigned b = (wave_raw_scratch[i << 4] >> 3) & 3;
            unsigned w = (wave_raw_scratch[(i << 4) | 15] >> 3) & 3;
            if ((b && b != black_code) || (w && w != white_code)) return -RT_ERROR;
            if (i) text_lut_set(f, i << 4, b);
            if (w) ++white_count[i];
        }
    }
    if (white_count[0] != 18 || black_count != 18) return -RT_ERROR;
    /* Preserve the DU's relative erase duration for lighter old gray levels. */
    for (i = 0; i < 15; ++i)
    {
        unsigned count;
        if (!white_count[i] || white_count[i] > white_count[0]) return -RT_ERROR;
        count = (white_count[i] * TEXT_ERASE_FRAMES + white_count[0] / 2) / white_count[0];
        for (f = 0; f < count; ++f) text_lut_set(f, (i << 4) | 15, white_code);
    }
    text_frames = gray_frames;
    return 0;
}

static void refresh_polish_half(int temp_c);

void ref57_wave_init(void)
{
    text_frames = 0;
    selected_mode = 3;
    wave_temp_c = 28;
    du_b_cfg = FAST_DU_B_DEFAULT;
    du_w_cfg = FAST_DU_W_DEFAULT;
    du_pre_cfg = FAST_DU_PRE_DEFAULT;
    a2_b_cfg = FAST_A2_B_DEFAULT;
    a2_w_cfg = FAST_A2_W_DEFAULT;
    a2_pre_cfg = FAST_A2_PRE_DEFAULT;
    active_fast_b = active_fast_w = active_fast_pre = active_fast_frames = 0;
    erase_white_end = fast_white_end = fast_erase0_net = 0;
    erase_cal_zone = erase_cal_mode = repaint_cal_zone = fast_cal_zone = polish_cal_zone = -1;
    polish_half_cached = 18u;
    gl_fast_bw_preshake = true;
    ready = waveform_bin_reader_init(CUSTOM_EPD_WAVE_TABLE_SIZE) == 0;
    fast_partial_ready = ready && waveform_bin_reader_get_frames(wave_temp_c, (WAVE_TABLE_MODE_T)EPD_WAVE_GL16_FAST);
    int z = temp_zone_index(wave_temp_c);
    if (ready) refresh_polish_half(wave_temp_c);
    gray_repaint_ready = ready && prepare_gray_repaint(wave_temp_c);
    if (ready) repaint_cal_zone = z;
    erase_ready = ready && prepare_balanced_erase(wave_temp_c, WAVE_MODE_PARTIAL);
    if (ready) { erase_cal_zone = z; erase_cal_mode = WAVE_MODE_PARTIAL; }
    fast_erase_ready = fast_partial_ready && prepare_fast_erase(wave_temp_c);
    if (fast_partial_ready) fast_cal_zone = z;
}

void ref57_wave_set_temperature(int temp_c)
{
    if (temp_c < -20) temp_c = -20;
    if (temp_c > 65) temp_c = 65;
    wave_temp_c = temp_c;
}

int ref57_wave_get_temperature(void) { return wave_temp_c; }

void ref57_wave_set_fast_profile(uint8_t du_b, uint8_t du_w, uint8_t du_pre,
                                 uint8_t a2_b, uint8_t a2_w, uint8_t a2_pre,
                                 bool bw_preshake)
{
    if (du_b >= FAST_DRIVE_MIN && du_b <= FAST_DRIVE_MAX) du_b_cfg = du_b;
    if (du_w >= FAST_DRIVE_MIN && du_w <= FAST_DRIVE_MAX) du_w_cfg = du_w;
    if (du_pre <= FAST_PRE_MAX) du_pre_cfg = du_pre;
    if (a2_b >= FAST_DRIVE_MIN && a2_b <= FAST_DRIVE_MAX) a2_b_cfg = a2_b;
    if (a2_w >= FAST_DRIVE_MIN && a2_w <= FAST_DRIVE_MAX) a2_w_cfg = a2_w;
    if (a2_pre <= FAST_PRE_MAX) a2_pre_cfg = a2_pre;
    gl_fast_bw_preshake = bw_preshake;
    if (fast_erase_ready) update_fast_erase_bw();
}

void ref57_wave_get_fast_profile(uint8_t *du_b, uint8_t *du_w, uint8_t *du_pre,
                                 uint8_t *a2_b, uint8_t *a2_w, uint8_t *a2_pre,
                                 bool *bw_preshake)
{
    if (du_b) *du_b = du_b_cfg;
    if (du_w) *du_w = du_w_cfg;
    if (du_pre) *du_pre = du_pre_cfg;
    if (a2_b) *a2_b = a2_b_cfg;
    if (a2_w) *a2_w = a2_w_cfg;
    if (a2_pre) *a2_pre = a2_pre_cfg;
    if (bw_preshake) *bw_preshake = gl_fast_bw_preshake;
}

void ref57_wave_set_fast_params(uint8_t du_fast_drive, uint8_t a2_ultra_drive,
                                bool bw_preshake)
{
    ref57_wave_set_fast_profile(du_fast_drive, du_fast_drive, 0u,
                                a2_ultra_drive, a2_ultra_drive, 0u, bw_preshake);
}

void ref57_wave_get_fast_params(uint8_t *du_fast_drive, uint8_t *a2_ultra_drive,
                                bool *bw_preshake)
{
    if (du_fast_drive) *du_fast_drive = du_w_cfg;
    if (a2_ultra_drive) *a2_ultra_drive = a2_w_cfg;
    if (bw_preshake) *bw_preshake = gl_fast_bw_preshake;
}

void ref57_wave_set_full_boost(uint8_t extra_w, uint8_t extra_b)
{
    if (extra_w > 24u) extra_w = 24u;
    if (extra_b > 24u) extra_b = 24u;
    full_extra_w = extra_w;
    full_extra_b = extra_b;
}

void ref57_wave_get_full_boost(uint8_t *extra_w, uint8_t *extra_b)
{
    if (extra_w) *extra_w = full_extra_w;
    if (extra_b) *extra_b = full_extra_b;
}

void ref57_wave_set_full_lel(uint8_t lel)
{
    if (lel < EPD_WAVE_LEL_FAST) lel = EPD_WAVE_LEL_FAST;
    full_lel = lel;
}

uint8_t ref57_wave_get_full_lel(void)
{
    return full_lel;
}

uint8_t ref57_wave_frame_lel(uint32_t frame_num)
{
    if (full_lel <= EPD_WAVE_LEL_FAST) return EPD_WAVE_LEL_FAST;
    if (selected_mode == 3)
    {
        uint32_t total = active_base_frames + full_extra_b + full_extra_w;
        return (active_base_frames >= 4u && frame_num + 2u < total) ? full_lel : EPD_WAVE_LEL_FAST;
    }
    if (selected_mode == 0 && active_base_frames >= 4u && active_rail_extra > 0u)
    {
        /* Keep all 14 intermediate gray levels on the factory-calibrated 85.38 Hz
         * body while running leading/trailing pure B/W rail saturation phases at
         * full_lel (55 Hz) for maximum whiteness and jet-black contrast at 0 DC. */
        uint32_t lead = (uint32_t)active_rail_extra + (uint32_t)full_extra_b;
        uint32_t body_end = active_base_frames - 2u;
        uint32_t tail_end = lead + body_end + (uint32_t)active_rail_extra + (uint32_t)full_extra_w;
        if (frame_num < lead) return full_lel;
        if (frame_num >= lead + body_end && frame_num < tail_end) return full_lel;
    }
    return EPD_WAVE_LEL_FAST;
}

bool ref57_wave_mode_partial_diag_zero(int mode)
{
    return mode == 1 || mode == WAVE_MODE_PARTIAL || mode == EPD_WAVE_GL16_FAST ||
           mode == EPD_WAVE_TEXT || mode == EPD_WAVE_DU_FAST || mode == EPD_WAVE_A2_ULTRA;
}

static void refresh_polish_half(int temp_c)
{
    uint32_t fr = waveform_bin_reader_get_frames(temp_c, (WAVE_TABLE_MODE_T)0);
    unsigned nb = 0u, nw = 0u;
    for (uint32_t f = 0; f < fr; ++f)
    {
        waveform_bin_reader_fill_lut(wave_raw_scratch, f);
        unsigned code = (wave_raw_scratch[0xffu] >> 3) & 3u;
        if (code == 1u) ++nb;
        else if (code == 2u) ++nw;
    }
    unsigned half = nb < nw ? nb : nw;
    if (half < 6u) half = 18u;
    if (half > 72u) half = 72u;
    polish_half_cached = (uint8_t)half;
    polish_cal_zone = temp_zone_index(temp_c);
}

uint8_t ref57_wave_polish_half_phases(void)
{
    if (!ready) return 18u;
    int z = temp_zone_index(wave_temp_c);
    if (polish_cal_zone != z)
    {
        refresh_polish_half(wave_temp_c);
        if (selected_mode == 0 || selected_mode == 1 || selected_mode == 3 ||
            selected_mode == EPD_WAVE_GL16_FAST || selected_mode == WAVE_MODE_PARTIAL)
            (void)waveform_bin_reader_get_frames(wave_temp_c, (WAVE_TABLE_MODE_T)selected_mode);
    }
    return polish_half_cached;
}

int ref57_wave_prepare_mode(int mode)
{
    selected_mode = -1;
    active_fast_b = active_fast_w = active_fast_pre = active_fast_frames = 0;
    active_rail_extra = 0u;
    active_base_frames = 0u;
    if (!ready) return -RT_ERROR;
    if (mode == EPD_WAVE_DU_FAST || mode == EPD_WAVE_A2_ULTRA)
    {
        bool is_a2 = mode == EPD_WAVE_A2_ULTRA;
        uint8_t sb = scale_fast_drive(is_a2 ? a2_b_cfg : du_b_cfg, wave_temp_c);
        uint8_t sw = scale_fast_drive(is_a2 ? a2_w_cfg : du_w_cfg, wave_temp_c);
        uint8_t sp = is_a2 ? a2_pre_cfg : du_pre_cfg;
        if (sb && sw)
        {
            /* Maintain strict zero-DC (sb + sp == sw) across all temperature zones
             * whenever bipolar pre-shake is enabled. */
            if (sp > 0u && sw > sb)
            {
                unsigned need = (unsigned)(sw - sb);
                if (need > FAST_PRE_MAX)
                {
                    sp = FAST_PRE_MAX;
                    sw = (uint8_t)(sb + sp);
                }
                else sp = (uint8_t)need;
            }
            else if (wave_temp_c >= 36 && sp > 1u) --sp;
            uint8_t total_drive = (uint8_t)(sp + sw);
            if (sb > total_drive) total_drive = sb;
            selected_mode = mode;
            active_fast_b = sb;
            active_fast_w = sw;
            active_fast_pre = sp;
            active_fast_frames = (uint8_t)(total_drive + 1u);
            return 0;
        }
        /* Below 10 C fall back to the temperature-compensated vendor DU table. */
        mode = 1;
    }
    if (mode == EPD_WAVE_GL16_FAST && !fast_partial_ready) mode = WAVE_MODE_PARTIAL;
    if (mode != 0 && mode != 1 && mode != 3 &&
        mode != EPD_WAVE_GL16_FAST && mode != WAVE_MODE_PARTIAL && mode != EPD_WAVE_TEXT)
        return -RT_EINVAL;
    selected_mode = mode;
    if (mode == WAVE_MODE_PARTIAL || mode == WAVE_MODE_FULL)
    {
        int z = temp_zone_index(wave_temp_c);
        bool recal = false;
        if (erase_cal_zone != z || erase_cal_mode != mode)
        {
            erase_ready = prepare_balanced_erase(wave_temp_c, mode);
            erase_cal_zone = z;
            erase_cal_mode = mode;
            recal = true;
        }
        if (mode == WAVE_MODE_PARTIAL && repaint_cal_zone != z)
        {
            gray_repaint_ready = prepare_gray_repaint(wave_temp_c);
            repaint_cal_zone = z;
            recal = true;
        }
        if (recal) (void)waveform_bin_reader_get_frames(wave_temp_c, (WAVE_TABLE_MODE_T)mode);
    }
    else if (mode == EPD_WAVE_GL16_FAST)
    {
        int z = temp_zone_index(wave_temp_c);
        if (fast_cal_zone != z)
        {
            fast_erase_ready = prepare_fast_erase(wave_temp_c);
            fast_cal_zone = z;
            (void)waveform_bin_reader_get_frames(wave_temp_c, (WAVE_TABLE_MODE_T)mode);
        }
    }
    if (mode == EPD_WAVE_TEXT) return prepare_text();
    if (mode == WAVE_MODE_FULL)
    {
        int z = temp_zone_index(wave_temp_c);
        if (polish_cal_zone != z) refresh_polish_half(wave_temp_c);
    }
    active_base_frames = waveform_bin_reader_get_frames(wave_temp_c, (WAVE_TABLE_MODE_T)mode);
    if (mode == WAVE_MODE_FULL && full_lel > EPD_WAVE_LEL_FAST && active_base_frames >= 4u)
    {
        uint32_t t_fast = 388u + EPD_WAVE_LEL_FAST;
        uint32_t t_slow = 388u + (uint32_t)full_lel;
        uint32_t extra = ((uint32_t)polish_half_cached * (t_slow - t_fast) + t_slow - 1u) / t_slow;
        if (extra > 12u) extra = 12u;
        active_rail_extra = (uint8_t)extra;
    }
    return 0;
}

int ref57_wave_get_selected_mode(void) { return selected_mode; }

uint32_t ref57_wave_get_frames(void)
{
    if (!ready || selected_mode < 0) return 0;
    if (selected_mode == EPD_WAVE_DU_FAST || selected_mode == EPD_WAVE_A2_ULTRA)
        return active_fast_frames;
    if (selected_mode == EPD_WAVE_TEXT) return text_frames;
    uint32_t base = waveform_bin_reader_get_frames(wave_temp_c, (WAVE_TABLE_MODE_T)selected_mode);
    active_base_frames = base;
    if (base >= 4u && selected_mode == 0)
        return base + 2u * (uint32_t)active_rail_extra + (uint32_t)full_extra_b + (uint32_t)full_extra_w;
    if (base >= 4u && selected_mode == 3)
        return base + (uint32_t)full_extra_b + (uint32_t)full_extra_w;
    return base;
}

WAVE_HOT void ref57_wave_fill_lut(uint32_t *lut, uint32_t frame_num)
{
    unsigned i;
    if (selected_mode == EPD_WAVE_DU_FAST || selected_mode == EPD_WAVE_A2_ULTRA)
    {
        unsigned drive_b = active_fast_b;
        unsigned drive_w = active_fast_w;
        unsigned pre = active_fast_pre;
        if (!active_fast_frames || frame_num + 1u >= active_fast_frames)
        {
            for (i = 0; i < 256u; ++i) lut[i] = 0xff000000u;
            return;
        }
        for (i = 0; i < 256u; ++i)
        {
            unsigned old = i >> 4, next = i & 15u;
            uint32_t code = 0u;
            if (old != next)
            {
                if (next < 8u)
                {
                    unsigned dur = (old * drive_b + 7u) / 15u;
                    if (!dur) dur = 1u;
                    if (frame_num < dur) code = 1u;
                }
                else
                {
                    unsigned w_dur = ((15u - old) * drive_w + 7u) / 15u;
                    if (!w_dur) w_dur = 1u;
                    if (pre && old < 4u)
                    {
                        if (frame_num < pre) code = 1u;
                        else if (frame_num < pre + w_dur) code = 2u;
                    }
                    else if (frame_num < w_dur)
                        code = 2u;
                }
            }
            lut[i] = 0xff000000u | code;
        }
        return;
    }
    if (selected_mode == EPD_WAVE_TEXT)
    {
        if (frame_num >= text_frames)
        {
            for (i = 0; i < 256; ++i) lut[i] = 0xff000000u;
            return;
        }
        const uint8_t *codes = text_luts[frame_num];
        for (i = 0; i < 256; i += 4)
        {
            unsigned packed = *codes++;
            lut[i]     = 0xff000000u | (packed & 3u);
            lut[i + 1] = 0xff000000u | ((packed >> 2) & 3u);
            lut[i + 2] = 0xff000000u | ((packed >> 4) & 3u);
            lut[i + 3] = 0xff000000u | ((packed >> 6) & 3u);
        }
        return;
    }
    if ((selected_mode == 0 || selected_mode == 3) && active_base_frames >= 4u &&
        (active_rail_extra || full_extra_w || full_extra_b))
    {
        uint32_t rail = (selected_mode == 0) ? (uint32_t)active_rail_extra : 0u;
        uint32_t lead = rail + (uint32_t)full_extra_b;
        uint32_t tail = rail + (uint32_t)full_extra_w;
        uint32_t body_end = active_base_frames - 2u;
        if (frame_num < lead)
        {
            if (frame_num < rail)
            {
                for (i = 0; i < 256u; ++i)
                {
                    unsigned dst = i & 15u;
                    lut[i] = dst == 15u ? 0xff000001u : (dst == 0u ? 0xff000002u : 0xff000000u);
                }
            }
            else
            {
                uint32_t fill = (selected_mode == 3) ? 0xff000001u : 0xff000000u;
                for (i = 0; i < 256u; ++i) lut[i] = fill;
                if (selected_mode == 0) lut[0xffu] = 0xff000001u;
            }
            return;
        }
        if (frame_num >= lead + body_end)
        {
            uint32_t t = frame_num - (lead + body_end);
            if (t < rail)
            {
                for (i = 0; i < 256u; ++i)
                {
                    unsigned dst = i & 15u;
                    lut[i] = dst == 15u ? 0xff000002u : (dst == 0u ? 0xff000001u : 0xff000000u);
                }
            }
            else if (t < tail)
            {
                if (selected_mode == 3)
                {
                    for (i = 0; i < 256u; ++i) lut[i] = 0xff000002u;
                }
                else
                {
                    for (i = 0; i < 256u; ++i)
                        lut[i] = ((i & 15u) == 15u) ? 0xff000002u : 0xff000000u;
                }
            }
            else
            {
                for (i = 0; i < 256u; ++i) lut[i] = 0xff000000u;
            }
            return;
        }
        frame_num -= lead;
    }
    waveform_bin_reader_fill_lut(lut, frame_num);
    int z = temp_zone_index(wave_temp_c);
    const uint8_t *indices = epd_wave_gray_repaint_indices();
    if (indices)
    {
        for (unsigned gray = 0; gray < 15; ++gray)
            lut[gray_repaint_slot[gray]] = lut[gray * 17u];
    }
    if ((selected_mode == WAVE_MODE_PARTIAL || selected_mode == WAVE_MODE_FULL) &&
        erase_ready && erase_cal_zone == z && erase_cal_mode == selected_mode)
        apply_erase(lut, frame_num, erase_white_end, erase);
    else if (selected_mode == EPD_WAVE_GL16_FAST && fast_erase_ready &&
             fast_cal_zone == z && frame_num < fast_white_end)
    {
        apply_erase(lut, frame_num, fast_white_end, fast_erase);
        uint64_t bit = 1ull << frame_num;
        for (unsigned gray = 0; gray < 15; ++gray)
        {
            if (fast_draw_dark[gray] & bit) lut[0xf0u | gray] = 1u << 3;
            else if (fast_draw_hold[gray] & bit) lut[0xf0u | gray] = 0;
        }
    }
    /* Keep unchanged pixels steady during a partial scan of the whole panel. */
    bool partial = selected_mode == 1 || selected_mode == WAVE_MODE_PARTIAL ||
                   selected_mode == EPD_WAVE_GL16_FAST;
    for (i = 0; i < 256; ++i)
    {
        /* Vendor bits 4:3 -> EPD_8BIT/F2_SWAP bits 1:0. */
        lut[i] = (lut[i] >> 3) | 0xff000000u;
        if (partial && (i >> 4) == (i & 15)) lut[i] = 0xff000000u;
    }
}
