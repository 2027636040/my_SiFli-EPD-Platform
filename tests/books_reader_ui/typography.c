/* SPDX-License-Identifier: Apache-2.0 */
/* Comprehensive W3C CLREQ & UAX #14 typography regression against real MiSans-Normal.ttf. */
#include "epd_reader_layout.h"
#include "reader_wire.h"
#include "compute_reader_font.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s:%d: FAIL: %s\n", __FILE__, __LINE__, #x); \
        exit(1); \
    } \
} while (0)

static crf_context *g_font;
static crf_font_identity g_face;

static crf_status read_at(void *file, const crf_font_identity *id, uint32_t offset,
                          void *dst, size_t n, size_t *got)
{
    (void)id;
    if (fseek(file, (long)offset, SEEK_SET)) return CRF_IO_ERROR;
    *got = fread(dst, 1, n, file);
    return *got == n ? CRF_OK : CRF_SHORT_READ;
}
static void *alloc_fn(void *user, size_t n) { (void)user; return malloc(n); }
static void free_fn(void *user, void *p) { (void)user; free(p); }

static unsigned utf8_decode(const char *s, unsigned len, uint32_t *out)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!len) { *out = 0; return 0; }
    if (p[0] < 0x80u) { *out = p[0]; return 1; }
    if ((p[0] & 0xE0u) == 0xC0u && len >= 2u) {
        *out = ((uint32_t)(p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu);
        return 2;
    }
    if ((p[0] & 0xF0u) == 0xE0u && len >= 3u) {
        *out = ((uint32_t)(p[0] & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
        return 3;
    }
    if ((p[0] & 0xF8u) == 0xF0u && len >= 4u) {
        *out = ((uint32_t)(p[0] & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
               ((uint32_t)(p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu);
        return 4;
    }
    *out = p[0];
    return 1;
}

static crf_glyph measure_cp(unsigned px, uint32_t cp, unsigned *line_h_out)
{
    crf_glyph g;
    crf_result r;
    memset(&g, 0, sizeof(g));
    uint32_t q = cp;
    if (q == '\t' || q == 0x00A0u || q == 0x202Fu) q = ' ';
    else if (q == 0x00ADu) q = '-';
    if (q == '\r' || q == '\n' || q == 0xFEFFu) {
        if (line_h_out) *line_h_out = px;
        return g;
    }
    CHECK(crf_measure_pair(g_font, &g_face, (crf_style){.size_px = (uint16_t)px}, q, 0, &g, &r) == CRF_OK);
    if (line_h_out) *line_h_out = (unsigned)r.metrics.line_height;
    return g;
}

static void fill_text_record(epd_reader_batch_t *b, const char *utf8, unsigned px,
                             uint32_t style, bool real_ink)
{
    unsigned len = (unsigned)strlen(utf8);
    CHECK(len <= EPD_READER_RECORD_TEXT);
    b->kind = EPD_READER_TEXT_RECORD;
    b->length = len;
    b->style = style;
    b->link = 0;
    b->next_record = b->page.cursor.record + 1u;
    memcpy(b->data, utf8, len + 1u);
    memset(b->glyphs, 0, sizeof(b->glyphs));
    unsigned lh = px;
    for (unsigned i = 0; i < len; ) {
        uint32_t cp = 0;
        unsigned n = utf8_decode(utf8 + i, len - i, &cp);
        crf_glyph g = measure_cp(px, cp, &lh);
        b->glyphs[i] = (epd_reader_glyph_t){
            cp,
            (uint16_t)g.advance_px,
            (uint16_t)n,
            real_ink ? (int16_t)g.ofs_x : 0,
            real_ink ? (uint16_t)g.box_w : 0
        };
        i += n;
    }
    b->font_size = px;
    b->font_height = lh;
    if (!b->base_height) b->base_height = lh;
}

static void layout_single_record(epd_reader_batch_t *b, const char *utf8, unsigned px,
                                 unsigned width, unsigned height, uint32_t style,
                                 epd_paragraph_style_t para, bool real_ink)
{
    memset(b, 0, sizeof(*b));
    b->width = width;
    b->height = height;
    b->line_space = 4;
    b->limit = EPD_READER_BATCH;
    b->paragraph = para;
    b->page.collect = 1;
    fill_text_record(b, utf8, px, style, real_ink);
    while (!b->page.done && b->page.cursor.record == 0u) {
        CHECK(epd_reader_layout(b) == 0);
    }
    if (!b->page.done) {
        b->kind = EPD_READER_EOF;
        b->length = 0;
        CHECK(epd_reader_layout(b) == 0);
    }
    CHECK(b->page.done);
}

typedef struct {
    unsigned y;
    unsigned first_run, last_run; /* inclusive */
    unsigned left, right;
    char text[512];
    unsigned text_len;
} line_info_t;

static unsigned collect_lines(const epd_reader_page_t *p, line_info_t *lines, unsigned max_lines)
{
    unsigned n = 0;
    for (unsigned i = 0; i < p->count; ) {
        CHECK(n < max_lines);
        line_info_t *L = &lines[n];
        memset(L, 0, sizeof(*L));
        L->y = p->runs[i].y;
        L->first_run = i;
        L->left = p->runs[i].x;
        unsigned prev_r = 0;
        while (i < p->count && p->runs[i].y == L->y) {
            const epd_reader_run_t *r = &p->runs[i];
            CHECK(r->x >= prev_r);
            CHECK(L->text_len + r->bytes < sizeof(L->text));
            memcpy(L->text + L->text_len, p->text + r->text, r->bytes);
            L->text_len += r->bytes;
            L->last_run = i;
            L->right = r->x + r->width;
            prev_r = L->right;
            ++i;
        }
        L->text[L->text_len] = '\0';
        ++n;
    }
    return n;
}

static uint32_t line_first_cp(const line_info_t *L)
{
    uint32_t cp = 0;
    utf8_decode(L->text, L->text_len, &cp);
    return cp;
}

static uint32_t line_last_cp(const line_info_t *L)
{
    uint32_t cp = 0;
    for (unsigned i = 0; i < L->text_len; ) {
        unsigned n = utf8_decode(L->text + i, L->text_len - i, &cp);
        if (!n) break;
        i += n;
    }
    return cp;
}

/* 1. CLREQ §3.1.4-3.1.5: line-start kinsoku (squeeze-in + push-out). */
static void test_kinsoku_line_start(void)
{
    static epd_reader_batch_t b;
    epd_paragraph_style_t none = {0};
    const char *sample = "春水初生，春林初盛。春风十里：不如你！真的吗？是的；好、对《书》【注】（释）「引」『语』“说”";
    unsigned squeezed_cases = 0, pushed_cases = 0;
    for (unsigned w = 160; w <= 420; w += 7) {
        layout_single_record(&b, sample, 40, w, 1200, 0, none, true);
        line_info_t lines[32];
        unsigned n = collect_lines(&b.page, lines, 32);
        CHECK(n >= 2);
        for (unsigned i = 1; i < n; ++i) {
            uint32_t c = line_first_cp(&lines[i]);
            /* None of the line-start-prohibited marks may open a wrapped line. */
            CHECK(c != 0xFF0Cu && c != 0x3002u && c != 0xFF1Au && c != 0xFF01u &&
                  c != 0xFF1Fu && c != 0xFF1Bu && c != 0x3001u && c != 0x300Bu &&
                  c != 0x3011u && c != 0xFF09u && c != 0x300Du && c != 0x300Fu &&
                  c != 0x201Du);
        }
        /* Check both squeeze-in and push-out occur across widths. */
        if (line_last_cp(&lines[0]) == 0xFF0Cu || line_last_cp(&lines[0]) == 0x3002u)
            ++squeezed_cases;
        else
            ++pushed_cases;
    }
    /* Explicit squeeze-in test: 4 Han (160px) + ， (40px, rtrim ~18px => 182px) in 190px fits on 1 line! */
    layout_single_record(&b, "春水初生，春", 40, 190, 600, 0, none, true);
    line_info_t lines[8];
    unsigned n = collect_lines(&b.page, lines, 8);
    CHECK(n == 2);
    CHECK(line_last_cp(&lines[0]) == 0xFF0Cu);
    CHECK(lines[0].right <= 190);
    CHECK(line_first_cp(&lines[1]) == 0x6625u /* 春 */);
    CHECK(squeezed_cases > 0 && pushed_cases > 0);
    puts("PASS W3C-1 kinsoku line-start prohibition (squeeze-in + push-out)");
}

/* 2. CLREQ §3.1.4: line-end kinsoku (opening brackets/quotes never stranded at EOL). */
static void test_kinsoku_line_end(void)
{
    static epd_reader_batch_t b;
    epd_paragraph_style_t none = {0};
    const char *sample = "测试文字（说明文字）以及《中文排版》还有【注释】和「对话」与“引文”和(English)";
    for (unsigned w = 160; w <= 420; w += 5) {
        layout_single_record(&b, sample, 40, w, 1200, 0, none, true);
        line_info_t lines[32];
        unsigned n = collect_lines(&b.page, lines, 32);
        CHECK(n >= 2);
        for (unsigned i = 0; i + 1 < n; ++i) {
            uint32_t c = line_last_cp(&lines[i]);
            CHECK(c != 0xFF08u && c != 0x300Au && c != 0x3010u && c != 0x300Cu &&
                  c != 0x300Eu && c != 0x201Cu && c != '(');
        }
    }
    puts("PASS W3C-2 kinsoku line-end prohibition (no stranded opening marks)");
}

/* 3. CLREQ §3.1.6 & UAX #14: inseparable —— / …… and mixed CJK/Western word wrapping. */
static void test_inseparable_and_mixed_words(void)
{
    static epd_reader_batch_t b;
    epd_paragraph_style_t none = {0};

    /* —— and …… must never split across lines nor stretch under justification. */
    const char *insep = "这是破折号——不断开以及省略号……不断开的句子。";
    for (unsigned w = 200; w <= 420; w += 7) {
        layout_single_record(&b, insep, 40, w, 1200, 0, none, true);
        line_info_t lines[24];
        unsigned n = collect_lines(&b.page, lines, 24);
        for (unsigned i = 0; i + 1 < n; ++i) {
            uint32_t last = line_last_cp(&lines[i]);
            uint32_t next = line_first_cp(&lines[i + 1]);
            CHECK(!(last == 0x2014u && next == 0x2014u));
            CHECK(!(last == 0x2026u && next == 0x2026u));
        }
        /* Verify inseparable pairs live in the same run (never stretched apart). */
        for (unsigned i = 0; i < b.page.count; ++i) {
            const epd_reader_run_t *r = &b.page.runs[i];
            if (i + 1 < b.page.count && b.page.runs[i + 1].y == r->y) {
                uint32_t c1 = 0, c2 = 0;
                for (unsigned k = 0; k < r->bytes; ) {
                    unsigned nb = utf8_decode(b.page.text + r->text + k, r->bytes - k, &c1);
                    k += nb;
                }
                utf8_decode(b.page.text + b.page.runs[i + 1].text, b.page.runs[i + 1].bytes, &c2);
                CHECK(!(c1 == 0x2014u && c2 == 0x2014u));
                CHECK(!(c1 == 0x2026u && c2 == 0x2026u));
            }
        }
    }

    /* Mixed CJK -> Western word must NOT split Typography mid-word! */
    layout_single_record(&b, "这是一个Typography测试文本", 40, 320, 600, 0, none, true);
    line_info_t lines[8];
    unsigned n = collect_lines(&b.page, lines, 8);
    CHECK(n >= 2);
    CHECK(strstr(lines[0].text, "Typo") == NULL);
    CHECK(strstr(lines[1].text, "Typography") != NULL);

    /* Decimal 3.14 and postfix 100% must stay atomic. */
    layout_single_record(&b, "数值大约是3.14而且比率为100%稳定", 40, 260, 600, 0, none, true);
    n = collect_lines(&b.page, lines, 8);
    for (unsigned i = 0; i < n; ++i) {
        if (strstr(lines[i].text, "3.")) CHECK(strstr(lines[i].text, "3.14") != NULL);
        if (strstr(lines[i].text, "100")) CHECK(strstr(lines[i].text, "100%") != NULL);
    }
    puts("PASS W3C-3 inseparable ——/…… and mixed CJK/Western word atomicity");
}

/* 4. UAX #14 NBSP (U+00A0) and Soft Hyphen (U+00AD). */
static void test_nbsp_and_soft_hyphen(void)
{
    static epd_reader_batch_t b;
    epd_paragraph_style_t none = {0};

    /* NBSP glues "hello" and "world" together onto line 1 instead of breaking between them. */
    layout_single_record(&b, "Alpha beta hello\xC2\xA0world end", 40, 320, 600, 0, none, true);
    line_info_t lines[8];
    unsigned n = collect_lines(&b.page, lines, 8);
    CHECK(n >= 2);
    CHECK(strstr(lines[0].text, "hello") == NULL);
    CHECK(strstr(lines[1].text, "hello\xC2\xA0world") != NULL);

    /* Soft hyphen hidden when word fits on one line. */
    layout_single_record(&b, "inter\xC2\xADnational", 40, 500, 600, 0, none, true);
    n = collect_lines(&b.page, lines, 8);
    CHECK(n == 1 && !strcmp(lines[0].text, "international"));
    for (unsigned i = 0; i < b.page.count; ++i)
        CHECK((b.page.runs[i].style & EPD_READER_RUN_SOFT_HYPHEN) == 0u);

    /* Soft hyphen breaks with EPD_READER_RUN_SOFT_HYPHEN and hyphen width when narrow. */
    layout_single_record(&b, "inter\xC2\xADnational", 40, 160, 600, 0, none, true);
    n = collect_lines(&b.page, lines, 8);
    CHECK(n == 2);
    CHECK(!strcmp(lines[0].text, "inter"));
    CHECK(!strcmp(lines[1].text, "national"));
    const epd_reader_run_t *last0 = &b.page.runs[lines[0].last_run];
    CHECK((last0->style & EPD_READER_RUN_SOFT_HYPHEN) != 0u);
    CHECK(lines[0].right <= 160);
    puts("PASS W3C-4 NBSP non-breaking glue and U+00AD soft hyphenation");
}

/* 5. CLREQ §3.1.2-3.1.3: punctuation compression & optical line-start/end alignment. */
static void test_punctuation_compression_and_optical_margins(void)
{
    static epd_reader_batch_t b;
    epd_paragraph_style_t none = {0};

    /* Line-start fullwidth opening bracket shifts left optically while keeping ink >= 0. */
    layout_single_record(&b, "（测试）", 40, 400, 600, 0, none, true);
    CHECK(b.page.count >= 1);
    uint32_t shift = epd_reader_run_shift_left(b.page.runs[0].style);
    crf_glyph g_open = measure_cp(40, 0xFF08u /* （ */, NULL);
    CHECK(b.page.runs[0].x == 0);
    CHECK(shift > 0u);
    CHECK(g_open.ofs_x - (int32_t)shift >= 2);

    /* Consecutive fullwidth punctuation pairs compress significantly without ink overlap. */
    const char *pairs[] = {"），", "：《", "。》", "（《"};
    for (unsigned k = 0; k < 4; ++k) {
        layout_single_record(&b, pairs[k], 40, 400, 600, 0, none, true);
        line_info_t lines[4];
        unsigned n = collect_lines(&b.page, lines, 4);
        CHECK(n == 1);
        uint32_t c1 = 0, c2 = 0;
        unsigned n1 = utf8_decode(pairs[k], (unsigned)strlen(pairs[k]), &c1);
        utf8_decode(pairs[k] + n1, (unsigned)strlen(pairs[k]) - n1, &c2);
        crf_glyph g1 = measure_cp(40, c1, NULL);
        crf_glyph g2 = measure_cp(40, c2, NULL);
        unsigned raw_w = g1.advance_px + g2.advance_px;
        CHECK(lines[0].right < raw_w - 10u);

        /* Verify actual rendered ink boxes do not collide. */
        CHECK(b.page.count >= 2);
        int32_t rx1 = (int32_t)b.page.runs[0].x - (int32_t)epd_reader_run_shift_left(b.page.runs[0].style);
        int32_t rx2 = (int32_t)b.page.runs[1].x - (int32_t)epd_reader_run_shift_left(b.page.runs[1].style);
        int32_t ink1_r = rx1 + g1.ofs_x + (int32_t)g1.box_w;
        int32_t ink2_l = rx2 + g2.ofs_x;
        CHECK(ink1_r < ink2_l);
    }

    /* MiSans proportional curly quotes “ ” must NOT over-compress or collide with 。! */
    layout_single_record(&b, "。”", 40, 400, 600, 0, none, true);
    CHECK(b.page.count == 2);
    crf_glyph g_stop = measure_cp(40, 0x3002u, NULL);
    crf_glyph g_rquo = measure_cp(40, 0x201Du, NULL);
    int32_t stop_r = (int32_t)b.page.runs[0].x + g_stop.ofs_x + (int32_t)g_stop.box_w;
    int32_t rquo_l = (int32_t)b.page.runs[1].x - (int32_t)epd_reader_run_shift_left(b.page.runs[1].style) + g_rquo.ofs_x;
    CHECK(stop_r < rquo_l);
    puts("PASS W3C-5 punctuation compression and optical margin alignment (zero ink overlap)");
}

/* 6. CLREQ §3.2.2: CJK <-> Western/Digit autospace (~1/6 em). */
static void test_cjk_western_autospace(void)
{
    static epd_reader_batch_t b;
    epd_paragraph_style_t none = {0};
    layout_single_record(&b, "中文ABC测试123", 40, 600, 600, 0, none, true);
    line_info_t lines[4];
    unsigned n = collect_lines(&b.page, lines, 4);
    CHECK(n == 1);
    unsigned raw = 0;
    const char *s = "中文ABC测试123";
    for (unsigned i = 0; s[i]; ) {
        uint32_t cp = 0;
        unsigned nb = utf8_decode(s + i, (unsigned)strlen(s + i), &cp);
        raw += measure_cp(40, cp, NULL).advance_px;
        i += nb;
    }
    /* Three CJK<->Western boundaries: 文|A, C|测, 试|1 -> 3 * ((40+3)/6 = 7px) = 21px! */
    CHECK(lines[0].right == raw + 21u);

    /* No autospace inside PREFORMAT or next to spaces / fullwidth punctuation. */
    layout_single_record(&b, "中文ABC", 40, 600, 600, EPD_READER_PREFORMAT, none, true);
    n = collect_lines(&b.page, lines, 4);
    CHECK(n == 1 && b.page.count == 1);
    unsigned pre_raw = measure_cp(40, 0x4E2Du, NULL).advance_px + measure_cp(40, 0x6587u, NULL).advance_px +
                       measure_cp(40, 'A', NULL).advance_px + measure_cp(40, 'B', NULL).advance_px +
                       measure_cp(40, 'C', NULL).advance_px;
    CHECK(lines[0].right == pre_raw);
    puts("PASS W3C-6 CJK-Western autospace (~1/6 em) and PREFORMAT exemption");
}

/* 7. CLREQ §3.2.1 & §3.2.4: default full justification + two-tier gap priority. */
static void test_two_tier_justification_and_defaults(void)
{
    static epd_reader_batch_t b;
    epd_paragraph_style_t none = {0};

    /* Default body text justifies wrapped lines flush to width; last line stays left-aligned. */
    layout_single_record(&b, "中文排版需要在两端对齐时保持均匀的字距和清晰的视觉节奏，末行左对齐。", 40, 380, 800, 0, none, true);
    line_info_t lines[16];
    unsigned n = collect_lines(&b.page, lines, 16);
    CHECK(n >= 3);
    for (unsigned i = 0; i + 1 < n; ++i) {
        CHECK(lines[i].left == 0);
        CHECK(lines[i].right == 380);
    }
    CHECK(lines[n - 1].left == 0 && lines[n - 1].right < 380);

    /* Two-tier test (a): small slack (<= high_gaps * em/4) expands ONLY HIGH gaps. */
    layout_single_record(&b, "中文排版 Hello world 测试收尾文字", 40, 450, 800, 0, none, true);
    n = collect_lines(&b.page, lines, 16);
    CHECK(n >= 2 && lines[0].right == 450);
    CHECK(lines[0].last_run >= 1);
    unsigned gap_han01 = b.page.runs[1].x - (b.page.runs[0].x + b.page.runs[0].width);
    CHECK(gap_han01 == 0u);

    /* Two-tier test (b): larger slack (> high_gaps * em/4) caps HIGH at em/4 and spills remainder into LOW. */
    layout_single_record(&b, "中文排版 Hello world 测试收尾文字", 40, 465, 800, 0, none, true);
    n = collect_lines(&b.page, lines, 16);
    CHECK(n >= 2 && lines[0].right == 465);
    unsigned gap_han_b = b.page.runs[1].x - (b.page.runs[0].x + b.page.runs[0].width);
    unsigned max_high_gap = 0;
    for (unsigned i = lines[0].first_run + 1; i <= lines[0].last_run; ++i) {
        unsigned g = b.page.runs[i].x - (b.page.runs[i - 1].x + b.page.runs[i - 1].width);
        if (g > max_high_gap) max_high_gap = g;
    }
    CHECK(max_high_gap > gap_han_b);

    /* Explicit ALIGN_LEFT, HEADING, CENTER, RIGHT preserve their alignments. */
    epd_paragraph_style_t left_p = {.flags = EPD_PARAGRAPH_ACTIVE, .align = EPD_ALIGN_LEFT};
    layout_single_record(&b, "中文排版测试左对齐段落文字内容足够换行显示", 40, 300, 800, 0, left_p, true);
    n = collect_lines(&b.page, lines, 16);
    CHECK(n >= 2 && lines[0].right < 300);

    layout_single_record(&b, "居中标题", 40, 400, 600, EPD_READER_CENTER, none, true);
    n = collect_lines(&b.page, lines, 16);
    CHECK(n == 1 && lines[0].left > 100 && lines[0].right < 300);

    layout_single_record(&b, "右对齐", 40, 400, 600, EPD_READER_RIGHT, none, true);
    n = collect_lines(&b.page, lines, 16);
    CHECK(n == 1 && lines[0].right == 400 && lines[0].left > 200);

    /* Verify trailing space across inline span boundary does not leave a right-edge gap under justify. */
    memset(&b, 0, sizeof(b));
    b.width = 220; b.height = 600; b.line_space = 4; b.limit = EPD_READER_BATCH; b.page.collect = 1;
    fill_text_record(&b, "Alpha beta ", 40, 0, true);
    CHECK(epd_reader_layout(&b) == 0 && !b.page.done);
    fill_text_record(&b, "wonderful", 40, EPD_READER_BOLD, true);
    CHECK(epd_reader_layout(&b) == 0 && !b.page.done);
    b.kind = EPD_READER_EOF; b.length = 0;
    CHECK(epd_reader_layout(&b) == 0 && b.page.done);
    n = collect_lines(&b.page, lines, 8);
    CHECK(n == 2 && lines[0].right == 220);
    puts("PASS W3C-7 default full justification, two-tier gap priority, and alignment preservation");
}

/* 8. CLREQ §3.4.3: heading widow / keep-with-next prevention. */
static void test_heading_widow_keep_with_next(void)
{
    static epd_reader_batch_t b;
    memset(&b, 0, sizeof(b));
    unsigned lh = 0;
    measure_cp(40, 0x4E2Du, &lh);
    unsigned line_space = 4;
    unsigned step = lh + line_space;
    /* Room for 2 body lines + 1 heading line, NOT enough for heading + space_after + 1 body line. */
    b.width = 400;
    b.height = 3 * step + 10;
    b.line_space = line_space;
    b.base_height = lh;
    b.limit = EPD_READER_BATCH;
    b.page.collect = 1;

    /* Put two body paragraphs taking ~2 lines. */
    fill_text_record(&b, "第一段正文内容。", 40, 0, true);
    CHECK(epd_reader_layout(&b) == 0 && !b.page.done);
    b.kind = EPD_READER_PARAGRAPH; b.length = 0; b.next_record = b.page.cursor.record + 1;
    CHECK(epd_reader_layout(&b) == 0 && !b.page.done);
    fill_text_record(&b, "第二段正文内容。", 40, 0, true);
    CHECK(epd_reader_layout(&b) == 0 && !b.page.done);
    b.kind = EPD_READER_PARAGRAPH; b.length = 0; b.next_record = b.page.cursor.record + 1;
    CHECK(epd_reader_layout(&b) == 0 && !b.page.done);

    /* Now feed a heading record — it must defer to the next page! */
    uint32_t heading_rec = b.page.cursor.record;
    fill_text_record(&b, "第三章 标题防孤立", 48, EPD_READER_HEADING | EPD_READER_BOLD, true);
    CHECK(epd_reader_layout(&b) == 0);
    CHECK(b.page.done);
    CHECK(b.page.cursor.record == heading_rec && b.page.cursor.byte == 0u);
    for (unsigned i = 0; i < b.page.count; ++i)
        CHECK((b.page.runs[i].style & EPD_READER_HEADING) == 0u);

    /* Starting a fresh page with that heading must place it cleanly (never stall). */
    memset(&b.page, 0, sizeof(b.page));
    b.page.start = b.page.cursor = (epd_reader_cursor_t){heading_rec, 0};
    b.page.collect = 1;
    fill_text_record(&b, "第三章 标题防孤立", 48, EPD_READER_HEADING | EPD_READER_BOLD, true);
    CHECK(epd_reader_layout(&b) == 0 && !b.page.done && b.page.count > 0);
    CHECK((b.page.runs[0].style & EPD_READER_HEADING) != 0u);
    puts("PASS W3C-8 heading widow / keep-with-next prevention");
}

/* 9. Optical Latin kerning (gated on real ink metrics). */
static void test_optical_latin_kerning(void)
{
    static epd_reader_batch_t real_b, mock_b;
    epd_paragraph_style_t none = {0};
    const char *pairs = "AVToWaT.";
    layout_single_record(&real_b, pairs, 40, 500, 400, 0, none, true);
    layout_single_record(&mock_b, pairs, 40, 500, 400, 0, none, false);
    line_info_t rlines[4], mlines[4];
    CHECK(collect_lines(&real_b.page, rlines, 4) == 1);
    CHECK(collect_lines(&mock_b.page, mlines, 4) == 1);
    CHECK(rlines[0].right < mlines[0].right);
    CHECK(mock_b.page.count == 1); /* mock zero-ink keeps backward-compatible single run */
    puts("PASS W3C-9 optical Latin kerning (real ink tightens, zero-ink mock inert)");
}

/* 10. ACPU wire protocol encode/load/reply/apply bit-exact parity. */
static void test_wire_protocol_roundtrip(void)
{
    _Static_assert(READER_WIRE_VERSION == 6u, "wire version");
    _Static_assert(EPD_READER_VERSION == 7u, "layout version");
    _Static_assert(sizeof(epd_reader_glyph_t) == 12u, "glyph size");

    static epd_reader_batch_t local_b, remote_b, client_b;
    static epd_reader_page_t before_p;
    static uint8_t tx[READER_TX_MAX], rx[READER_RX_MAX];
    const char *text = "（测试《排版》）——这是Typography与inter\xC2\xADnational混排，检验AVTo连字与两端对齐。";

    memset(&local_b, 0, sizeof(local_b));
    local_b.width = 340; local_b.height = 800; local_b.line_space = 6;
    local_b.limit = 16; local_b.page.collect = 1;
    fill_text_record(&local_b, text, 40, 0, true);
    CHECK(epd_reader_batch_copy(&client_b, &local_b));

    uint32_t seq = 1;
    while (!local_b.page.done) {
        if (local_b.page.cursor.record > 0) {
            local_b.kind = client_b.kind = EPD_READER_EOF;
            local_b.length = client_b.length = 0;
        }
        uint32_t flags = (seq == 1) ? (READER_SEED_PAGE | READER_SEED_RECORD) :
                         (local_b.kind == EPD_READER_EOF ? READER_SEED_RECORD : 0u);
        size_t qlen = reader_wire_encode(tx, sizeof(tx), &client_b, 0, 1, seq, flags);
        CHECK(qlen > 0 && qlen <= sizeof(tx));
        if (flags & READER_SEED_PAGE) memset(&remote_b, 0, sizeof(remote_b));
        CHECK(reader_wire_load(&remote_b, (const reader_wire_request_t *)tx));
        CHECK(epd_reader_page_copy(&before_p, &remote_b.page));
        size_t bound = reader_wire_reply_bound(&remote_b);
        CHECK(bound <= sizeof(rx));
        CHECK(epd_reader_layout(&remote_b) == 0);
        size_t rlen = reader_wire_reply(rx, bound, (const reader_wire_request_t *)tx, &remote_b, &before_p);
        CHECK(rlen > 0 && rlen <= bound);
        CHECK(reader_wire_apply(&client_b, (const reader_wire_request_t *)tx, rx, rlen));

        CHECK(epd_reader_layout(&local_b) == 0);
        CHECK(reader_page_equal(&local_b.page, &client_b.page));
        ++seq;
    }
    CHECK(seq > 3);
    puts("PASS W3C-10 ACPU wire protocol round-trip bit-exact parity");
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    FILE *file = fopen(argv[1], "rb");
    CHECK(file && !fseek(file, 0, SEEK_END));
    long bytes = ftell(file);
    CHECK(bytes > 0 && bytes <= CRF_MAX_FILE_BYTES);
    g_face.file_size = (uint32_t)bytes;
    crf_config cfg;
    crf_result opened;
    crf_config_init(&cfg);
    cfg.read_user = file; cfg.read_at = read_at; cfg.alloc = alloc_fn; cfg.free = free_fn;
    CHECK(crf_create(&cfg, &g_font) == CRF_OK && crf_open(g_font, &g_face, &opened) == CRF_OK);

    test_kinsoku_line_start();
    test_kinsoku_line_end();
    test_inseparable_and_mixed_words();
    test_nbsp_and_soft_hyphen();
    test_punctuation_compression_and_optical_margins();
    test_cjk_western_autospace();
    test_two_tier_justification_and_defaults();
    test_heading_widow_keep_with_next();
    test_optical_latin_kerning();
    test_wire_protocol_roundtrip();

    crf_destroy(g_font);
    fclose(file);
    puts("ALL 10 W3C CLREQ / UAX #14 TYPOGRAPHY TESTS PASSED");
    return 0;
}
