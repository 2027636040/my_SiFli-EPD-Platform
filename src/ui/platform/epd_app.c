#include "platform/epd_render_profile.h"
#include "app_service.h"
#include "platform/app_content.h"
#include "platform/epd_app_font.h"
#include "epd_app.h"
#include "app_lv_proxy.h"
#include "epd_memory_manager.h"
#include "epd_input.h"
#include "epd_refresh.h"
#include "ui_font.h"
#include "ui_reader_font_cache.h"
#include "ui_reader_font_remote.h"
#include "reading_font.h"
#include "frontlight.h"
#include "wallpaper.h"
#include "apps/reading_fonts.h"
#include <rtdevice.h>
#include "ui_internal.h"
#include "ui_shell.h"
#include "bloom_style.h"
#include "icons/ui_icons.h"
#include <rtm.h>
#include "mem_section.h"
#include "src/misc/lv_text_private.h"
#include "src/draw/lv_image_decoder_private.h"

RTM_EXPORT(app_content_query);
RTM_EXPORT(app_content_open);
RTM_EXPORT(app_content_receive);
RTM_EXPORT(app_content_error);

L2_RET_BSS_SECT_BEGIN(render_profile)
static struct {
    uint32_t calls, ticks, started, depth;
} render_profile[EPD_RENDER_DIAGNOSTIC_COUNT] L2_RET_BSS_SECT(render_profile);
static epd_render_diagnostic_t render_diagnostic_base L2_RET_BSS_SECT(render_profile);
L2_RET_BSS_SECT_END
volatile uint32_t epd_render_profile_generation;
static uint32_t render_profile_serial;
static bool render_legacy_window, render_diagnostic_window;

static int render_profile_init(void)
{
    memset(render_profile, 0, sizeof(render_profile));
    memset(&render_diagnostic_base, 0, sizeof(render_diagnostic_base));
    return RT_EOK;
}
INIT_COMPONENT_EXPORT(render_profile_init);

uint32_t epd_render_profile_begin_active(unsigned stage)
{
    rt_base_t level = rt_hw_interrupt_disable();
    uint32_t generation = epd_render_profile_generation;
    if (generation) {
        ++render_profile[stage].calls;
        if (!render_profile[stage].depth++)
            render_profile[stage].started = (uint32_t)rt_tick_get();
    }
    rt_hw_interrupt_enable(level);
    return generation;
}

void epd_render_profile_end_active(unsigned stage, uint32_t generation)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (generation == epd_render_profile_generation &&
        render_profile[stage].depth && !--render_profile[stage].depth)
        render_profile[stage].ticks += (uint32_t)rt_tick_get() - render_profile[stage].started;
    rt_hw_interrupt_enable(level);
}

static void render_profile_window_set(bool enabled)
{
    rt_base_t level = rt_hw_interrupt_disable();
    uint32_t now = (uint32_t)rt_tick_get();
    epd_render_profile_generation = 0;
    for (unsigned i = 0; i < EPD_RENDER_DIAGNOSTIC_COUNT; ++i) {
        if (render_profile[i].depth)
            render_profile[i].ticks += now - render_profile[i].started;
        render_profile[i].depth = 0;
    }
    if (enabled) {
        memset(render_profile, 0, sizeof(render_profile));
        if (!++render_profile_serial) ++render_profile_serial;
        epd_render_profile_generation = render_profile_serial;
    }
    rt_hw_interrupt_enable(level);
}

void epd_render_profile_window(bool enabled)
{
    rt_base_t level = rt_hw_interrupt_disable();
    render_legacy_window = enabled;
    if (!render_diagnostic_window) render_profile_window_set(enabled);
    rt_hw_interrupt_enable(level);
}
RTM_EXPORT(epd_render_profile_window);

void epd_render_profile_snapshot(epd_render_profile_t *out)
{
    if (!out) return;
    rt_base_t level = rt_hw_interrupt_disable();
    uint32_t now = (uint32_t)rt_tick_get();
    for (unsigned i = 0; i < EPD_RENDER_PROFILE_COUNT; ++i) {
        out->stage[i].calls = render_profile[i].calls;
        out->stage[i].ticks = render_profile[i].ticks + (render_profile[i].depth ?
            now - render_profile[i].started : 0);
    }
    rt_hw_interrupt_enable(level);
}
RTM_EXPORT(epd_render_profile_snapshot);

void epd_render_diagnostic_snapshot(epd_render_diagnostic_t *out)
{
    if (!out) return;
    rt_base_t level = rt_hw_interrupt_disable();
    uint32_t now = (uint32_t)rt_tick_get();
    for (unsigned i = 0; i < EPD_RENDER_DIAGNOSTIC_COUNT; ++i) {
        if (render_diagnostic_window) {
            out->stage[i].calls = render_profile[i].calls - render_diagnostic_base.stage[i].calls;
            out->stage[i].ticks = render_profile[i].ticks + (render_profile[i].depth ?
                now - render_profile[i].started : 0) - render_diagnostic_base.stage[i].ticks;
        } else out->stage[i] = render_diagnostic_base.stage[i];
    }
    rt_hw_interrupt_enable(level);
}

void epd_render_diagnostic_window(bool enabled)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (enabled) {
        if (!epd_render_profile_generation) render_profile_window_set(true);
        uint32_t now = (uint32_t)rt_tick_get();
        for (unsigned i = 0; i < EPD_RENDER_DIAGNOSTIC_COUNT; ++i) {
            render_diagnostic_base.stage[i].calls = render_profile[i].calls;
            render_diagnostic_base.stage[i].ticks = render_profile[i].ticks + (render_profile[i].depth ?
                now - render_profile[i].started : 0);
        }
        render_diagnostic_window = true;
    } else if (render_diagnostic_window) {
        epd_render_diagnostic_snapshot(&render_diagnostic_base);
        render_diagnostic_window = false;
        if (!render_legacy_window) render_profile_window_set(false);
    }
    rt_hw_interrupt_enable(level);
}

