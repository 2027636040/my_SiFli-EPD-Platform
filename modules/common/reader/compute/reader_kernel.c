/* SPDX-License-Identifier: Apache-2.0 */
#include "epd_reader_layout.h"
#include <stddef.h>
#include <string.h>

/* --------------------------------------------------------------------------
 * W3C CLREQ (Chinese Layout Requirements) & UAX #14 character classification
 * -------------------------------------------------------------------------- */

static bool is_ascii_space(uint32_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

static bool is_nbsp(uint32_t c)
{
    return c == 0x00A0u || c == 0x202Fu || c == 0xFEFFu;
}

static bool is_soft_hyphen(uint32_t c)
{
    return c == 0x00ADu;
}

static bool is_ideo_space(uint32_t c)
{
    return c == 0x3000u;
}

/* CLREQ §3.1.6: inseparable characters (—— em-dash, …… ellipsis). */
static bool is_inseparable(uint32_t c)
{
    return c == 0x2014u || c == 0x2015u || c == 0x2026u || c == 0x2025u;
}

/* CLREQ cl-01: fullwidth/CJK opening punctuation (line-end prohibited). */
static bool is_open_full(uint32_t c)
{
    switch (c) {
    case 0x2018u: /* ‘ */
    case 0x201Cu: /* “ */
    case 0x3008u: /* 〈 */
    case 0x300Au: /* 《 */
    case 0x300Cu: /* 「 */
    case 0x300Eu: /* 『 */
    case 0x3010u: /* 【 */
    case 0x3014u: /* 〔 */
    case 0x3016u: /* 〖 */
    case 0x3018u: /* 〘 */
    case 0x301Au: /* 〚 */
    case 0x301Du: /* 〝 */
    case 0xFE59u: /* ﹙ */
    case 0xFE5Bu: /* ﹛ */
    case 0xFE5Du: /* ﹝ */
    case 0xFF08u: /* （ */
    case 0xFF3Bu: /* ［ */
    case 0xFF5Bu: /* ｛ */
    case 0xFF5Fu: /* ｟ */
    case 0xFF62u: /* ｢ */
        return true;
    default:
        return false;
    }
}

/* Halfwidth opening brackets and prefix signs (line-end prohibited). */
static bool is_open_half(uint32_t c)
{
    switch (c) {
    case '(':
    case '[':
    case '{':
    case '$':
    case 0x00A3u: /* £ */
    case 0x00A5u: /* ¥ */
    case 0x00A7u: /* § */
    case 0x00ABu: /* « */
    case 0x2039u: /* ‹ */
    case 0x20ACu: /* € */
    case 0x2116u: /* № */
    case 0xFFE5u: /* ￥ */
        return true;
    default:
        return false;
    }
}

static bool is_line_end_prohibited(uint32_t c)
{
    return is_open_full(c) || is_open_half(c);
}

/* CLREQ cl-02: fullwidth/CJK closing punctuation (line-start prohibited). */
static bool is_close_full(uint32_t c)
{
    switch (c) {
    case 0x2019u: /* ’ */
    case 0x201Du: /* ” */
    case 0x3009u: /* 〉 */
    case 0x300Bu: /* 》 */
    case 0x300Du: /* 」 */
    case 0x300Fu: /* 』 */
    case 0x3011u: /* 】 */
    case 0x3015u: /* 〕 */
    case 0x3017u: /* 〗 */
    case 0x3019u: /* 〙 */
    case 0x301Bu: /* 〛 */
    case 0x301Eu: /* 〞 */
    case 0x301Fu: /* 〟 */
    case 0xFE5Au: /* ﹚ */
    case 0xFE5Cu: /* ﹜ */
    case 0xFE5Eu: /* ﹞ */
    case 0xFF09u: /* ） */
    case 0xFF3Du: /* ］ */
    case 0xFF5Du: /* ｝ */
    case 0xFF60u: /* ｠ */
    case 0xFF63u: /* ｣ */
        return true;
    default:
        return false;
    }
}

/* CLREQ cl-06/cl-07: fullwidth stops, commas, colons, exclamations (line-start prohibited). */
static bool is_stop_full(uint32_t c)
{
    if (c >= 0xFE50u && c <= 0xFE57u) return true;
    switch (c) {
    case 0x203Cu: /* ‼ */
    case 0x2047u: /* ⁇ */
    case 0x2048u: /* ⁈ */
    case 0x2049u: /* ⁉ */
    case 0x3001u: /* 、 */
    case 0x3002u: /* 。 */
    case 0xFF01u: /* ！ */
    case 0xFF0Cu: /* ， */
    case 0xFF0Eu: /* ． */
    case 0xFF1Au: /* ： */
    case 0xFF1Bu: /* ； */
    case 0xFF1Fu: /* ？ */
    case 0xFF61u: /* ｡ */
    case 0xFF64u: /* ､ */
        return true;
    default:
        return false;
    }
}

/* CLREQ cl-04/cl-05/cl-09/cl-10/cl-11: middle dots, iteration, wave, small kana. */
static bool is_mid_full(uint32_t c)
{
    switch (c) {
    case 0x00B7u: /* · */
    case 0x2027u: /* ‧ */
    case 0x3003u: /* 〃 */
    case 0x3005u: /* 々 */
    case 0x301Cu: /* 〜 */
    case 0x303Bu: /* 〻 */
    case 0x3041u: case 0x3043u: case 0x3045u: case 0x3047u: case 0x3049u:
    case 0x3063u: case 0x3083u: case 0x3085u: case 0x3087u: case 0x308Eu:
    case 0x309Du: case 0x309Eu:
    case 0x30A1u: case 0x30A3u: case 0x30A5u: case 0x30A7u: case 0x30A9u:
    case 0x30C3u: case 0x30E3u: case 0x30E5u: case 0x30E7u: case 0x30EEu:
    case 0x30F5u: case 0x30F6u:
    case 0x30FBu: /* ・ */
    case 0x30FCu: /* ー */
    case 0x30FDu: case 0x30FEu:
    case 0xFF5Eu: /* ～ */
    case 0xFF65u: /* ･ */
        return true;
    default:
        return false;
    }
}

/* Halfwidth closing brackets, punctuation, and unit postfixes (line-start prohibited). */
static bool is_close_half(uint32_t c)
{
    switch (c) {
    case ')':
    case ']':
    case '}':
    case ',':
    case '.':
    case ';':
    case ':':
    case '!':
    case '?':
    case '%':
    case 0x00B0u: /* ° */
    case 0x00BBu: /* » */
    case 0x2030u: /* ‰ */
    case 0x2032u: /* ′ */
    case 0x2033u: /* ″ */
    case 0x203Au: /* › */
    case 0x2103u: /* ℃ */
    case 0x2109u: /* ℉ */
        return true;
    default:
        return false;
    }
}

static bool is_line_start_prohibited(uint32_t c)
{
    return is_close_full(c) || is_stop_full(c) || is_mid_full(c) || is_close_half(c);
}

static bool is_close_or_stop_full(uint32_t c)
{
    return is_close_full(c) || is_stop_full(c) || is_mid_full(c);
}

/* CLREQ §3.2.2: Han/Kana/Hangul characters that take CJK-Western autospace. */
static bool is_cjk_ideograph(uint32_t c)
{
    if (is_open_full(c) || is_close_full(c) || is_stop_full(c) ||
        is_mid_full(c) || is_ideo_space(c) || is_inseparable(c))
        return false;
    return (c >= 0x3041u && c <= 0x3096u) ||
           (c >= 0x30A1u && c <= 0x30FAu) ||
           (c >= 0x3100u && c <= 0x312Fu) ||
           (c >= 0x3400u && c <= 0x9FFFu) ||
           (c >= 0xAC00u && c <= 0xD7AFu) ||
           (c >= 0xF900u && c <= 0xFAFFu) ||
           (c >= 0x20000u && c <= 0x2FA1Fu);
}

/* Latin/Greek/Cyrillic letters and ASCII digits (autospace counterpart to CJK). */
static bool is_western_alnum(uint32_t c)
{
    return (c >= '0' && c <= '9') ||
           (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= 0x00C0u && c <= 0x024Fu && c != 0x00D7u && c != 0x00F7u) ||
           (c >= 0x0370u && c <= 0x03FFu) ||
           (c >= 0x0400u && c <= 0x04FFu);
}

static bool is_breakable_cjk(uint32_t c)
{
    return is_cjk_ideograph(c) || is_ideo_space(c) ||
           is_open_full(c) || is_close_full(c) || is_stop_full(c) ||
           is_mid_full(c) || is_inseparable(c) ||
           (c >= 0x2E80u && c <= 0x303Fu) ||
           (c >= 0xFF00u && c <= 0xFFEFu);
}

static bool is_western_word_char(uint32_t c)
{
    return !is_ascii_space(c) && !is_breakable_cjk(c) &&
           !is_open_half(c) && !is_close_half(c);
}

/* --------------------------------------------------------------------------
 * Glyph optical metrics, punctuation compression, autospace & Latin kerning
 * -------------------------------------------------------------------------- */

static bool glyph_valid(const epd_reader_batch_t *b, uint32_t at, epd_reader_glyph_t *out)
{
    if (at >= b->length) return false;
    epd_reader_glyph_t g = b->glyphs[at];
    if (!g.bytes || g.bytes > 4u || g.bytes > b->length - at)
        return false;
    *out = g;
    return true;
}

static bool glyph_has_ink(epd_reader_glyph_t g)
{
    return g.box_w > 0 && g.width > 0;
}

static uint32_t glyph_lsb(epd_reader_glyph_t g)
{
    return (g.box_w > 0 && g.ofs_x > 0) ? (uint32_t)g.ofs_x : 0u;
}

static uint32_t glyph_rsb(epd_reader_glyph_t g)
{
    if (!g.box_w || !g.width) return 0u;
    int32_t right = (int32_t)g.ofs_x + (int32_t)g.box_w;
    return (right > 0 && (uint32_t)right < g.width) ? g.width - (uint32_t)right : 0u;
}

static uint32_t font_em(const epd_reader_batch_t *b)
{
    return b->font_size ? b->font_size : b->base_height;
}

/* Target natural optical sidebearing (~1/8 em, matching Han glyphs). */
static uint32_t optical_min_sb(uint32_t em)
{
    uint32_t sb = (em + 4u) / 8u;
    return sb > 2u ? sb : 2u;
}

static uint32_t punct_trim_right(epd_reader_glyph_t g, uint32_t em)
{
    if (!glyph_has_ink(g) || g.width < (em * 3u) / 4u) return 0u;
    if (!is_close_or_stop_full(g.letter)) return 0u;
    uint32_t rsb = glyph_rsb(g);
    uint32_t min_sb = optical_min_sb(em);
    if (rsb <= min_sb + 2u) return 0u;
    uint32_t trim = rsb - min_sb;
    uint32_t cap = g.width / 2u;
    if (trim > cap) trim = cap;
    return trim > 255u ? 255u : trim;
}

static uint32_t punct_trim_left(epd_reader_glyph_t g, uint32_t em)
{
    if (!glyph_has_ink(g) || g.width < (em * 3u) / 4u) return 0u;
    if (!(is_open_full(g.letter) || is_mid_full(g.letter))) return 0u;
    uint32_t lsb = glyph_lsb(g);
    uint32_t min_sb = optical_min_sb(em);
    if (lsb <= min_sb + 2u) return 0u;
    uint32_t trim = lsb - min_sb;
    uint32_t cap = g.width / 2u;
    if (trim > cap) trim = cap;
    return trim > 63u ? 63u : trim;
}

/* CLREQ §3.2.2 / CSS text-autospace: ~1/6 em between Han/Kana and Latin/digits. */
static uint32_t autospace_px(uint32_t em)
{
    if (em < 12u) return 0u;
    uint32_t px = (em + 3u) / 6u;
    return px > 2u ? px : 2u;
}

/* Subtle optical kerning for classic Latin diagonal/overhang pairs (when font
 * provides real ink metrics, e.g., GPOS-only fonts where stbtt kern is 0). */
static uint32_t optical_latin_kern(uint32_t prev, uint32_t curr, uint32_t em)
{
    if (prev >= 128u || curr >= 128u || em < 16u) return 0u;
    switch (prev) {
    case 'A':
        if (curr == 'V' || curr == 'W' || curr == 'Y') return (em + 7u) / 14u;
        if (curr == 'T') return (em + 9u) / 18u;
        return 0u;
    case 'V':
    case 'W':
    case 'Y':
        if (curr == 'A' || curr == '.' || curr == ',') return (em + 7u) / 14u;
        if (curr == 'a' || curr == 'e' || curr == 'o') return (em + 9u) / 18u;
        return 0u;
    case 'T':
        if (curr == '.' || curr == ',') return (em + 7u) / 14u;
        if (curr == 'A' || curr == 'a' || curr == 'e' || curr == 'o' ||
            curr == 'r' || curr == 'u' || curr == 'w' || curr == 'y')
            return (em + 9u) / 18u;
        return 0u;
    case 'L':
        if (curr == 'T' || curr == 'V' || curr == 'W' || curr == 'Y')
            return (em + 7u) / 14u;
        return 0u;
    case 'F':
    case 'P':
        if (curr == '.' || curr == ',') return (em + 7u) / 14u;
        if (curr == 'A') return (em + 9u) / 18u;
        return 0u;
    case 'r':
        if (curr == '.' || curr == ',') return (em + 9u) / 18u;
        return 0u;
    default:
        return 0u;
    }
}

/* Pack/unpack last_meta stored in epd_reader_page_t across batches/records. */
#define META_RSB_TRIM_MASK 0x000000FFu
#define META_RSB_SHIFT     8u
#define META_RSB_MASK      0x0000FF00u
#define META_HAS_INK       (1u << 16)
#define META_TRIMMED       (1u << 17)

static uint32_t meta_pack(uint32_t rsb_trim, uint32_t rsb, bool has_ink, bool trimmed)
{
    if (rsb_trim > 255u) rsb_trim = 255u;
    if (rsb > 255u) rsb = 255u;
    return (rsb_trim & META_RSB_TRIM_MASK) |
           ((rsb & 0xFFu) << META_RSB_SHIFT) |
           (has_ink ? META_HAS_INK : 0u) |
           (trimmed ? META_TRIMMED : 0u);
}

static uint32_t meta_rsb_trim(uint32_t meta)
{
    return (meta & META_TRIMMED) ? 0u : (meta & META_RSB_TRIM_MASK);
}

static bool meta_has_ink(uint32_t meta)
{
    return (meta & META_HAS_INK) != 0u;
}

typedef struct {
    uint32_t prev_trim;       /* pixels to trim retroactively off previous run */
    uint32_t curr_shift_left; /* left optical shift on current glyph */
    uint32_t extra_space;     /* CJK-Western autospace before current glyph */
    uint32_t gap_tier;        /* 0, EPD_READER_RUN_GAP_LOW, or EPD_READER_RUN_GAP_HIGH */
} pair_plan_t;

static pair_plan_t plan_pair(uint32_t prev_letter, uint32_t prev_meta,
                             epd_reader_glyph_t curr, uint32_t em,
                             bool at_line_start, bool preformat, bool justify)
{
    pair_plan_t out = {0};
    if (preformat) return out;

    if (at_line_start) {
        /* CLREQ §3.1.3: line-start opening fullwidth punctuation aligns optically. */
        if (is_open_full(curr.letter))
            out.curr_shift_left = punct_trim_left(curr, em);
        return out;
    }

    uint32_t prev_trim = meta_rsb_trim(prev_meta);
    bool prev_close_stop = is_close_or_stop_full(prev_letter);
    bool curr_close_stop = is_close_or_stop_full(curr.letter);
    bool prev_open = is_line_end_prohibited(prev_letter);
    bool curr_open = is_line_end_prohibited(curr.letter);

    /* 1. CLREQ §3.1.2: consecutive punctuation compression */
    if (prev_close_stop && curr_close_stop) {
        out.prev_trim = prev_trim;
        return out; /* keep compressed pair glued (gap_tier = 0) */
    }
    if (prev_close_stop && curr_open) {
        out.prev_trim = prev_trim;
        out.curr_shift_left = punct_trim_left(curr, em);
        if (justify) out.gap_tier = EPD_READER_RUN_GAP_HIGH;
        return out;
    }
    if (prev_open && is_open_full(curr.letter)) {
        out.curr_shift_left = punct_trim_left(curr, em);
        return out; /* keep nested opening brackets glued (gap_tier = 0) */
    }

    /* 2. CLREQ §3.2.2: CJK <-> Western alphanumeric autospace */
    if ((is_cjk_ideograph(prev_letter) && is_western_alnum(curr.letter)) ||
        (is_western_alnum(prev_letter) && is_cjk_ideograph(curr.letter))) {
        out.extra_space = autospace_px(em);
        if (justify) out.gap_tier = EPD_READER_RUN_GAP_HIGH;
        return out;
    }

    /* 3. Optical Latin kerning (only when real ink metrics are supplied) */
    if (meta_has_ink(prev_meta) && glyph_has_ink(curr)) {
        uint32_t kern = optical_latin_kern(prev_letter, curr.letter, em);
        if (kern) out.prev_trim = kern;
    }

    /* 4. Justification gap tier (CLREQ §3.2.4) */
    if (!justify) return out;
    if (curr.letter == ' ') return out;
    if (is_inseparable(prev_letter) && is_inseparable(curr.letter)) return out;
    if (is_line_start_prohibited(curr.letter)) return out;
    if (is_line_end_prohibited(prev_letter)) return out;
    if (is_nbsp(prev_letter) || is_nbsp(curr.letter)) return out;
    if (is_soft_hyphen(prev_letter) || is_soft_hyphen(curr.letter)) return out;

    if (prev_letter == ' ' || prev_close_stop)
        out.gap_tier = EPD_READER_RUN_GAP_HIGH;
    else if (is_breakable_cjk(prev_letter) || is_breakable_cjk(curr.letter))
        out.gap_tier = EPD_READER_RUN_GAP_LOW;
    return out;
}

/* Measure an indivisible typographic cluster starting at `start` (for forward
 * kinsoku, inseparable sequences, Western words, and trailing punctuation).
 * Returns signed width delta on the current line (accounting for compression
 * against `prev_letter` and autospace) via `*eol_delta_cur`, and the cluster's
 * width on a fresh line via `*eol_fresh`. Returns 0 if no valid glyph at start. */
static bool measure_cluster(const epd_reader_batch_t *b, uint32_t start,
                            uint32_t prev_letter, uint32_t prev_meta,
                            bool has_prev, uint32_t limit,
                            int32_t *eol_delta_cur, uint32_t *eol_fresh)
{
    epd_reader_glyph_t first;
    if (!glyph_valid(b, start, &first)) return false;

    uint32_t em = font_em(b);
    uint32_t at = start;
    int32_t cur_w = 0;
    uint32_t fresh_w = 0;
    uint32_t cur_prev = prev_letter;
    uint32_t cur_meta = prev_meta;
    uint32_t fresh_prev = 0;
    uint32_t fresh_meta = 0;
    bool cur_start = !has_prev;
    bool fresh_start = true;
    uint32_t last_trim_r = 0;

    /* Helper macro to advance one glyph into both cur_w and fresh_w. */
#define CONSUME_GLYPH(G) do { \
        epd_reader_glyph_t _g = (G); \
        pair_plan_t _pc = plan_pair(cur_prev, cur_meta, _g, em, cur_start, false, false); \
        pair_plan_t _pf = plan_pair(fresh_prev, fresh_meta, _g, em, fresh_start, false, false); \
        uint32_t _wc = _g.width > _pc.curr_shift_left ? _g.width - _pc.curr_shift_left : 0u; \
        uint32_t _wf = _g.width > _pf.curr_shift_left ? _g.width - _pf.curr_shift_left : 0u; \
        cur_w += (int32_t)_pc.extra_space + (int32_t)_wc - (int32_t)_pc.prev_trim; \
        if (_pf.prev_trim <= fresh_w) fresh_w -= _pf.prev_trim; else fresh_w = 0u; \
        fresh_w += _pf.extra_space + _wf; \
        uint32_t _tr = punct_trim_right(_g, em); \
        uint32_t _rsb = glyph_rsb(_g); \
        bool _ink = glyph_has_ink(_g); \
        cur_prev = fresh_prev = _g.letter; \
        cur_meta = fresh_meta = meta_pack(_tr, _rsb, _ink, false); \
        cur_start = fresh_start = false; \
        last_trim_r = _tr; \
        at += _g.bytes; \
    } while (0)

    /* 1. Leading line-end prohibited opening marks (up to 4, e.g. （《). */
    unsigned open_cnt = 0;
    epd_reader_glyph_t g;
    while (open_cnt < 4u && glyph_valid(b, at, &g) && is_line_end_prohibited(g.letter)) {
        CONSUME_GLYPH(g);
        ++open_cnt;
        if (fresh_w > limit) break;
    }

    /* 2. Core atomic unit following any opening marks. */
    if (fresh_w <= limit && glyph_valid(b, at, &g) && !is_ascii_space(g.letter)) {
        if (is_inseparable(g.letter)) {
            unsigned cnt = 0;
            while (cnt < 4u && glyph_valid(b, at, &g) && is_inseparable(g.letter)) {
                CONSUME_GLYPH(g);
                ++cnt;
                if (fresh_w > limit) break;
            }
        } else if (is_breakable_cjk(g.letter) && !is_line_start_prohibited(g.letter)) {
            CONSUME_GLYPH(g);
        } else if (!is_line_start_prohibited(g.letter)) {
            /* Western word / number / URL segment / NBSP-glued sequence. */
            uint32_t word_start = at;
            while (glyph_valid(b, at, &g)) {
                if (is_ascii_space(g.letter)) break;
                if (is_soft_hyphen(g.letter)) break; /* break opportunity before next syllable */
                if (is_breakable_cjk(g.letter)) break;
                if (is_open_half(g.letter) && at > word_start) break;
                if (is_close_half(g.letter)) {
                    /* Keep internal decimal/thousand/domain dots & commas (3.14, 1,000, a.b)
                     * inside the word; trailing close_half is handled by step 3 below. */
                    epd_reader_glyph_t nxt;
                    if ((g.letter == '.' || g.letter == ',' || g.letter == ':') &&
                        glyph_valid(b, at + g.bytes, &nxt) && is_western_alnum(nxt.letter)) {
                        CONSUME_GLYPH(g);
                        if (fresh_w > limit) break;
                        continue;
                    }
                    break;
                }
                CONSUME_GLYPH(g);
                if (fresh_w > limit) break;
                /* Allow break after an internal hyphen or slash (not leading). */
                if (at > word_start + g.bytes && (g.letter == '-' || g.letter == '/'))
                    break;
            }
        }
    }

    /* 3. Trailing line-start prohibited punctuation run (up to 4, e.g. 。” / ！？ / 50%). */
    unsigned close_cnt = 0;
    while (close_cnt < 4u && glyph_valid(b, at, &g) && is_line_start_prohibited(g.letter)) {
        CONSUME_GLYPH(g);
        ++close_cnt;
        if (fresh_w > limit + em) break;
    }

#undef CONSUME_GLYPH

    if (at == start) return false;

    /* At EOL, trailing fullwidth closing/stop punctuation whitespace is trimmed
     * optically (CLREQ §3.1.3 & §3.1.5 squeeze-in). */
    *eol_delta_cur = cur_w - (int32_t)last_trim_r;
    *eol_fresh = fresh_w > last_trim_r ? fresh_w - last_trim_r : 0u;
    return true;
}

