/* Production reader bridge and asynchronous cache; transport is deterministic. */

const lv_font_t lv_font_montserrat_16 = {.line_height = 16};
const lv_font_t lv_font_montserrat_20 = {.line_height = 20};
const lv_font_t lv_font_montserrat_24 = {.line_height = 24};
const lv_font_t lv_font_montserrat_28 = {.line_height = 28};
const lv_font_t lv_font_montserrat_36 = {.line_height = 36};
bool ui_reader_font_cache_attach(lv_font_t *font) { (void)font; assert(0); return false; }
void ui_reader_font_cache_detach(lv_font_t *font) { (void)font; assert(0); }
void *lv_malloc_zeroed(size_t n) { (void)n; assert(0); return NULL; }
void lv_free(void *p) { (void)p; assert(0); }
/* Reading construction must never enter native TinyTTF/system-font loading. */
bool ui_font_source_init(void) { assert(0); return false; }
unsigned ui_scale_percent_at(unsigned index) { (void)index; return 100; }
bool ui_system_font_cache_attach(lv_font_t *font) { (void)font; assert(0); return false; }
void ui_system_font_cache_detach(lv_font_t *font) { (void)font; assert(0); }
lv_font_t *ui_system_font_cache_style_create(const lv_font_t *font, unsigned flags)
{ (void)font; (void)flags; assert(0); return NULL; }
void ui_system_font_cache_style_destroy(lv_font_t *font) { (void)font; assert(0); }
lv_font_t *lv_tiny_ttf_create_file_ex(const char *path, int32_t size, lv_font_kerning_t kerning, size_t count)
{ (void)path; (void)size; (void)kerning; (void)count; assert(0); return NULL; }
void lv_tiny_ttf_destroy(lv_font_t *font) { (void)font; assert(0); }
void lv_draw_wait_for_finish(void) { assert(0); }
lv_font_t *epd_app_font_oblique(const lv_font_t *font) { return ui_reader_font_remote_oblique(font); }
void epd_app_font_destroy(lv_font_t *font) { ui_reader_font_remote_destroy(font); }

#define fonts system_fonts
#include "../../src/ui/ui_font.c"
#undef fonts
void ui_global_font_boot(void) {}
void ui_global_font_reset(void) {}
const char *ui_global_font_path(void) { return NULL; }
uint32_t ui_global_font_signature(void) { return 0; }
bool ui_global_font_attach(lv_font_t *f,lv_font_t *b) { (void)f;(void)b;return false; }
lv_font_t *ui_global_font_detach(lv_font_t *f) { (void)f;return NULL; }
void ui_reading_font_source_revoke(uint32_t id) { (void)id; }
void ui_reading_font_source_revoke_storage(void) {}
#include "../../modules/common/reader/reader_font.c"