static void back_clicked(lv_event_t *event)
{
    (void)event;
    gui_app_goback();
}

const lv_font_t *epd_app_font(void)
{
    return ui_font_body();
}
RTM_EXPORT(epd_app_font);

const void *epd_app_builtin_font_data(size_t *size)
{
    return ui_font_builtin_data(size);
}
RTM_EXPORT(epd_app_builtin_font_data);

const lv_font_t *epd_app_font_role(epd_font_role_t role)
{
    switch (role)
    {
    case EPD_FONT_SMALL: return ui_font_small();
    case EPD_FONT_TITLE: return ui_font_title();
    case EPD_FONT_CAPTION: return ui_font_caption();
    case EPD_FONT_TEMPERATURE: return ui_font_temperature();
    case EPD_FONT_HEADLINE: return ui_font_settings_title();
    case EPD_FONT_SUBTITLE: return ui_font_settings_value();
    default: return ui_font_body();
    }
}
const lv_font_t *epd_app_font_style(epd_font_role_t role, unsigned flags)
{
    return ui_font_style(epd_app_font_role(role), flags);
}
RTM_EXPORT(epd_app_font_style);
static bool epd_app_parent_allowed(lv_obj_t *parent)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return true;
    return parent && app_lv_owner_is_open(caller) && app_lv_caller_owns_obj(caller, parent);
}

void epd_app_object_init(lv_obj_t *obj) { epd_obj_init(obj); }
lv_obj_t *epd_app_label(lv_obj_t *p, const char *t, int x, int y, int w, const lv_font_t *f)
{
    if (!epd_app_parent_allowed(p)) return NULL;
    lv_obj_t *label = label_create(p, t, x, y, w, f);
    if (label && f == ui_font_title()) lv_obj_set_style_text_color(label, lv_color_black(), 0);
    return label;
}
lv_obj_t *epd_app_centered_label(lv_obj_t *p, const char *t, int x, int y, int w, const lv_font_t *f)
{
    if (!epd_app_parent_allowed(p)) return NULL;
    return centered_label(p, t, x, y, w, f);
}
lv_obj_t *epd_app_panel(lv_obj_t *p, int x, int y, int w, int h)
{
    if (!epd_app_parent_allowed(p)) return NULL;
    return panel_create(p, x, y, w, h);
}
lv_obj_t *epd_app_icon(lv_obj_t *p, const lv_image_dsc_t *s, int x, int y)
{
    if (!epd_app_parent_allowed(p)) return NULL;
    return icon_create(p, s, x, y);
}
bool epd_app_text(lv_obj_t *label, const char *text) { return text_update(label, text); }
bool epd_app_status_text(lv_obj_t *label, const char *text)
{
    epd_refresh_status_begin();
    bool ok = text_update(label, text);
    epd_refresh_status_end();
    return ok;
}
void epd_app_status_begin(void) { epd_refresh_status_begin(); }
void epd_app_status_end(void) { epd_refresh_status_end(); }
static lv_obj_t *toast_obj;
static lv_timer_t *toast_timer;

static void toast_obj_deleted(lv_event_t *event)
{
    if (lv_event_get_target_obj(event) == toast_obj)
        toast_obj = NULL;
}

static void toast_dismiss(void)
{
    /* Toast overlays live on lv_layer_top() and outlive any dynamic .sap page
     * that invoked epd_app_toast(); own both timer and pill under SYSTEM so
     * app_lv_proxy_cancel_owner() on app exit never leaves dangling pointers. */
    epd_memory_owner_t previous = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    lv_timer_t *timer = toast_timer;
    toast_timer = NULL;
    if (timer) lv_timer_delete(timer);
    lv_obj_t *obj = toast_obj;
    toast_obj = NULL;
    if (obj) lv_obj_delete(obj);
    if (previous != EPD_MEMORY_OWNER_INVALID) epd_memory_owner_leave_trusted(previous);
}

static void toast_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    toast_dismiss();
}

void epd_app_toast(const char *text, uint32_t duration_ms)
{
    if (!text || !text[0]) { toast_dismiss(); return; }
    epd_memory_owner_t previous = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    toast_dismiss();
    lv_obj_t *layer = lv_layer_top();
    if (!layer)
    {
        if (previous != EPD_MEMORY_OWNER_INVALID) epd_memory_owner_leave_trusted(previous);
        return;
    }
    const lv_font_t *font = ui_font_small();
    int32_t max_w = lv_display_get_horizontal_resolution(NULL) - epd_ui_px(64);
    int32_t pad_x = epd_ui_px(24), pad_y = epd_ui_px(12);
    lv_point_t sz = {0};
    lv_text_get_size(&sz, text, font, 0, 0, LV_MAX(1, max_w - 2 * pad_x), LV_TEXT_FLAG_NONE);
    int32_t w = LV_MIN(max_w, sz.x + 2 * pad_x);
    int32_t h = LV_MAX(epd_ui_px(48), sz.y + 2 * pad_y);
    int32_t bottom = ui_shell_content_bottom();
    int32_t y = LV_MAX(epd_ui_px(64), bottom - h - epd_ui_px(28));
    lv_obj_t *pill = lv_obj_create(layer);
    if (!pill)
    {
        if (previous != EPD_MEMORY_OWNER_INVALID) epd_memory_owner_leave_trusted(previous);
        return;
    }
    epd_obj_init(pill);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(pill, w, h);
    lv_obj_set_pos(pill, (lv_display_get_horizontal_resolution(NULL) - w) / 2, y);
    lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(pill, BLOOM_COLOR_INK, 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pill, 0, 0);
    lv_obj_t *lbl = lv_label_create(pill);
    if (!lbl)
    {
        lv_obj_delete(pill);
        if (previous != EPD_MEMORY_OWNER_INVALID) epd_memory_owner_leave_trusted(previous);
        return;
    }
    epd_obj_init(lbl);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(lbl, w - 2 * pad_x);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(pill, toast_obj_deleted, LV_EVENT_DELETE, NULL);
    /* Let toast_timer_cb() explicitly delete the timer via toast_dismiss()
     * instead of relying on auto-delete repeat_count=1, preventing any
     * out-of-band timer deletion from leaving toast_timer dangling. */
    toast_timer = lv_timer_create(toast_timer_cb, duration_ms ? duration_ms : 2000u, NULL);
    if (!toast_timer)
    {
        lv_obj_delete(pill);
        if (previous != EPD_MEMORY_OWNER_INVALID) epd_memory_owner_leave_trusted(previous);
        return;
    }
    toast_obj = pill;
    lv_obj_move_foreground(pill);
    if (previous != EPD_MEMORY_OWNER_INVALID) epd_memory_owner_leave_trusted(previous);
}
RTM_EXPORT(epd_app_toast);