/* --------------------------------------------------------------------------
 * Page & line state management
 * -------------------------------------------------------------------------- */

static bool has_line(const epd_reader_page_t *p)
{
    return p->count > p->line_start;
}

static uint32_t position(int32_t n, uint32_t maximum)
{
    return n < 0 ? 0u : (uint32_t)n > maximum ? maximum : (uint32_t)n;
}

static void margin_consume(epd_reader_batch_t *b)
{
    epd_reader_page_t *p = &b->page;
    if (p->count && (p->margin_positive || p->margin_negative))
        p->y = position((int32_t)p->y + p->margin_positive + p->margin_negative, 3u * UINT16_MAX);
    p->margin_positive = p->margin_negative = 0;
}

static void margin_add(epd_reader_page_t *p, int32_t value)
{
    if (value > p->margin_positive) p->margin_positive = value;
    if (value < p->margin_negative) p->margin_negative = value;
}

static uint32_t default_align_for(uint32_t style)
{
    if (style & (EPD_READER_HEADING | EPD_READER_PREFORMAT)) return EPD_ALIGN_LEFT;
    if (style & EPD_READER_CENTER) return EPD_ALIGN_CENTER;
    if (style & EPD_READER_RIGHT) return EPD_ALIGN_RIGHT;
    /* W3C CLREQ §3.2.1: default body paragraphs use full justification (last line left). */
    return EPD_ALIGN_JUSTIFY;
}