static lv_font_t *chain_create(unsigned id, unsigned size)
{
    uint32_t identity = 0; lv_font_t *fallback = (void *)1;
    lv_font_t *font = ui_font_reading_create(id, size, 0, &identity, &fallback);
    assert(font && identity && !fallback && !font->fallback && !font->line_height);
    return font;
}
static void chain_destroy(lv_font_t *font) { ui_font_reader_destroy(font); idle(); }
static void reader_async_sizes(void)
{
    const unsigned sizes[] = {16, 24, 32, 36, 48};
    uint32_t previous = 0;
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        lv_font_t *font = chain_create(1, sizes[i]);
        idle(); assert(!font->line_height);
        assert(!ui_font_reader_faulted(font));
        assert(font->line_height == sizes[i] + 2 && remote(font)->generation != previous);
        previous = remote(font)->generation; chain_destroy(font);
    }
}
static void reader_async_error_cleanup(void)
{
    allow_shared = false;
    for (unsigned id = 0; id < 2; ++id) {
        lv_font_t *font = chain_create(id, 32); idle();
        assert(ui_font_reader_faulted(font) && !font->fallback && !font->line_height);
        assert(ui_reader_font_remote_prepare(font, "A", 1, true) == -1);
        chain_destroy(font);
    }
}
static void reader_revoked_cached_source(void)
{
    lv_font_t *font = chain_create(1, 36); ready_font(font); prepare(font, "A", true);
    epd_app_font_glyph_t held;
    assert(ui_reader_font_remote_acquire(font, 'A', 0, true, &held) == 1);
    const uint8_t *old_pixels = held.pixels;
    lv_font_glyph_dsc_t stale = descriptor(font, 'A');
    LONG before = commands;
    ui_font_reader_revoke(1); idle();
    assert(ui_font_reader_faulted(font) && !font->get_glyph_bitmap(&stale, NULL));
    assert(ui_reader_font_remote_ready(font, 'A', 0, true) == -1 && !font->fallback);
    assert(ui_reader_font_remote_prepare(font, "A", 1, true) == -1);
    assert(commands == before && held.pixels == old_pixels && held.pixels[0] == 0xab);
    InterlockedIncrement(&fixture_generation);
    lv_font_t *replacement = chain_create(1, 36); ready_font(replacement); prepare(replacement, "A", true);
    assert(remote(replacement)->generation != remote(font)->generation);
    assert(ui_reader_font_remote_ready(replacement, 'A', 0, true) == 1);
    chain_destroy(font); ui_reader_font_remote_release(&held); idle(); chain_destroy(replacement);
}
static void reader_remote_oblique(void)
{
    lv_font_t *font = chain_create(0, 24), *italic = document_font_oblique(font); assert(italic);
    ready_font(font); ready_font(italic);
    assert(ui_reader_font_remote_owns(italic) && remote(italic)->primary == remote(font)->primary);
    prepare(italic, "A", true); LONG before = commands;
    lv_font_glyph_dsc_t d = descriptor(italic, 'A'); assert(d.box_w > glyph_side);
    assert(italic->get_glyph_bitmap(&d, NULL)); italic->release_glyph(italic, &d);
    assert(commands == before);
    document_font_free(italic); idle(); chain_destroy(font);
}
static void reader_mid_reading_self_evict(void)
{
    glyph_side = 48;
    lv_font_t *font = chain_create(0, 48); ready_font(font);
    for (uint32_t c = 0x4e00; c < 0x4e50; ++c)
        assert(ui_reader_font_remote_ready(font, c, 0, true) >= 0);
    idle();
    epd_app_font_page_t page = ui_reader_font_remote_page_create(); assert(page);
    assert(ui_reader_font_remote_page_pin(page, font, 0x4e00, 0, true) == 1);
    assert(ui_reader_font_remote_page_pin(page, font, 0x4e01, 0, true) == 1);
    assert(pixel_bytes > 100u * 1024u && pixel_bytes < PIXEL_BUDGET);
    uint64_t evictions_before = diagnostics.pixel_evictions;
    /* Simulate global PSRAM starvation while local PIXEL_BUDGET is not yet full. */
    available_bytes = 1;
    assert(ui_reader_font_remote_ready(font, 0x5000, 0, true) >= 0);
    idle();
    assert(ui_reader_font_remote_ready(font, 0x5000, 0, true) == 1);
    assert(!font_memory_denied(remote(font)));
    assert(diagnostics.pixel_evictions > evictions_before);
    assert(ui_reader_font_remote_ready(font, 0x4e00, 0, true) == 1);
    assert(ui_reader_font_remote_ready(font, 0x4e01, 0, true) == 1);
    available_bytes = 64u * 1024u * 1024u;
    ui_reader_font_remote_page_release(page); chain_destroy(font);
}
static void reader_bg_oom_no_fg_poison(void)
{
    glyph_side = 32;
    lv_font_t *font = chain_create(0, 32); ready_font(font);
    prepare(font, "A", true);
    epd_app_font_glyph_t held = {0};
    assert(ui_reader_font_remote_acquire(font, 'A', 0, true, &held) == 1);
    /* 1. HCPU low-memory during speculative background prewarm must not poison font. */
    assert(ui_reader_font_remote_purpose(font, EPD_COMPUTE_BACKGROUND) == 1);
    available_bytes = 256u * 1024u;
    assert(ui_reader_font_remote_prepare(font, "B", 1, true) == 0);
    idle();
    fake_ticks += 6u * RT_TICK_PER_SECOND;
    assert(!font_memory_denied(remote(font)));
    assert(ui_reader_font_remote_ready(font, 'B', 0, false) == 1);
    /* 2. ACPU CRF_NO_MEMORY during background prewarm must yield without poisoning font. */
    available_bytes = 64u * 1024u * 1024u;
    output_status = CRF_NO_MEMORY; output_status_skip = 0;
    assert(ui_reader_font_remote_prepare(font, "D", 1, true) == 0);
    idle();
    output_status = 0;
    fake_ticks += 6u * RT_TICK_PER_SECOND;
    assert(!remote(font)->remote_memory_waiting && !font_memory_denied(remote(font)));
    /* Foreground request immediately succeeds without needing manual retry. */
    assert(ui_reader_font_remote_purpose(font, EPD_COMPUTE_FOREGROUND) == 1);
    prepare(font, "CD", true);
    assert(ui_reader_font_remote_ready(font, 'C', 0, true) == 1);
    assert(ui_reader_font_remote_ready(font, 'D', 0, true) == 1);
    ui_reader_font_remote_release(&held); chain_destroy(font);
}
static void reader_shrink_batch_64(void)
{
    glyph_side = 32;
    lv_font_t *font = chain_create(0, 32); ready_font(font);
    for (uint32_t c = 0x4e00; c < 0x4e40; ++c)
        assert(ui_reader_font_remote_ready(font, c, 0, true) >= 0);
    idle();
    assert(pixel_bytes > 0);
    size_t released = 0;
    assert(remote_resource_shrink(NULL, 1, SIZE_MAX, &released) == EPD_RESOURCE_OK);
    assert(released > 0 && pixel_bytes == 0);
    chain_destroy(font);
}
static void reader_credit_uses_shared_cache(void)
{
    glyph_side = 32;
    lv_font_t *font = chain_create(0, 32); ready_font(font);
    epd_app_font_page_t page = ui_reader_font_remote_page_create(); assert(page);
    /* Simulate a reader NEARBY credit (1 MiB headroom floor) while free PSRAM
     * is only 512 KiB. Shared font cache allocations must run under
     * remote_resource.owner so the credit is neither drained nor blocked. */
    available_bytes = 512u * 1024u;
    fixture_credit_token = 99;
    fixture_credit_parent = 42;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(fixture_credit_token);
    assert(epd_memory_credit_current() == 99 && epd_memory_owner_current() == 42);
    assert(ui_reader_font_remote_prepare(font, "A", 1, true) == 0);
    assert(epd_memory_credit_current() == 99 && epd_memory_owner_current() == 42);
    assert(ui_reader_font_remote_page_pin(page, font, 'A', 0, true) == 0);
    assert(epd_memory_credit_current() == 99 && epd_memory_owner_current() == 42);
    epd_memory_owner_leave_trusted(prev);
    fixture_credit_token = EPD_MEMORY_OWNER_INVALID;
    fixture_credit_parent = EPD_MEMORY_OWNER_SYSTEM;
    idle();
    assert(ui_reader_font_remote_ready(font, 'A', 0, true) == 1);
    available_bytes = 64u * 1024u * 1024u;
    ui_reader_font_remote_page_release(page); chain_destroy(font);
}