bool epd_app_publish_cover_file(const char *app_id, const char *path)
{
    return wallpaper_publish_app_cover(app_id, path) == RT_EOK;
}
RTM_EXPORT(epd_app_publish_cover_file);

bool epd_app_publish_cover_l8(const char *app_id, const uint8_t *pixels,
                              uint16_t width, uint16_t height)
{
    return wallpaper_publish_app_cover_l8(app_id, pixels, width, height) == RT_EOK;
}
RTM_EXPORT(epd_app_publish_cover_l8);

static void poster_fill_rect(uint8_t *buf, int w, int h, int x, int y, int rw, int rh, uint8_t val)
{
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + rw > w ? w : x + rw, y1 = y + rh > h ? h : y + rh;
    for (int row = y0; row < y1; ++row)
        memset(buf + row * w + x0, val, (size_t)(x1 - x0));
}

static void poster_stroke_rect(uint8_t *buf, int w, int h, int x, int y, int rw, int rh, int t, uint8_t val)
{
    poster_fill_rect(buf, w, h, x, y, rw, t, val);
    poster_fill_rect(buf, w, h, x, y + rh - t, rw, t, val);
    poster_fill_rect(buf, w, h, x, y, t, rh, val);
    poster_fill_rect(buf, w, h, x + rw - t, y, t, rh, val);
}

static int poster_measure_line(const lv_font_t *font, const char *text, uint32_t len)
{
    int width = 0;
    uint32_t i = 0;
    while (i < len && text[i])
    {
        uint32_t code = lv_text_encoded_next(text, &i);
        uint32_t next_i = i;
        uint32_t next_code = next_i < len && text[next_i] ? lv_text_encoded_next(text, &next_i) : 0;
        lv_font_glyph_dsc_t g = {0};
        if (lv_font_get_glyph_dsc(font, &g, code, next_code))
            width += (int)g.adv_w;
    }
    return width;
}

static void poster_draw_line_centered(uint8_t *buf, int w, int h, int y,
                                      const lv_font_t *font, const char *text, uint32_t len, uint8_t ink)
{
    if (!font || !text || !len) return;
    int line_w = poster_measure_line(font, text, len);
    int pen_x = (w - line_w) / 2;
    uint32_t i = 0;
    while (i < len && text[i])
    {
        uint32_t code = lv_text_encoded_next(text, &i);
        uint32_t next_i = i;
        uint32_t next_code = next_i < len && text[next_i] ? lv_text_encoded_next(text, &next_i) : 0;
        lv_font_glyph_dsc_t g = {0};
        if (!lv_font_get_glyph_dsc(font, &g, code, next_code)) continue;
        if (g.box_w > 0 && g.box_h > 0)
        {
            const lv_draw_buf_t *bmp = lv_font_get_glyph_bitmap(&g, NULL);
            if (bmp && bmp->data)
            {
                int gx0 = pen_x + g.ofs_x;
                int gy0 = y + (int)font->line_height - (int)font->base_line - (int)g.box_h - g.ofs_y;
                for (unsigned r = 0; r < g.box_h; ++r)
                {
                    int py = gy0 + (int)r;
                    if (py < 0 || py >= h) continue;
                    const uint8_t *src = bmp->data + r * bmp->header.stride;
                    uint8_t *dst = buf + py * w;
                    for (unsigned c = 0; c < g.box_w; ++c)
                    {
                        int px = gx0 + (int)c;
                        if (px < 0 || px >= w) continue;
                        uint8_t alpha = g.format == LV_FONT_GLYPH_FORMAT_A8 ? src[c] :
                                        g.format == LV_FONT_GLYPH_FORMAT_A4 ?
                                            (uint8_t)(((src[c >> 1] >> ((c & 1u) ? 0u : 4u)) & 0xFu) * 17u) :
                                            ((src[c >> 3] & (0x80u >> (c & 7u))) ? 255u : 0u);
                        if (!alpha) continue;
                        unsigned bg = dst[px];
                        dst[px] = (uint8_t)((bg * (255u - alpha) + (unsigned)ink * alpha) / 255u);
                    }
                }
            }
            lv_font_glyph_release_draw_data(&g);
        }
        pen_x += (int)g.adv_w;
    }
}