static uint32_t line_available_width(const epd_reader_batch_t *b)
{
    const epd_reader_page_t *p = &b->page;
    uint32_t span = p->line_right > p->line_left ? p->line_right - p->line_left : 0u;
    if (b->style & EPD_READER_HEADING) {
        uint32_t inset = epd_reader_heading_inset(b->font_height, span);
        span = span > inset ? span - inset : 0u;
    }
    return span;
}

static void line_begin(epd_reader_batch_t *b)
{
    epd_reader_page_t *p = &b->page;
    bool styled = (b->paragraph.flags & EPD_PARAGRAPH_ACTIVE) != 0;
    uint32_t max_inset = b->width / 3u;
    p->line_left = styled ? position(epd_paragraph_pixels(b->paragraph.left, font_em(b), b->width), max_inset) : 0u;
    uint32_t right = styled ? position(epd_paragraph_pixels(b->paragraph.right, font_em(b), b->width), max_inset) : 0u;
    if (p->line_left + right > max_inset) {
        uint32_t total = p->line_left + right;
        p->line_left = (uint32_t)((uint64_t)p->line_left * max_inset / total);
        right = max_inset - p->line_left;
    }
    p->line_right = b->width - right;
    p->line_align = styled ? b->paragraph.align : EPD_ALIGN_DEFAULT;
    if (!p->line_align) p->line_align = default_align_for(b->style);
    int32_t advance = styled ? epd_paragraph_pixels(b->paragraph.line_height, font_em(b), font_em(b)) : 0;
    p->line_advance = advance > 0 ? (uint32_t)advance : 0u;
    p->x = p->line_left;
    if (styled && !p->cursor.byte && (b->style & EPD_READER_PARAGRAPH_START))
        p->x = position((int32_t)p->x + epd_paragraph_pixels(b->paragraph.indent, font_em(b), p->line_right - p->line_left), p->line_right - 1u);
    if (b->style & EPD_READER_HEADING)
        p->x += epd_reader_heading_inset(b->font_height, p->line_right - p->x);
    p->last_letter = 0u;
    p->last_meta = 0u;
}

