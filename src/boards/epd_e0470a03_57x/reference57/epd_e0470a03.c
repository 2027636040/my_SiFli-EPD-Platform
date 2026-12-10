#include "platform/epd_render_profile.h"
/*
 * SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 * SPDX-License-Identifier: Apache-2.0
 */
#include <rtthread.h>
#include <rtdevice.h>
#include <rthw.h>
#include <stdlib.h>
#include <string.h>
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>
#endif
#include "board.h"
#ifdef HAL_TSEN_MODULE_ENABLED
#include "bf0_hal_tsen.h"
#endif
#include "drv_io.h"
#include "drv_lcd.h"
#include "mem_section.h"
#include "epd_memory.h"
#include "epd_e0470a03_timing.h"
#include "epd_tps.h"
#include "epd_waveform.h"
#include "gyd7n6/reference_waveform.h"
#include "../epd_display_chunks.h"
#include "../epd_gray_pixels.h"
#include "../epd_panel_pm.h"
#ifdef RT_USING_PM
#include "platform/epd_power.h"
#if defined(SF32LB57X) && defined(SOC_BF0_HCPU)
#include "bf0_pm.h"
#ifdef BSP_USING_NOR_FLASH2
#include "drv_flash.h"
#endif
#ifdef RT_USING_SDIO
#include <drivers/mmcsd_core.h>
#endif
#include "platform/epd_pcm_output.h"
#define EPD_SCAN_DVFS 1
#endif
#endif

#define DBG_LEVEL DBG_ERROR
#define LOG_TAG "epd.reference57"
#include "log.h"
#define THE_LCD_ID 0x19357
#define PANEL_WIDTH 1216
#define PANEL_HEIGHT 684
#define EPD_STATS_APP_LUT 32
#define EPD_STATS_APP_GC 33
#define EPD_STATS_PIPE 34
#define PIPE_EPOCHS 120u
#define PIPE_MAX_SUBFRAMES 1000u
#define PIPE_IDLE_SUBFRAMES 90u /* < PIPE_EPOCHS so idle watchdog always retires before epoch wrap */
#define EPD_DEPOL_THRESHOLD_DEFAULT 16u
#define EPD_POLISH_HALF_DEFAULT 0u /* 0 = auto vendor GC16 0xFF zero-DC polish (18B/18W @ 21-38C) */
#define PIPE_SHADOW_BANDS (PANEL_WIDTH / 32u)
#define PIPE_TILE_COLS ((PANEL_HEIGHT + 31u) / 32u)
#define PIPE_TILE_COUNT (PIPE_SHADOW_BANDS * PIPE_TILE_COLS)
enum { PIPE_TILE_UNKNOWN = 0u, PIPE_TILE_WHITE = 1u, PIPE_TILE_BLACK = 2u, PIPE_TILE_MIXED = 3u };
typedef struct {
    uint8_t tag[PIPE_TILE_COUNT];
    uint32_t h1[PIPE_TILE_COUNT];
    uint32_t h2[PIPE_TILE_COUNT];
    epd_gray_dirty_t frame_dirty;
} pipe_tile_cache_t;
#define APP_ERASE_POLARITY_FRAMES 8u
#define APP_ERASE_FIRST 0x0fu /* black to white */
#define APP_ERASE_LAST  0x8fu /* dark gray to white */
L2_RET_BSS_SECT_BEGIN(epd_app_lut)
static const uint8_t *app_lut L2_RET_BSS_SECT(epd_app_lut);
static uint8_t staged_lut_count L2_RET_BSS_SECT(epd_app_lut);
static epd_frame_transition_t frame_transition L2_RET_BSS_SECT(epd_app_lut);
static bool app_lut_active L2_RET_BSS_SECT(epd_app_lut);
L2_RET_BSS_SECT_END

void epd_display_stage_frame(const uint8_t *phases, uint8_t count, epd_frame_transition_t transition)
{
    app_lut = phases;
    staged_lut_count = count;
    frame_transition = transition;
}
static LCDC_InitTypeDef lcdc_config;
/* Keep bulk pixel & secondary shadow buffers in L2 PSRAM; place hot dirty/pair
 * control structures (~1.9 KB) in L1 SRAM to avoid PSRAM bus contention. */
L2_NON_RET_BSS_SECT_BEGIN(reference57_pixels)
L2_NON_RET_BSS_SECT(reference57_pixels, ALIGN(64) static uint8_t mixed[PANEL_WIDTH * PANEL_HEIGHT]);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t sync_dirty);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t prepared_dirty);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t coverage_dirty);
L2_NON_RET_BSS_SECT(reference57_pixels, static uint8_t frame_coverage[EPD_GRAY_COVERAGE_BYTES]);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t fast_polish_dirty);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t pipe_dirty);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t pipe_frame_dirty);
L2_NON_RET_BSS_SECT_END
static epd_gray_dirty_t frame_dirty;
static uint8_t present_pairs[256];
static rt_timer_t rail_idle_timer;
static uint32_t rail_keepalive_ms;
static uint32_t vcom_keepalive_ms;
static rt_tick_t last_vcom_off_at;
static volatile bool idle_poweroff_req;
static volatile bool vcom_timeout_req;
static volatile bool powering_off;
static bool vcom_active;
static bool standby_hot;
static bool standby_hot_enabled = true;
#ifdef EPD_SCAN_DVFS
static volatile bool scan_dvfs_active, discharge_dvfs_active;
static bool dvfs_enabled = true;
static uint32_t dvfs_scan_hits, dvfs_scan_skips, dvfs_discharge_hits, dvfs_last_scan_mhz;

static void dvfs_lock_buses(void)
{
#ifdef BSP_USING_NOR_FLASH2
    rt_flash_lock(FLASH2_BASE_ADDR);
#endif
#ifdef RT_USING_SDIO
    rt_mmcsd_lock();
#endif
}

static void dvfs_unlock_buses(void)
{
#ifdef RT_USING_SDIO
    rt_mmcsd_unlock();
#endif
#ifdef BSP_USING_NOR_FLASH2
    rt_flash_unlock(FLASH2_BASE_ADDR);
#endif
}

static bool dvfs_try_enter(uint8_t mode, uint32_t expected_hz)
{
    if (!dvfs_enabled || epd_audio_is_active()) return false;
    dvfs_lock_buses();
    bool ok = false;
    uint8_t cur = rt_pm_run_mode_get();
    if (cur == mode && HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) == expected_hz)
    {
        ok = true;
    }
    else if (mode < cur)
    {
        rt_pm_run_enter(mode);
        ok = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) == expected_hz;
    }
    else if (mode + 1u < PM_RUN_MODE_MAX)
    {
        /* rt_pm_run_enter() applies frequency changes synchronously when
         * target < current run_mode, and defers to tidle when target > current.
         * Stepping through (mode + 1) in a critical section applies the
         * downgrade deterministically even while rdview prefetches next page. */
        rt_enter_critical();
        rt_pm_run_enter((uint8_t)(mode + 1u));
        rt_pm_run_enter(mode);
        rt_exit_critical();
        ok = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) == expected_hz;
    }
    dvfs_unlock_buses();
    return ok;
}

static void dvfs_restore_high(void)
{
    if (rt_pm_run_mode_get() == PM_RUN_MODE_HIGH_SPEED &&
        HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) == 240000000u)
        return;
    dvfs_lock_buses();
    rt_pm_run_enter(PM_RUN_MODE_HIGH_SPEED);
    dvfs_unlock_buses();
}
#endif
static bool direct_active;
static int32_t direct_changed;
static int tsen_last_raw_c = 28;
static int tsen_ambient_c = 28;
static bool tsen_valid, temp_manual_override;
static rt_tick_t tsen_sampled_at;
static uint32_t lut[HAL_LCDC_LOOKUP_TABLE_SIZE >> 2];
static struct rt_semaphore finished;
static rt_thread_t finish_thread;
static LCDC_HandleTypeDef *active_lcdc;
static LCDC_HandleTypeDef *panel_lcdc;
static volatile bool pipe_active, pipe_stop_req, pipe_abort_req, pipe_closing, pipe_polish_after, pipe_failed;
static volatile uint32_t pipe_subframe, pipe_active_until, pipe_last_commit_sf, pipe_ingest_busy;
static uint32_t pipe_retire_cursor, pipe_last_retire_sf, pipe_batch_birth_sf, pipe_batch_birth_e;
static uint8_t pipe_drive_b, pipe_drive_w, pipe_pre_b;
static bool pipe_batch_open, pipe_exited_lp, pipe_pm_held;
static pipe_tile_cache_t *pipe_tiles;
static void (*sdk_complete)(LCDC_HandleTypeDef *);
static void (*sdk_error)(LCDC_HandleTypeDef *);
static HAL_LCDC_PixelFormat input_format;
static uint32_t frame_count, next_frame;
static volatile bool drawing, powered, collecting, pending, finishing;
static volatile bool resume_pending;
static volatile bool frame_succeeded;
static bool initialized, failed;
/* Low nibbles retain the desired image even when a request fails. */
static bool shadow_known, scan_started, recovery_init, init_only;
static int32_t changed;
static uint8_t *prepared_pixels;
static uint8_t *fast_erased_mask;
static rt_device_t prepared_lcd;
ALIGN(4) static uint16_t prepared_token;
static volatile bool prepared_busy, prepared_in_flight, bench_active;
static bool pairs_ready, fast_polish_pending;
static volatile bool clear_polish_req;
static bool fast_polish_enabled = true;
static uint8_t polish_slot;
static uint8_t polish_half_phases = EPD_POLISH_HALF_DEFAULT;
static uint8_t polish_active_half;
static uint32_t polish_phase_start;
static uint32_t fast_depol_budget;
static uint32_t fast_depol_threshold = EPD_DEPOL_THRESHOLD_DEFAULT;
static EpdDrawMode prepared_mode;
static struct { const void *pixels; uint32_t stride; bool first, last; } chunk;
extern void BSP_EPD_BusIdle(void);

typedef struct {
    rt_tick_t prepare, poweron, scan, poweroff, commit, eof;
} request_timing_t;
typedef struct {
    int last_mode;
    uint32_t frame_count, skipped_frames, elapsed_ms, input_pixels;
    uint32_t completed, input, gl, gc, init, other, errors;
    request_timing_t timing;
} panel_stats_t;
static panel_stats_t panel_stats = {.last_mode = -1};
static request_timing_t request_timing;
static rt_tick_t request_started, scan_started_at;
static uint32_t request_frames, request_skipped, request_input_pixels;
static bool scan_timing_active;

static uint32_t stats_ms(rt_tick_t ticks)
{
    return (uint32_t)((uint64_t)ticks * 1000u / RT_TICK_PER_SECOND);
}

/* Count committed requests, including all scans of INIT + GC recovery.
 * Unchanged requests do not drive the panel and do not enter these counters. */
static void stats_finish_request(bool success)
{
    int mode = pipe_active ? EPD_STATS_PIPE :
               (app_lut_active ? EPD_STATS_APP_LUT : ref57_wave_get_selected_mode());
    if (!pipe_active && frame_transition == EPD_FRAME_APP_SWITCH) mode = EPD_STATS_APP_GC;
    rt_tick_t elapsed = rt_tick_get() - request_started;
    uint32_t elapsed_ms = stats_ms(elapsed);
    rt_base_t level = rt_hw_interrupt_disable();
    if (success)
    {
        panel_stats.last_mode = mode;
        panel_stats.frame_count = request_frames;
        panel_stats.skipped_frames = request_skipped;
        panel_stats.elapsed_ms = elapsed_ms;
        panel_stats.input_pixels = request_input_pixels;
        panel_stats.timing = request_timing;
        ++panel_stats.completed;
        if (mode == 1 || mode == EPD_WAVE_DU_FAST || mode == EPD_WAVE_A2_ULTRA) ++panel_stats.input;
        else if (mode == EPD_WAVE_GL16_FAST || mode == 5) ++panel_stats.gl;
        else if (mode == 0 || mode == EPD_STATS_APP_GC) ++panel_stats.gc;
        else if (mode == 3) ++panel_stats.init;
        else ++panel_stats.other;
    }
    else ++panel_stats.errors;
    rt_hw_interrupt_enable(level);
}

static void epd_sample_ambient_temp(bool post_deep_sleep)
{
#ifdef HAL_TSEN_MODULE_ENABLED
    rt_tick_t now = rt_tick_get();
    if (tsen_valid &&
        (rt_tick_t)(now - tsen_sampled_at) < rt_tick_from_millisecond(60000u))
        return;
    TSEN_HandleTypeDef htsen;
    memset(&htsen, 0, sizeof(htsen));
    htsen.Instance = hwp_tsen;
    if (HAL_TSEN_Init(&htsen) != HAL_OK) return;
    int raw = HAL_TSEN_Read(&htsen);
    HAL_TSEN_DeInit(&htsen);
    if (raw <= -30 || raw >= 85) return;
    tsen_last_raw_c = raw;
    tsen_sampled_at = now;
    if (!tsen_valid || post_deep_sleep)
    {
        /* Right after boot or DEEP sleep SoC die sits ~2 C above panel ambient. */
        tsen_ambient_c = raw - 2;
        tsen_valid = true;
    }
    else
    {
        /* Active SoC/Wi-Fi self-heating raises die temp by 4..10 C: follow cooling
         * promptly, and only raise ambient estimate conservatively. */
        if (raw - 4 < tsen_ambient_c) tsen_ambient_c = raw - 4;
        else if (raw - 8 > tsen_ambient_c) tsen_ambient_c = raw - 8;
    }
    if (!temp_manual_override) epd_wave_set_temperature(tsen_ambient_c);
#else
    (void)post_deep_sleep;
#endif
}

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static const char *stats_mode_name(int mode)
{
    switch (mode)
    {
    case -1: return "NONE";
    case 0: return "GC";
    case 1: return "INPUT_DU";
    case 3: return "INIT";
    case EPD_WAVE_GL16_FAST: return "GL_FAST";
    case 5: return "GL";
    case EPD_WAVE_TEXT: return "TEXT";
    case EPD_WAVE_DU_FAST: return "DU_FAST";
    case EPD_WAVE_A2_ULTRA: return "A2_ULTRA";
    case EPD_STATS_APP_LUT: return "APP_LUT";
    case EPD_STATS_APP_GC: return "APP_GC";
    case EPD_STATS_PIPE: return "PIPE";
    default: return "OTHER";
    }
}

static void epd_stats(int argc, char **argv)
{
    bool reset = argc == 2 && !strcmp(argv[1], "reset");
    if (argc != 1 && !reset)
    {
        rt_kprintf("usage: epd_stats [reset]\n");
        return;
    }
    rt_base_t level = rt_hw_interrupt_disable();
    if (reset)
    {
        /* In-flight requests count when they finish, even after a reset. */
        memset(&panel_stats, 0, sizeof(panel_stats));
        panel_stats.last_mode = -1;
    }
    panel_stats_t snapshot = panel_stats;
    rt_hw_interrupt_enable(level);
    rt_kprintf("epd_stats last_mode=%s mode=%d frame_count=%lu elapsed_ms=%lu\n",
               stats_mode_name(snapshot.last_mode), snapshot.last_mode,
               (unsigned long)snapshot.frame_count, (unsigned long)snapshot.elapsed_ms);
    rt_kprintf("epd_stats completed=%lu input=%lu gl=%lu gc=%lu init=%lu other=%lu errors=%lu\n",
               (unsigned long)snapshot.completed, (unsigned long)snapshot.input,
               (unsigned long)snapshot.gl, (unsigned long)snapshot.gc,
               (unsigned long)snapshot.init, (unsigned long)snapshot.other,
               (unsigned long)snapshot.errors);
    rt_kprintf("epd_stats prepare_ms=%lu poweron_ms=%lu scan_ms=%lu poweroff_ms=%lu commit_ms=%lu eof_ms=%lu input_pixels=%lu\n",
               (unsigned long)stats_ms(snapshot.timing.prepare),
               (unsigned long)stats_ms(snapshot.timing.poweron),
               (unsigned long)stats_ms(snapshot.timing.scan),
               (unsigned long)stats_ms(snapshot.timing.poweroff),
               (unsigned long)stats_ms(snapshot.timing.commit),
               (unsigned long)stats_ms(snapshot.timing.eof),
               (unsigned long)snapshot.input_pixels);
}
MSH_CMD_EXPORT(epd_stats, read or reset panel completion statistics);

static void power_off(void);
#ifdef BSP_USING_LCDC
static void epd_wave_rescan(bool clear_first);
#endif

static unsigned full_refresh_hz_x10(void)
{
    uint32_t line_clks = 388u + (uint32_t)ref57_wave_get_full_lel();
    return (unsigned)(240000000ull / (689ull * line_clks));
}