static int poster_draw_wrapped(uint8_t *buf, int w, int h, int y, int max_w, int max_lines,
                               int line_gap, const lv_font_t *font, const char *text, uint8_t ink)
{
    if (!font || !text || !text[0]) return y;
    uint32_t total = (uint32_t)strlen(text);
    uint32_t off = 0;
    int drawn = 0;
    lv_text_attributes_t attr;
    lv_text_attributes_init(&attr);
    attr.max_width = max_w;
    while (off < total && drawn < max_lines)
    {
        uint32_t step = lv_text_get_next_line(text + off, total - off, font, NULL, &attr);
        if (!step) break;
        uint32_t vis = step;
        while (vis > 0 && (text[off + vis - 1] == '\n' || text[off + vis - 1] == '\r' || text[off + vis - 1] == ' '))
            --vis;
        if (vis > 0)
        {
            poster_draw_line_centered(buf, w, h, y, font, text + off, vis, ink);
            y += (int)font->line_height + line_gap;
            ++drawn;
        }
        off += step;
    }
    return y;
}

bool epd_app_publish_cover_poster(const char *app_id, const char *eyebrow,
                                  const char *headline, const char *body,
                                  const char *footer)
{
    if (!app_id || !app_id[0] || !headline || !headline[0]) return false;
    const int pw = WIDTH, ph = HEIGHT;
    size_t bytes = (size_t)pw * (size_t)ph;
    uint8_t *buf = epd_app_alloc(bytes, EPD_APP_PSRAM);
    if (!buf) return false;
    memset(buf, 0xFF, bytes);

    /* Bloom editorial double hairline frame */
    poster_stroke_rect(buf, pw, ph, 40, 56, pw - 80, ph - 112, 2, 0x10);
    poster_stroke_rect(buf, pw, ph, 52, 68, pw - 104, ph - 136, 1, 0x78);

    /* Top eyebrow & hairline rule */
    const lv_font_t *cap_f = ui_font_caption();
    const lv_font_t *head_f = ui_font_settings_title();
    const lv_font_t *body_f = ui_font_body();
    const lv_font_t *small_f = ui_font_small();
    if (eyebrow && eyebrow[0])
    {
        poster_draw_wrapped(buf, pw, ph, 112, pw - 160, 1, 0, cap_f, eyebrow, 0x48);
        poster_fill_rect(buf, pw, ph, 96, 168, pw - 192, 1, 0x90);
    }

    /* Main editorial headline (multi-line centered in upper-middle golden zone) */
    int y = poster_draw_wrapped(buf, pw, ph, 360, pw - 168, 4, 22, head_f, headline, 0x00);

    /* Centered ornamental ink rule + diamond accent */
    int rule_y = y + 36;
    if (rule_y < ph - 260)
    {
        poster_fill_rect(buf, pw, ph, (pw - 112) / 2, rule_y, 112, 2, 0x20);
        for (int dy = -5; dy <= 5; ++dy)
        {
            int span = 5 - (dy < 0 ? -dy : dy);
            poster_fill_rect(buf, pw, ph, pw / 2 - span, rule_y + dy, span * 2 + 1, 1, 0x10);
        }
        y = rule_y + 48;
    }

    /* Subtitle / body excerpt */
    if (body && body[0] && y < ph - 220)
        poster_draw_wrapped(buf, pw, ph, y, pw - 180, 4, 14, body_f, body, 0x38);

    /* Bottom rule & footer metadata/progress */
    if (footer && footer[0])
    {
        poster_fill_rect(buf, pw, ph, 96, ph - 172, pw - 192, 1, 0x90);
        poster_draw_wrapped(buf, pw, ph, ph - 134, pw - 160, 1, 0, small_f, footer, 0x28);
    }

    bool ok = wallpaper_publish_app_cover_l8(app_id, buf, (uint16_t)pw, (uint16_t)ph) == RT_EOK;
    epd_app_free(buf);
    return ok;
}
RTM_EXPORT(epd_app_publish_cover_poster);

bool epd_app_clear_cover(const char *app_id)
{
    return wallpaper_clear_app_cover(app_id) == RT_EOK;
}
RTM_EXPORT(epd_app_clear_cover);

bool epd_app_set_lock_wallpaper(const char *path)
{
    if (!path || !path[0]) return false;
    return wallpaper_import(path) == RT_EOK;
}
RTM_EXPORT(epd_app_set_lock_wallpaper);