static void trim_last_run_right(epd_reader_page_t *p, uint32_t trim)
{
    if (!trim || !has_line(p)) return;
    epd_reader_run_t *last = &p->runs[p->count - 1u];
    if (last->image) return;
    if (trim >= last->width) trim = last->width ? last->width - 1u : 0u;
    if (trim > p->x) trim = p->x;
    last->width = (uint16_t)(last->width - trim);
    p->x -= trim;
}

static void line_finish(epd_reader_batch_t *b, bool wrapped)
{
    epd_reader_page_t *p = &b->page;
    if (!p->line_right) {
        p->line_right = b->width;
        p->line_align = default_align_for(p->line_style);
    }

    /* CLREQ §3.1.3: trim optical right whitespace of a line-ending fullwidth
     * closing/stop punctuation mark so the right margin aligns visually. */
    if (has_line(p) && (wrapped || p->x > p->line_right)) {
        uint32_t rtrim = meta_rsb_trim(p->last_meta);
        if (rtrim) {
            trim_last_run_right(p, rtrim);
            p->last_meta |= META_TRIMMED;
        }
    }

    uint32_t available = p->line_right > p->x ? p->line_right - p->x : 0u;
    uint32_t delta = p->line_align == EPD_ALIGN_CENTER ? available / 2u :
                     p->line_align == EPD_ALIGN_RIGHT ? available : 0u;

    /* CLREQ §3.2.4 two-tier justification: expand word/autospace/post-punct
     * gaps first, then distribute any remainder evenly across CJK gaps. */
    uint32_t high_gaps = 0u, low_gaps = 0u;
    uint32_t high_alloc = 0u, low_alloc = 0u;
    if (wrapped && p->line_align == EPD_ALIGN_JUSTIFY && available > 0u) {
        for (uint32_t i = p->line_start + 1u; i < p->count; ++i) {
            uint32_t tier = p->runs[i].style & EPD_READER_RUN_GAP_MASK;
            if (tier == EPD_READER_RUN_GAP_HIGH) ++high_gaps;
            else if (tier == EPD_READER_RUN_GAP_LOW) ++low_gaps;
        }
        uint32_t em = font_em(b);
        if (low_gaps == 0u && high_gaps > 0u) {
            /* Pure Western/space-separated line: guard against huge rivers. */
            if (available <= high_gaps * em) high_alloc = available;
        } else if (high_gaps > 0u && low_gaps > 0u) {
            uint32_t high_cap = high_gaps * ((em + 2u) / 4u);
            if (available <= high_cap) {
                high_alloc = available;
            } else {
                uint32_t rem = available - high_cap;
                if (rem <= low_gaps * em) {
                    high_alloc = high_cap;
                    low_alloc = rem;
                } else if (available <= (high_gaps + low_gaps) * em) {
                    high_alloc = (uint32_t)((uint64_t)available * high_gaps / (high_gaps + low_gaps));
                    low_alloc = available - high_alloc;
                }
            }
        } else if (low_gaps > 0u) {
            if (available <= low_gaps * em) low_alloc = available;
        }
    }

    uint32_t seen_high = 0u, seen_low = 0u;
    bool justified = (high_alloc + low_alloc) > 0u;
    for (uint32_t i = p->line_start; i < p->count; ++i) {
        if (i > p->line_start) {
            uint32_t tier = p->runs[i].style & EPD_READER_RUN_GAP_MASK;
            if (tier == EPD_READER_RUN_GAP_HIGH) ++seen_high;
            else if (tier == EPD_READER_RUN_GAP_LOW) ++seen_low;
        }
        uint32_t shift = delta;
        if (justified) {
            shift = 0u;
            if (high_alloc && high_gaps)
                shift += (uint32_t)(((uint64_t)high_alloc * seen_high + high_gaps / 2u) / high_gaps);
            if (low_alloc && low_gaps)
                shift += (uint32_t)(((uint64_t)low_alloc * seen_low + low_gaps / 2u) / low_gaps);
        }
        p->runs[i].x = (uint16_t)(p->runs[i].x + shift);
        p->runs[i].style &= ~EPD_READER_RUN_GAP_MASK;
    }

    uint32_t height = p->line_height ? p->line_height : b->base_height;
    uint32_t advance = p->line_advance ? p->line_advance : height;
    if (advance < height) advance = height;
    /* Authored line height sets the paragraph baseline; the reader's extra
     * line spacing must apply to styled and unstyled paragraphs alike. */
    p->y += advance + b->line_space;
    p->x = 0u; p->line_height = 0u; p->line_start = p->count; p->line_style = 0u;
    p->line_advance = p->line_left = p->line_right = p->line_align = 0u;
    p->last_letter = 0u; p->last_meta = 0u;
}