static void epd_wave_tune(int argc, char **argv)
{
    uint8_t du_b = 0, du_w = 0, du_pre = 0, a2_b = 0, a2_w = 0, a2_pre = 0;
    uint8_t full_w = 0, full_b = 0;
    bool bw_preshake = true;
    ref57_wave_get_fast_profile(&du_b, &du_w, &du_pre, &a2_b, &a2_w, &a2_pre, &bw_preshake);
    ref57_wave_get_full_boost(&full_w, &full_b);
    if (argc >= 2 && !strcmp(argv[1], "auto_temp"))
    {
        temp_manual_override = false;
        tsen_valid = false;
        epd_sample_ambient_temp(true);
    }
#ifdef EPD_SCAN_DVFS
    else if (argc >= 2 && !strcmp(argv[1], "dvfs"))
    {
        if (argc == 3)
        {
            dvfs_enabled = atoi(argv[2]) != 0;
            if (!dvfs_enabled && !scan_dvfs_active) dvfs_restore_high();
        }
    }
#endif
    else if (argc >= 2 && !strcmp(argv[1], "full_hz"))
    {
        if (argc != 3) goto usage;
        int hz = atoi(argv[2]);
        if (hz < 54 || hz > 85) goto usage;
        if (hz >= 85) ref57_wave_set_full_lel(EPD_WAVE_LEL_FAST);
        else
        {
            uint32_t clks = (24000000u + 689u * (uint32_t)hz / 2u) / (689u * (uint32_t)hz);
            uint32_t lel = clks > 388u ? clks - 388u : EPD_WAVE_LEL_FAST;
            if (lel < EPD_WAVE_LEL_FAST) lel = EPD_WAVE_LEL_FAST;
            if (lel > 255u) lel = 255u;
            ref57_wave_set_full_lel((uint8_t)lel);
        }
    }
    else if (argc >= 2 && !strcmp(argv[1], "wboost"))
    {
        if (argc < 3 || argc > 4) goto usage;
        int w = atoi(argv[2]);
        int b = argc == 4 ? atoi(argv[3]) : 0;
        if (w < 0 || w > 24 || b < 0 || b > 24) goto usage;
        ref57_wave_set_full_boost((uint8_t)w, (uint8_t)b);
    }
#ifdef BSP_USING_LCDC
    else if (argc >= 2 && !strcmp(argv[1], "rescan"))
    {
        bool clear = argc >= 3 && !strcmp(argv[2], "clear");
        epd_wave_rescan(clear);
        return;
    }
#endif
    else if (argc >= 2 && !strcmp(argv[1], "standby"))
    {
        if (argc == 3) standby_hot_enabled = atoi(argv[2]) != 0;
    }
    else if (argc >= 2 && !strcmp(argv[1], "polish"))
    {
        if (argc == 3) fast_polish_enabled = atoi(argv[2]) != 0;
    }
    else if (argc >= 2 && !strcmp(argv[1], "polish_half"))
    {
        if (argc == 3)
        {
            int v = atoi(argv[2]);
            if (v != 0 && (v < 3 || v > 36)) goto usage;
            polish_half_phases = (uint8_t)v;
        }
    }
    else if (argc >= 2 && !strcmp(argv[1], "depol"))
    {
        if (argc == 3)
        {
            int v = atoi(argv[2]);
            if (v < 0 || v > 500) goto usage;
            fast_depol_threshold = (uint32_t)v;
        }
    }
    else if (argc >= 2 && !strcmp(argv[1], "preshake"))
    {
        if (argc == 3)
            ref57_wave_set_fast_profile(du_b, du_w, du_pre, a2_b, a2_w, a2_pre, atoi(argv[2]) != 0);
    }
    else if (argc >= 2 && !strcmp(argv[1], "temp"))
    {
        if (argc == 3) { temp_manual_override = true; epd_wave_set_temperature(atoi(argv[2])); }
    }
    else if (argc >= 2 && !strcmp(argv[1], "vcom"))
    {
        if (argc == 3)
        {
            int mv = atoi(argv[2]);
            if (mv < 1500 || mv > 2500) goto usage;
            if (drawing || pipe_active || collecting || finishing ||
                prepared_busy || prepared_in_flight)
            {
                rt_kprintf("epd_wave: panel busy, retry when idle\n");
                return;
            }
            power_off();
            if (tps_set_vcom((uint16_t)mv) != RT_EOK)
            {
                rt_kprintf("epd_wave: set vcom=%d mV failed\n", mv);
                return;
            }
        }
    }
    else if (argc >= 2 && !strcmp(argv[1], "mode"))
    {
        if (argc == 3) epd_wave_set_mode(atoi(argv[2]));
    }
    else if (argc >= 4 && !strcmp(argv[1], "du"))
    {
        int b = atoi(argv[2]), w = atoi(argv[3]);
        int pre = argc >= 5 ? atoi(argv[4]) : (int)du_pre;
        if (b < 3 || b > 22 || w < 3 || w > 22 || pre < 0 || pre > 6) goto usage;
        ref57_wave_set_fast_profile((uint8_t)b, (uint8_t)w, (uint8_t)pre,
                                    a2_b, a2_w, a2_pre, bw_preshake);
    }
    else if (argc >= 4 && !strcmp(argv[1], "a2"))
    {
        int b = atoi(argv[2]), w = atoi(argv[3]);
        int pre = argc >= 5 ? atoi(argv[4]) : (int)a2_pre;
        if (b < 3 || b > 22 || w < 3 || w > 22 || pre < 0 || pre > 6) goto usage;
        ref57_wave_set_fast_profile(du_b, du_w, du_pre,
                                    (uint8_t)b, (uint8_t)w, (uint8_t)pre, bw_preshake);
    }
    else if (argc >= 2)
    {
        int d = atoi(argv[1]);
        int a = argc >= 3 ? atoi(argv[2]) : (int)a2_w;
        int p = argc >= 4 ? atoi(argv[3]) : (int)bw_preshake;
        if (d < 3 || d > 22 || a < 3 || a > 22) goto usage;
        ref57_wave_set_fast_params((uint8_t)d, (uint8_t)a, p != 0);
        if (argc >= 5)
        {
            temp_manual_override = true;
            epd_wave_set_temperature(atoi(argv[4]));
        }
    }
    ref57_wave_get_fast_profile(&du_b, &du_w, &du_pre, &a2_b, &a2_w, &a2_pre, &bw_preshake);
    ref57_wave_get_full_boost(&full_w, &full_b);
    unsigned eff_pol = polish_half_phases ? polish_half_phases : ref57_wave_polish_half_phases();
    unsigned fhz = full_refresh_hz_x10();
    rt_kprintf("epd_wave du=%u/%u+%u a2=%u/%u+%u gl_bw_preshake=%u polish=%u(%uB%uW%s) depol=%lu/%lu mode_override=%d temp_c=%d zone=%d tsen_raw=%d vcom_mv=%u full_hz=%u.%u(lel=%u) wboost=%u/%u standby_hot=%u vcom_ka_ms=%lu skipped=%lu\n",
               (unsigned)du_b, (unsigned)du_w, (unsigned)du_pre,
               (unsigned)a2_b, (unsigned)a2_w, (unsigned)a2_pre,
               (unsigned)bw_preshake, (unsigned)fast_polish_enabled,
               eff_pol, eff_pol, polish_half_phases ? "" : ":auto",
               (unsigned long)fast_depol_budget, (unsigned long)fast_depol_threshold,
               epd_wave_get_mode(), epd_wave_get_temperature(), epd_wave_get_tempzone(),
               tsen_last_raw_c, (unsigned)tps_get_vcom(),
               fhz / 10u, fhz % 10u, (unsigned)ref57_wave_get_full_lel(),
               (unsigned)full_w, (unsigned)full_b,
               (unsigned)standby_hot_enabled,
               (unsigned long)vcom_keepalive_ms, (unsigned long)panel_stats.skipped_frames);
#ifdef EPD_SCAN_DVFS
    rt_kprintf("epd_dvfs en=%u hclk_now=%luM scan_mhz=%lu hits=%lu skips=%lu disch=%lu\n",
               (unsigned)dvfs_enabled, (unsigned long)(HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) / 1000000u),
               (unsigned long)dvfs_last_scan_mhz, (unsigned long)dvfs_scan_hits,
               (unsigned long)dvfs_scan_skips, (unsigned long)dvfs_discharge_hits);
#endif
    return;
usage:
    rt_kprintf("usage: epd_wave_tune [du <b> <w> [pre] | a2 <b> <w> [pre] | preshake <0|1> | polish <0|1> | polish_half <0|3..36> | depol <0..500>]\n");
    rt_kprintf("       epd_wave_tune [temp <C> | auto_temp | vcom <1500..2500> | full_hz <54..85> | wboost <0..24> [bboost] | rescan [clear] | standby <0|1> | mode <-1|0|1|4|5|17|18>]\n");
}
MSH_CMD_EXPORT(epd_wave_tune, inspect or tune fast EPD waveform and standby settings);
#endif

static void panel_quiesce(void)
{
    epd_e0470a03_timing_stop();
    /* Stop panel drive even when the next scan reuses the powered rails. */
    HAL_PIN_Set(PAD_PA26, GPIO_A26, PIN_NOPULL, 1);
    BSP_GPIO_Set(26, 0, 1);
    BSP_LCD_GMODE_Set(0);
    HAL_Delay_us(20);
}

static void panel_enable_oe(void)
{
    GPIO_InitTypeDef oe = {.Pin = 26, .Mode = GPIO_MODE_INPUT, .Pull = GPIO_NOPULL};
    HAL_GPIO_Init(hwp_gpio1, &oe);
    HAL_PIN_Set(PAD_PA26, LCDC1_TCON_SDOE, PIN_NOPULL, 1);
}

static void finish_power_off(rt_tick_t vcom_disabled_at, bool keep_standby)
{
    /* LCDC/PTM1 are already quiesced and VCOM is off. Release IDLE before the
     * 150 ms passive rail discharge so the MCU can enter LIGHT sleep while
     * powered/powering_off keep DEEP sleep and new power-ups gated. */
#ifdef EPD_SCAN_DVFS
    scan_dvfs_active = false;
#endif
#ifdef RT_USING_PM
    rt_pm_release(PM_SLEEP_MODE_IDLE);
#endif
#ifdef EPD_SCAN_DVFS
    /* Drop to 48 MHz D1 (DLL1/DLL2 off) across the 150 ms passive discharge
     * for single non-burst turns so SoC floor drops from ~18 mA to ~3 mA. */
    if (!keep_standby && rail_keepalive_ms == 0u && !pipe_active && !bench_active)
    {
        if (dvfs_try_enter(PM_RUN_MODE_MEDIUM_SPEED, 48000000u))
        {
            discharge_dvfs_active = true;
            ++dvfs_discharge_hits;
        }
    }
    else
    {
        dvfs_restore_high();
    }
#endif
    if (keep_standby)
    {
        tps_finish_standby(vcom_disabled_at);
        standby_hot = true;
    }
    else
    {
        tps_finish_powerdown(vcom_disabled_at);
        standby_hot = false;
    }
#ifdef EPD_SCAN_DVFS
    bool was_discharge_dvfs = discharge_dvfs_active;
    discharge_dvfs_active = false;
    if (was_discharge_dvfs && epd_audio_is_active())
        dvfs_restore_high();
#endif
    BSP_EPD_BusIdle();
    epd_e0470a03_timing_release();
    powered = false;
    vcom_active = false;
}

static void rail_idle_timeout(void *parameter)
{
    (void)parameter;
    if (vcom_active) vcom_timeout_req = true;
    else idle_poweroff_req = true;
    rt_sem_release(&finished);
}

void epd_display_set_rail_keepalive_ms(uint32_t ms)
{
    rail_keepalive_ms = ms;
    if (ms == 0u) vcom_keepalive_ms = 0u;
}

void epd_display_set_vcom_keepalive_ms(uint32_t ms)
{
    vcom_keepalive_ms = ms;
}

void epd_panel_sleep(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool drop = standby_hot && !powered && !powering_off &&
                !drawing && !collecting && !finishing;
    if (drop)
    {
        standby_hot = false;
        powering_off = true;
    }
    rt_hw_interrupt_enable(level);
    if (drop)
    {
        tps_drop_standby();
        powering_off = false;
    }
}

bool epd_panel_clock_owned(void)
{
#ifdef EPD_SCAN_DVFS
    return scan_dvfs_active || discharge_dvfs_active ||
           ((idle_poweroff_req || powering_off) && rail_keepalive_ms == 0u &&
            !pipe_active && !bench_active);
#else
    return false;
#endif
}

static void power_off(void)
{
    if (rail_idle_timer) rt_timer_stop(rail_idle_timer);
    rt_base_t level = rt_hw_interrupt_disable();
    idle_poweroff_req = false;
    vcom_timeout_req = false;
    rt_hw_interrupt_enable(level);
    while (powering_off) rt_thread_mdelay(2);
    if (!powered)
    {
        if (standby_hot)
        {
            tps_drop_standby();
            standby_hot = false;
        }
        return;
    }
    panel_quiesce();
    rt_tick_t vcom_at = vcom_active ? tps_disable_vcom() : last_vcom_off_at;
    vcom_active = false;
    finish_power_off(vcom_at, false);
}

static int start_power_on(LCDC_HandleTypeDef *lcdc, bool *cold)
{
    if (rail_idle_timer) rt_timer_stop(rail_idle_timer);
    rt_base_t level = rt_hw_interrupt_disable();
    idle_poweroff_req = false;
    vcom_timeout_req = false;
    rt_hw_interrupt_enable(level);
    while (powering_off) rt_thread_mdelay(2);
    /* Idle power-down may have finished while this request was waiting. */
    *cold = !powered;
    if (!*cold)
    {
        /* Keep the TCON claim and rails across warm handoffs; check PG first
         * (75 us I2C read), then skip VCOM bounce delay if already active. */
        if (!tps_rails_good()) return -RT_ERROR;
        if (!vcom_active)
        {
            tps_enable_vcom();
            vcom_active = true;
        }
        return RT_EOK;
    }
#ifdef RT_USING_PM
    rt_pm_request(PM_SLEEP_MODE_IDLE);
#endif
    BSP_LCD_PowerUp();
    /* SDK DEEP sleep stops the clocks without issuing LCD CTRL_RESUME.
     * Restore the TCON before enabling panel power. */
    bool woke_deep = resume_pending;
    if (resume_pending)
    {
        if (HAL_LCDC_Resume(lcdc) != HAL_OK) goto fail;
        HAL_LCDC_SetROIArea(lcdc, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
        resume_pending = false;
    }
    epd_sample_ambient_temp(woke_deep);
#ifdef EPD_SCAN_DVFS
    /* Lower HCLK to 144 MHz S0 (DLL2=240 MHz -> PSRAM 120 MHz, 2.5x margin)
     * on single non-burst scans, then sync LCDC SDCLK=24 MHz and PTM1 cycles
     * to the settled HCLK before arming the panel. */
    if (!pipe_active && !bench_active && rail_keepalive_ms == 0u)
    {
        if (dvfs_try_enter(PM_RUN_MODE_NORMAL_SPEED, 144000000u))
        {
            scan_dvfs_active = true;
            ++dvfs_scan_hits;
        }
        else
        {
            scan_dvfs_active = false;
            dvfs_restore_high();
            ++dvfs_scan_skips;
        }
    }
    else
    {
        scan_dvfs_active = false;
        dvfs_restore_high();
    }
    dvfs_last_scan_mhz = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) / 1000000u;
    HAL_LCDC_SetFreq(lcdc, lcdc_config.freq);
#endif
    panel_enable_oe();
    if (!epd_e0470a03_timing_prepare(lcdc)) goto fail;
    if (tps_start_powerup() != RT_EOK)
    {
        panel_quiesce();
        tps_enter_sleep();
        standby_hot = false;
        goto fail;
    }
    standby_hot = false;
    powered = true; /* Also owns a started ramp until failure cleanup. */
    return RT_EOK;

fail:
#ifdef EPD_SCAN_DVFS
    scan_dvfs_active = false;
    dvfs_restore_high();
#endif
    BSP_EPD_BusIdle();
    epd_e0470a03_timing_release();
#ifdef RT_USING_PM
    rt_pm_release(PM_SLEEP_MODE_IDLE);
#endif
    return -RT_ERROR;
}

static void launch_scan(LCDC_HandleTypeDef *lcdc, int frames);
static EPD_GRAY_HOT void epd_active_pairs_collect(bool partial_diag_zero);

static void clear_fast_polish(void)
{
    if (!fast_polish_pending) return;
    if (fast_erased_mask)
    {
        unsigned next = 0, offset, length;
        while (epd_gray_next_span(&fast_polish_dirty, &next, &offset, &length))
            memset(fast_erased_mask + offset / 8u, 0, length / 8u);
    }
    memset(&fast_polish_dirty, 0, sizeof(fast_polish_dirty));
    fast_polish_pending = false;
}

static EPD_GRAY_HOT unsigned apply_fast_polish(uint8_t slot)
{
    if (!fast_polish_pending || !fast_erased_mask || !slot) return 0u;
    unsigned polished = 0u, next = 0, offset, length;
    while (epd_gray_next_span(&fast_polish_dirty, &next, &offset, &length))
    {
        unsigned b0 = offset >> 3, b1 = (offset + length) >> 3;
        for (unsigned bi = b0; bi < b1; ++bi)
        {
            uint8_t bits = fast_erased_mask[bi];
            if (!bits) continue;
            fast_erased_mask[bi] = 0;
            unsigned base = bi << 3;
            bool block_marked = false;
            for (unsigned k = 0; k < 8u; ++k)
            {
                if (!(bits & (1u << k))) continue;
                unsigned idx = base + k;
                uint8_t cur = mixed[idx];
                if (cur == 0xffu)
                {
                    mixed[idx] = slot;
                    ++polished;
                    if (!block_marked)
                    {
                        epd_gray_mark(&frame_dirty, idx);
                        block_marked = true;
                    }
                }
                else if ((cur >> 4) == 15u && (cur & 15u) > 0u && (cur & 15u) < 15u)
                {
                    /* Fast-erased pixels landing on a non-white gray (e.g. #EEEEEE
                     * card/dock surface) may retain residual dark pigment. Re-seed
                     * source to 0 so GL16 drives a full W->B->gray reset instead of
                     * a white-to-light-gray nudge that bakes the ghost in. */
                    uint8_t reset_pair = (uint8_t)(cur & 15u);
                    mixed[idx] = reset_pair;
                    present_pairs[reset_pair] = 1u;
                    if (!block_marked)
                    {
                        epd_gray_mark(&frame_dirty, idx);
                        block_marked = true;
                    }
                }
            }
        }
    }
    memset(&fast_polish_dirty, 0, sizeof(fast_polish_dirty));
    fast_polish_pending = false;
    return polished;
}