bool epd_app_refresh_done(void) { return lv_refreshing_done(); }
bool epd_app_refresh_can_prepare(void) { return epd_refresh_can_prepare(); }
void epd_app_defer_first_frame(lv_obj_t *screen, bool defer)
{ epd_refresh_defer_first_frame(screen, defer); }
size_t epd_app_ui_available(void)
{
#ifdef RT_USING_MEMHEAP
    struct rt_memheap *heap = (struct rt_memheap *)rt_object_find("lv_psram", RT_Object_Class_MemHeap);
    if (!heap || rt_sem_take(&heap->lock, RT_WAITING_FOREVER) != RT_EOK) return 0;
    size_t available = heap->available_size;
    rt_sem_release(&heap->lock);
    return available;
#else
    return 0;
#endif
}
uint32_t epd_app_refresh_submission(void) { return epd_refresh_submission(); }
void epd_app_clean_draw_buffer(lv_draw_buf_t *buffer)
{
#if defined(PSRAM_CACHE_WB)
    if (buffer) mpu_dcache_clean(buffer->data, buffer->data_size);
#else
    (void)buffer;
#endif
}
lv_obj_t *epd_app_button(lv_obj_t *parent, int x, int y, int width, int height,
                         const char *text, lv_event_cb_t callback, void *data)
{
    if (!epd_app_parent_allowed(parent)) return NULL;
    lv_obj_t *button = panel_create(parent, x, y, width, height);
    if (!button) return NULL;
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    /* Avoid LV_STATE_PRESSED repaints on EPD: press+release would queue two
     * full GL16_FAST scans (~800ms) before the CLICKED action even renders. */
    lv_obj_set_style_border_color(button, lv_color_black(), LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_color(button, lv_color_black(), LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(button, 3, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_pad(button, -4, LV_STATE_FOCUS_KEY);
    if (callback) app_lv_proxy_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, data);
    epd_input_add_object(button);
    if (text)
    {
        int32_t lw = width > 16 ? width - 16 : width;
        lv_obj_t *label = centered_label(button, text, 0, 0, lw, ui_font_body());
        lv_obj_set_height(label, LV_SIZE_CONTENT);
        lv_obj_center(label);
    }
    return button;
}
RTM_EXPORT(epd_app_font_role);
RTM_EXPORT(epd_app_object_init);
RTM_EXPORT(epd_app_label);
RTM_EXPORT(epd_app_centered_label);
RTM_EXPORT(epd_app_panel);
RTM_EXPORT(epd_app_icon);
RTM_EXPORT(epd_app_text);
RTM_EXPORT(epd_app_status_text);
RTM_EXPORT(epd_app_status_begin);
RTM_EXPORT(epd_app_status_end);
RTM_EXPORT(epd_app_button);
RTM_EXPORT(epd_app_header);
RTM_EXPORT(epd_app_header_refresh);
RTM_EXPORT(epd_app_refresh_done);
RTM_EXPORT(epd_app_refresh_can_prepare);
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
RTM_EXPORT(epd_reader_timing_wait_page);
#endif
RTM_EXPORT(epd_app_defer_first_frame);
RTM_EXPORT(epd_app_ui_available);
RTM_EXPORT(epd_app_refresh_submission);
RTM_EXPORT(epd_app_clean_draw_buffer);
RTM_EXPORT(intent_get_string);

void epd_app_back_button_layout(lv_obj_t *button, int32_t x, int32_t center_y)
{
    int32_t size = epd_ui_touch(60);
    lv_obj_set_pos(button, x, center_y - size / 2);
    lv_obj_set_size(button, size, size);
    lv_obj_set_ext_click_area(button, epd_ui_px(18));
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *icon = lv_obj_get_child(button, 0);
    lv_image_set_src(icon, &ui_icon_nav_back);
    lv_obj_set_size(icon, epd_ui_px(60), epd_ui_px(60));
    lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_center(icon);
}
RTM_EXPORT(epd_app_back_button_layout);

lv_obj_t *epd_app_back_button_cb(lv_obj_t *screen, lv_event_cb_t callback, void *data)
{
    if (!epd_app_parent_allowed(screen)) return NULL;
    lv_obj_t *button = lv_obj_create(screen);
    if (!button) return NULL;
    lv_obj_remove_style_all(button);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    if (callback == back_clicked)
        lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, data);
    else if (callback)
        app_lv_proxy_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, data);
    lv_obj_set_style_outline_color(button, lv_color_black(), LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(button, 3, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_pad(button, -4, LV_STATE_FOCUS_KEY);
    epd_input_add_object(button);
    epd_app_input_back(screen, button);
    lv_obj_t *icon = lv_image_create(button);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    epd_app_back_button_layout(button, epd_ui_px(24),
        epd_ui_px(81) + ui_font_title()->line_height / 2);
    return button;
}
RTM_EXPORT(epd_app_back_button_cb);
lv_obj_t *epd_app_back_button(lv_obj_t *screen)
{
    return epd_app_back_button_cb(screen, back_clicked, NULL);
}
RTM_EXPORT(epd_app_back_button);

/* The SDK already exports app run/exit, root registration and create_page_ext. */
RTM_EXPORT(gui_app_goback);
RTM_EXPORT(gui_app_goback_to_page);
RTM_EXPORT(gui_app_this_page_memory);
RTM_EXPORT(gui_app_this_page_userdata);
RTM_EXPORT(gui_app_create_page_for_app_ext);
RTM_EXPORT(gui_app_close_anim);
/* lv_screen_active, lv_obj_create, lv_obj_add_event_cb, lv_event_get_user_data,
 * lv_timer_create/delete/get_user_data, lv_group_create/delete, and
 * lv_display_add/remove_event_cb_with_user_data are exported via app_lv_proxy.c. */
RTM_EXPORT(lv_color_white);
RTM_EXPORT(lv_color_black);
RTM_EXPORT(lv_image_create);
RTM_EXPORT(lv_image_set_src);
RTM_EXPORT(lv_image_get_src);
RTM_EXPORT(lv_image_set_inner_align);
RTM_EXPORT(lv_image_cache_drop);
RTM_EXPORT(lv_image_header_cache_drop);
RTM_EXPORT(lv_label_create);
RTM_EXPORT(lv_label_class);
RTM_EXPORT(lv_label_get_text);
RTM_EXPORT(lv_label_set_text);
RTM_EXPORT(lv_label_set_text_static);
RTM_EXPORT(lv_label_set_text_fmt);
RTM_EXPORT(lv_style_get_prop);
#if LV_USE_SPAN
RTM_EXPORT(lv_spangroup_create);
RTM_EXPORT(lv_spangroup_add_span);
RTM_EXPORT(lv_spangroup_refresh);
RTM_EXPORT(lv_spangroup_get_span_by_point);
RTM_EXPORT(lv_span_set_text);
RTM_EXPORT(lv_span_get_text);
RTM_EXPORT(lv_span_get_style);
RTM_EXPORT(lv_style_set_text_font);
RTM_EXPORT(lv_style_set_text_color);
RTM_EXPORT(lv_style_set_text_decor);
#endif
RTM_EXPORT(lv_obj_set_pos);
RTM_EXPORT(lv_obj_set_size);
RTM_EXPORT(lv_obj_set_ext_click_area);
RTM_EXPORT(lv_pct);
RTM_EXPORT(lv_obj_remove_style_all);
RTM_EXPORT(lv_obj_add_flag);
RTM_EXPORT(lv_obj_remove_flag);
RTM_EXPORT(lv_obj_set_style_text_font);
RTM_EXPORT(lv_obj_set_style_text_color);
RTM_EXPORT(lv_obj_set_style_image_recolor);
RTM_EXPORT(lv_obj_set_style_image_recolor_opa);
RTM_EXPORT(lv_obj_set_style_bg_color);
RTM_EXPORT(lv_obj_set_style_bg_opa);
RTM_EXPORT(lv_obj_set_style_border_width);
RTM_EXPORT(lv_obj_set_style_outline_width);
RTM_EXPORT(lv_obj_set_style_border_color);
RTM_EXPORT(lv_obj_set_style_border_opa);
RTM_EXPORT(lv_obj_align);
RTM_EXPORT(lv_obj_center);
RTM_EXPORT(lv_obj_delete);
RTM_EXPORT(lv_obj_clean);
RTM_EXPORT(lv_timer_pause);
RTM_EXPORT(lv_timer_resume);
RTM_EXPORT(lv_timer_reset);
RTM_EXPORT(lv_timer_set_period);
RTM_EXPORT(lv_canvas_get_draw_buf);
RTM_EXPORT(lv_color_hex);
RTM_EXPORT(lv_event_get_target_obj);
RTM_EXPORT(lv_group_add_obj);
RTM_EXPORT(lv_group_focus_obj);
RTM_EXPORT(lv_group_get_focused);
RTM_EXPORT(lv_group_remove_all_objs);
RTM_EXPORT(lv_obj_get_screen);
RTM_EXPORT(lv_obj_set_flex_align);
RTM_EXPORT(lv_obj_set_flex_flow);
RTM_EXPORT(lv_obj_set_style_pad_bottom);
RTM_EXPORT(lv_obj_set_style_pad_left);
RTM_EXPORT(lv_obj_set_style_pad_right);
RTM_EXPORT(lv_obj_set_style_pad_row);
RTM_EXPORT(lv_obj_set_style_pad_column);
RTM_EXPORT(lv_obj_set_style_pad_top);
RTM_EXPORT(lv_obj_set_style_radius);
RTM_EXPORT(lv_obj_set_style_clip_corner);
RTM_EXPORT(lv_obj_set_style_text_align);
RTM_EXPORT(lv_qrcode_create);
RTM_EXPORT(lv_qrcode_set_dark_color);
RTM_EXPORT(lv_qrcode_set_light_color);
RTM_EXPORT(lv_qrcode_set_quiet_zone);
RTM_EXPORT(lv_qrcode_set_size);
RTM_EXPORT(lv_qrcode_update);
RTM_EXPORT(lv_refr_now);
RTM_EXPORT(lv_tick_elaps);
RTM_EXPORT(lv_tick_get);
RTM_EXPORT(lv_display_trigger_activity);
RTM_EXPORT(lv_display_get_default);

void epd_app_status(epd_app_status_t *out)
{
    out->battery_percent = ui_battery_percent(status.battery_percent);
    rt_strncpy(out->clock, status.clock_text[0] ? status.clock_text : "--:--", sizeof(out->clock) - 1);
    out->clock[sizeof(out->clock) - 1] = 0;
}
void epd_app_set_recent_reading(const char *title, int percent)
{
    ui_app_set_recent_reading(title, percent);
}
void epd_app_request_full_refresh(void) { epd_refresh_request_full(); }
void epd_app_request_clean_full_refresh(void) { epd_refresh_request_clean_full(); }
bool epd_app_open_text_settings(void) { return ui_navigation_open(UI_PAGE_TEXT_SETTINGS); }
bool epd_app_open_font_install(void) { return reading_fonts_open_install(); }
bool epd_app_open_reading_fonts(void) { return reading_fonts_open_manage(); }
RTM_EXPORT(epd_app_open_font_install);
RTM_EXPORT(epd_app_open_reading_fonts);
RTM_EXPORT(ui_settings_set);
RTM_EXPORT(reading_font_list);
RTM_EXPORT(reading_font_select);
RTM_EXPORT(reading_font_job_status);
RTM_EXPORT(frontlight_get);
RTM_EXPORT(frontlight_preview);
RTM_EXPORT(frontlight_commit);
RTM_EXPORT(frontlight_set_mode);
bool epd_app_reading_font_begin(void) { return reading_font_begin(); }
uint32_t epd_app_reading_font_id(void) { return reading_font_selected(); }
uint32_t epd_app_reading_font_revision(void) { return reading_font_revision(); }
RTM_EXPORT(epd_app_reading_font_begin);
RTM_EXPORT(epd_app_reading_font_id);
RTM_EXPORT(epd_app_reading_font_revision);
lv_font_t *epd_app_font_create(unsigned family, unsigned size, unsigned weight,
                               uint32_t *identity, lv_font_t **fallback)
{
    if (family) { if (identity) *identity = 0; if (fallback) *fallback = NULL; return NULL; }
    return ui_font_reader_create(family, size, weight, identity, fallback);
}
lv_font_t *epd_app_reading_font_create(unsigned family, unsigned size, unsigned weight,
                                       uint32_t *identity, lv_font_t **fallback)
{ return ui_font_reading_create(family, size, weight, identity, fallback); }
RTM_EXPORT(epd_app_reading_font_create);
bool epd_app_reading_font_can_create(unsigned count)
{ return ui_reader_font_remote_can_create(count); }
RTM_EXPORT(epd_app_reading_font_can_create);
void epd_app_font_destroy(lv_font_t *font) { ui_font_reader_destroy(font); }
bool epd_app_font_prepare(const lv_font_t *font, uint32_t letter, bool adjacent)
{
    if (ui_reader_font_remote_owns(font)) return ui_reader_font_remote_ready(font, letter, 0, true) >= 0;
    return ui_reader_font_prepare(font, letter, adjacent);
}
RTM_EXPORT(epd_app_font_prepare);
int epd_app_font_status(const lv_font_t *font) { return ui_reader_font_remote_status(font); }
void epd_app_font_retry_memory(const lv_font_t *font) { ui_reader_font_remote_retry_memory(font); }
RTM_EXPORT(epd_app_font_retry_memory);
int epd_app_font_metrics(const lv_font_t *font, epd_app_font_metrics_t *out)
{ return ui_reader_font_remote_metrics(font, out); }
int epd_app_font_glyph_acquire(const lv_font_t *font, uint32_t letter, uint32_t next,
                              bool pixels, epd_app_font_glyph_t *out)
{ return ui_reader_font_remote_acquire(font, letter, next, pixels, out); }
void epd_app_font_glyph_release(epd_app_font_glyph_t *glyph) { ui_reader_font_remote_release(glyph); }
int epd_app_font_glyph_ready(const lv_font_t *font, uint32_t letter, uint32_t next, bool pixels)
{ return ui_reader_font_remote_ready(font, letter, next, pixels); }
int epd_app_font_prepare_text(const lv_font_t *font, const char *text, size_t length, bool pixels)
{ return ui_reader_font_remote_prepare(font, text, length, pixels); }
int epd_app_font_prepare_text_preview(const lv_font_t *font, const char *text, size_t length)
{ return ui_reader_font_remote_prepare_preview(font, text, length); }
lv_font_t *epd_app_font_oblique(const lv_font_t *font) { return ui_reader_font_remote_oblique(font); }
bool epd_app_font_ref(const lv_font_t *font) { return ui_reader_font_remote_ref(font); }
void epd_app_font_cancel(const lv_font_t *font) { ui_reader_font_remote_cancel(font); }
int epd_app_font_set_purpose(const lv_font_t *font, unsigned purpose)
{ return ui_reader_font_remote_purpose(font, purpose); }
epd_app_font_page_t epd_app_font_page_create(void) { return ui_reader_font_remote_page_create(); }
int epd_app_font_page_pin(epd_app_font_page_t page, const lv_font_t *font,
                         uint32_t letter, uint32_t next, bool pixels)
{ return ui_reader_font_remote_page_pin(page, font, letter, next, pixels); }
void epd_app_font_page_release(epd_app_font_page_t page) { ui_reader_font_remote_page_release(page); }
size_t epd_app_font_reclaim_pixels(size_t min_available)
{ return ui_reader_font_remote_reclaim_pixels(min_available); }
RTM_EXPORT(epd_app_font_status);
RTM_EXPORT(epd_app_font_metrics);
RTM_EXPORT(epd_app_font_glyph_acquire);
RTM_EXPORT(epd_app_font_glyph_release);
RTM_EXPORT(epd_app_font_glyph_ready);
RTM_EXPORT(epd_app_font_prepare_text);
RTM_EXPORT(epd_app_font_prepare_text_preview);
RTM_EXPORT(epd_app_font_oblique);
RTM_EXPORT(epd_app_font_ref);
RTM_EXPORT(epd_app_font_cancel);
RTM_EXPORT(epd_app_font_set_purpose);
RTM_EXPORT(epd_app_font_page_create);
RTM_EXPORT(epd_app_font_page_pin);
RTM_EXPORT(epd_app_font_page_release);
RTM_EXPORT(epd_app_font_reclaim_pixels);
void epd_app_font_cache_stats(epd_app_font_cache_stats_t *out)
{ ui_reader_font_cache_stats(out); ui_reader_font_remote_draw_stats(out); }
RTM_EXPORT(epd_app_font_cache_stats);
void epd_app_font_remote_stats(epd_app_font_remote_stats_t *out) { ui_reader_font_remote_stats(out); }
RTM_EXPORT(epd_app_font_remote_stats);
const lv_draw_buf_t *epd_app_font_derived_acquire(const lv_font_t *font, uint32_t glyph,
                                                uint32_t style, lv_cache_entry_t **entry)
{ return ui_reader_font_derived_acquire(font, glyph, style, entry); }
const lv_draw_buf_t *epd_app_font_derived_store(const lv_font_t *font, uint32_t glyph,
                                              uint32_t style, const lv_draw_buf_t *bitmap,
                                              lv_cache_entry_t **entry)
{ return ui_reader_font_derived_store(font, glyph, style, bitmap, entry); }
void epd_app_font_derived_release(lv_cache_entry_t *entry)
{ ui_reader_font_derived_release(entry); }
void epd_app_font_derived_drop(const lv_font_t *font)
{ ui_reader_font_derived_drop(font); }
RTM_EXPORT(epd_app_font_derived_acquire);
RTM_EXPORT(epd_app_font_derived_store);
RTM_EXPORT(epd_app_font_derived_release);
RTM_EXPORT(epd_app_font_derived_drop);
RTM_EXPORT(lv_draw_wait_for_finish);
RTM_EXPORT(rt_work_init);
RTM_EXPORT(rt_workqueue_sysq);
RTM_EXPORT(rt_workqueue_submit_work);
RTM_EXPORT(rt_workqueue_cancel_work);
RTM_EXPORT(rt_workqueue_cancel_work_sync);
RTM_EXPORT(epd_app_status);
RTM_EXPORT(epd_app_set_recent_reading);
RTM_EXPORT(epd_app_request_full_refresh);
RTM_EXPORT(epd_app_request_clean_full_refresh);
RTM_EXPORT(epd_app_open_text_settings);
RTM_EXPORT(epd_app_font_create);
RTM_EXPORT(epd_app_font_destroy);
RTM_EXPORT(ui_settings_enabled);
RTM_EXPORT(ui_settings_cycle);
RTM_EXPORT(ui_settings_value);
RTM_EXPORT(ui_settings_index);
RTM_EXPORT(ui_icon_bookshelf);
RTM_EXPORT(gui_app_exec_now);
RTM_EXPORT(gui_app_is_page_present);
RTM_EXPORT(lv_color_eq);
RTM_EXPORT(lv_event_get_indev);
RTM_EXPORT(lv_indev_get_point);
RTM_EXPORT(lv_label_set_long_mode);
#if LV_USE_LOG
RTM_EXPORT(lv_log_add);
#endif
RTM_EXPORT(lv_malloc);
RTM_EXPORT(lv_malloc_zeroed);
RTM_EXPORT(lv_realloc);
RTM_EXPORT(lv_free);
RTM_EXPORT(lv_obj_add_state);
RTM_EXPORT(lv_obj_remove_state);
RTM_EXPORT(lv_obj_get_child);
RTM_EXPORT(lv_obj_get_child_count);
RTM_EXPORT(lv_obj_get_parent);
RTM_EXPORT(lv_obj_move_to_index);
RTM_EXPORT(lv_obj_check_type);
RTM_EXPORT(lv_obj_update_layout);
RTM_EXPORT(lv_obj_get_style_prop);
RTM_EXPORT(lv_obj_get_local_style_prop);
RTM_EXPORT(lv_obj_get_width);
RTM_EXPORT(lv_obj_get_height);
RTM_EXPORT(lv_obj_has_flag);
RTM_EXPORT(lv_obj_has_state);
RTM_EXPORT(lv_obj_set_height);
RTM_EXPORT(lv_obj_set_width);
RTM_EXPORT(lv_obj_set_x);
RTM_EXPORT(lv_obj_set_y);
RTM_EXPORT(lv_obj_set_style_text_letter_space);
RTM_EXPORT(lv_obj_set_style_text_line_space);
RTM_EXPORT(lv_text_attributes_init);
RTM_EXPORT(lv_text_get_next_line);
RTM_EXPORT(lv_font_get_glyph_dsc);
RTM_EXPORT(lv_font_get_line_height);
RTM_EXPORT(lv_font_get_glyph_bitmap);
RTM_EXPORT(lv_font_glyph_release_draw_data);
RTM_EXPORT(lv_obj_set_style_text_decor);
RTM_EXPORT(app_service_start);
RTM_EXPORT(app_service_stop);
RTM_EXPORT(app_service_running);
RTM_EXPORT(lv_event_get_code);
RTM_EXPORT(lv_event_get_param);
RTM_EXPORT(lv_keyboard_create);
RTM_EXPORT(lv_keyboard_set_mode);
RTM_EXPORT(lv_keyboard_set_popovers);
RTM_EXPORT(lv_keyboard_set_textarea);
RTM_EXPORT(lv_keyboard_get_textarea);
RTM_EXPORT(lv_keyboard_get_map_array);
RTM_EXPORT(lv_keyboard_get_mode);
RTM_EXPORT(lv_buttonmatrix_get_selected_button);
RTM_EXPORT(lv_buttonmatrix_get_button_text);
RTM_EXPORT(lv_buttonmatrix_set_button_ctrl);
RTM_EXPORT(lv_buttonmatrix_clear_button_ctrl);
RTM_EXPORT(lv_textarea_create);
RTM_EXPORT(lv_textarea_get_text);
RTM_EXPORT(lv_textarea_get_one_line);
RTM_EXPORT(lv_textarea_set_text);
RTM_EXPORT(lv_textarea_set_accepted_chars);
RTM_EXPORT(lv_textarea_set_max_length);
RTM_EXPORT(lv_textarea_set_one_line);
RTM_EXPORT(lv_textarea_set_placeholder_text);
RTM_EXPORT(lv_textarea_get_placeholder_text);
RTM_EXPORT(lv_textarea_set_insert_replace);
RTM_EXPORT(lv_textarea_set_cursor_pos);
RTM_EXPORT(lv_textarea_get_cursor_pos);
RTM_EXPORT(lv_obj_get_y);
RTM_EXPORT(lv_obj_get_scroll_y);
RTM_EXPORT(lv_obj_get_scroll_bottom);
RTM_EXPORT(lv_obj_scroll_to_y);
RTM_EXPORT(lv_obj_scroll_to_view);
RTM_EXPORT(lv_obj_set_scroll_dir);
RTM_EXPORT(lv_obj_set_scrollbar_mode);
RTM_EXPORT(lv_obj_set_flex_grow);
RTM_EXPORT(lv_obj_align_to);
RTM_EXPORT(lv_indev_active);
RTM_EXPORT(lv_indev_wait_release);
RTM_EXPORT(lv_event_stop_processing);
RTM_EXPORT(lv_event_stop_bubbling);
RTM_EXPORT(lv_draw_triangle_dsc_init);
RTM_EXPORT(lv_draw_triangle);
RTM_EXPORT(lv_text_get_size);
RTM_EXPORT(lv_obj_set_style_anim_duration);
RTM_EXPORT(lv_obj_set_style_shadow_width);
RTM_EXPORT(lv_obj_set_style_border_side);
RTM_EXPORT(lv_slider_create);
RTM_EXPORT(lv_slider_get_value);
RTM_EXPORT(lv_slider_set_range);
RTM_EXPORT(lv_slider_set_value);