/* CLREQ §3.4.3: keep a heading together with at least one body line after it. */
static bool heading_widow_break(const epd_reader_batch_t *b)
{
    const epd_reader_page_t *p = &b->page;
    if (!(b->style & EPD_READER_HEADING) || !p->count || has_line(p))
        return false;
    const epd_reader_run_t *prev = &p->runs[p->count - 1u];
    /* Do not split a multi-line heading against itself. */
    if (!prev->image && (prev->style & EPD_READER_HEADING))
        return false;
    uint32_t adv = p->line_advance > b->font_height ? p->line_advance : b->font_height;
    uint32_t needed = adv + b->line_space + epd_reader_heading_space_after(b->font_height) + b->base_height;
    return p->y + needed > b->height;
}

static int append_letter(epd_reader_batch_t *b, epd_reader_glyph_t glyph)
{
    epd_reader_page_t *p = &b->page;
    if (!has_line(p)) {
        margin_consume(b);
        line_begin(b);
        if (heading_widow_break(b)) {
            p->x = p->line_left = p->line_right = p->line_advance = p->line_align = 0u;
            p->done = 1u;
            return 0;
        }
    }

    uint32_t em = font_em(b);
    bool preformat = (b->style & EPD_READER_PREFORMAT) != 0;
    bool justify = p->line_align == EPD_ALIGN_JUSTIFY && !preformat;
    uint32_t base_width = glyph.width * (glyph.letter == '\t' ? 4u : 1u);
    uint32_t rtrim = preformat ? 0u :
        (glyph.letter == ' ' ? (glyph.width > 255u ? 255u : glyph.width) : punct_trim_right(glyph, em));

    pair_plan_t plan = plan_pair(p->last_letter, p->last_meta, glyph, em,
                                 !has_line(p), preformat, justify);

    uint32_t eff_width = base_width > plan.curr_shift_left ? base_width - plan.curr_shift_left : 0u;
    int32_t projected = (int32_t)p->x + (int32_t)plan.extra_space + (int32_t)eff_width - (int32_t)plan.prev_trim;
    bool eol_squeeze = false;

    /* Allow a line-start-prohibited fullwidth punctuation mark to squeeze in at
     * line end when its optical ink fits inside line_right (CLREQ §3.1.5). */
    if (has_line(p) && projected > (int32_t)p->line_right) {
        if (!preformat && rtrim && is_line_start_prohibited(glyph.letter) &&
            projected - (int32_t)rtrim <= (int32_t)p->line_right) {
            eol_squeeze = true;
            eff_width = eff_width > rtrim ? eff_width - rtrim : 0u;
        } else {
            line_finish(b, true);
            line_begin(b);
            plan = plan_pair(0u, 0u, glyph, em, true, preformat, justify);
            eff_width = base_width > plan.curr_shift_left ? base_width - plan.curr_shift_left : 0u;
        }
    }

    if (eff_width > p->line_right - p->x) eff_width = p->line_right - p->x;
    if (!p->count && p->y + b->font_height > b->height) p->y = 0u;
    if (p->y + b->font_height > b->height) {
        if (!has_line(p)) {
            p->x = p->line_left = p->line_right = p->line_advance = p->line_align = 0u;
        }
        p->done = 1u;
        return 0;
    }

    uint32_t bytes = glyph.letter == '\t' ? 4u : glyph.bytes;
    if (p->bytes + bytes + 2u >= EPD_READER_TEXT || p->count >= EPD_READER_RUNS - 1u) {
        if (has_line(p)) line_finish(b, false);
        p->done = 1u;
        return 0;
    }

    /* Apply retroactive trim on the previous run (consecutive punct or kerning). */
    if (plan.prev_trim && has_line(p)) {
        trim_last_run_right(p, plan.prev_trim);
        p->last_meta |= META_TRIMMED;
    }
    if (plan.extra_space && has_line(p)) {
        uint32_t room = p->line_right > p->x ? p->line_right - p->x : 0u;
        uint32_t sp = plan.extra_space < room ? plan.extra_space : room;
        p->x += sp;
    }

    bool force_new_run = !has_line(p) || plan.gap_tier != 0u ||
                         plan.prev_trim != 0u || plan.curr_shift_left != 0u ||
                         plan.extra_space != 0u;
    uint32_t clean_style = b->style & EPD_READER_RUN_STYLE_MASK;
    epd_reader_run_t *run = p->count ? &p->runs[p->count - 1u] : NULL;
    if (force_new_run || !run || run->image || run->y != p->y ||
        (run->style & EPD_READER_RUN_STYLE_MASK) != clean_style ||
        (run->style & EPD_READER_RUN_SOFT_HYPHEN) != 0u ||
        run->link != b->link) {
        run = &p->runs[p->count++];
        memset(run, 0, sizeof(*run));
        run->x = (uint16_t)p->x;
        run->y = (uint16_t)p->y;
        run->text = (uint16_t)p->bytes;
        run->style = epd_reader_run_set_shift_left(clean_style | plan.gap_tier, plan.curr_shift_left);
        run->link = b->link;
    } else if (p->bytes) {
        --p->bytes;
    }

    if (p->collect)
        memcpy(p->text + p->bytes, glyph.letter == '\t' ? "    " : b->data + p->cursor.byte, bytes);
    p->bytes += bytes;
    run->bytes = (uint16_t)(run->bytes + bytes);
    if (p->collect) p->text[p->bytes] = 0;
    ++p->bytes;
    run->width = (uint16_t)(run->width + eff_width);
    run->height = (uint16_t)b->font_height;
    p->x += eff_width;
    p->last_letter = glyph.letter;
    p->last_meta = meta_pack(rtrim, glyph_rsb(glyph), glyph_has_ink(glyph), eol_squeeze);
    if (b->font_height > p->line_height) p->line_height = b->font_height;
    p->line_style |= clean_style;
    return 1;
}