static EPD_GRAY_HOT void apply_polish_lut_override(uint32_t *target_lut, uint32_t frame_idx)
{
    if (!polish_slot) return;
    uint32_t half = polish_active_half ? polish_active_half : polish_half_phases;
    uint32_t code = 0u;
    if (frame_idx >= polish_phase_start)
    {
        uint32_t rel = frame_idx - polish_phase_start;
        if (rel < half) code = 1u;              /* +B rail-saturated stiction break */
        else if (rel < 2u * half) code = 2u;    /* -W exact zero-DC bright white rail */
    }
    target_lut[polish_slot] = 0xff000000u | code;
}

static EPD_GRAY_HOT void commit_pixels(void)
{
    int mode = ref57_wave_get_selected_mode();
    bool record_fast = fast_polish_enabled && fast_erased_mask && !app_lut_active &&
                       (mode == EPD_WAVE_A2_ULTRA || mode == EPD_WAVE_DU_FAST);
    unsigned next = 0, offset, length;
    while (epd_gray_next_span(&frame_dirty, &next, &offset, &length))
    {
        if (record_fast)
        {
            const uint32_t *words = (const uint32_t *)(mixed + offset);
            unsigned nbytes = length >> 3;
            uint8_t *mask = fast_erased_mask + (offset >> 3);
            bool any = false;
            for (unsigned bi = 0; bi < nbytes; ++bi)
            {
                uint32_t w0 = words[bi * 2u], w1 = words[bi * 2u + 1u];
                uint32_t d0 = (w0 ^ (w0 >> 4)) & 0x0f0f0f0fu;
                uint32_t d1 = (w1 ^ (w1 >> 4)) & 0x0f0f0f0fu;
                if (!(d0 | d1)) continue;
                uint8_t set_m = 0u, clr_m = 0u;
                for (unsigned k = 0; k < 4u; ++k)
                {
                    uint32_t p0 = (w0 >> (k * 8u)) & 0xffu;
                    if ((p0 & 15u) == 15u) { if (p0 < 0x80u) set_m |= (uint8_t)(1u << k); }
                    else clr_m |= (uint8_t)(1u << k);
                    uint32_t p1 = (w1 >> (k * 8u)) & 0xffu;
                    if ((p1 & 15u) == 15u) { if (p1 < 0x80u) set_m |= (uint8_t)(1u << (k + 4u)); }
                    else clr_m |= (uint8_t)(1u << (k + 4u));
                }
                if (set_m)
                {
                    mask[bi] = (uint8_t)((mask[bi] & ~clr_m) | set_m);
                    any = true;
                }
                else if (clr_m && mask[bi])
                {
                    mask[bi] &= (uint8_t)~clr_m;
                }
            }
            if (any)
            {
                unsigned b0 = offset / EPD_GRAY_BLOCK_BYTES;
                unsigned b1 = (offset + length - 1u) / EPD_GRAY_BLOCK_BYTES;
                for (unsigned b = b0; b <= b1; ++b)
                    epd_gray_mark(&fast_polish_dirty, b * EPD_GRAY_BLOCK_BYTES);
                fast_polish_pending = true;
            }
        }
        epd_gray_settle_span(mixed + offset, length);
    }
    if (mode == 0 || mode == 3)
    {
        clear_fast_polish();
        fast_depol_budget = 0u;
    }
    else if (mode == EPD_WAVE_DU_FAST || mode == EPD_WAVE_A2_ULTRA)
        ++fast_depol_budget;
    for (unsigned i = 0; i < EPD_GRAY_DIRTY_WORDS; ++i)
        sync_dirty.blocks[i] |= frame_dirty.blocks[i];
    memset(&frame_dirty, 0, sizeof(frame_dirty));
}

static EPD_GRAY_HOT uint8_t pipe_encode_idx(uint32_t idx)
{
    uint32_t hi = idx / 15u;
    uint32_t r = idx - hi * 15u;
    uint32_t lo = r < hi ? r : r + 1u;
    return (uint8_t)((hi << 4) | lo);
}

static EPD_GRAY_HOT uint8_t pipe_encode_b(uint32_t e) { return pipe_encode_idx(e); }
static EPD_GRAY_HOT uint8_t pipe_encode_w(uint32_t e) { return pipe_encode_idx(PIPE_EPOCHS + e); }

static EPD_GRAY_HOT void pipe_fill_lut(uint32_t cur_sf)
{
    uint32_t cur_e = cur_sf % PIPE_EPOCHS;
    for (unsigned i = 0; i < 256u; ++i) lut[i] = 0xff000000u;
    uint32_t b_len = pipe_drive_b;
    uint32_t w_len = pipe_drive_w;
    uint32_t pre = pipe_pre_b;
    for (uint32_t age = 0; age < b_len; ++age)
    {
        uint32_t e = (cur_e + PIPE_EPOCHS - age) % PIPE_EPOCHS;
        lut[pipe_encode_b(e)] = 0xff000001u;
    }
    for (uint32_t age = 0; age < pre + w_len; ++age)
    {
        uint32_t e = (cur_e + PIPE_EPOCHS - age) % PIPE_EPOCHS;
        lut[pipe_encode_w(e)] = (age < pre) ? 0xff000001u : 0xff000002u;
    }
}