static bool is_cluster_start(uint32_t prev_letter, uint32_t curr_letter)
{
    if (is_line_start_prohibited(curr_letter)) return false;
    if (is_line_end_prohibited(prev_letter)) return false;
    if (is_inseparable(prev_letter) && is_inseparable(curr_letter)) return false;
    if (is_nbsp(prev_letter) || is_nbsp(curr_letter)) return false;
    if (is_western_word_char(prev_letter) && is_western_word_char(curr_letter) &&
        prev_letter != '-' && prev_letter != '/' && !is_soft_hyphen(prev_letter))
        return false;
    return true;
}

int epd_reader_layout(epd_reader_batch_t *b)
{
    if (!b) return -1;
    b->events = 0;
    if (!b->width || b->width > UINT16_MAX || !b->height || b->height > UINT16_MAX ||
        !b->base_height || b->base_height > UINT16_MAX || !b->font_height || b->font_height > UINT16_MAX ||
        b->line_space > UINT16_MAX || b->font_size > UINT16_MAX || b->paragraph.align > EPD_ALIGN_JUSTIFY ||
        !b->limit || b->limit > EPD_READER_BATCH ||
        b->kind > EPD_READER_IMAGE || b->page.count > EPD_READER_RUNS ||
        b->page.line_start > b->page.count || b->page.bytes > EPD_READER_TEXT ||
        b->page.x > b->width || b->page.y > 3u * UINT16_MAX ||
        b->page.line_height > UINT16_MAX || b->page.line_right > b->width ||
        b->page.line_left > b->page.line_right || b->page.line_align > EPD_ALIGN_JUSTIFY ||
        b->page.line_advance > UINT16_MAX || b->page.margin_positive < 0 || b->page.margin_negative > 0 ||
        b->page.cursor.byte > b->length ||
        (b->kind != EPD_READER_IMAGE && b->length > EPD_READER_RECORD_TEXT))
        return -1;

    epd_reader_page_t *p = &b->page;
    while (!p->done && b->events < b->limit) {
        ++b->events;
        switch (b->kind) {
        case EPD_READER_EOF:
            if (has_line(p)) line_finish(b, false);
            p->done = p->eof = 1u;
            return 0;

        case EPD_READER_TEXT_RECORD:
            if (p->cursor.byte < b->length) {
                if (!p->cursor.byte && (b->style & EPD_READER_PAGE_START)) {
                    if (p->count) {
                        if (has_line(p)) line_finish(b, false);
                        p->done = 1u;
                        return 0;
                    }
                    p->x = p->y = p->line_height = p->line_style = 0u;
                }
                epd_reader_glyph_t glyph;
                if (!glyph_valid(b, p->cursor.byte, &glyph)) return -1;

                if (glyph.letter == '\r') {
                    p->cursor.byte += glyph.bytes;
                } else if (glyph.letter == '\n') {
                    line_finish(b, false);
                    p->cursor.byte += glyph.bytes;
                } else if (is_soft_hyphen(glyph.letter)) {
                    /* Soft hyphen (U+00AD): invisible unless the following syllable
                     * would overflow the current line, in which case render '-'. */
                    uint32_t next_at = p->cursor.byte + glyph.bytes;
                    if (has_line(p) && !(b->style & EPD_READER_PREFORMAT) && next_at < b->length) {
                        uint32_t avail = line_available_width(b);
                        int32_t cur_w = 0;
                        uint32_t fresh_w = 0;
                        uint32_t hyph_w = glyph.width ? glyph.width : (font_em(b) + 2u) / 3u;
                        if (measure_cluster(b, next_at, p->last_letter, p->last_meta, true, avail, &cur_w, &fresh_w) &&
                            (int32_t)p->x + cur_w > (int32_t)p->line_right &&
                            fresh_w <= avail &&
                            p->x + hyph_w <= p->line_right) {
                            epd_reader_run_t *last = &p->runs[p->count - 1u];
                            if (!last->image) {
                                last->style |= EPD_READER_RUN_SOFT_HYPHEN;
                                last->width = (uint16_t)(last->width + hyph_w);
                                p->x += hyph_w;
                            }
                            line_finish(b, true);
                            p->cursor.byte = next_at;
                            if (p->y + b->font_height > b->height) { p->done = 1u; return 0; }
                            if (p->cursor.byte < b->length) continue;
                            break;
                        }
                    }
                    p->cursor.byte = next_at;
                    if (p->cursor.byte < b->length) continue;
                    break;
                } else {
                    if (!(b->style & EPD_READER_PREFORMAT)) {
                        if (glyph.letter == ' ') {
                            if (!has_line(p) && p->cursor.byte > 0u) {
                                /* Discard stray space at the start of a wrapped line. */
                                p->cursor.byte += glyph.bytes;
                                if (p->cursor.byte < b->length) continue;
                                break;
                            }
                            if (has_line(p)) {
                                uint32_t avail = line_available_width(b);
                                uint32_t next_at = p->cursor.byte + glyph.bytes;
                                int32_t next_cur = 0;
                                uint32_t next_fresh = 0;
                                bool has_next = next_at < b->length &&
                                    measure_cluster(b, next_at, ' ', 0u, true, avail, &next_cur, &next_fresh);
                                if (p->x + glyph.width > p->line_right ||
                                    (has_next && next_fresh <= avail &&
                                     (int32_t)(p->x + glyph.width) + next_cur > (int32_t)p->line_right)) {
                                    line_finish(b, true);
                                    p->cursor.byte += glyph.bytes;
                                    if (p->cursor.byte >= b->length) {
                                        p->cursor.record = b->next_record;
                                        p->cursor.byte = 0u;
                                    }
                                    if (p->y + b->font_height > b->height) { p->done = 1u; return 0; }
                                    if (!p->cursor.byte) return 0;
                                    continue;
                                }
                            }
                        } else if (has_line(p) && is_cluster_start(p->last_letter, glyph.letter)) {
                            uint32_t avail = line_available_width(b);
                            int32_t cur_w = 0;
                            uint32_t fresh_w = 0;
                            if (measure_cluster(b, p->cursor.byte, p->last_letter, p->last_meta,
                                                true, avail, &cur_w, &fresh_w) &&
                                fresh_w <= avail &&
                                (int32_t)p->x + cur_w > (int32_t)p->line_right) {
                                line_finish(b, true);
                                if (p->y + b->font_height > b->height) { p->done = 1u; return 0; }
                            }
                        }
                    }
                    if (!append_letter(b, glyph)) return 0;
                    p->cursor.byte += glyph.bytes;
                }
                if (p->cursor.byte < b->length) continue;
            }
            break;

        case EPD_READER_PARAGRAPH: {
            if (has_line(p)) line_finish(b, false);
            if (b->paragraph.flags & EPD_PARAGRAPH_ACTIVE) {
                int32_t margin = epd_paragraph_pixels(b->paragraph.margin, font_em(b), b->width);
                uint32_t padding = position(epd_paragraph_pixels(b->paragraph.padding, font_em(b), b->width), b->height);
                if (b->paragraph.flags & EPD_PARAGRAPH_BEGIN) margin_add(p, margin);
                if (padding) { margin_consume(b); p->y += padding; }
                if (b->paragraph.flags & EPD_PARAGRAPH_END) margin_add(p, margin);
                break;
            }
            const epd_reader_run_t *last = p->count ? &p->runs[p->count - 1u] : NULL;
            uint32_t gap = b->base_height / 3u;
            if (last && !last->image && (last->style & EPD_READER_HEADING) &&
                p->y == last->y + last->height + b->line_space) {
                uint32_t heading_gap = epd_reader_heading_space_after(last->height);
                if (heading_gap > gap) gap = heading_gap;
            }
            p->y += gap;
            break;
        }

        case EPD_READER_IMAGE: {
            if (!b->image_width || !b->image_height) return -1;
            if (has_line(p)) line_finish(b, false);
            bool full_page = (b->style & EPD_READER_IMAGE_PAGE) != 0;
            if (full_page && p->count) { p->done = 1u; return 0; }
            margin_consume(b);
            uint32_t width = b->image_width, height = b->image_height;
            if (width > b->width) {
                height = (uint64_t)height * b->width / width;
                if (!height) height = 1u;
                width = b->width;
            }
            if (height > b->height) {
                width = (uint64_t)width * b->height / height;
                if (!width) width = 1u;
                height = b->height;
            }
            if ((p->y + height > b->height && p->count) || p->count == EPD_READER_RUNS) {
                p->done = 1u;
                return 0;
            }
            epd_reader_run_t *run = &p->runs[p->count++];
            memset(run, 0, sizeof(*run));
            run->image = p->cursor.record + 1u; run->link = b->link;
            run->image_bytes = b->length | (full_page ? EPD_READER_IMAGE_FULL : 0u);
            run->width = (uint16_t)width; run->height = (uint16_t)height;
            run->x = (uint16_t)((b->width - width) / 2u); run->y = (uint16_t)p->y;
            p->y += height + b->line_space; p->line_start = p->count;
            if (full_page) p->done = 1u;
            break;
        }

        default:
            break;
        }
        p->cursor.record = b->next_record; p->cursor.byte = 0u;
        return 0;
    }
    return 0;
}