static EPD_GRAY_HOT void pipe_retire_blocks(bool retire_all, uint32_t cur_e)
{
    bool record_polish = fast_polish_enabled && fast_erased_mask != NULL;
    if (retire_all)
    {
        unsigned next = 0, offset, length;
        while (epd_gray_next_span(&pipe_dirty, &next, &offset, &length))
        {
            bool dirty_out = false, polish_any = false;
            for (unsigned i = offset; i < offset + length; i += 4u)
            {
                uint32_t w;
                memcpy(&w, mixed + i, 4u);
                if (w == 0xffffffffu || w == 0x00000000u) continue;
                uint32_t d = (w ^ (w >> 4)) & 0x0f0f0f0fu;
                if (!d) continue;
                for (unsigned k = 0; k < 4u; ++k)
                {
                    uint32_t idx = i + k;
                    uint8_t cur = mixed[idx];
                    if ((cur >> 4) == (cur & 15u)) continue;
                    bool is_w = (cur & 0x80u) != 0u;
                    if (pipe_abort_req)
                    {
                        /* Aborted mid-wave (e.g. unlock screen exit): mark aborted
                         * black-bound pixels as mid-gray so the incoming screen's
                         * GL16 frame cleanly drives both black and white targets
                         * to full contrast, and white-polish aborted white pixels. */
                        mixed[idx] = is_w ? 0xffu : 0x88u;
                        if (is_w && record_polish)
                        {
                            fast_erased_mask[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
                            polish_any = true;
                        }
                        else if (!is_w && fast_erased_mask)
                            fast_erased_mask[idx >> 3] &= (uint8_t)~(1u << (idx & 7u));
                    }
                    else
                    {
                        mixed[idx] = is_w ? 0xffu : 0x00u;
                        if (is_w && record_polish)
                        {
                            fast_erased_mask[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
                            polish_any = true;
                        }
                        else if (!is_w && fast_erased_mask)
                            fast_erased_mask[idx >> 3] &= (uint8_t)~(1u << (idx & 7u));
                    }
                    dirty_out = true;
                }
            }
            if (polish_any)
            {
                unsigned b0 = offset / EPD_GRAY_BLOCK_BYTES;
                unsigned b1 = (offset + length - 1u) / EPD_GRAY_BLOCK_BYTES;
                for (unsigned b = b0; b <= b1; ++b)
                    epd_gray_mark(&fast_polish_dirty, b * EPD_GRAY_BLOCK_BYTES);
                fast_polish_pending = true;
            }
            if (dirty_out)
            {
                mpu_dcache_clean(mixed + offset, length);
                unsigned b0 = offset / EPD_GRAY_BLOCK_BYTES;
                unsigned b1 = (offset + length - 1u) / EPD_GRAY_BLOCK_BYTES;
                for (unsigned b = b0; b <= b1; ++b)
                    epd_gray_mark(&sync_dirty, b * EPD_GRAY_BLOCK_BYTES);
            }
        }
        memset(&pipe_dirty, 0, sizeof(pipe_dirty));
        pipe_retire_cursor = 0u;
        return;
    }

    /* Incremental retirement: retire finished epochs eagerly well before
     * PIPE_EPOCHS (120) can wrap around during continuous back-and-forth drags. */
    uint32_t max_len = pipe_pre_b + pipe_drive_w;
    if (pipe_drive_b > max_len) max_len = pipe_drive_b;
    uint32_t retire_age = max_len + 2u;
    unsigned budget = (pipe_subframe - pipe_last_retire_sf >= 40u) ? EPD_GRAY_BLOCKS : 1024u;
    unsigned blk = pipe_retire_cursor;
    bool wrapped = false;
    while (budget)
    {
        blk = epd_gray_find_block(&pipe_dirty, blk, true);
        if (blk >= EPD_GRAY_BLOCKS)
        {
            if (wrapped || pipe_retire_cursor == 0u) { blk = 0u; break; }
            blk = 0u;
            wrapped = true;
            continue;
        }
        if (wrapped && blk >= pipe_retire_cursor) break;
        unsigned off = blk * EPD_GRAY_BLOCK_BYTES;
        bool dirty_out = false, still_active = false, polish_any = false;
        for (unsigned i = off; i < off + EPD_GRAY_BLOCK_BYTES; i += 4u)
        {
            uint32_t w;
            memcpy(&w, mixed + i, 4u);
            if (w == 0xffffffffu || w == 0x00000000u) continue;
            uint32_t d = (w ^ (w >> 4)) & 0x0f0f0f0fu;
            if (!d) continue;
            for (unsigned k = 0; k < 4u; ++k)
            {
                uint32_t idx = i + k;
                uint8_t cur = mixed[idx];
                uint8_t hi = cur >> 4, lo = cur & 15u;
                if (hi == lo) continue;
                uint32_t cidx = (uint32_t)hi * 15u + (lo < hi ? lo : (uint32_t)(lo - 1u));
                bool is_w = cidx >= PIPE_EPOCHS;
                uint32_t ep = is_w ? (cidx - PIPE_EPOCHS) : cidx;
                uint32_t age = (cur_e + PIPE_EPOCHS - ep) % PIPE_EPOCHS;
                if (age < retire_age || age >= PIPE_EPOCHS - 8u) { still_active = true; continue; }
                mixed[idx] = is_w ? 0xffu : 0x00u;
                if (is_w && record_polish)
                {
                    fast_erased_mask[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
                    polish_any = true;
                }
                else if (!is_w && fast_erased_mask)
                    fast_erased_mask[idx >> 3] &= (uint8_t)~(1u << (idx & 7u));
                dirty_out = true;
            }
        }
        if (polish_any)
        {
            epd_gray_mark(&fast_polish_dirty, off);
            fast_polish_pending = true;
        }
        if (dirty_out)
        {
            mpu_dcache_clean(mixed + off, EPD_GRAY_BLOCK_BYTES);
            epd_gray_mark(&sync_dirty, off);
        }
        if (!still_active)
            pipe_dirty.blocks[blk >> 5] &= ~(1u << (blk & 31u));
        ++blk;
        --budget;
    }
    pipe_retire_cursor = blk < EPD_GRAY_BLOCKS ? blk : 0u;
}

static void finish_pipe_request(void)
{
    /* Block new pipe ingest/commit callers immediately while quiescing. */
    rt_base_t plevel = rt_hw_interrupt_disable();
    pipe_closing = true;
    pipe_stop_req = true;
    rt_hw_interrupt_enable(plevel);

    rt_tick_t started = rt_tick_get();
    rt_tick_t vcom_disabled_at = 0;
    bool warm_rails = !failed && rail_keepalive_ms > 0u && rail_idle_timer != RT_NULL;
    bool keep_vcom_hot = powered && warm_rails && vcom_active && vcom_keepalive_ms > 0u;
    if (powered)
    {
        panel_quiesce();
        if (!keep_vcom_hot)
        {
            vcom_disabled_at = vcom_active ? tps_disable_vcom() : last_vcom_off_at;
            vcom_active = false;
            request_timing.poweroff += vcom_disabled_at - started;
        }
    }
    /* Wait for any in-flight ingest on epic_task/main to exit before retiring
     * mixed[] or freeing pipe_tiles (prevents cross-thread UAF/state tear). */
    while (pipe_ingest_busy > 0u)
        rt_thread_mdelay(1);

    started = rt_tick_get();
    if (!failed)
    {
        /* Preserve fast_erased_mask even when pipe_end(false) is called (e.g.
         * lock/screen-switch abort) so the very next GL16 frame still polishes
         * every pixel physically fast-erased on the glass. */
        pipe_retire_blocks(true, 0u);
        fast_depol_budget += 4u;
        request_timing.commit += rt_tick_get() - started;
        frame_succeeded = true;
    }
    else
    {
        memset(&pipe_dirty, 0, sizeof(pipe_dirty));
        clear_fast_polish();
        if (scan_started) shadow_known = false;
        frame_succeeded = false;
    }
    memset(&pipe_frame_dirty, 0, sizeof(pipe_frame_dirty));
    pipe_batch_open = false;
    if (pipe_tiles) { epd_app_free(pipe_tiles); pipe_tiles = NULL; }

    bool keep_rails = powered && !failed && rail_keepalive_ms > 0u && rail_idle_timer != RT_NULL;
    if (powered && !keep_rails)
    {
        started = rt_tick_get();
        finish_power_off(vcom_disabled_at, !failed && standby_hot_enabled);
        request_timing.poweroff += rt_tick_get() - started;
    }
    else if (keep_rails)
    {
        uint32_t wait_ms = rail_keepalive_ms;
        if (keep_vcom_hot)
        {
            if (vcom_keepalive_ms < wait_ms) wait_ms = vcom_keepalive_ms;
        }
        else last_vcom_off_at = vcom_disabled_at;
        rt_tick_t ticks = rt_tick_from_millisecond(wait_ms);
        rt_timer_control(rail_idle_timer, RT_TIMER_CTRL_SET_TIME, &ticks);
        rt_timer_start(rail_idle_timer);
    }

    request_frames = pipe_subframe;
    stats_finish_request(frame_succeeded);
    if (active_lcdc)
    {
        HAL_LCDC_LayerSetFormat(active_lcdc, HAL_LCDC_LAYER_DEFAULT, input_format);
        active_lcdc->XferCpltCallback = sdk_complete;
        active_lcdc->XferErrorCallback = sdk_error;
#ifdef BSP_USING_LCDC
        if (pipe_exited_lp)
        {
            HAL_LCDC_Enter_LP(active_lcdc);
            pipe_exited_lp = false;
        }
#endif
    }
    sdk_complete = RT_NULL;
    sdk_error = RT_NULL;
    active_lcdc = NULL;
#ifdef RT_USING_PM
    if (pipe_pm_held)
    {
        rt_pm_release(PM_SLEEP_MODE_IDLE);
        rt_pm_hw_device_stop();
        pipe_pm_held = false;
    }
#endif
    rt_base_t level = rt_hw_interrupt_disable();
    pipe_active = false;
    pipe_stop_req = false;
    pipe_abort_req = false;
    pipe_closing = false;
    drawing = false;
    finishing = false;
    rt_hw_interrupt_enable(level);
#ifdef RT_USING_PM
    epd_power_notify();
#endif
}

/* Finish the scan and power-down before releasing the SDK LCD request. */
static void finish_request(void)
{
    if (pipe_active)
    {
        finish_pipe_request();
        return;
    }
    LCDC_HandleTypeDef *lcdc = active_lcdc;
    rt_tick_t started = rt_tick_get();
    if (!failed && recovery_init)
    {
        panel_quiesce();
        /* INIT establishes white independently of the old image. Retain every
         * desired target for GC16 without another TPS power cycle. */
        for (size_t i = 0; i < sizeof(mixed); ++i) mixed[i] |= 0xf0u;
        memset(&frame_dirty, 0xff, sizeof(frame_dirty));
        shadow_known = true;
        recovery_init = scan_started = false;
        finishing = false;
        int frames = ref57_wave_prepare_mode(0) == 0 ? (int)ref57_wave_get_frames() : -RT_ERROR;
        request_timing.prepare += rt_tick_get() - started;
        launch_scan(lcdc, frames);
        return;
    }
    rt_tick_t vcom_disabled_at = 0;
    bool warm_rails =
#ifdef EPD_SCAN_DVFS
        !scan_dvfs_active &&
#endif
        !failed && rail_keepalive_ms > 0u && rail_idle_timer != RT_NULL;
    bool keep_vcom_hot = powered && warm_rails && vcom_active && vcom_keepalive_ms > 0u;
    if (powered)
    {
        panel_quiesce();
#ifdef EPD_SCAN_DVFS
        scan_dvfs_active = false;
#endif
        if (!keep_vcom_hot)
        {
            vcom_disabled_at = vcom_active ? tps_disable_vcom() : last_vcom_off_at;
            vcom_active = false;
            request_timing.poweroff += vcom_disabled_at - started;
        }
    }
    started = rt_tick_get();
    if (!failed)
    {
        if (init_only)
        {
            memset(mixed, 0xff, sizeof(mixed));
            memset(&frame_dirty, 0xff, sizeof(frame_dirty));
        }
        commit_pixels();
        shadow_known = true;
    }
    else if (scan_started) shadow_known = false;
    rt_tick_t settled = rt_tick_get();
    request_timing.commit += settled - started;
    bool async_poweroff = false;
    if (powered)
    {
        if (keep_vcom_hot)
        {
            uint32_t vcom_ms = vcom_keepalive_ms < rail_keepalive_ms ?
                               vcom_keepalive_ms : rail_keepalive_ms;
            rt_tick_t ticks = rt_tick_from_millisecond(vcom_ms);
            rt_timer_control(rail_idle_timer, RT_TIMER_CTRL_SET_TIME, &ticks);
            rt_timer_start(rail_idle_timer);
        }
        else if (warm_rails)
        {
            last_vcom_off_at = vcom_disabled_at;
            rt_tick_t ticks = rt_tick_from_millisecond(rail_keepalive_ms);
            rt_timer_control(rail_idle_timer, RT_TIMER_CTRL_SET_TIME, &ticks);
            rt_timer_start(rail_idle_timer);
        }
        else if (!failed)
        {
            last_vcom_off_at = vcom_disabled_at;
            idle_poweroff_req = true;
            async_poweroff = true;
        }
        else
        {
            finish_power_off(vcom_disabled_at, false);
            request_timing.poweroff += rt_tick_get() - settled;
        }
    }
    started = rt_tick_get();
    epd_wave_finish_frame(mixed, sizeof(mixed), !failed);
    HAL_LCDC_LayerSetFormat(lcdc, HAL_LCDC_LAYER_DEFAULT, input_format);
    void (*callback)(LCDC_HandleTypeDef *) = sdk_complete;
    sdk_complete = RT_NULL;
    lcdc->XferCpltCallback = callback;
    lcdc->XferErrorCallback = sdk_error;
    frame_succeeded = !failed;
    request_timing.commit += rt_tick_get() - started;
    stats_finish_request(frame_succeeded);
    frame_transition = EPD_FRAME_NORMAL;
    polish_slot = 0u;
    drawing = finishing = false;
    if (callback) callback(lcdc);
    if (async_poweroff) rt_sem_release(&finished);
#ifdef RT_USING_PM
    epd_power_notify_idle();
#endif
}

static void finish_pending(void)
{
    if (finishing)
    {
        finish_request();
        return;
    }
    if (vcom_timeout_req)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        bool drop_vcom = vcom_timeout_req && powered && vcom_active &&
                         !drawing && !finishing && !collecting;
        vcom_timeout_req = false;
        rt_hw_interrupt_enable(level);
        if (drop_vcom)
        {
            last_vcom_off_at = tps_disable_vcom();
            vcom_active = false;
            if (rail_keepalive_ms > vcom_keepalive_ms && rail_idle_timer)
            {
                rt_tick_t ticks = rt_tick_from_millisecond(rail_keepalive_ms - vcom_keepalive_ms);
                rt_timer_control(rail_idle_timer, RT_TIMER_CTRL_SET_TIME, &ticks);
                rt_timer_start(rail_idle_timer);
                return;
            }
            idle_poweroff_req = true;
        }
    }
    if (idle_poweroff_req)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        bool run = idle_poweroff_req && powered && !drawing && !finishing && !collecting;
        idle_poweroff_req = false;
        if (run) powering_off = true;
        rt_hw_interrupt_enable(level);
        if (run)
        {
            rt_tick_t vcom_at = vcom_active ? tps_disable_vcom() : last_vcom_off_at;
            vcom_active = false;
            finish_power_off(vcom_at, standby_hot_enabled && rail_keepalive_ms > 0u);
            powering_off = false;
#ifdef RT_USING_PM
            epd_power_notify_idle();
#endif
        }
    }
}

static void finish_entry(void *parameter)
{
    (void)parameter;
    for (;;)
    {
        rt_sem_take(&finished, RT_WAITING_FOREVER);
        finish_pending();
    }
}

static void finish_scan(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool signal = !finishing;
    finishing = true;
    if (signal && scan_timing_active)
    {
        rt_tick_t now = rt_tick_get();
        request_timing.scan += now - scan_started_at;
        /* Offset from request start, not another additive phase. Recovery
         * replaces the INIT endpoint with the final successful GC endpoint. */
        if (!failed) request_timing.eof = now - request_started;
        scan_timing_active = false;
    }
    rt_hw_interrupt_enable(level);
    if (signal) rt_sem_release(&finished);
}

/* Extend the erase only over existing HOLD slots, preserving the net drive. */
static bool app_erase_fits(void)
{
    for (unsigned frame = 0; frame < 2u * APP_ERASE_POLARITY_FRAMES; ++frame)
    {
        epd_wave_table_fill_lut(lut, frame);
        for (unsigned i = APP_ERASE_FIRST; i <= APP_ERASE_LAST; i += 16u)
            if (lut[i] & 3u) return false;
    }
    return true;
}

static EPD_GRAY_HOT bool start_frame(LCDC_HandleTypeDef *lcdc, uint32_t index)
{
    if (index >= frame_count) return false;
    if (app_lut_active)
    {
        const uint8_t *phase = app_lut + index * EPD_LUT_PHASE_BYTES;
        for (unsigned i = 0; i < 256; ++i)
            lut[i] = 0xff000000u | ((phase[i / 4u] >> (2u * (i % 4u))) & 3u);
    }
    else
    {
        epd_wave_table_fill_lut(lut, index);
        apply_polish_lut_override(lut, index);
        if (frame_transition == EPD_FRAME_APP_SWITCH && index < 2u * APP_ERASE_POLARITY_FRAMES)
        {
            uint32_t drive = index < APP_ERASE_POLARITY_FRAMES ? 1u : 2u;
            for (unsigned i = APP_ERASE_FIRST; i <= APP_ERASE_LAST; i += 16u)
                lut[i] |= drive;
        }
    }
    epd_e0470a03_timing_set_lel(lcdc, app_lut_active ? EPD_WAVE_LEL_FAST : ref57_wave_frame_lel(index));
    BSP_LCD_GMODE_Set(0);
    HAL_Delay_us(1);
    BSP_LCD_GMODE_Set(1);
    if (!epd_e0470a03_timing_arm()) { failed = true; return false; }
    if (HAL_LCDC_SendLayerData_IT(lcdc) == HAL_OK) return true;
    failed = true;
    LOG_E("frame %u failed", index);
    return false;
}

static EPD_GRAY_HOT bool start_pipe_subframe(LCDC_HandleTypeDef *lcdc, uint32_t sf)
{
    pipe_fill_lut(sf);
    BSP_LCD_GMODE_Set(0);
    HAL_Delay_us(1);
    BSP_LCD_GMODE_Set(1);
    if (!epd_e0470a03_timing_arm()) { failed = true; return false; }
    if (HAL_LCDC_SendLayerData_IT(lcdc) == HAL_OK) return true;
    failed = true;
#ifdef BSP_USING_LCDC
    LOG_E("pipe sf %u failed state=%d err=0x%lx", sf, (int)lcdc->State, (unsigned long)lcdc->ErrorCode);
#endif
    return false;
}

static void frame_complete(LCDC_HandleTypeDef *lcdc)
{
    bool timing_ok = epd_e0470a03_timing_complete();
    /* The HAL records ICB overflow but still dispatches the EOF callback. */
    if (!timing_ok || (lcdc->ErrorCode & HAL_LCDC_ERROR_OVERFLOW))
    {
        failed = true;
        if (pipe_active) pipe_failed = true;
        finish_scan();
        return;
    }
    if (pipe_active)
    {
        uint32_t next_sf = ++pipe_subframe;
        if (pipe_abort_req ||
            (pipe_stop_req && next_sf >= pipe_active_until) ||
            (next_sf >= pipe_active_until && (next_sf - pipe_last_commit_sf) >= PIPE_IDLE_SUBFRAMES) ||
            next_sf >= PIPE_MAX_SUBFRAMES)
        {
            finish_scan();
            return;
        }
        if (!start_pipe_subframe(lcdc, next_sf)) finish_scan();
        return;
    }
    if (!start_frame(lcdc, next_frame++)) finish_scan();
}

static void frame_error(LCDC_HandleTypeDef *lcdc)
{
    (void)lcdc;
    failed = true;
    finish_scan();
}

void epd_display_queue_chunk(const void *pixels, uint32_t stride, bool first, bool last)
{
    rt_base_t level = rt_hw_interrupt_disable();
    RT_ASSERT(pixels && !chunk.pixels);
    chunk.stride = stride;
    chunk.first = first;
    chunk.last = last;
    chunk.pixels = pixels;
    rt_hw_interrupt_enable(level);
}

void epd_display_set_pending(bool value) { pending = value; }
void epd_panel_resume(void) { resume_pending = true; }
bool epd_panel_last_frame_succeeded(void) { return frame_succeeded; }
void epd_panel_get_stats(uint32_t *full_count, uint32_t *partial_count, uint32_t *error_count)
{
    rt_base_t level = rt_hw_interrupt_disable();
    uint32_t full = panel_stats.gc + panel_stats.init;
    uint32_t partial = panel_stats.gl + panel_stats.input + panel_stats.other;
    uint32_t errs = panel_stats.errors;
    rt_hw_interrupt_enable(level);
    if (full_count) *full_count = full;
    if (partial_count) *partial_count = partial;
    if (error_count) *error_count = errs;
}
bool epd_panel_idle(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool idle = !drawing && !pipe_active && !powered && !powering_off && !collecting &&
                !chunk.pixels && !pending && !prepared_in_flight && !direct_active;
    rt_hw_interrupt_enable(level);
    return idle;
}

bool epd_display_prepare_init(void)
{
    prepared_lcd = rt_device_find("lcd");
    if (!prepared_lcd) return false;
    prepared_pixels = epd_app_alloc(EPD_GRAY_PREPARE_BYTES, EPD_APP_PSRAM);
    if (!prepared_pixels) return false;
    memset(prepared_pixels, 0, EPD_GRAY_PREPARE_BYTES);
    if (!fast_erased_mask)
    {
        fast_erased_mask = epd_app_alloc(EPD_GRAY_COVERAGE_BYTES, EPD_APP_PSRAM);
        if (fast_erased_mask) memset(fast_erased_mask, 0, EPD_GRAY_COVERAGE_BYTES);
    }
    return true;
}

static bool prepared_ready(void) { return prepared_pixels && !prepared_busy && !pipe_active; }
static bool direct_ready(void)
{
    return prepared_pixels && !prepared_busy && !prepared_in_flight &&
           !drawing && !pipe_active && !collecting && !finishing;
}
bool epd_display_can_prepare(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool ready = !bench_active && prepared_pixels && !prepared_busy &&
                 (!pipe_active || pipe_abort_req);
    rt_hw_interrupt_enable(level);
    return ready;
}
bool epd_display_can_direct(void) { return !bench_active && direct_ready(); }
bool epd_display_prepared_in_flight(void) { return prepared_in_flight; }

static EPD_GRAY_HOT void prepare_portrait_unaligned(const uint8_t *pixels, uint32_t stride,
                                       uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t *valid = prepared_pixels + EPD_GRAY_BYTES / 2u;
    for (unsigned y = y0; y <= y1; ++y)
    {
        const uint8_t *row = pixels + (uint32_t)(y - y0) * stride;
        for (unsigned x = x0; x <= x1; ++x)
        {
            epd_gray_prepare_pixel(prepared_pixels, valid,
                                   (PANEL_HEIGHT - 1u - x) * PANEL_WIDTH + y, row[x - x0] >> 4);
        }
    }
}

void epd_display_prepare_l8_portrait(const uint8_t *pixels, uint32_t stride,
                                     uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    if (!epd_display_can_prepare() || x0 > x1 || y0 > y1 ||
        x1 >= PANEL_HEIGHT || y1 >= PANEL_WIDTH) return;
    for (unsigned x = x0; x <= x1; ++x)
    {
        unsigned offset = (PANEL_HEIGHT - 1u - x) * PANEL_WIDTH;
        unsigned last = (offset + y1) / EPD_GRAY_BLOCK_BYTES;
        for (unsigned block = (offset + y0) / EPD_GRAY_BLOCK_BYTES; block <= last; ++block)
            epd_gray_mark(&prepared_dirty, block * EPD_GRAY_BLOCK_BYTES);
    }
    uint16_t ay0 = (uint16_t)((y0 + 7u) & ~7u);
    uint16_t ay1 = (uint16_t)(((uint32_t)y1 + 1u) & ~7u);
    if (ay1 > ay0)
    {
        if (y0 < ay0)
            prepare_portrait_unaligned(pixels, stride, x0, y0, x1, (uint16_t)(ay0 - 1u));
        const epd_gray_area_t area = {x0, ay0, x1, (uint16_t)(ay1 - 1u)};
        const uint8_t *mid = pixels + (uint32_t)(ay0 - y0) * stride;
        epd_gray_prepare_l8_packed(prepared_pixels, mid, stride, &area);
        if (ay1 <= y1)
            prepare_portrait_unaligned(pixels + (uint32_t)(ay1 - y0) * stride, stride,
                                       x0, ay1, x1, y1);
        return;
    }
    prepare_portrait_unaligned(pixels, stride, x0, y0, x1, y1);
}

void epd_display_prepare_l8_landscape(const uint8_t *pixels, uint32_t stride,
                                      uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    if (!epd_display_can_prepare() || x0 > x1 || y0 > y1 ||
        x1 >= PANEL_WIDTH || y1 >= PANEL_HEIGHT) return;
    const epd_gray_area_t area = {x0, y0, x1, y1};
    epd_gray_prepare_l8_native(prepared_pixels, &prepared_dirty, pixels, stride, &area);
}

static void clear_coverage(void)
{
    unsigned next = 0, offset, length;
    while (epd_gray_next_span(&coverage_dirty, &next, &offset, &length))
        memset(frame_coverage + offset / 8u, 0, length / 8u);
    memset(&coverage_dirty, 0, sizeof(coverage_dirty));
}

static EPD_GRAY_HOT int32_t count_dirty_changed(void)
{
    int32_t total = 0;
    unsigned next = 0, offset, length;
    while (epd_gray_next_span(&frame_dirty, &next, &offset, &length))
        for (unsigned i = offset; i < offset + length; ++i)
            total += (mixed[i] >> 4) != (mixed[i] & 15u);
    return total;
}

void epd_display_direct_l8_portrait(const uint8_t *pixels, uint32_t stride,
                                    uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    if (!epd_display_can_direct() || x0 > x1 || y0 > y1 ||
        x1 >= PANEL_HEIGHT || y1 >= PANEL_WIDTH) return;
    if (!direct_active)
    {
        clear_coverage();
        direct_changed = count_dirty_changed();
        direct_active = true;
    }
    const epd_gray_area_t area = {x0, y0, x1, y1};
    direct_changed += epd_gray_direct_l8_portrait(mixed, &frame_dirty,
        frame_coverage, &coverage_dirty, pixels, stride, &area);
}

void epd_display_direct_l8_landscape(const uint8_t *pixels, uint32_t stride,
                                     uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    if (!direct_ready() || x0 > x1 || y0 > y1 ||
        x1 >= PANEL_WIDTH || y1 >= PANEL_HEIGHT) return;
    if (!direct_active)
    {
        clear_coverage();
        direct_changed = count_dirty_changed();
        direct_active = true;
    }
    const epd_gray_area_t area = {x0, y0, x1, y1};
    direct_changed += epd_gray_direct_l8_native(mixed, &frame_dirty,
        frame_coverage, &coverage_dirty, pixels, stride, &area);
}

static EPD_GRAY_HOT void consume_prepared(bool apply)
{
    unsigned next = 0, offset, length;
    if (apply)
    {
        if (direct_active)
        {
            for (unsigned i = 0; i < EPD_GRAY_DIRTY_WORDS; ++i)
                coverage_dirty.blocks[i] |= prepared_dirty.blocks[i];
        }
        else
            coverage_dirty = prepared_dirty;
    }
    while (epd_gray_next_span(&prepared_dirty, &next, &offset, &length))
    {
        uint8_t *coverage = prepared_pixels + EPD_GRAY_BYTES / 2u + offset / 8u;
        if (apply)
        {
            changed += epd_gray_apply_prepared(mixed, &frame_dirty, prepared_pixels, offset, length);
            uint8_t *dst = frame_coverage + offset / 8u;
            if (direct_active)
            {
                for (unsigned k = 0; k < length / 8u; ++k) dst[k] |= coverage[k];
            }
            else
                memcpy(dst, coverage, length / 8u);
        }
        memset(coverage, 0, length / 8u);
    }
    memset(&prepared_dirty, 0, sizeof(prepared_dirty));
    if (apply) direct_active = false;
}

void epd_display_discard_prepared(void)
{
    RT_ASSERT(epd_display_can_prepare());
    consume_prepared(false);
    direct_active = false;
    direct_changed = 0;
}

static rt_err_t prepared_complete(rt_device_t lcd, void *pixels)
{
    (void)lcd;
    if (pixels == &prepared_token)
    {
        if (prepared_busy)
        {
            consume_prepared(false);
            prepared_busy = false;
        }
        prepared_in_flight = false;
    }
    return RT_EOK;
}

void epd_display_submit_prepared(EpdDrawMode mode)
{
    RT_ASSERT(prepared_ready() && !prepared_in_flight);
    prepared_mode = mode;
    prepared_busy = prepared_in_flight = true;
    frame_succeeded = false;
    rt_device_set_tx_complete(prepared_lcd, prepared_complete);
    const struct rt_device_graphic_ops *ops = rt_graphix_ops(prepared_lcd);
    /* The SDK serializes this request with its LCD controls. The board driver
     * recognizes the token and consumes the already prepared pixels. */
    ops->set_window(0, 0, 0, 0);
    ops->draw_rect_async((const char *)&prepared_token, 0, 0, 0, 0);
}

static void begin_pixels(void)
{
    frame_succeeded = false;
    uint32_t trace = epd_render_profile_begin(EPD_RENDER_SETTLE);
    /* A failed pre-scan request or direct L8 merge already populated frame_dirty. */
    if (direct_active)
    {
        changed = direct_changed;
        direct_changed = 0;
    }
    else
    {
        changed = count_dirty_changed();
        clear_coverage();
    }
    epd_render_profile_end(EPD_RENDER_SETTLE, trace);
}

static void sync_pixels(void)
{
    for (unsigned i = 0; i < EPD_GRAY_DIRTY_WORDS; ++i)
        sync_dirty.blocks[i] |= frame_dirty.blocks[i];
    unsigned next = 0, offset, length;
    while (epd_gray_next_span(&sync_dirty, &next, &offset, &length))
        mpu_dcache_clean(mixed + offset, length);
    memset(&sync_dirty, 0, sizeof(sync_dirty));
}

static EPD_GRAY_HOT void copy_pixels(const uint8_t *pixels, uint32_t stride,
                        const epd_gray_area_t *area, HAL_LCDC_PixelFormat format)
{
    RT_ASSERT(format == LCDC_PIXEL_FORMAT_A4);
    for (unsigned x = area->x0; x <= area->x1; ++x)
        epd_gray_cover_span(frame_coverage, &coverage_dirty,
            (PANEL_HEIGHT - 1u - x) * PANEL_WIDTH + area->y0, area->y1 - area->y0 + 1u);
    for (uint32_t y = area->y0; y <= area->y1; ++y)
    {
        const uint8_t *row = pixels + (y - area->y0) * stride;
        for (uint32_t x = area->x0; x <= area->x1; ++x)
        {
            uint32_t sx = x - area->x0;
            uint8_t value = (row[sx / 2u] >> ((sx & 1u) * 4u)) & 15u;
            changed += epd_gray_store(mixed, &frame_dirty,
                                      (PANEL_HEIGHT - 1u - x) * PANEL_WIDTH + y, value);
        }
    }
}

static void LCD_Init(LCDC_HandleTypeDef *lcdc)
{
    if (!finish_thread)
    {
        rt_err_t result = rt_sem_init(&finished, "epd_end", 0, RT_IPC_FLAG_FIFO);
        RT_ASSERT(result == RT_EOK);
        finish_thread = rt_thread_create("epd_pwr", finish_entry, RT_NULL,
                                         1536, RT_THREAD_PRIORITY_HIGH + 2, 10);
        RT_ASSERT(finish_thread);
        result = rt_thread_startup(finish_thread);
        RT_ASSERT(result == RT_EOK);
        (void)result;
        rail_keepalive_ms = 250u;
        vcom_keepalive_ms = 0u;
        last_vcom_off_at = 0;
        idle_poweroff_req = false;
        vcom_timeout_req = false;
        powering_off = false;
        vcom_active = false;
        standby_hot = false;
        standby_hot_enabled = true;
        direct_active = false;
        direct_changed = 0;
        rail_idle_timer = rt_timer_create("epd_rail", rail_idle_timeout, RT_NULL,
                                          rt_tick_from_millisecond(250),
                                          RT_TIMER_FLAG_ONE_SHOT | RT_TIMER_FLAG_SOFT_TIMER);
    }
    power_off();
    vcom_keepalive_ms = 0u;
    vcom_active = false;
    standby_hot = false;
    standby_hot_enabled = true;
    temp_manual_override = false;
    tsen_valid = false;
    panel_lcdc = lcdc;
    lcdc_config = epd_e0470a03_gyd7n6_config;
    lcdc->Init = lcdc_config;
    HAL_LCDC_Init(lcdc);
    HAL_LCDC_SetROIArea(lcdc, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
    resume_pending = false;
    memset(mixed, 0xff, sizeof(mixed));
    memset(&frame_dirty, 0, sizeof(frame_dirty));
    memset(&sync_dirty, 0xff, sizeof(sync_dirty));
    memset(&coverage_dirty, 0, sizeof(coverage_dirty));
    memset(frame_coverage, 0, sizeof(frame_coverage));
    memset(&fast_polish_dirty, 0, sizeof(fast_polish_dirty));
    memset(&pipe_dirty, 0, sizeof(pipe_dirty));
    memset(&pipe_frame_dirty, 0, sizeof(pipe_frame_dirty));
    pipe_active = pipe_stop_req = pipe_abort_req = pipe_polish_after = pipe_failed = false;
    pipe_batch_open = false;
    pipe_subframe = pipe_active_until = pipe_last_commit_sf = pipe_retire_cursor = pipe_last_retire_sf = 0u;
    if (fast_erased_mask) memset(fast_erased_mask, 0, EPD_GRAY_COVERAGE_BYTES);
    fast_polish_pending = false;
    clear_polish_req = false;
    fast_polish_enabled = true;
    polish_slot = 0u;
    polish_half_phases = EPD_POLISH_HALF_DEFAULT;
    polish_phase_start = 0u;
    fast_depol_budget = 0u;
    fast_depol_threshold = EPD_DEPOL_THRESHOLD_DEFAULT;
    memset(&chunk, 0, sizeof(chunk));
    collecting = drawing = pending = finishing = false;
    frame_succeeded = false;
    shadow_known = scan_started = recovery_init = init_only = false;
    app_lut = NULL;
    staged_lut_count = 0;
    frame_transition = EPD_FRAME_NORMAL;
    app_lut_active = false;
    epd_wave_table();
    epd_sample_ambient_temp(true);
    initialized = tps_init(EPD_VCOM_MV) == RT_EOK;
    tps_enter_sleep();
    BSP_EPD_BusIdle();
}

static EPD_GRAY_HOT int epd_quantize_input_fast(uint8_t *buf, size_t len)
{
    uint32_t *words = (uint32_t *)buf;
    size_t n = len >> 2;
    if (!n) return 0;
    uint32_t chg = 0, prev = ~words[0];
    for (size_t i = 0; i < n; ++i)
    {
        uint32_t w = words[i];
        uint32_t d = (w ^ (w >> 4)) & 0x0f0f0f0fu;
        uint32_t out = w;
        if (d)
        {
            uint32_t m = (((d + 0x0f0f0f0fu) >> 4) & 0x01010101u) * 15u;
            uint32_t q = ((w & 0x08080808u) >> 3) * 15u;
            out = (w & ~m) | (q & m);
            if (out != w) words[i] = out;
            chg |= (out ^ (out >> 4)) & 0x0f0f0f0fu;
        }
        if (out != prev)
        {
            prev = out;
            present_pairs[out & 0xffu] = 1;
            present_pairs[(out >> 8) & 0xffu] = 1;
            present_pairs[(out >> 16) & 0xffu] = 1;
            present_pairs[out >> 24] = 1;
        }
    }
    return chg != 0;
}

static void LCD_WriteMultiplePixels(LCDC_HandleTypeDef *lcdc, const uint8_t *pixels,
                                    uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    const epd_gray_area_t area = {x0, y0, x1, y1};
    bool is_prepared = pixels == (const uint8_t *)&prepared_token;
    bool is_chunk = chunk.pixels == pixels;
    bool first = !is_chunk || chunk.first;
    bool last = !is_chunk || chunk.last;
    uint32_t stride = is_chunk ? chunk.stride : (x1 - x0 + 2u) / 2u;
    RT_ASSERT(!drawing && x0 <= x1 && y0 <= y1 && x1 < PANEL_HEIGHT && y1 < PANEL_WIDTH);
    if (first)
    {
        RT_ASSERT(!collecting);
        if (is_prepared) epd_wave_submit_frame(prepared_mode);
        epd_wave_begin_frame();
        begin_pixels();
        collecting = true;
    }
    RT_ASSERT(collecting);
    if (is_chunk) chunk.pixels = RT_NULL;
    uint32_t trace = epd_render_profile_begin(EPD_RENDER_COPY);
    if (is_prepared)
    {
        consume_prepared(true);
        prepared_busy = false;
    }
    else copy_pixels(pixels, stride, &area, lcdc->Layer[HAL_LCDC_LAYER_DEFAULT].data_format);
    epd_render_profile_end(EPD_RENDER_COPY, trace);
    if (!last)
    {
        if (lcdc->XferCpltCallback) lcdc->XferCpltCallback(lcdc);
        return;
    }
    if (!shadow_known && epd_wave_get_mode() != 3) epd_wave_request_full();
    request_started = rt_tick_get();
    request_frames = request_skipped = request_input_pixels = 0;
    memset(&request_timing, 0, sizeof(request_timing));
    scan_timing_active = false;
    pairs_ready = false;
    if (epd_wave_binary_target())
    {
        /* frame_dirty also retains targets from failed requests. Quantization
         * must cover those spans without replacing their physical source, and
         * simultaneously collects present_pairs in one PSRAM pass. */
        memset(present_pairs, 0, sizeof(present_pairs));
        changed = 0;
        unsigned next = 0, offset, length;
        while (epd_gray_next_span(&frame_dirty, &next, &offset, &length))
        {
            changed |= epd_quantize_input_fast(mixed + offset, length);
            request_input_pixels += length;
        }
        pairs_ready = true;
    }
    if (clear_polish_req && !epd_wave_binary_target())
    {
        clear_polish_req = false;
        clear_fast_polish();
    }
    bool will_polish = fast_polish_enabled && fast_polish_pending && shadow_known &&
                       !epd_wave_binary_target();
    bool need_depol = fast_depol_threshold > 0u && fast_depol_budget >= fast_depol_threshold &&
                      shadow_known && !epd_wave_binary_target() &&
                      epd_wave_get_mode() != 0 && epd_wave_get_mode() != 3;
    if (need_depol) epd_wave_request_full();
    int frames = epd_wave_prepare_frame(changed != 0 || will_polish || need_depol);
    int mode = ref57_wave_get_selected_mode();
    /* Full refreshes, input waveforms and unknown-shadow recovery remain
     * driven by the calibrated system table. */
    app_lut_active = staged_lut_count && frames > 0 && shadow_known &&
        (mode == EPD_WAVE_GL16_FAST || mode == 5);
    if (app_lut_active) frames = (int)staged_lut_count;
    staged_lut_count = 0;
    bool clear_first = frame_transition == EPD_FRAME_CLEAR_FIRST;
    if (frame_transition != EPD_FRAME_APP_SWITCH || !shadow_known || mode != 0 || frames != 44 || !app_erase_fits())
        frame_transition = EPD_FRAME_NORMAL;
    if (frames == 0)
    {
        collecting = false;
        commit_pixels();
        frame_succeeded = true;
        if (lcdc->XferCpltCallback) lcdc->XferCpltCallback(lcdc);
        return;
    }
    polish_slot = 0u;
    polish_phase_start = 0u;
    if (mode == 0 || mode == 3 || clear_first)
        clear_fast_polish();
    else if (will_polish && !app_lut_active &&
             (mode == EPD_WAVE_GL16_FAST || mode == 5 || mode == EPD_WAVE_TEXT))
    {
        uint32_t want_half = polish_half_phases ? polish_half_phases : ref57_wave_polish_half_phases();
        /* Promote this settle frame to vendor GL16 (mode 5, zero full-screen flash)
         * when GL16_FAST (29f) is too short for the factory zero-DC white rail
         * saturation pulse (e.g. 18B/18W + 1 HOLD = 37f at 21..38 C). */
        if (mode != 5 && (uint32_t)frames < 2u * want_half + 1u &&
            ref57_wave_prepare_mode(5) == 0)
        {
            frames = (int)ref57_wave_get_frames();
            mode = ref57_wave_get_selected_mode();
        }
        uint8_t slot = 0u;
        if (!changed)
        {
            slot = 0x0fu;
            memset(present_pairs, 0, sizeof(present_pairs));
            pairs_ready = true;
        }
        else
        {
            epd_active_pairs_collect(true);
            pairs_ready = true;
            for (int g = 14; g >= 0; --g)
            {
                uint8_t cand = (uint8_t)(((unsigned)g << 4) | 0x0fu);
                if (!present_pairs[cand]) { slot = cand; break; }
            }
        }
        if (slot)
        {
            unsigned polished = apply_fast_polish(slot);
            if (polished)
            {
                polish_slot = slot;
                present_pairs[slot] = 1u;
                uint32_t max_half = frames > 2 ? (uint32_t)(frames - 1) / 2u : 1u;
                uint32_t half = want_half;
                if (half > max_half) half = max_half;
                polish_active_half = (uint8_t)half;
                uint32_t span = 2u * half;
                if (!changed || (uint32_t)frames <= span + 1u)
                    polish_phase_start = 0u;
                else
                    polish_phase_start = (uint32_t)frames - 1u - span;
            }
            else if (!changed)
            {
                collecting = false;
                commit_pixels();
                frame_succeeded = true;
                if (lcdc->XferCpltCallback) lcdc->XferCpltCallback(lcdc);
                return;
            }
        }
    }
    active_lcdc = lcdc;
    sdk_complete = lcdc->XferCpltCallback;
    sdk_error = lcdc->XferErrorCallback;
    input_format = lcdc->Layer[HAL_LCDC_LAYER_DEFAULT].data_format;
    drawing = true;
    collecting = false;
    failed = scan_started = recovery_init = false;
    init_only = !clear_first && frames > 0 && mode == 3;
    if (frames > 0 && (clear_first || (!shadow_known && !init_only)))
    {
        recovery_init = true;
        frames = ref57_wave_prepare_mode(3) == 0 ? (int)ref57_wave_get_frames() : -RT_ERROR;
    }
    request_timing.prepare += rt_tick_get() - request_started;
    launch_scan(lcdc, frames);
}

/* Lossless leading & redundant trailing HOLD skip: collect present (old<<4|new)
 * pairs (scanning only frame_dirty for partial modes where diagonal pairs are
 * always HOLD), then trim both leading HOLDs and redundant trailing HOLDs while
 * strictly preserving one mandatory trailing 0 V capacitor-discharge HOLD phase. */
static EPD_GRAY_HOT void epd_collect_pairs_span(const uint8_t *buf, size_t len)
{
    const uint32_t *words = (const uint32_t *)buf;
    size_t nwords = len >> 2;
    if (!nwords) return;
    uint32_t prev = ~words[0];
    for (size_t i = 0; i < nwords; ++i)
    {
        uint32_t w = words[i];
        if (w == prev) continue;
        prev = w;
        present_pairs[w & 0xffu] = 1;
        present_pairs[(w >> 8) & 0xffu] = 1;
        present_pairs[(w >> 16) & 0xffu] = 1;
        present_pairs[w >> 24] = 1;
    }
}

static EPD_GRAY_HOT void epd_active_pairs_collect(bool partial_diag_zero)
{
    memset(present_pairs, 0, sizeof(present_pairs));
    if (partial_diag_zero)
    {
        unsigned next = 0, offset, length;
        while (epd_gray_next_span(&frame_dirty, &next, &offset, &length))
            epd_collect_pairs_span(mixed + offset, length);
        return;
    }
    epd_collect_pairs_span(mixed, sizeof(mixed));
}

static EPD_GRAY_HOT void epd_active_phase_range(uint32_t total_frames,
                                                uint32_t *out_start,
                                                uint32_t *out_end)
{
    if (total_frames <= 1u || init_only || recovery_init ||
        frame_transition == EPD_FRAME_APP_SWITCH)
    {
        *out_start = 0u;
        *out_end = total_frames;
        return;
    }
    uint32_t first = total_frames, last = 0u;
    for (uint32_t f = 0; f < total_frames; ++f)
    {
        bool active = false;
        if (app_lut_active)
        {
            const uint8_t *phase = app_lut + f * EPD_LUT_PHASE_BYTES;
            for (unsigned i = 0; i < 256u; ++i)
                if (present_pairs[i] && ((phase[i / 4u] >> (2u * (i % 4u))) & 3u))
                {
                    active = true;
                    break;
                }
        }
        else
        {
            epd_wave_table_fill_lut(lut, f);
            apply_polish_lut_override(lut, f);
            for (unsigned i = 0; i < 256u; ++i)
                if (present_pairs[i] && (lut[i] & 3u))
                {
                    active = true;
                    break;
                }
        }
        if (active)
        {
            if (first == total_frames) first = f;
            last = f;
        }
    }
    if (first == total_frames)
    {
        *out_start = total_frames - 1u;
        *out_end = total_frames;
        return;
    }
    /* Keep exactly one trailing HOLD phase after last_active for pixel cap discharge. */
    uint32_t end = last + 2u;
    if (end > total_frames) end = total_frames;
    *out_start = first;
    *out_end = end;
}

static void launch_scan(LCDC_HandleTypeDef *lcdc, int frames)
{
    if (!initialized || frames <= 0)
    {
        failed = true;
        finish_scan();
        return;
    }
    bool cold;
    rt_tick_t started = rt_tick_get();
    int result = start_power_on(lcdc, &cold);
    request_timing.poweron += rt_tick_get() - started;
    if (result != RT_EOK) goto fail;

    const uint8_t *indices = app_lut_active ? NULL : epd_wave_gray_repaint_indices();
    bool skip_eligible = !init_only && !recovery_init &&
                         frame_transition != EPD_FRAME_APP_SWITCH && frames > 1;
    bool partial_diag_zero = app_lut_active ||
        ref57_wave_mode_partial_diag_zero(ref57_wave_get_selected_mode());
    uint32_t total_frames = (uint32_t)frames;
    uint32_t start_idx = 0u, end_idx = total_frames;
    if (!indices)
    {
        /* Write back ordinary transition bytes, collect present pairs and scan
         * active LUT phase range while PWRUP is ramping. */
        started = rt_tick_get();
        if (skip_eligible && !(pairs_ready && partial_diag_zero))
            epd_active_pairs_collect(partial_diag_zero);
        pairs_ready = false;
        if (skip_eligible) epd_active_phase_range(total_frames, &start_idx, &end_idx);
        sync_pixels();
        request_timing.prepare += rt_tick_get() - started;
    }
    if (cold)
    {
        started = rt_tick_get();
        result = tps_wait_powerup();
        request_timing.poweron += rt_tick_get() - started;
        if (result != RT_EOK) goto fail;
        vcom_active = true;
    }

    started = rt_tick_get();
    /* Repaint rewrites the source nibbles. Do not do it until power-good,
     * so a pre-scan power failure preserves the known physical image. */
    scan_started = true;
    if (indices)
    {
        unsigned next = 0, offset, length;
        while (epd_gray_next_span(&coverage_dirty, &next, &offset, &length))
            epd_gray_repaint_span(mixed, &frame_dirty, frame_coverage, indices, offset, length);
        if (skip_eligible) epd_active_pairs_collect(partial_diag_zero);
        sync_pixels();
        if (skip_eligible) epd_active_phase_range(total_frames, &start_idx, &end_idx);
    }
    frame_count = end_idx;
    request_skipped += start_idx + (total_frames - end_idx);
    request_frames += (end_idx - start_idx);
    if (!cold) panel_enable_oe();
    HAL_LCDC_LayerSetData(lcdc, HAL_LCDC_LAYER_DEFAULT, mixed, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
    HAL_LCDC_LayerSetFormat(lcdc, HAL_LCDC_LAYER_DEFAULT, LCDC_PIXEL_FORMAT_L8);
    HAL_LCDC_LayerSetLTab(lcdc, HAL_LCDC_LAYER_DEFAULT, (LCDC_AColorDef *)lut);
    lcdc->XferCpltCallback = frame_complete;
    lcdc->XferErrorCallback = frame_error;
    /* ErrorCode is sticky across transfers; this scan owns new overflow errors. */
    lcdc->ErrorCode &= ~HAL_LCDC_ERROR_OVERFLOW;
    next_frame = start_idx + 1u;
    scan_started_at = rt_tick_get();
    request_timing.prepare += scan_started_at - started;
    scan_timing_active = true;
    if (!start_frame(lcdc, start_idx)) finish_scan();
    return;

fail:
    failed = true;
    finish_scan();
}

static uint8_t pipe_scale_drive(uint8_t base, int temp_c)
{
    unsigned d = base;
    if (temp_c < 18) d = (base * 135u + 50u) / 100u;
    else if (temp_c >= 36) d = (base * 85u + 50u) / 100u;
    if (d < 3u) d = 3u;
    if (d > 18u) d = 18u;
    return (uint8_t)d;
}

bool epd_display_pipe_active(void) { return pipe_active; }

static EPD_GRAY_HOT void pipe_seed_tiles(void)
{
    if (!pipe_tiles) return;
    memset(pipe_tiles->tag, 3u, PIPE_TILE_COUNT);
    memset(&pipe_tiles->frame_dirty, 0, sizeof(pipe_tiles->frame_dirty));
    for (unsigned r = 0u; r < PANEL_HEIGHT; ++r)
    {
        unsigned x = PANEL_HEIGHT - 1u - r;
        unsigned tx_idx = x >> 5;
        const uint32_t *row_w = (const uint32_t *)(mixed + r * PANEL_WIDTH);
        for (unsigned wy = 0u; wy < PIPE_SHADOW_BANDS; ++wy)
        {
            unsigned t = wy * PIPE_TILE_COLS + tx_idx;
            if (!pipe_tiles->tag[t]) continue;
            const uint32_t *mp = row_w + wy * 8u;
            uint32_t and_w = mp[0] & mp[1] & mp[2] & mp[3] & mp[4] & mp[5] & mp[6] & mp[7];
            uint32_t or_w  = mp[0] | mp[1] | mp[2] | mp[3] | mp[4] | mp[5] | mp[6] | mp[7];
            if (and_w == 0xffffffffu) pipe_tiles->tag[t] &= PIPE_TILE_WHITE;
            else if (or_w == 0x00000000u) pipe_tiles->tag[t] &= PIPE_TILE_BLACK;
            else pipe_tiles->tag[t] = PIPE_TILE_UNKNOWN;
        }
    }
    for (unsigned wy = 0u; wy < PIPE_SHADOW_BANDS; ++wy)
        pipe_tiles->tag[wy * PIPE_TILE_COLS + (PIPE_TILE_COLS - 1u)] = PIPE_TILE_UNKNOWN;
}

bool epd_display_pipe_begin(uint8_t drive_b, uint8_t drive_w, uint8_t pre_b)
{
    if (!initialized || !panel_lcdc || !shadow_known || pipe_active) return false;
    int temp_c = epd_wave_get_temperature();
    if (temp_c < 10) return false;
    if (!drive_b || !drive_w)
    {
        uint8_t a2_b = 4u, a2_w = 7u, a2_pre = 3u;
        ref57_wave_get_fast_profile(NULL, NULL, NULL, &a2_b, &a2_w, &a2_pre, NULL);
        if (!drive_b) drive_b = a2_b;
        if (!drive_w) drive_w = a2_w;
        if (!pre_b) pre_b = a2_pre;
    }
    if (pre_b > 6u) pre_b = 6u;

    rt_base_t level = rt_hw_interrupt_disable();
    bool busy = drawing || collecting || finishing || prepared_busy || prepared_in_flight;
    if (!busy)
    {
        drawing = true;
        pipe_active = true;
        pipe_closing = true;
        pipe_ingest_busy = 0u;
        pipe_stop_req = false;
        pipe_abort_req = false;
        pipe_polish_after = true;
        pipe_failed = false;
        pipe_batch_open = false;
        pipe_subframe = 0u;
        pipe_active_until = 2u;
        pipe_last_commit_sf = 0u;
        pipe_retire_cursor = 0u;
        pipe_last_retire_sf = 0u;
    }
    rt_hw_interrupt_enable(level);
    if (busy) return false;
    if (clear_polish_req)
    {
        clear_polish_req = false;
        clear_fast_polish();
    }

    pipe_drive_b = pipe_scale_drive(drive_b, temp_c);
    pipe_drive_w = pipe_scale_drive(drive_w, temp_c);
    /* Keep bipolar pipeline strictly zero-DC (drive_b + pre_b == drive_w) across
     * all temperature zones whenever pre-shake is enabled. */
    if (pre_b > 0u && pipe_drive_w > pipe_drive_b)
    {
        unsigned need = (unsigned)(pipe_drive_w - pipe_drive_b);
        if (need > 6u)
        {
            pipe_pre_b = 6u;
            pipe_drive_w = (uint8_t)(pipe_drive_b + 6u);
        }
        else pipe_pre_b = (uint8_t)need;
    }
    else pipe_pre_b = pre_b;
    memset(&pipe_dirty, 0, sizeof(pipe_dirty));
    memset(&pipe_frame_dirty, 0, sizeof(pipe_frame_dirty));
    if (pipe_tiles) { epd_app_free(pipe_tiles); pipe_tiles = NULL; }
    pipe_tiles = (pipe_tile_cache_t *)epd_app_alloc(sizeof(pipe_tile_cache_t), EPD_APP_PSRAM);

    active_lcdc = panel_lcdc;
    sdk_complete = panel_lcdc->XferCpltCallback;
    sdk_error = panel_lcdc->XferErrorCallback;
    input_format = panel_lcdc->Layer[HAL_LCDC_LAYER_DEFAULT].data_format;
    pipe_exited_lp = false;
    pipe_pm_held = false;
    failed = false;
    scan_started = false;
    request_started = rt_tick_get();
    request_frames = request_skipped = request_input_pixels = 0u;
    memset(&request_timing, 0, sizeof(request_timing));

#ifdef RT_USING_PM
    rt_pm_request(PM_SLEEP_MODE_IDLE);
    rt_pm_hw_device_start();
    pipe_pm_held = true;
#endif
#ifdef BSP_USING_LCDC
    if (panel_lcdc->State == HAL_LCDC_STATE_LOWPOWER)
    {
        if (HAL_LCDC_Exit_LP(panel_lcdc) != HAL_OK) goto fail;
        pipe_exited_lp = true;
    }
    HAL_LCDC_SetROIArea(panel_lcdc, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
#endif

    bool cold;
    rt_tick_t started = rt_tick_get();
    int result = start_power_on(panel_lcdc, &cold);
    request_timing.poweron += rt_tick_get() - started;
    if (result != RT_EOK) goto fail;
    sync_pixels();
    /* Pre-seed L1 836-tile cache before LCDC DMA starts (overlapped with TPS ramp). */
    pipe_seed_tiles();
    if (cold)
    {
        started = rt_tick_get();
        result = tps_wait_powerup();
        request_timing.poweron += rt_tick_get() - started;
        if (result != RT_EOK) goto fail;
        vcom_active = true;
    }
    else panel_enable_oe();

    epd_e0470a03_timing_set_lel(panel_lcdc, EPD_WAVE_LEL_FAST);
    HAL_LCDC_LayerSetData(panel_lcdc, HAL_LCDC_LAYER_DEFAULT, mixed, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
    HAL_LCDC_LayerSetFormat(panel_lcdc, HAL_LCDC_LAYER_DEFAULT, LCDC_PIXEL_FORMAT_L8);
    HAL_LCDC_LayerSetLTab(panel_lcdc, HAL_LCDC_LAYER_DEFAULT, (LCDC_AColorDef *)lut);
    panel_lcdc->XferCpltCallback = frame_complete;
    panel_lcdc->XferErrorCallback = frame_error;
    panel_lcdc->ErrorCode &= ~HAL_LCDC_ERROR_OVERFLOW;
    scan_started_at = rt_tick_get();
    scan_timing_active = true;
    scan_started = true;
    if (!start_pipe_subframe(panel_lcdc, 0u))
    {
        scan_started = false;
        goto fail;
    }
    level = rt_hw_interrupt_disable();
    pipe_closing = false;
    rt_hw_interrupt_enable(level);
    return true;

fail:
    failed = true;
    pipe_failed = true;
    finish_scan();
    while (pipe_active) rt_thread_mdelay(1);
    return false;
}

static EPD_GRAY_HOT bool pipe_update_pixel(uint32_t idx, bool want_white, uint32_t cur_e,
                                           uint8_t b_new, uint8_t w_new, bool record_polish)
{
    uint8_t cur = mixed[idx];
    uint8_t hi = cur >> 4, lo = cur & 15u;
    if (hi == lo)
    {
        if (want_white)
        {
            if (lo == 15u) return false;
            /* Always launch on future birth_e (never back-date into active DMA scan). */
            mixed[idx] = w_new;
            if (lo < 8u && record_polish)
                fast_polish_pending = true;
            return true;
        }
        if (lo == 0u) return false;
        mixed[idx] = b_new;
        return true;
    }

    uint32_t cidx = (uint32_t)hi * 15u + (lo < hi ? lo : (uint32_t)(lo - 1u));
    bool is_w = cidx >= PIPE_EPOCHS;
    if (is_w == want_white) return false;
    (void)cur_e;
    /* Never back-date into the currently scanning DMA window, and never assume
     * an interrupted W transition started from saturated black (e.g. a moving
     * white glyph inside a freshly drawn black thumb): always launch a full
     * tear-free future transition at birth_e. */
    mixed[idx] = want_white ? w_new : b_new;
    if (want_white && record_polish)
        fast_polish_pending = true;
    return true;
}

static epd_gray_dirty_t *pipe_cur_dirty(void)
{
    return pipe_tiles ? &pipe_tiles->frame_dirty : &pipe_frame_dirty;
}

static void pipe_flush_dirty(void)
{
    epd_gray_dirty_t *fd = pipe_cur_dirty();
    unsigned next = 0, offset, length;
    bool any = false;
    while (epd_gray_next_span(fd, &next, &offset, &length))
    {
        mpu_dcache_clean(mixed + offset, length);
        any = true;
    }
    if (any)
    {
        for (unsigned i = 0; i < EPD_GRAY_DIRTY_WORDS; ++i)
            pipe_dirty.blocks[i] |= fd->blocks[i];
        memset(fd, 0, sizeof(*fd));
        uint32_t max_len = pipe_pre_b + pipe_drive_w;
        if (pipe_drive_b > max_len) max_len = pipe_drive_b;
        uint32_t until = pipe_batch_birth_sf + max_len + 1u;
        rt_base_t level = rt_hw_interrupt_disable();
        if (until > pipe_active_until) pipe_active_until = until;
        rt_hw_interrupt_enable(level);
    }
}

static void pipe_open_batch(void)
{
    uint32_t cur_sf = pipe_subframe;
    pipe_last_commit_sf = cur_sf;
#ifdef BSP_USING_LCDC
    uint32_t min_sf = cur_sf + 2u;
    uint32_t init_sf = cur_sf + 3u;
#else
    uint32_t min_sf = cur_sf + 1u;
    uint32_t init_sf = cur_sf + 1u;
#endif
    if (pipe_batch_open && min_sf > pipe_batch_birth_sf)
        pipe_flush_dirty();
    if (!pipe_batch_open || min_sf > pipe_batch_birth_sf)
    {
        pipe_batch_birth_sf = init_sf;
        pipe_batch_birth_e = init_sf % PIPE_EPOCHS;
        pipe_batch_open = true;
    }
}

static bool pipe_ingest_enter(bool allow_stop_req)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool ok = pipe_active && !pipe_closing && (allow_stop_req || !pipe_stop_req);
    if (ok) ++pipe_ingest_busy;
    rt_hw_interrupt_enable(level);
    return ok;
}

static void pipe_ingest_exit(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (pipe_ingest_busy > 0u) --pipe_ingest_busy;
    rt_hw_interrupt_enable(level);
}

/* Portrait L8 -> Ring-LUT mixed[] injector.
 * Touches ONLY ONE PSRAM array (mixed[]) and ONLY on tiles that actually changed
 * according to the L1 SRAM 836-tile cache (0 PSRAM bytes on unchanged tiles;
 * 4-byte SWAR skip + 32-byte uniform batch write on changed tiles). */
EPD_GRAY_HOT void epd_display_pipe_l8_portrait(const uint8_t *pixels, uint32_t stride,
                                               uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    if (!pixels || x0 > x1 || y0 > y1 ||
        x1 >= PANEL_HEIGHT || y1 >= PANEL_WIDTH) return;
    if (!pipe_ingest_enter(false)) return;
    pipe_tile_cache_t *tiles = pipe_tiles;
    pipe_open_batch();
    uint32_t cur_e = pipe_subframe % PIPE_EPOCHS;
    uint32_t birth_e = pipe_batch_birth_e;
    uint8_t b_new = pipe_encode_b(birth_e);
    uint8_t w_new = pipe_encode_w(birth_e);
    bool record_polish = fast_polish_enabled && fast_erased_mask != NULL;
    epd_gray_dirty_t *fd = tiles ? &tiles->frame_dirty : &pipe_frame_dirty;
    uint8_t tile[32][32];
    unsigned x_len = (unsigned)(x1 - x0 + 1u);

    for (unsigned py = y0; py <= y1; )
    {
        unsigned wy = py >> 5;
        unsigned py_end = py | 31u;
        if (py_end > y1) py_end = y1;
        unsigned th = py_end - py + 1u;
        for (unsigned tx = 0u; tx < x_len; tx += 32u)
        {
            unsigned tw = x_len - tx;
            if (tw > 32u) tw = 32u;
            unsigned ax = (unsigned)x0 + tx;
            bool full_aligned = (tw == 32u) && (th == 32u) && ((ax & 31u) == 0u);
            unsigned tidx = wy * PIPE_TILE_COLS + (ax >> 5);
            bool uniform = false;
            bool uni_white = false;
            uint32_t th1 = 2166136261u, th2 = 0x9e3779b9u;
            if (tw == 32u)
            {
                uint32_t and_acc = 0xffffffffu, or_acc = 0u;
                for (unsigned ly = 0u; ly < th; ++ly)
                {
                    const uint8_t *src = pixels + (uint32_t)(py + ly - y0) * stride + tx;
                    for (unsigned k = 0u; k < 32u; k += 4u)
                    {
                        uint32_t w;
                        memcpy(&w, src + k, 4u);
                        and_acc &= w;
                        or_acc |= w;
                        if (full_aligned && tiles)
                        {
                            uint32_t bw = w & 0x80808080u;
                            th1 = (th1 ^ bw) * 16777619u;
                            th2 = ((th2 << 5) - th2) ^ (bw >> 7);
                        }
                    }
                }
                if ((and_acc & 0x80808080u) == 0x80808080u) { uniform = true; uni_white = true; }
                else if ((or_acc & 0x80808080u) == 0u) { uniform = true; uni_white = false; }
            }
            if (tiles)
            {
                if (full_aligned)
                {
                    uint8_t want_tag = uniform ? (uni_white ? PIPE_TILE_WHITE : PIPE_TILE_BLACK) : PIPE_TILE_MIXED;
                    if (tiles->tag[tidx] == want_tag &&
                        (want_tag != PIPE_TILE_MIXED ||
                         (tiles->h1[tidx] == th1 && tiles->h2[tidx] == th2)))
                        continue;
                }
                else
                {
                    tiles->tag[tidx] = PIPE_TILE_UNKNOWN;
                    unsigned tidx2 = wy * PIPE_TILE_COLS + ((ax + tw - 1u) >> 5);
                    if (tidx2 != tidx) tiles->tag[tidx2] = PIPE_TILE_UNKNOWN;
                }
            }

            if (uniform)
            {
                uint32_t target4 = uni_white ? 0xffffffffu : 0x00000000u;
                uint32_t t4 = uni_white ? 0x80808080u : 0x00000000u;
                uint32_t opp4 = ~target4;
                uint8_t code_new = uni_white ? w_new : b_new;
                for (unsigned lx = 0u; lx < tw; ++lx)
                {
                    uint32_t row_base = (PANEL_HEIGHT - 1u - (ax + lx)) * PANEL_WIDTH;
                    uint32_t idx_base = row_base + py;
                    uint8_t *dst = mixed + idx_base;
                    if (th == 32u)
                    {
                        const uint32_t *mp = (const uint32_t *)dst;
                        if ((mp[0] == target4) & (mp[1] == target4) & (mp[2] == target4) & (mp[3] == target4) &
                            (mp[4] == target4) & (mp[5] == target4) & (mp[6] == target4) & (mp[7] == target4))
                            continue;
                        if ((mp[0] == opp4) & (mp[1] == opp4) & (mp[2] == opp4) & (mp[3] == opp4) &
                            (mp[4] == opp4) & (mp[5] == opp4) & (mp[6] == opp4) & (mp[7] == opp4))
                        {
                            memset(dst, code_new, 32u);
                            if (uni_white && record_polish) fast_polish_pending = true;
                            epd_gray_mark(fd, idx_base);
                            continue;
                        }
                    }
                    bool row_chg = false;
                    unsigned ly = 0u;
                    for (; ly + 4u <= th; ly += 4u)
                    {
                        uint32_t m4;
                        memcpy(&m4, dst + ly, 4u);
                        if (((m4 ^ t4) & 0x80808080u) == 0u)
                        {
                            if (m4 == target4) continue;
                            uint32_t d = (m4 ^ (m4 >> 4)) & 0x0f0f0f0fu;
                            if (((d - 0x01010101u) & ~d & 0x80808080u) == 0u) continue;
                        }
                        if (m4 == opp4)
                        {
                            uint32_t fill = (uint32_t)code_new * 0x01010101u;
                            memcpy(dst + ly, &fill, 4u);
                            if (uni_white && record_polish) fast_polish_pending = true;
                            row_chg = true;
                            continue;
                        }
                        for (unsigned k = 0u; k < 4u; ++k)
                            row_chg |= pipe_update_pixel(idx_base + ly + k, uni_white,
                                                         cur_e, b_new, w_new, record_polish);
                    }
                    for (; ly < th; ++ly)
                        row_chg |= pipe_update_pixel(idx_base + ly, uni_white,
                                                     cur_e, b_new, w_new, record_polish);
                    if (row_chg) epd_gray_mark(fd, idx_base);
                }
            }
            else
            {
                for (unsigned ly = 0u; ly < th; ++ly)
                {
                    const uint8_t *src = pixels + (uint32_t)(py + ly - y0) * stride + tx;
                    for (unsigned lx = 0u; lx < tw; ++lx)
                        tile[lx][ly] = src[lx] & 0x80u;
                }
                for (unsigned lx = 0u; lx < tw; ++lx)
                {
                    uint32_t row_base = (PANEL_HEIGHT - 1u - (ax + lx)) * PANEL_WIDTH;
                    uint32_t idx_base = row_base + py;
                    uint8_t *dst = mixed + idx_base;
                    const uint8_t *tr = tile[lx];
                    bool row_chg = false;
                    unsigned ly = 0u;
                    for (; ly + 4u <= th; ly += 4u)
                    {
                        uint32_t m4, t4;
                        memcpy(&m4, dst + ly, 4u);
                        memcpy(&t4, tr + ly, 4u);
                        if (((m4 ^ t4) & 0x80808080u) == 0u)
                        {
                            if (m4 == 0xffffffffu || m4 == 0x00000000u) continue;
                            uint32_t d = (m4 ^ (m4 >> 4)) & 0x0f0f0f0fu;
                            if (((d - 0x01010101u) & ~d & 0x80808080u) == 0u) continue;
                        }
                        for (unsigned k = 0u; k < 4u; ++k)
                            row_chg |= pipe_update_pixel(idx_base + ly + k, tr[ly + k] != 0u,
                                                         cur_e, b_new, w_new, record_polish);
                    }
                    for (; ly < th; ++ly)
                        row_chg |= pipe_update_pixel(idx_base + ly, tr[ly] != 0u,
                                                     cur_e, b_new, w_new, record_polish);
                    if (row_chg) epd_gray_mark(fd, idx_base);
                }
            }
            if (full_aligned && tiles)
            {
                if (uniform)
                    tiles->tag[tidx] = uni_white ? PIPE_TILE_WHITE : PIPE_TILE_BLACK;
                else
                {
                    tiles->tag[tidx] = PIPE_TILE_MIXED;
                    tiles->h1[tidx] = th1;
                    tiles->h2[tidx] = th2;
                }
            }
        }
        py = py_end + 1u;
    }
    pipe_ingest_exit();
}

EPD_GRAY_HOT void epd_display_pipe_l8_landscape(const uint8_t *pixels, uint32_t stride,
                                                uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    if (!pixels || x0 > x1 || y0 > y1 ||
        x1 >= PANEL_WIDTH || y1 >= PANEL_HEIGHT) return;
    if (!pipe_ingest_enter(false)) return;
    pipe_tile_cache_t *tiles = pipe_tiles;
    if (tiles) memset(tiles->tag, PIPE_TILE_UNKNOWN, PIPE_TILE_COUNT);
    pipe_open_batch();
    uint32_t cur_e = pipe_subframe % PIPE_EPOCHS;
    uint32_t birth_e = pipe_batch_birth_e;
    uint8_t b_new = pipe_encode_b(birth_e);
    uint8_t w_new = pipe_encode_w(birth_e);
    bool record_polish = fast_polish_enabled && fast_erased_mask != NULL;
    epd_gray_dirty_t *fd = tiles ? &tiles->frame_dirty : &pipe_frame_dirty;
    unsigned x_len = (unsigned)(x1 - x0 + 1u);
    for (unsigned y = y0; y <= y1; ++y)
    {
        const uint8_t *row = pixels + (uint32_t)(y - y0) * stride;
        uint32_t row_base = y * PANEL_WIDTH + x0;
        uint8_t *dst = mixed + row_base;
        unsigned lx = 0u;
        for (; lx + 4u <= x_len; lx += 4u)
        {
            uint32_t m4, s4;
            memcpy(&m4, dst + lx, 4u);
            memcpy(&s4, row + lx, 4u);
            uint32_t t4 = s4 & 0x80808080u;
            if (((m4 ^ t4) & 0x80808080u) == 0u)
            {
                if (m4 == 0xffffffffu || m4 == 0x00000000u) continue;
                uint32_t d = (m4 ^ (m4 >> 4)) & 0x0f0f0f0fu;
                if (((d - 0x01010101u) & ~d & 0x80808080u) == 0u) continue;
            }
            uint32_t idx0 = row_base + lx;
            bool chg = false;
            for (unsigned k = 0u; k < 4u; ++k)
                chg |= pipe_update_pixel(idx0 + k, row[lx + k] >= 128u,
                                         cur_e, b_new, w_new, record_polish);
            if (chg)
            {
                epd_gray_mark(fd, idx0);
                epd_gray_mark(fd, idx0 + 3u);
            }
        }
        for (; lx < x_len; ++lx)
        {
            uint32_t idx = row_base + lx;
            if (pipe_update_pixel(idx, row[lx] >= 128u, cur_e, b_new, w_new, record_polish))
                epd_gray_mark(fd, idx);
        }
    }
    pipe_ingest_exit();
}

void epd_display_pipe_commit(void)
{
    if (!pipe_ingest_enter(true)) return;
    if (pipe_batch_open)
    {
        pipe_flush_dirty();
        pipe_batch_open = false;
        uint32_t cur_sf = pipe_subframe;
        pipe_last_commit_sf = cur_sf;
        uint32_t max_len = pipe_pre_b + pipe_drive_w;
        if (pipe_drive_b > max_len) max_len = pipe_drive_b;
        if (cur_sf >= max_len + 2u && cur_sf > pipe_last_retire_sf)
        {
            pipe_retire_blocks(false, cur_sf % PIPE_EPOCHS);
            pipe_last_retire_sf = cur_sf;
        }
    }
    pipe_ingest_exit();
}

void epd_display_pipe_request_stop(bool polish_after)
{
    if (!pipe_active) return;
    if (!pipe_abort_req) epd_display_pipe_commit();
    rt_base_t level = rt_hw_interrupt_disable();
    if (polish_after) pipe_polish_after = true;
    else if (!pipe_abort_req) pipe_polish_after = false;
    pipe_stop_req = true;
    rt_hw_interrupt_enable(level);
}

void epd_display_pipe_abort(void)
{
    if (!pipe_active) return;
    epd_display_set_rail_keepalive_ms(1250u);
    epd_display_set_vcom_keepalive_ms(350u);
    rt_base_t level = rt_hw_interrupt_disable();
    pipe_polish_after = true;
    pipe_stop_req = true;
    pipe_abort_req = true;
    rt_hw_interrupt_enable(level);
}

void epd_display_pipe_end(bool polish_after)
{
    if (!pipe_active) return;
    epd_display_pipe_request_stop(polish_after);
    while (pipe_active) rt_thread_mdelay(2);
}

void epd_display_clear_fast_polish(void)
{
    clear_polish_req = true;
}

static uint32_t LCD_ReadID(LCDC_HandleTypeDef *lcdc) { (void)lcdc; return THE_LCD_ID; }
static void LCD_DisplayOn(LCDC_HandleTypeDef *lcdc) { (void)lcdc; }
static void LCD_DisplayOff(LCDC_HandleTypeDef *lcdc) { (void)lcdc; }
static void LCD_SetRegion(LCDC_HandleTypeDef *lcdc, uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{ (void)lcdc; (void)x0; (void)y0; (void)x1; (void)y1; }
static void LCD_WritePixel(LCDC_HandleTypeDef *lcdc, uint16_t x, uint16_t y, const uint8_t *pixel)
{ (void)lcdc; (void)x; (void)y; (void)pixel; }
static void LCD_SetColorMode(LCDC_HandleTypeDef *lcdc, uint16_t mode) { (void)lcdc; (void)mode; }
static void LCD_SetBrightness(LCDC_HandleTypeDef *lcdc, uint8_t brightness)
{
    (void)lcdc;
    rt_device_t light = rt_device_find("lcdlight");
    if (light && rt_device_open(light, RT_DEVICE_OFLAG_RDWR) == RT_EOK)
    {
        rt_device_write(light, 0, &brightness, 1);
        rt_device_close(light);
    }
}
static void IdleModeOn(LCDC_HandleTypeDef *lcdc) { (void)lcdc; power_off(); }
static void IdleModeOff(LCDC_HandleTypeDef *lcdc) { (void)lcdc; }

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#ifdef BSP_USING_LCDC
static void epd_wave_rescan(bool clear_first)
{
    rt_tick_t wait_start = rt_tick_get();
    bool acquired = false;
    while ((rt_tick_t)(rt_tick_get() - wait_start) < rt_tick_from_millisecond(1500u))
    {
        rt_base_t level = rt_hw_interrupt_disable();
        if (!bench_active && direct_ready())
        {
            bench_active = true;
            acquired = true;
        }
        rt_hw_interrupt_enable(level);
        if (acquired) break;
        rt_thread_mdelay(2);
    }
    if (!acquired)
    {
        rt_kprintf("epd_wave: panel busy, retry when idle\n");
        return;
    }
    rt_err_t (*saved_cb)(rt_device_t, void *) = prepared_lcd->tx_complete;
    uint32_t saved_rail_ka = rail_keepalive_ms;
    uint32_t saved_vcom_ka = vcom_keepalive_ms;
    epd_display_set_rail_keepalive_ms(0u);
    epd_display_set_vcom_keepalive_ms(0u);
    clear_coverage();
    memset(&frame_dirty, 0xff, sizeof(frame_dirty));
    direct_active = true;
    direct_changed = 1;
    if (clear_first) epd_display_stage_frame(NULL, 0, EPD_FRAME_CLEAR_FIRST);
    epd_display_submit_prepared(EPD_DRAW_MODE_FULL);
    while (prepared_busy || prepared_in_flight || drawing || finishing) rt_thread_mdelay(1);
    panel_stats_t snap = panel_stats;
    unsigned fhz = full_refresh_hz_x10();
    uint8_t fw = 0, fb = 0;
    ref57_wave_get_full_boost(&fw, &fb);
    rt_kprintf("epd_rescan clear=%u mode=%s ph=%lu scan_ms=%lu tot_ms=%lu full_hz=%u.%u wboost=%u/%u temp=%d vcom=%u err=%lu\n",
               (unsigned)clear_first, stats_mode_name(snap.last_mode),
               (unsigned long)snap.frame_count,
               (unsigned long)stats_ms(snap.timing.scan),
               (unsigned long)snap.elapsed_ms,
               fhz / 10u, fhz % 10u, (unsigned)fw, (unsigned)fb,
               epd_wave_get_temperature(), (unsigned)tps_get_vcom(),
               (unsigned long)snap.errors);
    epd_display_set_rail_keepalive_ms(saved_rail_ka);
    epd_display_set_vcom_keepalive_ms(saved_vcom_ka);
    rt_device_set_tx_complete(prepared_lcd, saved_cb);
    bench_active = false;
}
#endif

static void epd_fast_bench(int argc, char **argv)
{
    if (argc < 2)
    {
        rt_kprintf("usage: epd_fast_bench <a2|du_fast|input|gl_fast|gc> [count=6] [partial|full]\n");
        return;
    }
    EpdDrawMode draw_mode = EPD_DRAW_MODE_A2;
    uint32_t vcom_ka = 150u;
    if (!strcmp(argv[1], "a2")) { draw_mode = EPD_DRAW_MODE_A2; vcom_ka = 150u; }
    else if (!strcmp(argv[1], "du_fast")) { draw_mode = EPD_DRAW_MODE_FAST; vcom_ka = 150u; }
    else if (!strcmp(argv[1], "input")) { draw_mode = EPD_DRAW_MODE_INPUT; vcom_ka = 150u; }
    else if (!strcmp(argv[1], "gl_fast")) { draw_mode = EPD_DRAW_MODE_PARTIAL; vcom_ka = 0u; }
    else if (!strcmp(argv[1], "gc")) { draw_mode = EPD_DRAW_MODE_FULL; vcom_ka = 0u; }
    else
    {
        rt_kprintf("epd_fast_bench: unknown mode %s\n", argv[1]);
        return;
    }
    int count = argc >= 3 ? atoi(argv[2]) : 6;
    if (count < 1) count = 1;
    if (count > 20) count = 20;
    bool full_area = argc >= 4 && !strcmp(argv[3], "full");

    rt_tick_t wait_start = rt_tick_get();
    bool acquired = false;
    while ((rt_tick_t)(rt_tick_get() - wait_start) < rt_tick_from_millisecond(1500u))
    {
        rt_base_t level = rt_hw_interrupt_disable();
        if (!bench_active && direct_ready())
        {
            bench_active = true;
            acquired = true;
        }
        rt_hw_interrupt_enable(level);
        if (acquired) break;
        rt_thread_mdelay(2);
    }
    if (!acquired)
    {
        rt_kprintf("epd_fast_bench: display busy\n");
        return;
    }
    uint8_t *row = rt_malloc(PANEL_WIDTH);
    if (!row)
    {
        bench_active = false;
        rt_kprintf("epd_fast_bench: oom\n");
        return;
    }

    rt_err_t (*saved_cb)(rt_device_t, void *) = prepared_lcd->tx_complete;
    uint32_t saved_rail_ka = rail_keepalive_ms;
    uint32_t saved_vcom_ka = vcom_keepalive_ms;
    epd_display_set_rail_keepalive_ms(1250u);
    epd_display_set_vcom_keepalive_ms(vcom_ka);

    uint16_t x0 = full_area ? 0u : 200u, x1 = full_area ? (PANEL_WIDTH - 1u) : 519u;
    uint16_t y0 = full_area ? 0u : 100u, y1 = full_area ? (PANEL_HEIGHT - 1u) : 419u;
    uint32_t warm_total_ms = 0u, warm_frames = 0u, first_ms = 0u;
    rt_tick_t wall_warm_start = 0u;

    for (int i = 0; i < count; ++i)
    {
        uint8_t val = (i & 1) ? 0xffu : 0x00u;
        memset(row, val, (size_t)(x1 - x0 + 1u));
        for (uint16_t y = y0; y <= y1; ++y)
            epd_display_direct_l8_landscape(row, PANEL_WIDTH, x0, y, x1, y);
        if (i == 1) wall_warm_start = rt_tick_get();
        epd_display_submit_prepared(draw_mode);
        while (prepared_busy || prepared_in_flight || drawing || finishing) rt_thread_mdelay(1);
        panel_stats_t snap = panel_stats;
        rt_kprintf("bench[%d] mode=%s ph=%lu skip=%lu prep=%lu pwr=%lu scan=%lu cmt=%lu eof=%lu tot=%lu err=%lu\n",
                   i, stats_mode_name(snap.last_mode),
                   (unsigned long)snap.frame_count, (unsigned long)snap.skipped_frames,
                   (unsigned long)stats_ms(snap.timing.prepare),
                   (unsigned long)stats_ms(snap.timing.poweron),
                   (unsigned long)stats_ms(snap.timing.scan),
                   (unsigned long)stats_ms(snap.timing.commit),
                   (unsigned long)stats_ms(snap.timing.eof),
                   (unsigned long)snap.elapsed_ms,
                   (unsigned long)snap.errors);
        if (i == 0) first_ms = snap.elapsed_ms;
        else
        {
            warm_total_ms += snap.elapsed_ms;
            ++warm_frames;
        }
    }
    if (warm_frames)
    {
        uint32_t wall_ms = stats_ms(rt_tick_get() - wall_warm_start);
        uint32_t avg_ms = warm_total_ms / warm_frames;
        uint32_t fps_x10 = avg_ms ? (10000u / avg_ms) : 0u;
        uint32_t wall_fps_x10 = wall_ms ? ((warm_frames * 10000u) / wall_ms) : 0u;
        rt_kprintf("bench_summary mode=%s area=%s warm_n=%lu avg_ms=%lu fps=%lu.%lu wall_ms=%lu wall_fps=%lu.%lu\n",
                   argv[1], full_area ? "full" : "320x320",
                   (unsigned long)warm_frames, (unsigned long)avg_ms,
                   (unsigned long)(fps_x10 / 10u), (unsigned long)(fps_x10 % 10u),
                   (unsigned long)wall_ms,
                   (unsigned long)(wall_fps_x10 / 10u), (unsigned long)(wall_fps_x10 % 10u));
    }
    else
    {
        rt_kprintf("bench_summary mode=%s area=%s warm_n=0 first_ms=%lu\n",
                   argv[1], full_area ? "full" : "320x320", (unsigned long)first_ms);
    }

    epd_display_set_rail_keepalive_ms(saved_rail_ka);
    epd_display_set_vcom_keepalive_ms(saved_vcom_ka);
    rt_device_set_tx_complete(prepared_lcd, saved_cb);
    bench_active = false;
    rt_free(row);
}
MSH_CMD_EXPORT(epd_fast_bench, benchmark EPD refresh modes and FPS on live panel);

static EPD_GRAY_HOT void pipe_draw_sheet_row(uint8_t *row, uint16_t y, uint16_t sheet_h, bool anchored)
{
    memset(row, 0xffu, PANEL_HEIGHT);
    if (y >= sheet_h) return;
    /* Crisp 4 px bottom border + grab handle bar */
    if (y + 4u >= sheet_h) { memset(row, 0x00u, PANEL_HEIGHT); return; }
    if (sheet_h > 36u && y >= sheet_h - 24u && y < sheet_h - 17u)
        memset(row + 260, 0x00u, 164);
    /* Anchored unveil (cy = y) or rigid translating curtain (cy = y + 840 - h) */
    int32_t cy = anchored ? (int32_t)y : ((int32_t)y + (840 - (int32_t)sheet_h));
    if (cy < 0) return;
    /* Top header separator */
    if (cy >= 136 && cy < 140) memset(row + 40, 0x00u, PANEL_HEIGHT - 80);
    /* Brightness slider track (filled 70%) */
    if (cy >= 190 && cy < 236)
    {
        if (cy < 194 || cy >= 232) memset(row + 60, 0x00u, 564);
        else { memset(row + 60, 0x00u, 390); row[620] = row[621] = row[622] = row[623] = 0x00u; }
    }
    /* Volume slider track (filled 45%) */
    if (cy >= 280 && cy < 326)
    {
        if (cy < 284 || cy >= 322) memset(row + 60, 0x00u, 564);
        else { memset(row + 60, 0x00u, 260); row[620] = row[621] = row[622] = row[623] = 0x00u; }
    }
    /* 4 quick-toggle cards (2x2 grid) */
    for (int r = 0; r < 2; ++r)
    {
        int32_t ty = 380 + r * 190;
        if (cy >= ty && cy < ty + 150)
        {
            bool border = (cy < ty + 4 || cy >= ty + 146);
            bool fill_left = (r == 0); /* Wi-Fi tile active solid black */
            for (int c = 0; c < 2; ++c)
            {
                int32_t tx = 60 + c * 296;
                if (border || (fill_left && c == 0)) memset(row + tx, 0x00u, 268);
                else
                {
                    memset(row + tx, 0x00u, 4);
                    memset(row + tx + 264, 0x00u, 4);
                }
            }
        }
    }
}

static void epd_pipe_bench(int argc, char **argv)
{
    int fps = argc >= 2 ? atoi(argv[1]) : 30;
    int frames = argc >= 3 ? atoi(argv[2]) : 24;
    const char *kind = argc >= 4 ? argv[3] : "sheet";
    bool settle_after = argc >= 5 ? (atoi(argv[4]) != 0) : true;
    if (fps < 5) fps = 5;
    if (fps > 85) fps = 85;
    if (frames < 2) frames = 2;
    if (frames > 240) frames = 240;

    rt_tick_t wait_start = rt_tick_get();
    bool acquired = false;
    while ((rt_tick_t)(rt_tick_get() - wait_start) < rt_tick_from_millisecond(1500u))
    {
        rt_base_t level = rt_hw_interrupt_disable();
        if (!bench_active && direct_ready()) { bench_active = true; acquired = true; }
        rt_hw_interrupt_enable(level);
        if (acquired) break;
        rt_thread_mdelay(2);
    }
    if (!acquired) { rt_kprintf("epd_pipe_bench: display busy\n"); return; }

    uint16_t strip_rows = 32u;
    uint8_t *strip = rt_malloc((size_t)strip_rows * PANEL_HEIGHT);
    if (!strip)
    {
        strip_rows = 1u;
        strip = rt_malloc(PANEL_HEIGHT);
    }
    if (!strip) { bench_active = false; rt_kprintf("epd_pipe_bench: oom\n"); return; }

    rt_err_t (*saved_cb)(rt_device_t, void *) = prepared_lcd->tx_complete;
    uint32_t saved_rail_ka = rail_keepalive_ms;
    uint32_t saved_vcom_ka = vcom_keepalive_ms;
    epd_display_set_rail_keepalive_ms(1250u);
    epd_display_set_vcom_keepalive_ms(150u);

    uint32_t err_before = panel_stats.errors;
    if (!epd_display_pipe_begin(0u, 0u, 0u))
    {
        rt_kprintf("epd_pipe_bench: pipe_begin failed\n");
        epd_display_set_rail_keepalive_ms(saved_rail_ka);
        epd_display_set_vcom_keepalive_ms(saved_vcom_ka);
        bench_active = false;
        rt_free(strip);
        return;
    }

    rt_tick_t t_start = rt_tick_get();
    uint32_t inj_sum = 0u, inj_max = 0u;
    uint32_t draw_ticks = 0u, put_ticks = 0u, cmt_ticks = 0u;
    uint16_t prev_h = 0u;
    bool is_bar = !strcmp(kind, "bar");
    bool is_down = !strcmp(kind, "down");
    bool is_reveal = !strcmp(kind, "reveal");
    bool is_reveal_down = !strcmp(kind, "reveal_down");

    for (int f = 0; f < frames; ++f)
    {
        rt_tick_t f_start = rt_tick_get();
        if (is_bar)
        {
            uint16_t bx = (uint16_t)(40u + ((uint32_t)f * 500u) / (uint32_t)(frames - 1));
            for (uint16_t y0 = 420u; y0 < 580u; y0 += strip_rows)
            {
                rt_tick_t s0 = rt_tick_get();
                uint16_t y1 = y0 + strip_rows - 1u;
                if (y1 >= 580u) y1 = 579u;
                for (uint16_t y = y0; y <= y1; ++y)
                {
                    uint8_t *row = strip + (uint32_t)(y - y0) * PANEL_HEIGHT;
                    memset(row, 0xffu, PANEL_HEIGHT);
                    if (y < 424u || y >= 576u) memset(row + 40, 0x00u, 604);
                    else
                    {
                        memset(row + 40, 0x00u, 4);
                        memset(row + 640, 0x00u, 4);
                        memset(row + bx, 0x00u, 100);
                    }
                }
                rt_tick_t s1 = rt_tick_get();
                epd_display_pipe_l8_portrait(strip, PANEL_HEIGHT, 0u, y0, PANEL_HEIGHT - 1u, y1);
                rt_tick_t s2 = rt_tick_get();
                draw_ticks += s1 - s0;
                put_ticks += s2 - s1;
            }
        }
        else
        {
            uint16_t h;
            bool anchored = is_reveal || is_reveal_down;
            if (is_down || is_reveal_down)
                h = (uint16_t)(60u + ((uint32_t)(f + 1) * 780u) / (uint32_t)frames);
            else
            {
                int half = frames / 2;
                if (f < half)
                    h = (uint16_t)(60u + ((uint32_t)(f + 1) * 780u) / (uint32_t)half);
                else
                    h = (uint16_t)(840u - ((uint32_t)(f - half + 1) * 840u) / (uint32_t)(frames - half));
            }
            uint16_t max_h = h > prev_h ? h : prev_h;
            if (max_h > PANEL_WIDTH) max_h = PANEL_WIDTH;
            for (uint16_t y0 = 0u; y0 < max_h; y0 += strip_rows)
            {
                rt_tick_t s0 = rt_tick_get();
                uint16_t y1 = y0 + strip_rows - 1u;
                if (y1 >= max_h) y1 = max_h - 1u;
                for (uint16_t y = y0; y <= y1; ++y)
                    pipe_draw_sheet_row(strip + (uint32_t)(y - y0) * PANEL_HEIGHT, y, h, anchored);
                rt_tick_t s1 = rt_tick_get();
                epd_display_pipe_l8_portrait(strip, PANEL_HEIGHT, 0u, y0, PANEL_HEIGHT - 1u, y1);
                rt_tick_t s2 = rt_tick_get();
                draw_ticks += s1 - s0;
                put_ticks += s2 - s1;
            }
            prev_h = h;
        }
        rt_tick_t c0 = rt_tick_get();
        epd_display_pipe_commit();
        rt_tick_t c1 = rt_tick_get();
        cmt_ticks += c1 - c0;
        uint32_t inj_ms = stats_ms(c1 - f_start);
        inj_sum += inj_ms;
        if (inj_ms > inj_max) inj_max = inj_ms;

        rt_tick_t target = t_start + rt_tick_from_millisecond(((uint32_t)(f + 1) * 1000u) / (uint32_t)fps);
        while ((int32_t)(target - rt_tick_get()) > 0) rt_thread_mdelay(1);
    }

    uint32_t anim_wall_ms = stats_ms(rt_tick_get() - t_start);
    epd_display_pipe_end(settle_after);
    uint32_t total_wall_ms = stats_ms(rt_tick_get() - t_start);
    uint32_t subframes = panel_stats.frame_count;
    uint32_t overflows = panel_stats.errors - err_before;
    uint32_t real_fps_x10 = anim_wall_ms ? (((uint32_t)frames * 10000u) / anim_wall_ms) : 0u;
    uint32_t settle_ms = 0u;
    if (settle_after && !overflows)
    {
        /* Trigger one crisp GL16_FAST auto-polish landing frame. */
        memset(strip, 0xffu, PANEL_HEIGHT);
        epd_display_direct_l8_portrait(strip, PANEL_HEIGHT, 0u, 0u, 15u, 0u);
        epd_display_submit_prepared(EPD_DRAW_MODE_PARTIAL);
        while (prepared_busy || prepared_in_flight || drawing || finishing) rt_thread_mdelay(1);
        settle_ms = panel_stats.elapsed_ms;
    }

    rt_kprintf("pipe_bench kind=%s target_fps=%d frames=%d anim_ms=%lu real_fps=%lu.%lu tail_ms=%lu subframes=%lu inj_avg_ms=%lu inj_max_ms=%lu (draw=%lu put=%lu cmt=%lu strip=%p) settle_ms=%lu err=%lu\n",
               kind, fps, frames, (unsigned long)anim_wall_ms,
               (unsigned long)(real_fps_x10 / 10u), (unsigned long)(real_fps_x10 % 10u),
               (unsigned long)(total_wall_ms - anim_wall_ms),
               (unsigned long)subframes,
               (unsigned long)(inj_sum / (uint32_t)frames), (unsigned long)inj_max,
               (unsigned long)(stats_ms(draw_ticks) / (uint32_t)frames),
               (unsigned long)(stats_ms(put_ticks) / (uint32_t)frames),
               (unsigned long)(stats_ms(cmt_ticks) / (uint32_t)frames),
               strip,
               (unsigned long)settle_ms, (unsigned long)overflows);

    epd_display_set_rail_keepalive_ms(saved_rail_ka);
    epd_display_set_vcom_keepalive_ms(saved_vcom_ka);
    rt_device_set_tx_complete(prepared_lcd, saved_cb);
    bench_active = false;
    rt_free(strip);
}
MSH_CMD_EXPORT(epd_pipe_bench, benchmark 30-42 Hz pipelined Ring-LUT EPD animations);

typedef struct
{
    uint8_t b64_in[3];
    uint8_t b64_len;
    char line[76];
    uint8_t line_len;
    uint32_t enc_bytes;
    uint32_t lines_out;
} epd_dump_enc_t;

static uint32_t epd_dump_crc32_update(uint32_t crc, uint8_t b)
{
    static const uint32_t tab[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
    };
    crc ^= b;
    crc = (crc >> 4) ^ tab[crc & 0x0Fu];
    crc = (crc >> 4) ^ tab[crc & 0x0Fu];
    return crc;
}

static void epd_dump_flush_line(epd_dump_enc_t *enc)
{
    if (!enc->line_len) return;
    enc->line[enc->line_len] = '\0';
    rt_kprintf("%s\n", enc->line);
    enc->line_len = 0u;
    if ((++enc->lines_out & 7u) == 0u) rt_thread_mdelay(1);
}

static void epd_dump_emit_byte(epd_dump_enc_t *enc, uint8_t b)
{
    static const char b64[65] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    enc->enc_bytes++;
    enc->b64_in[enc->b64_len++] = b;
    if (enc->b64_len < 3u) return;
    uint32_t v = ((uint32_t)enc->b64_in[0] << 16) |
                 ((uint32_t)enc->b64_in[1] << 8) |
                 (uint32_t)enc->b64_in[2];
    enc->line[enc->line_len++] = b64[(v >> 18) & 0x3Fu];
    enc->line[enc->line_len++] = b64[(v >> 12) & 0x3Fu];
    enc->line[enc->line_len++] = b64[(v >> 6) & 0x3Fu];
    enc->line[enc->line_len++] = b64[v & 0x3Fu];
    enc->b64_len = 0u;
    if (enc->line_len >= 72u) epd_dump_flush_line(enc);
}

static void epd_dump_finish(epd_dump_enc_t *enc)
{
    static const char b64[65] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (enc->b64_len == 1u)
    {
        uint32_t v = (uint32_t)enc->b64_in[0] << 16;
        enc->line[enc->line_len++] = b64[(v >> 18) & 0x3Fu];
        enc->line[enc->line_len++] = b64[(v >> 12) & 0x3Fu];
        enc->line[enc->line_len++] = '=';
        enc->line[enc->line_len++] = '=';
    }
    else if (enc->b64_len == 2u)
    {
        uint32_t v = ((uint32_t)enc->b64_in[0] << 16) | ((uint32_t)enc->b64_in[1] << 8);
        enc->line[enc->line_len++] = b64[(v >> 18) & 0x3Fu];
        enc->line[enc->line_len++] = b64[(v >> 12) & 0x3Fu];
        enc->line[enc->line_len++] = b64[(v >> 6) & 0x3Fu];
        enc->line[enc->line_len++] = '=';
    }
    enc->b64_len = 0u;
    epd_dump_flush_line(enc);
}

static inline uint8_t epd_dump_pack_pair(uint32_t pair_idx, unsigned shift)
{
    uint32_t base = pair_idx << 1;
    uint8_t p0 = (uint8_t)((mixed[base] >> shift) & 0x0Fu);
    uint8_t p1 = (uint8_t)((mixed[base + 1u] >> shift) & 0x0Fu);
    return (uint8_t)((p0 << 4) | p1);
}

static void epd_dump(int argc, char **argv)
{
    bool high = false;
    bool wait_idle = false;
    for (int a = 1; a < argc; ++a)
    {
        if (!strcmp(argv[a], "high")) high = true;
        else if (!strcmp(argv[a], "low")) high = false;
        else if (!strcmp(argv[a], "wait")) wait_idle = true;
        else
        {
            rt_kprintf("usage: epd_dump [low|high] [wait]\n");
            return;
        }
    }
    if (wait_idle)
    {
        rt_tick_t start = rt_tick_get();
        while ((drawing || finishing || prepared_busy || prepared_in_flight) &&
               (rt_tick_t)(rt_tick_get() - start) < rt_tick_from_millisecond(2000u))
            rt_thread_mdelay(5);
    }

    const unsigned shift = high ? 4u : 0u;
    const uint32_t raw_len = ((uint32_t)PANEL_WIDTH * (uint32_t)PANEL_HEIGHT) >> 1;
    epd_dump_enc_t enc;
    memset(&enc, 0, sizeof(enc));
    uint32_t crc = 0xFFFFFFFFu;
    uint8_t lit[128];
    uint32_t lit_len = 0u;

    rt_kprintf("EPD_DUMP_BEGIN w=%u h=%u nibble=%s fmt=gray4_packbits raw=%lu busy=%u pipe=%u\n",
               (unsigned)PANEL_WIDTH, (unsigned)PANEL_HEIGHT,
               high ? "high" : "low", (unsigned long)raw_len,
               (unsigned)(drawing || finishing || prepared_busy || prepared_in_flight),
               (unsigned)pipe_active);

    uint32_t i = 0u;
    while (i < raw_len)
    {
        uint8_t b = epd_dump_pack_pair(i, shift);
        uint32_t run = 1u;
        while (run < 128u && (i + run) < raw_len && epd_dump_pack_pair(i + run, shift) == b)
            ++run;
        if (run >= 3u)
        {
            if (lit_len)
            {
                epd_dump_emit_byte(&enc, (uint8_t)(lit_len - 1u));
                for (uint32_t k = 0u; k < lit_len; ++k) epd_dump_emit_byte(&enc, lit[k]);
                lit_len = 0u;
            }
            epd_dump_emit_byte(&enc, (uint8_t)(257u - run));
            epd_dump_emit_byte(&enc, b);
            for (uint32_t k = 0u; k < run; ++k) crc = epd_dump_crc32_update(crc, b);
            i += run;
        }
        else
        {
            lit[lit_len++] = b;
            crc = epd_dump_crc32_update(crc, b);
            ++i;
            if (lit_len == 128u)
            {
                epd_dump_emit_byte(&enc, 127u);
                for (uint32_t k = 0u; k < 128u; ++k) epd_dump_emit_byte(&enc, lit[k]);
                lit_len = 0u;
            }
        }
    }
    if (lit_len)
    {
        epd_dump_emit_byte(&enc, (uint8_t)(lit_len - 1u));
        for (uint32_t k = 0u; k < lit_len; ++k) epd_dump_emit_byte(&enc, lit[k]);
    }
    epd_dump_finish(&enc);
    rt_kprintf("EPD_DUMP_END enc=%lu crc=%08lx\n",
               (unsigned long)enc.enc_bytes, (unsigned long)(crc ^ 0xFFFFFFFFu));
}
MSH_CMD_EXPORT(epd_dump, dump EPD push buffer as gray4 PackBits Base64);
#endif

static const LCD_DrvOpsDef operations = {
    LCD_Init, LCD_ReadID, LCD_DisplayOn, LCD_DisplayOff,
    LCD_SetRegion, LCD_WritePixel, LCD_WriteMultiplePixels, NULL,
    LCD_SetColorMode, LCD_SetBrightness, IdleModeOn, IdleModeOff,
    NULL, NULL, NULL, NULL,
};
LCD_DRIVER_EXPORT2(epd_e0470a03_57, THE_LCD_ID, &lcdc_config, &operations, 1);
