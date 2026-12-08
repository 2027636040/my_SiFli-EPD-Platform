#include "platform/epd_locale.h"
#include "platform/epd_app_font.h"
#include "books_ui.h"
#include "books_prefs.h"
#include "reader_controls.h"
#include "src/widgets/image/lv_image_private.h"
#include "reader_ai.h"
#include "../common/reader/reader.h"
#include "reader_gesture.h"
#include "storage.h"
#include "document/document_view.h"
#include "cover_cache.h"
#include "../common/reader/reader_geometry.h"
#include "../common/reader/reader_ui_layout.h"
#include "../common/reader/reader_view_touch_ui.h"


#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
static struct {
    uint32_t start, last, max_gap;
    unsigned state, polls, changes;
    bool active;
} reader_ui_timing;

static void reader_ui_timing_poll(bool foreground, bool idle, bool prepare)
{
    if (!reader_ui_timing.active) return;
    uint32_t now = lv_tick_get(), gap = now - reader_ui_timing.last;
    unsigned state = (foreground ? 1u : 0u) | (idle ? 2u : 0u) | (prepare ? 4u : 0u);
    bool done = ui_reader_view()->ready || ui_reader_view()->error[0] ||
                now - reader_ui_timing.start >= 5000u;
    reader_ui_timing.last = now;
    ++reader_ui_timing.polls;
    if (gap > reader_ui_timing.max_gap) reader_ui_timing.max_gap = gap;
    if (done || (state != reader_ui_timing.state && reader_ui_timing.changes < 24u)) {
        ++reader_ui_timing.changes;
        rt_kprintf("b45_ui tick=%lu event=%s fg=%u lcd_busy=%u prepare=%u gap=%lu max_gap=%lu polls=%u\n",
                   (unsigned long)rt_tick_get(), done ? "end" : "gate", (unsigned)foreground,
                   (unsigned)!idle, (unsigned)prepare, (unsigned long)gap,
                   (unsigned long)reader_ui_timing.max_gap, reader_ui_timing.polls);
    }
    reader_ui_timing.state = state;
    if (done) reader_ui_timing.active = false;
}
#endif

/* Capture the view revision only when a successful bind creates a body root. */
static struct { lv_obj_t *root; uint32_t revision; int line_space; } diagnostic_bound;
static void diagnostic_bound_deleted(lv_event_t *event)
{
    if (lv_event_get_target_obj(event) == diagnostic_bound.root)
        memset(&diagnostic_bound, 0, sizeof(diagnostic_bound));
}
static bool reader_bind_body(void)
{
    if (!ui_reader_bind(current->reader_body)) return false;
    lv_obj_t *root = lv_obj_get_child(current->reader_body, 0);
    if (root && root != diagnostic_bound.root) {
        bool full = epd_reader_full_picture();
        bool negative = ui_settings_index(UI_SETTING_READER_APPEARANCE) & UI_READER_NEGATIVE;
        lv_color_t ink = negative ? lv_color_white() : lv_color_black();
        lv_color_t muted = negative ? lv_color_hex(0xCCCCCC) : lv_color_hex(0x555555);
        lv_color_t paper = negative ? lv_color_black() : lv_color_white();
        if (!lv_color_eq(lv_obj_get_style_bg_color(current->screen, 0), paper)) {
            lv_obj_set_style_bg_color(current->screen, paper, 0);
            epd_app_request_full_refresh();
        }
        lv_obj_t *track = lv_obj_get_parent(current->reader_progress);
        lv_obj_t *labels[] = {current->reader_title, current->reader_chapter,
            current->reader_footer, current->reader_battery, current->reader_clock};
        for (unsigned i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i) {
            if (!lv_color_eq(lv_obj_get_style_text_color(labels[i], 0), muted))
                lv_obj_set_style_text_color(labels[i], muted, 0);
        }
        lv_obj_set_style_bg_color(track, negative ? lv_color_hex(0x444444) : lv_color_hex(0xCCCCCC), 0);
        lv_obj_set_style_bg_color(current->reader_progress, ink, 0);
        (void)full;
        reader_apply_chrome_mode();
        lv_obj_add_event_cb(root, diagnostic_bound_deleted, LV_EVENT_DELETE, NULL);
        diagnostic_bound.revision = ui_reader_view()->revision;
        diagnostic_bound.line_space = ui_reader_view()->line_space;
    }
    diagnostic_bound.root = root;
    return true;
}
static void diagnostic_text(const char *text)
{
    rt_kprintf("\"");
    for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; ++p) {
        if (*p == '"' || *p == '\\') rt_kprintf("\\%c", *p);
        else if (*p < 32 || *p == 127) rt_kprintf("\\u%04x", (unsigned)*p);
        else rt_kprintf("%c", *p);
    }
    rt_kprintf("\"");
}
/* UI-thread, explicit query only; reads widgets without refreshing or scanning. */
void books_page_diagnostic(void)
{
    if (!current) { rt_kprintf("books binding: inactive\n"); return; }
    if (current->id == UI_PAGE_READER) {
        bool bound = diagnostic_bound.root && current->reader_body &&
            lv_obj_get_parent(diagnostic_bound.root) == current->reader_body;
        rt_kprintf("reader binding: bound=%u bound_revision=%u view_revision=%u\n",
            bound, bound ? (unsigned)diagnostic_bound.revision : 0,
            (unsigned)ui_reader_view()->revision);
        rt_kprintf("reader viewport: width=%d height=%d landscape=%u rotating=%u\n",
            (int)lv_obj_get_width(current->screen), (int)lv_obj_get_height(current->screen),
            current->reader_landscape, current->reader_rotating);
        rt_kprintf("reader render: render_revision=%u bound_line_space=%d reflow=%u\n",
            (unsigned)current->reader_revision,
            bound ? diagnostic_bound.line_space : 0, current->reader_reflow_pending);
        rt_kprintf("reader settings: font_id=%u size_index=%u line_index=%u size=",
            ui_settings_index(UI_SETTING_FONT), ui_settings_index(UI_SETTING_FONT_SIZE),
            ui_settings_index(UI_SETTING_LINE_SPACING));
        diagnostic_text(ui_settings_value(UI_SETTING_FONT_SIZE));
        rt_kprintf(" line="); diagnostic_text(ui_settings_value(UI_SETTING_LINE_SPACING));
        rt_kprintf(" appearance=%u fullscreen=%u notes=%u\n", ui_settings_index(UI_SETTING_READER_APPEARANCE),
                   epd_reader_full_picture(), epd_reader_note_count());
        const lv_image_dsc_t *image = epd_reader_bound_image(current->reader_body);
        document_anchor_t source;
        if (image && image->header.cf == LV_COLOR_FORMAT_L8 && epd_reader_position(&source)) {
            uint32_t gray = 0, hash = 2166136261u;
            int first_ink = image->header.w, last_ink = -1;
            uint8_t paper = ui_settings_index(UI_SETTING_READER_APPEARANCE) & UI_READER_NEGATIVE ? 0 : 255;
            for (unsigned y = 0; y < image->header.h; ++y) {
                const uint8_t *row = image->data + y * image->header.stride;
                for (unsigned x = 0; x < image->header.w; ++x) {
                    if (row[x] != paper) {
                        if ((int)x < first_ink) first_ink = (int)x;
                        if ((int)x > last_ink) last_ink = (int)x;
                    }
                    gray += row[x] != 0 && row[x] != 255;
                    hash = (hash ^ row[x]) * 16777619u;
                }
            }
            rt_kprintf("reader bound_pixels: source=%u:%u:%u:%u size=%ux%u gray=%u fnv=%08x\n",
                (unsigned)source.unit, (unsigned)source.chapter, (unsigned)source.offset, (unsigned)source.skip_utf8,
                (unsigned)image->header.w, (unsigned)image->header.h, (unsigned)gray, (unsigned)hash);
            lv_area_t body, screen;
            lv_obj_get_coords(current->reader_body, &body);
            lv_obj_get_coords(current->screen, &screen);
            rt_kprintf("reader bounds: left=%d right=%d margin_index=%u ink_x=%d..%d\n",
                (int)(body.x1 - screen.x1), (int)(screen.x2 - body.x2), ui_settings_index(UI_SETTING_MARGIN),
                last_ink < 0 ? -1 : first_ink, last_ink);
        }
        return;
    }
    if (current->id != UI_PAGE_BOOKSHELF) return;
    rt_kprintf("bookshelf binding: foreground=%u first=%u display_idle=%u\n",
        current->foreground, current->bookshelf_first, lv_refreshing_done());
    books_cover_cache_diagnostic();
    if (!current->foreground) return;
    unsigned psize = bookshelf_page_size();
    for (unsigned slot = 0; slot < psize; ++slot) {
        if (!current->books[slot].card || lv_obj_has_flag(current->books[slot].card, LV_OBJ_FLAG_HIDDEN)) continue;
        unsigned index = ui_bookshelf_visual_index(current->bookshelf_first + slot);
        const ui_bookshelf_book_t *book = ui_bookshelf_book(index);
        const char *title = current->books[slot].title ? lv_label_get_text(current->books[slot].title) : "";
        /* This field is a known lv_image widget. Avoid a new platform export.
         * Only compare its source pointer; never dereference an unmatched source. */
        const lv_image_t *image = (const lv_image_t *)current->books[slot].cover_image;
        bool match = image && book && image->src == &book->cover.image;
        rt_kprintf("bookshelf card: slot=%u index=%u model=%u metadata_checked=%u title_match=%u\n",
            slot, index, book != NULL, book && book->metadata_checked,
            book && !strcmp(title, book->file.name));
        rt_kprintf("bookshelf cover: slot=%u visible=%u match=%u w=%d h=%d bytes=%u checksum=unavailable\n",
            slot,
            image && !lv_obj_has_flag(current->books[slot].cover_image, LV_OBJ_FLAG_HIDDEN), match,
            image && image->src ? (int)image->w : 0, image && image->src ? (int)image->h : 0,
            match && book->cover.image.data ? (unsigned)book->cover.image.data_size : 0);
        rt_kprintf("bookshelf title: slot=%u title=", slot);
        diagnostic_text(title); rt_kprintf("\n");
    }
}

static lv_obj_t *book_progress_create(lv_obj_t *parent, int x, int y, int width);
static void bookshelf_page_button_update(lv_obj_t *button, bool visible, bool enabled);
static void bookshelf_layout(void);
static void bookshelf_sheet_close(void);
static void bookshelf_sheet_open(unsigned book_index);
static bool bookshelf_update(bool reset_focus);
static void bookshelf_create(lv_obj_t *screen);

unsigned bookshelf_page_size(void)
{
    return books_prefs_get()->shelf_view == BOOKS_VIEW_GRID ? 9u : 4u;
}

static const char *books_sort_label(uint8_t sort)
{
    if (sort == BOOKS_SORT_NAME) return epd_get_str(books_sort_name);
    if (sort == BOOKS_SORT_SIZE) return epd_get_str(books_sort_size);
    if (sort == BOOKS_SORT_UNREAD) return epd_get_str(books_sort_unread);
    return epd_get_str(books_sort_recent);
}

/* Crisp geometric vector icons (ZERO EMOJI) */
static void books_draw_view_toggle(lv_event_t *event)
{
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &a);
    lv_layer_t *layer = lv_event_get_layer(event);
    int32_t cx = (a.x1 + a.x2) / 2;
    int32_t cy = (a.y1 + a.y2) / 2;
    bool is_grid = books_prefs_get()->shelf_view == BOOKS_VIEW_GRID;
    if (is_grid)
    {
        /* Show 3-line list icon (click to switch to List) */
        lv_draw_line_dsc_t l;
        lv_draw_line_dsc_init(&l);
        l.color = lv_color_black();
        l.width = 2;
        l.round_start = 1;
        l.round_end = 1;
        int32_t hw = epd_ui_px(11), dy = epd_ui_px(7);
        for (int r = -1; r <= 1; ++r)
        {
            l.p1 = (lv_point_precise_t){cx - hw, cy + r * dy};
            l.p2 = (lv_point_precise_t){cx + hw, cy + r * dy};
            lv_draw_line(layer, &l);
        }
    }
    else
    {
        /* Show 2x2 / 3x3 grid icon (click to switch to Cover Wall) */
        lv_draw_rect_dsc_t r;
        lv_draw_rect_dsc_init(&r);
        r.bg_color = lv_color_black();
        r.bg_opa = LV_OPA_COVER;
        r.radius = 2;
        int32_t s = epd_ui_px(6), step = epd_ui_px(9);
        for (int gy = -1; gy <= 1; ++gy)
            for (int gx = -1; gx <= 1; ++gx)
            {
                int32_t x = cx + gx * step - s / 2;
                int32_t y = cy + gy * step - s / 2;
                lv_area_t box = {x, y, x + s - 1, y + s - 1};
                lv_draw_rect(layer, &r, &box);
            }
    }
}

static void books_draw_editorial_cover(lv_event_t *event)
{
    lv_obj_t *cover = lv_event_get_current_target_obj(event);
    lv_obj_t *img = lv_event_get_user_data(event);
    if (img && !lv_obj_has_flag(img, LV_OBJ_FLAG_HIDDEN)) return;
    lv_area_t a;
    lv_obj_get_coords(cover, &a);
    lv_layer_t *layer = lv_event_get_layer(event);
    /* Subtle paper-white editorial spine line + thin inner top/bottom accent */
    int32_t sx = a.x1 + epd_ui_px(14);
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.color = lv_color_hex(0x444444);
    l.width = 1;
    l.p1 = (lv_point_precise_t){sx, a.y1 + epd_ui_px(8)};
    l.p2 = (lv_point_precise_t){sx, a.y2 - epd_ui_px(8)};
    lv_draw_line(layer, &l);

    l.color = lv_color_hex(0x999999);
    l.p1 = (lv_point_precise_t){sx + epd_ui_px(8), a.y2 - epd_ui_px(22)};
    l.p2 = (lv_point_precise_t){a.x2 - epd_ui_px(10), a.y2 - epd_ui_px(22)};
    lv_draw_line(layer, &l);
}

static void books_draw_padlock(lv_event_t *event)
{
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &a);
    lv_layer_t *layer = lv_event_get_layer(event);
    bool negative = ui_settings_index(UI_SETTING_READER_APPEARANCE) & UI_READER_NEGATIVE;
    lv_color_t ink = negative ? lv_color_hex(0xCCCCCC) : lv_color_hex(0x444444);
    int32_t cx = (a.x1 + a.x2) / 2;
    int32_t cy = (a.y1 + a.y2) / 2;
    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.color = ink;
    arc.width = 2;
    arc.center.x = cx;
    arc.center.y = cy - epd_ui_px(2);
    arc.radius = (uint16_t)epd_ui_px(5);
    arc.start_angle = 180;
    arc.end_angle = 360;
    lv_draw_arc(layer, &arc);

    lv_draw_rect_dsc_t body;
    lv_draw_rect_dsc_init(&body);
    body.bg_color = ink;
    body.bg_opa = LV_OPA_COVER;
    body.radius = 2;
    lv_area_t r = {cx - epd_ui_px(6), cy - epd_ui_px(1), cx + epd_ui_px(6), cy + epd_ui_px(8)};
    lv_draw_rect(layer, &body, &r);
}

void reader_apply_chrome_mode(void)
{
    if (!current || current->id != UI_PAGE_READER) return;
    bool full_pic = epd_reader_full_picture();
    uint8_t chrome = books_prefs_get()->chrome_mode;
    bool show_header = !full_pic && chrome == BOOKS_CHROME_FULL;
    bool show_footer = !full_pic && chrome != BOOKS_CHROME_PURE;
    bool touch_locked = !books_reader_touch_enabled();
    object_visible(current->reader_title, show_header);
    object_visible(current->reader_chapter, show_header);
    object_visible(current->reader_battery, show_footer);
    object_visible(current->reader_footer, show_footer);
    object_visible(current->reader_clock, show_footer);
    if (current->reader_progress)
        object_visible(lv_obj_get_parent(current->reader_progress), show_footer);
    if (current->reader_lock_badge)
        object_visible(current->reader_lock_badge, !full_pic && touch_locked);
}
static bool reader_status_render(void);
static bool reader_footer_render(void);
static void reader_render(void);
static void reader_update(void);
static void reader_touch_event(lv_event_t *event);
static void reader_create(lv_obj_t *screen);
static bool reader_option_render(void);
static void reader_panel_close(void);
static void reader_panel_open(void);
static void reader_save_position(void);
static void reader_resume(void);
static void reader_resume_prepare(void);
static void books_locale_refresh(void);
static void reader_controls_layout(void);
static void reader_rotate(void);
static bool reader_viewport_matches(void)
{
    return current->reader_landscape ==
        (lv_obj_get_width(current->screen) > lv_obj_get_height(current->screen));
}

bool reader_session;
static reader_view_touch_t reader_gesture;
static unsigned saved_bookshelf_first;
unsigned bookshelf_saved_first(void)
{
    return saved_bookshelf_first;
}
static bool reader_page_live;
static bool reader_resume_pending;
static bool reader_save_failed_shown;
static uint32_t books_storage_revision;
static unsigned refresh_page;
static uint32_t refresh_started;
static bool refresh_pending, refresh_busy;
static epd_app_font_cache_stats_t refresh_glyphs;

/* Timings start when the UI observes a pending target, not at the input event.
 * step_ms includes reader publication/save work; poll_gap_ms excludes this
 * callback. busy_polls samples the display guard, not physical panel duration. */
static struct
{
    bool active;
    uint32_t started, last, poll_gap_ms, max_gap_ms, step_ms, last_step_ms, max_step_ms, render_ms, max_render_ms;
    unsigned busy_polls;
} submit_trace;

static void reader_submit_poll(bool idle)
{
    if (!submit_trace.active)
    {
        if (!ui_reader_waiting()) return;
        memset(&submit_trace, 0, sizeof(submit_trace));
        submit_trace.active = true;
        submit_trace.started = submit_trace.last = lv_tick_get();
    }
    uint32_t gap = lv_tick_elaps(submit_trace.last);
    submit_trace.poll_gap_ms += gap;
    if (gap > submit_trace.max_gap_ms) submit_trace.max_gap_ms = gap;
    if (!idle) ++submit_trace.busy_polls;
}

void bookshelf_start(lv_obj_t *screen)
{
    current->bookshelf_first = saved_bookshelf_first;
    if (!reader_session && (!ui_bookshelf_storage_ready() || books_storage_revision != storage_revision()))
    {
        ui_bookshelf_refresh();
        books_storage_revision = storage_revision();
    }
    bookshelf_create(screen);
}

void bookshelf_resume(void)
{
    if (!reader_session && books_storage_revision != storage_revision())
    {
        ui_bookshelf_refresh();
        books_storage_revision = storage_revision();
    }
    unsigned psize = bookshelf_page_size();
    if ((!reader_session || !reader_page_live) && current && current->screen &&
        (!ui_bookshelf_storage_ready() ||
         !ui_bookshelf_covers_ready(current->bookshelf_first, psize)))
        epd_app_defer_first_frame(current->screen, true);
    if (reader_session && !reader_page_live && books_service)
        epd_service_ui_request(books_service, 0);
    bookshelf_update(false);
}
void bookshelf_pause(void)
{
    bookshelf_sheet_close();
    epd_app_defer_first_frame(current->screen, false);
    saved_bookshelf_first = current->bookshelf_first;
    ui_bookshelf_metadata_cancel_reads();
}

static lv_display_t *entry_display;
static lv_obj_t *entry_screen;
static void reader_entry_refreshed(lv_event_t *event)
{
    (void)event;
    if (entry_screen && lv_screen_active() == entry_screen && ui_reader_open_pending()) {
        ui_reader_first_frame();
        epd_service_ui_request(books_service, 0);
    }
}
static void reader_entry_unwatch(void)
{
    if (entry_display)
        lv_display_remove_event_cb_with_user_data(entry_display, reader_entry_refreshed, NULL);
    entry_display = NULL; entry_screen = NULL;
}

void reader_start(lv_obj_t *screen)
{
    reader_entry_unwatch();
    entry_screen = screen;
    entry_display = lv_display_get_default();
    if (entry_display)
        lv_display_add_event_cb(entry_display, reader_entry_refreshed, LV_EVENT_REFR_READY, NULL);
    submit_trace.active = false;
    refresh_pending = refresh_busy = false;
    refresh_page = 0;
    reader_view_touch_reset(&reader_gesture);
    reader_page_live = true;
    reader_resume_pending = false;
    const ui_reader_view_t *reading = ui_reader_view();
    if (!reading->ready && !reading->error[0]) {
        /* Loading feedback is part of the first screen submission. */
        current->reader_loading = current->reader_loading_shown = true;
        current->reader_loading_tick = lv_tick_get();
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
        memset(&reader_ui_timing, 0, sizeof(reader_ui_timing));
        reader_ui_timing.start = reader_ui_timing.last = current->reader_loading_tick;
        reader_ui_timing.state = ~0u;
        reader_ui_timing.active = true;
        epd_reader_timing_wait_page(screen);
#endif
        epd_app_defer_first_frame(screen, false);
    }
    reader_create(screen);
}

void reader_foreground(void)
{
    if (current->reader_landscape) epd_app_reader_landscape(current->screen, true);
    reader_resume();
}

void reader_pause(void)
{
    epd_app_defer_first_frame(current->screen, false);
    books_menu_pause();
    epd_reader_suspend(true);
    ui_reader_background_pause(true);
    submit_trace.active = false;
    refresh_pending = refresh_busy = false;
    reader_view_touch_reset(&reader_gesture);
    reader_resume_pending = current->reader_rotate_pending = false;
    if (reader_session) {
        if (reader_viewport_matches()) ui_reader_cache_entry(current->reader_body);
        if (!current->reader_rotating) ui_reader_cancel_pending();
        current->reader_confirm_pending = false;
        reader_save_position();
        ui_bookshelf_save_soon();
    }
    epd_app_reader_landscape(current->screen, false);
}

void reader_stop(void)
{
    epd_app_reader_landscape(current->screen, false);
    reader_entry_unwatch();
    epd_app_defer_first_frame(current->screen, false);
    books_menu_close();
    epd_reader_suspend(true);
    ui_reader_background_pause(true);
    submit_trace.active = false;
    refresh_pending = refresh_busy = false;
    reader_view_touch_reset(&reader_gesture);
    reader_page_live = false;
    reader_resume_pending = false;
    if (document_view_active()) document_view_detach();
}

bool reader_action(int *request, bool *opened)
{
    (void)opened;
    if (launcher_current_page() != UI_PAGE_READER) return false;
    if ((current->reader_rotating || current->reader_rotate_pending) &&
        *request != NAV_BACK && *request != POPUP_CLOSE) return true;
    if (books_menu_action(*request)) return true;
    if (*request == READER_PREVIOUS || *request == READER_NEXT) {
        if (!current->reader_panel) ui_reader_turn(*request == READER_PREVIOUS ? -1 : 1);
        return true;
    }
    return false;
}

static void bookshelf_sheet_outside(lv_event_t *event)
{
    if (current && current->bookshelf_sheet &&
        lv_event_get_target_obj(event) == current->bookshelf_sheet &&
        pending_page == NAV_IDLE)
    {
        pending_page = BOOKSHELF_SHEET_CLOSE;
        if (books_service) epd_service_ui_request(books_service, 0);
    }
}

static void bookshelf_sheet_btn_cb(lv_event_t *event)
{
    if (!current || !current->foreground || storage_changing() || pending_page != NAV_IDLE) return;
    pending_page = (int)(intptr_t)lv_event_get_user_data(event);
    if (books_service) epd_service_ui_request(books_service, 0);
}

static void bookshelf_sheet_close(void)
{
    if (!current || !current->bookshelf_sheet) return;
    lv_obj_delete(current->bookshelf_sheet);
    current->bookshelf_sheet = NULL;
    current->bookshelf_delete_armed = false;
}

static void bookshelf_sheet_open(unsigned book_index)
{
    if (!current || !current->screen) return;
    const ui_bookshelf_book_t *book = ui_bookshelf_book(book_index);
    if (!book) return;
    bookshelf_sheet_close();
    current->bookshelf_menu_book = book_index;
    current->bookshelf_delete_armed = false;

    lv_obj_t *mask = panel_create(current->screen, 0, 0, WIDTH, HEIGHT);
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(mask, 0, 0);
    lv_obj_set_style_radius(mask, 0, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(mask, bookshelf_sheet_outside, LV_EVENT_CLICKED, NULL);
    current->bookshelf_sheet = mask;

    int sw = WIDTH - epd_ui_px(48);
    int pad = epd_ui_px(24), row_h = epd_ui_touch(66), gap = epd_ui_px(10);
    int sh = epd_ui_px(110) + 4 * row_h + 3 * gap + pad;
    lv_obj_t *sheet = panel_create(mask, (WIDTH - sw) / 2, HEIGHT - sh - epd_ui_px(36), sw, sh);
    lv_obj_set_style_bg_color(sheet, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sheet, 2, 0);
    lv_obj_set_style_border_color(sheet, lv_color_black(), 0);
    lv_obj_set_style_radius(sheet, epd_ui_px(28), 0);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);

    /* Top grabber pill */
    lv_obj_t *grab = panel_create(sheet, (sw - epd_ui_px(56)) / 2, epd_ui_px(12), epd_ui_px(56), epd_ui_px(5));
    lv_obj_set_style_bg_color(grab, lv_color_hex(0x999999), 0);
    lv_obj_set_style_border_width(grab, 0, 0);
    lv_obj_set_style_radius(grab, LV_RADIUS_CIRCLE, 0);
    lv_obj_remove_flag(grab, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *hdr = label_create(sheet, book->file.name, pad, epd_ui_px(34), sw - 2 * pad, ui_font_title());
    lv_obj_set_style_text_color(hdr, lv_color_black(), 0);

    bool pinned = books_prefs_is_pinned(book->file.path);
    const char *labels[4] = {
        pinned ? epd_get_str(books_action_unpin) : epd_get_str(books_action_pin),
        epd_get_str(books_action_cover),
        epd_get_str(books_action_reset),
        epd_get_str(books_action_delete)
    };
    const int actions[4] = {BOOKSHELF_MENU_PIN, BOOKSHELF_MENU_COVER, BOOKSHELF_MENU_RESET, BOOKSHELF_MENU_DELETE};
    int ry = epd_ui_px(100);
    for (unsigned i = 0; i < 4; ++i)
    {
        lv_obj_t *b = epd_app_button(sheet, pad, ry, sw - 2 * pad, row_h, labels[i],
                                     bookshelf_sheet_btn_cb, (void *)(intptr_t)actions[i]);
        lv_obj_set_style_radius(b, epd_ui_px(16), 0);
        if (i == 0)
        {
            lv_obj_set_style_bg_color(b, lv_color_black(), 0);
            lv_obj_set_style_border_width(b, 0, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_white(), 0);
        }
        else
        {
            lv_obj_set_style_bg_color(b, lv_color_white(), 0);
            lv_obj_set_style_border_width(b, 1, 0);
            lv_obj_set_style_border_color(b, lv_color_hex(0x555555), 0);
            lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_black(), 0);
        }
        ry += row_h + gap;
    }
}

bool bookshelf_action(int *request, bool *opened)
{
    int target = *request;
    if (launcher_current_page() == UI_PAGE_BOOKSHELF)
    {
        if (target == NAV_BACK && current->bookshelf_sheet)
        {
            bookshelf_sheet_close();
            return true;
        }
        if (target == BOOKSHELF_SHEET_CLOSE)
        {
            bookshelf_sheet_close();
            return true;
        }
        if (target == BOOKSHELF_VIEW_TOGGLE)
        {
            bookshelf_sheet_close();
            uint8_t next_view = books_prefs_get()->shelf_view == BOOKS_VIEW_GRID ? BOOKS_VIEW_LIST : BOOKS_VIEW_GRID;
            books_prefs_set_view(next_view);
            unsigned psize = bookshelf_page_size();
            current->bookshelf_first = (current->bookshelf_first / psize) * psize;
            bookshelf_layout();
            if (current->bookshelf_view_btn) lv_obj_invalidate(current->bookshelf_view_btn);
            return true;
        }
        if (target == BOOKSHELF_SORT_CYCLE)
        {
            bookshelf_sheet_close();
            uint8_t next_sort = (uint8_t)((books_prefs_get()->shelf_sort + 1u) % BOOKS_SORT_COUNT);
            books_prefs_set_sort(next_sort);
            ui_bookshelf_sort_rebuild(next_sort);
            current->bookshelf_first = 0;
            if (current->bookshelf_sort_btn)
                text_update(lv_obj_get_child(current->bookshelf_sort_btn, 0), books_sort_label(next_sort));
            bookshelf_update(true);
            return true;
        }
        if (target <= BOOK_MENU_BASE && target > BOOK_MENU_BASE - (int)BOOKSHELF_PAGE_SIZE)
        {
            unsigned slot = (unsigned)(BOOK_MENU_BASE - target);
            unsigned visual = current->bookshelf_first + slot;
            if (visual < ui_bookshelf_count())
                bookshelf_sheet_open(ui_bookshelf_visual_index(visual));
            return true;
        }
        if (target == BOOKSHELF_MENU_PIN)
        {
            unsigned idx = current->bookshelf_menu_book;
            const ui_bookshelf_book_t *book = ui_bookshelf_book(idx);
            bookshelf_sheet_close();
            if (book)
            {
                bool pinned = books_prefs_toggle_pin(book->file.path);
                ui_bookshelf_sort_rebuild(books_prefs_get()->shelf_sort);
                current->bookshelf_first = 0;
                bookshelf_update(true);
                epd_app_toast(pinned ? epd_get_str(books_pinned) : epd_get_str(books_unpinned), 1800);
            }
            return true;
        }
        if (target == BOOKSHELF_MENU_COVER)
        {
            unsigned idx = current->bookshelf_menu_book;
            bookshelf_sheet_close();
            if (ui_bookshelf_publish_book_forced(idx, true))
                epd_app_toast(epd_get_str(books_cover_published), 1800);
            return true;
        }
        if (target == BOOKSHELF_MENU_RESET)
        {
            unsigned idx = current->bookshelf_menu_book;
            bookshelf_sheet_close();
            if (ui_bookshelf_reset_progress(idx))
            {
                bookshelf_update(false);
                epd_app_toast(epd_get_str(books_progress_reset), 1800);
            }
            return true;
        }
        if (target == BOOKSHELF_MENU_DELETE)
        {
            if (!current->bookshelf_delete_armed)
            {
                current->bookshelf_delete_armed = true;
                epd_app_toast(epd_get_str(books_action_delete_confirm), 1800);
                return true;
            }
            unsigned idx = current->bookshelf_menu_book;
            bookshelf_sheet_close();
            if (ui_bookshelf_delete_book(idx))
                epd_app_toast(epd_get_str(books_deleted), 1800);
            return true;
        }
        unsigned psize = bookshelf_page_size();
        if (target == BOOKSHELF_PREVIOUS || target == BOOKSHELF_NEXT)
        {
            if (target == BOOKSHELF_PREVIOUS && current->bookshelf_first > 0)
                current->bookshelf_first = current->bookshelf_first >= psize ? current->bookshelf_first - psize : 0;
            else if (target == BOOKSHELF_NEXT && current->bookshelf_first + psize < ui_bookshelf_count())
                current->bookshelf_first += psize;
            else
                return true;
            bookshelf_update(true);
            return true;
        }
        if (target >= BOOK_OPEN_BASE && target < BOOK_OPEN_BASE + (int)BOOKSHELF_PAGE_SIZE)
        {
            unsigned visual = current->bookshelf_first + (unsigned)(target - BOOK_OPEN_BASE);
            if (visual >= ui_bookshelf_count()) return true;
            unsigned index = ui_bookshelf_visual_index(visual);
            if (!ui_bookshelf_book(index)) return true;
            bookshelf_sheet_close();
            ui_bookshelf_metadata_cancel();
            ui_bookshelf_publish_book(index, false);
            /* ui_reader_open replaces the previous session even when opening fails. */
            reader_session = false;
            if (!ui_reader_open(index))
            {
                popup_show(BOOKS_NOTICE_OPEN, document_view_get()->error_code, RT_EOK);
                return true;
            }
            reader_session = true;
            *opened = true;
            target = UI_PAGE_READER;
        }
    }

    *request = target;
    return false;
}

bool books_reader_request_rotation(bool landscape)
{
    if (!current || current->id != UI_PAGE_READER || !current->foreground ||
        !reader_viewport_matches() || !ui_reader_view()->ready || ui_reader_view()->error_code ||
        ui_reader_waiting() || ui_reader_settings_changed() || books_menu_font_pending()) return false;
    current->reader_rotate_pending = landscape != current->reader_landscape;
    if (current->reader_rotate_pending) epd_service_ui_request(books_service, 0);
    return true;
}

static void reader_rotate(void)
{
    if (!current->reader_rotate_pending) return;
    current->reader_rotate_pending = false;
    bool wide = !current->reader_landscape;
    if (!epd_app_reader_landscape(current->screen, wide)) {
        books_menu_close(); popup_show(BOOKS_NOTICE_PAGE, READER_ERROR_NONE, RT_EOK);
        return;
    }
    current->reader_landscape = wide;
    lv_obj_update_layout(current->screen);
    if (!reader_viewport_matches() || !epd_reader_resize()) {
        current->reader_landscape = !wide;
        epd_app_reader_landscape(current->screen, !wide);
        books_menu_close(); popup_show(BOOKS_NOTICE_PAGE, READER_ERROR_NONE, RT_EOK);
        return;
    }
    current->reader_rotating = true;
    current->reader_has_content = false;
    reader_view_touch_reset(&reader_gesture);
    epd_reader_detach();
    text_update(current->reader_body, epd_get_str(reader_preparing));
    books_menu_rotation_changed();
    current->content_area.x2 = -1;
}

void books_process(void)
{
    bool idle = lv_refreshing_done();
    if (current && current->foreground && current->id == UI_PAGE_READER) {
        if (!reader_viewport_matches()) {
            ui_reader_background_pause(true);
            ui_reader_step(0, false, false);
            return;
        }
        if (idle && pending_page == NAV_IDLE) reader_rotate();
    }
    if (idle) ui_bookshelf_resources_refresh();
    bool can_render = idle || epd_app_refresh_can_prepare();
    if (idle && ui_reader_cache_process() && reader_page_live && current &&
        current->foreground && current->id == UI_PAGE_READER) {
        if (!ui_reader_view()->ready && !ui_reader_preview_active()) current->reader_has_content = false;
        reader_render();
    }
    bool menu_active = books_menu_active();
    bool other_modal = epd_reader_note_visible() || (current && current->foreground &&
        current->popup && !lv_obj_has_flag(current->popup, LV_OBJ_FLAG_HIDDEN));
    bool modal = menu_active || other_modal;
    ui_reader_background_pause(!current || !current->foreground || other_modal ||
        (menu_active && !books_menu_pagination_active()) || books_menu_font_pending());
    if (!reader_session || !reader_page_live) {
        refresh_pending = refresh_busy = false; refresh_page = 0;
        submit_trace.active = false;
    } else if (refresh_pending) {
        if (!idle) refresh_busy = true;
        else if (refresh_busy) {
#if !defined(BUILD_DLMODULE) || (defined(EPD_DEBUG_CONSOLE) && EPD_DEBUG_CONSOLE) || (defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED)
            /* The page is a bitmap. These counters cover global font draw
             * callbacks; remote preparation/I/O have separate diagnostics. */
            epd_app_font_cache_stats_t glyphs;
            epd_app_font_cache_stats(&glyphs);
            unsigned source_ms = glyphs.ticks_per_second ?
                (unsigned)((glyphs.source_bitmap_ticks - refresh_glyphs.source_bitmap_ticks) * 1000 /
                           glyphs.ticks_per_second) : 0;
            rt_kprintf("books panel page=%u commit_to_idle_ms=%u font_scope=global_draw glyph_hit=%u glyph_miss=%u source_calls=%u source_ms=%u prepare_fail=%u\n",
                refresh_page, (unsigned)lv_tick_elaps(refresh_started),
                (unsigned)(glyphs.glyph_hits - refresh_glyphs.glyph_hits),
                (unsigned)(glyphs.glyph_misses - refresh_glyphs.glyph_misses),
                (unsigned)(glyphs.source_bitmap_calls - refresh_glyphs.source_bitmap_calls), source_ms,
                (unsigned)(glyphs.prepare_failures - refresh_glyphs.prepare_failures));
#endif
            refresh_pending = false;
        }
    }
    if (idle && current && current->foreground)
        books_scale_refresh();
    if (idle && current && current->foreground && current->locale_revision != epd_locale_revision())
        books_locale_refresh();
    /* Reader saves use shelf indices until the reading session closes. */
    if (idle && !reader_session && current && current->foreground &&
        current->id == UI_PAGE_BOOKSHELF && !current->popup && pending_page == NAV_IDLE)
    {
        unsigned shelf_generation = ui_bookshelf_generation();
        if (ui_bookshelf_process())
        {
            bookshelf_update(false);
            if (shelf_generation != ui_bookshelf_generation()) books_command_scan_result(0);
        }
        int scan_error = ui_bookshelf_take_error();
        if (scan_error)
        {
            books_command_scan_result(scan_error);
            popup_show(BOOKS_NOTICE_SCAN, READER_ERROR_NONE, RT_EOK);
        }
    }
    if (reader_session)
    {
        bool leaving_page = pending_page == NAV_BACK ||
            (pending_page >= UI_PAGE_HOME && pending_page < UI_PAGE_COUNT &&
             pending_page != UI_PAGE_READER);
        bool resuming = idle && reader_page_live && launcher_current_page() == UI_PAGE_READER &&
            current->foreground && !leaving_page && !current->popup && !books_menu_font_pending() &&
            (reader_resume_pending || ui_reader_settings_changed());
        if (resuming)
        {
            reader_resume_pending = false;
            reader_resume_prepare();
        }
        if (idle && reader_page_live && current && current->foreground &&
            launcher_current_page() == UI_PAGE_READER && !leaving_page && !modal)
            books_menu_navigate();
        bool foreground = launcher_current_page() == UI_PAGE_READER && !leaving_page &&
            reader_page_live && current->foreground &&
            !current->popup && !books_menu_font_pending();
        if (foreground) reader_submit_poll(idle);
        else submit_trace.active = false;
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
        reader_ui_timing_poll(foreground, idle, can_render);
#endif
        uint32_t step_started = lv_tick_get();
        ui_reader_step(idle ? 8 : 2, foreground, can_render);
        if (submit_trace.active)
        {
            submit_trace.last_step_ms = lv_tick_elaps(step_started);
            submit_trace.step_ms += submit_trace.last_step_ms;
            if (submit_trace.last_step_ms > submit_trace.max_step_ms) submit_trace.max_step_ms = submit_trace.last_step_ms;
        }
        if (resuming)
        {
            reader_update();
            reader_status_render();
            if (current->reader_panel) reader_option_render();
        }
        if (idle && launcher_current_page() == UI_PAGE_READER && current->reader_reflow_pending &&
            document_view_active() && current->reader_revision != ui_reader_view()->revision)
            reader_render();
        if (idle && launcher_current_page() == UI_PAGE_READER && current->reader_reflow_pending &&
            ((ui_reader_view()->ready && !ui_reader_waiting()) || ui_reader_view()->error[0]))
        {
            current->reader_reflow_pending = false;
            /* An untouched menu target follows the restored text position after reflow. */
            if (current->reader_jump == current->reader_reflow_page)
                current->reader_jump = ui_reader_view()->page;
            reader_update();
            if (current->reader_panel) reader_option_render();
        }
        if (idle && !reader_page_live &&
            (ui_reader_open_pending() || document_view_active() || !ui_reader_view()->indexing || ui_reader_view()->error[0] ||
             ui_reader_settings_changed()))
        {
            ui_reader_close();
            reader_session = false;
            reader_resume_pending = false;
            if (launcher_current_page() == UI_PAGE_BOOKSHELF) bookshelf_resume();
        }
    }
    if (reader_page_live && current && current->foreground && launcher_current_page() == UI_PAGE_READER &&
        !current->popup && can_render)
    {
        if (current->reader_confirm_pending)
        {
            if (document_view_active() && current->reader_revision != ui_reader_view()->revision) reader_render();
            const ui_reader_view_t *reading = ui_reader_view();
            unsigned target = reading->pages && current->reader_jump > reading->pages ? reading->pages : current->reader_jump;
            if ((reading->page == target && !ui_reader_waiting()) || reading->error[0])
            {
                reader_panel_close();
                reader_render();
            }
        }
        reader_update();
        if (!ui_reader_waiting() && !ui_reader_open_pending()) ui_reader_step(0, true, false);
    }
    ui_reader_cache_idle(reader_page_live && current && current->id == UI_PAGE_READER ? current->reader_body : NULL,
        idle && !modal && pending_page == NAV_IDLE && !books_menu_font_pending());
    if (submit_trace.active) submit_trace.last = lv_tick_get();
}

static lv_obj_t *book_progress_create(lv_obj_t *parent, int x, int y, int width)
{
    lv_obj_t *track = panel_create(parent, x, y, width, 8);
    lv_obj_remove_flag(track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_border_width(track, 0, 0);
    lv_obj_set_style_bg_color(track, lv_color_hex(0x666666), 0);
    lv_obj_set_style_radius(track, 4, 0);
    lv_obj_t *fill = panel_create(track, 0, 0, 0, 8);
    lv_obj_remove_flag(fill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_border_width(fill, 0, 0);
    lv_obj_set_style_bg_color(fill, lv_color_hex(0x222222), 0);
    lv_obj_set_style_radius(fill, 4, 0);
    return fill;
}

static void bookshelf_page_button_update(lv_obj_t *button, bool visible, bool enabled)
{
    object_visible(button, visible);
    if (lv_obj_has_state(button, LV_STATE_DISABLED) == !enabled) return;
    if (enabled)
    {
        lv_obj_remove_state(button, LV_STATE_DISABLED);
        lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    }
    else
    {
        lv_obj_add_state(button, LV_STATE_DISABLED);
        lv_obj_remove_flag(button, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_set_style_text_color(lv_obj_get_child(button, 0),
                               lv_color_hex(enabled ? 0x222222 : 0x666666), 0);
}

static void bookshelf_card_long_cb(lv_event_t *event)
{
    if (!current || !current->foreground || current->id != UI_PAGE_BOOKSHELF ||
        current->popup || current->bookshelf_sheet || pending_page != NAV_IDLE) return;
    unsigned slot = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    lv_indev_t *indev = lv_event_get_indev(event);
    if (indev) lv_indev_wait_release(indev);
    pending_page = BOOK_MENU_BASE - (int)slot;
    if (books_service) epd_service_ui_request(books_service, 0);
}

static void bookshelf_swipe_cb(lv_event_t *event)
{
    if (!current || !current->foreground || current->id != UI_PAGE_BOOKSHELF ||
        current->popup || current->bookshelf_sheet || pending_page != NAV_IDLE) return;
    lv_event_code_t code = lv_event_get_code(event);
    lv_indev_t *indev = lv_event_get_indev(event);
    if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) return;
    lv_point_t pt = {0};
    lv_indev_get_point(indev, &pt);
    if (code == LV_EVENT_PRESSED)
    {
        current->shelf_touch_tracking = true;
        current->shelf_touch_x = pt.x;
        current->shelf_touch_y = pt.y;
    }
    else if (code == LV_EVENT_RELEASED && current->shelf_touch_tracking)
    {
        current->shelf_touch_tracking = false;
        int32_t dx = pt.x - current->shelf_touch_x;
        int32_t dy = pt.y - current->shelf_touch_y;
        int32_t adx = dx < 0 ? -dx : dx;
        int32_t ady = dy < 0 ? -dy : dy;
        if (adx >= epd_ui_px(64) && adx > ady * 3 / 2)
        {
            pending_page = dx < 0 ? BOOKSHELF_NEXT : BOOKSHELF_PREVIOUS;
            if (books_service) epd_service_ui_request(books_service, 0);
        }
        else if (ady >= epd_ui_px(80) && ady > adx * 3 / 2 && current->shelf_touch_y >= epd_ui_px(140))
        {
            pending_page = dy < 0 ? BOOKSHELF_NEXT : BOOKSHELF_PREVIOUS;
            if (books_service) epd_service_ui_request(books_service, 0);
        }
    }
}

static bool bookshelf_update(bool reset_focus)
{
    bool updated = true;
    unsigned count = ui_bookshelf_count();
    unsigned psize = bookshelf_page_size();
    bool is_grid = books_prefs_get()->shelf_view == BOOKS_VIEW_GRID;
    char text[128];
    if (current->bookshelf_first >= count)
        current->bookshelf_first = count ? ((count - 1) / psize) * psize : 0;
    else
        current->bookshelf_first = (current->bookshelf_first / psize) * psize;
    bool covers_ready = ui_bookshelf_covers_ready(current->bookshelf_first, psize);
    if (!reader_session) {
        ui_bookshelf_metadata_request(current->bookshelf_first, psize);
        if (ui_bookshelf_storage_ready() && !covers_ready)
            ui_bookshelf_reload_visible_covers(current->bookshelf_first, psize);
        if (covers_ready)
            ui_reader_cache_preload(current->bookshelf_first, psize);
    }
    if (ui_bookshelf_storage_ready() && (count == 0 || covers_ready))
        epd_app_defer_first_frame(current->screen, false);
    bool empty = ui_bookshelf_storage_ready() && count == 0;
    object_visible(current->bookshelf_empty, empty);
    if (empty) updated &= text_update(current->bookshelf_empty, epd_get_str(books_empty));
    for (unsigned slot = 0; slot < BOOKSHELF_PAGE_SIZE; ++slot)
    {
        unsigned visual = current->bookshelf_first + slot;
        bool visible = slot < psize && visual < count;
        object_visible(current->books[slot].card, visible);
        unsigned index = visible ? ui_bookshelf_visual_index(visual) : 0;
        const ui_bookshelf_book_t *book = visible ? ui_bookshelf_book(index) : NULL;
        bool has_cover = book && book->cover.image.data;
        lv_image_set_src(current->books[slot].cover_image, has_cover ? &book->cover.image : NULL);
        object_visible(current->books[slot].cover_image, has_cover);
        object_visible(current->books[slot].cover_icon, false);
        object_visible(current->books[slot].cover_tag, !has_cover && book != NULL);
        object_visible(current->books[slot].cover_title, !has_cover && book != NULL);
        if (!book) continue;
        updated &= text_update(current->books[slot].title, book->file.name);
        if (!has_cover)
        {
            updated &= text_update(current->books[slot].cover_tag, document_format_name(book->file.format));
            updated &= text_update(current->books[slot].cover_title, book->file.name);
        }
        const char *last_read = book->last_read_kind == BOOK_LAST_READ_TODAY ? epd_get_str(books_today) :
            book->last_read_kind == BOOK_LAST_READ_READ ? epd_get_str(books_read) :
            book->last_read_kind == BOOK_LAST_READ_DATE ? book->last_read : "--";
        EPD_FMT_books_metadata(text, sizeof(text), document_format_name(book->file.format),
                 (unsigned long)((book->file.size + 1023u) / 1024u), last_read);
        updated &= text_update(current->books[slot].metadata, text);
        object_visible(current->books[slot].metadata, !is_grid);
        unsigned percent = book->position.progress > 100 ? 100 : book->position.progress;
        int width = (lv_obj_get_width(lv_obj_get_parent(current->books[slot].fill)) * percent + 50) / 100;
        object_visible(current->books[slot].fill, width > 0);
        if (lv_obj_get_width(current->books[slot].fill) != width)
            lv_obj_set_width(current->books[slot].fill, width);
        bool pinned = books_prefs_is_pinned(book->file.path);
        if (is_grid)
        {
            char prog[48];
            if (book->last_read_kind != BOOK_LAST_READ_NONE || percent > 0)
                snprintf(prog, sizeof(prog), "%u%%", percent);
            else
                snprintf(prog, sizeof(prog), "%s", epd_get_str(books_unread));
            if (pinned)
                snprintf(text, sizeof(text), "%s · %s", epd_get_str(books_badge_pin), prog);
            else
                snprintf(text, sizeof(text), "%s", prog);
        }
        else if (book->position.current_page && book->position.total_pages)
            EPD_FMT_books_progress_pages(text, sizeof(text),
                     (unsigned)book->position.progress, (unsigned)book->position.current_page,
                     (unsigned)book->position.total_pages);
        else if (book->position.current_page)
            EPD_FMT_books_progress_page(text, sizeof(text),
                     (unsigned)book->position.progress, (unsigned)book->position.current_page);
        else if (book->last_read_kind != BOOK_LAST_READ_NONE) snprintf(text, sizeof(text), "%u%%", percent);
        else snprintf(text, sizeof(text), "%s", epd_get_str(books_unread));
        if (!is_grid && pinned)
        {
            char combined[160];
            snprintf(combined, sizeof(combined), "%s · %s", epd_get_str(books_badge_pin), text);
            updated &= text_update(current->books[slot].progress, combined);
        }
        else
        {
            updated &= text_update(current->books[slot].progress, text);
        }
    }
    unsigned total_pages = count ? (count + psize - 1u) / psize : 1u;
    unsigned cur_page = current->bookshelf_first / psize + 1u;
    bool show_pager = count > 0;
    bookshelf_page_button_update(current->bookshelf_previous, show_pager, current->bookshelf_first > 0);
    bookshelf_page_button_update(current->bookshelf_next, show_pager, current->bookshelf_first + psize < count);
    if (current->bookshelf_pager_label)
    {
        object_visible(current->bookshelf_pager_label, show_pager);
        snprintf(text, sizeof(text), "%u / %u", cur_page, total_pages);
        updated &= text_update(current->bookshelf_pager_label, text);
    }
    if (reset_focus || !focus_eligible(lv_group_get_focused(current->group))) focus_restore(0);
    return updated;
}

/* Clip only the two left cover corners directly in the L8 framebuffer before
 * the card's post-border draws, avoiding 4x 471 KB ARGB8888 offscreen layers.
 * Use a const style so no PAGE-scoped lv_psram property block outlives the page
 * and pins the books APP owner across module reclamation. */
static const lv_style_const_prop_t bookshelf_card_post_props[] = {
    LV_STYLE_CONST_BORDER_POST(true),
    LV_STYLE_CONST_PROPS_END
};
static LV_STYLE_CONST_INIT(bookshelf_card_post_style, bookshelf_card_post_props);

static int32_t bookshelf_isqrt(int32_t value)
{
    if (value <= 0) return 0;
    uint32_t op = (uint32_t)value, res = 0, one = 1u << 30;
    while (one > op) one >>= 2;
    while (one) {
        if (op >= res + one) { op -= res + one; res = (res >> 1) + one; }
        else res >>= 1;
        one >>= 2;
    }
    return (int32_t)res;
}

static void bookshelf_card_corner_mask_cb(lv_event_t *event)
{
    if (books_prefs_get()->shelf_view == BOOKS_VIEW_GRID) return;
    lv_obj_t *cover_image = lv_event_get_user_data(event);
    if (!cover_image || lv_obj_has_flag(cover_image, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_t *card = lv_event_get_current_target_obj(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    if (!card || !layer) return;
    lv_area_t coords;
    lv_obj_get_coords(card, &coords);
    int32_t radius = epd_ui_px(16);
    int32_t max_r = (coords.y2 - coords.y1 + 1) / 2;
    if (radius > max_r) radius = max_r;
    if (radius <= 2) return;
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = lv_color_white();
    dsc.bg_opa = LV_OPA_COVER;
    dsc.border_width = 0;
    dsc.radius = 0;
    int32_t r_mid = radius - 1;
    int32_t r_mid_sq = r_mid * r_mid;
    for (int32_t dy = 0; dy < r_mid; ++dy) {
        int32_t dist_y = r_mid - dy;
        int32_t inside_x = bookshelf_isqrt(r_mid_sq - dist_y * dist_y);
        int32_t width = radius - inside_x;
        if (width <= 0) continue;
        lv_area_t top = { coords.x1, coords.y1 + dy, coords.x1 + width - 1, coords.y1 + dy };
        lv_draw_rect(layer, &dsc, &top);
        lv_area_t bottom = { coords.x1, coords.y2 - dy, coords.x1 + width - 1, coords.y2 - dy };
        lv_draw_rect(layer, &dsc, &bottom);
    }
}

static void bookshelf_create(lv_obj_t *screen)
{
    lv_obj_add_flag(screen, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(screen, bookshelf_swipe_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(screen, bookshelf_swipe_cb, LV_EVENT_RELEASED, NULL);

    current->bookshelf_title = page_title_create(screen, epd_get_str(books_title), ui_font_title());
    lv_obj_set_style_text_color(current->bookshelf_title, lv_color_black(), 0);

    /* Top-right Sort pill + View Toggle (3x3 Cover Wall <-> Detail List) */
    current->bookshelf_sort_btn = button_create(screen, WIDTH - MARGIN - 168, BACK_BUTTON_Y, 96, 52,
                                                books_sort_label(books_prefs_get()->shelf_sort), BOOKSHELF_SORT_CYCLE);
    lv_obj_set_style_radius(current->bookshelf_sort_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(current->bookshelf_sort_btn, lv_color_white(), 0);
    lv_obj_set_style_border_width(current->bookshelf_sort_btn, 1, 0);
    lv_obj_set_style_border_color(current->bookshelf_sort_btn, lv_color_hex(0x555555), 0);
    {
        lv_obj_t *sort_lbl = lv_obj_get_child(current->bookshelf_sort_btn, 0);
        if (sort_lbl)
        {
            lv_obj_set_style_text_font(sort_lbl, ui_font_caption(), 0);
            lv_obj_set_style_text_color(sort_lbl, lv_color_black(), 0);
            lv_obj_set_height(sort_lbl, LV_SIZE_CONTENT);
            lv_obj_center(sort_lbl);
        }
    }

    current->bookshelf_view_btn = button_create(screen, WIDTH - MARGIN - 60, BACK_BUTTON_Y, 60, 52,
                                                NULL, BOOKSHELF_VIEW_TOGGLE);
    lv_obj_set_style_radius(current->bookshelf_view_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(current->bookshelf_view_btn, lv_color_white(), 0);
    lv_obj_set_style_border_width(current->bookshelf_view_btn, 1, 0);
    lv_obj_set_style_border_color(current->bookshelf_view_btn, lv_color_hex(0x555555), 0);
    lv_obj_add_event_cb(current->bookshelf_view_btn, books_draw_view_toggle, LV_EVENT_DRAW_MAIN_END, NULL);

    for (unsigned slot = 0; slot < BOOKSHELF_PAGE_SIZE; ++slot)
    {
        lv_obj_t *card = button_create(screen, MARGIN, 178, 190, 260, NULL, BOOK_OPEN_BASE + (int)slot);
        current->books[slot].card = card;
        lv_obj_add_flag(card, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_add_event_cb(card, bookshelf_card_long_cb, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)slot);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(0x555555), 0);
        lv_obj_set_style_bg_color(card, lv_color_white(), 0);
        lv_obj_set_style_radius(card, epd_ui_px(16), 0);
        lv_obj_add_style(card, &bookshelf_card_post_style, 0);

        lv_obj_t *cover = panel_create(card, 0, 0, 146, 186);
        current->books[slot].cover = cover;
        lv_obj_remove_flag(cover, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(cover, lv_color_white(), 0);
        lv_obj_set_style_border_width(cover, 1, 0);
        lv_obj_set_style_border_color(cover, lv_color_hex(0x666666), 0);
        lv_obj_set_style_radius(cover, epd_ui_px(10), 0);
        lv_obj_set_style_clip_corner(cover, true, 0);

        current->books[slot].cover_icon = icon_create(cover, &ui_icon_bookshelf, 15, 32);
        object_visible(current->books[slot].cover_icon, false);

        current->books[slot].cover_image = lv_image_create(cover);
        lv_obj_remove_flag(current->books[slot].cover_image, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(current->books[slot].cover_image, lv_pct(100), lv_pct(100));
        lv_image_set_inner_align(current->books[slot].cover_image, LV_IMAGE_ALIGN_COVER);
        lv_obj_center(current->books[slot].cover_image);
        object_visible(current->books[slot].cover_image, false);
        lv_obj_add_event_cb(cover, books_draw_editorial_cover, LV_EVENT_DRAW_MAIN_END, current->books[slot].cover_image);
        lv_obj_add_event_cb(card, bookshelf_card_corner_mask_cb, LV_EVENT_DRAW_POST_BEGIN,
                            current->books[slot].cover_image);

        current->books[slot].cover_tag = label_create(cover, "", 20, 12, 100, ui_font_caption());
        lv_obj_set_style_text_color(current->books[slot].cover_tag, lv_color_hex(0x555555), 0);
        lv_obj_remove_flag(current->books[slot].cover_tag, LV_OBJ_FLAG_CLICKABLE);

        current->books[slot].cover_title = label_create(cover, "", 20, 44, 110, ui_font_small());
        lv_obj_set_style_text_color(current->books[slot].cover_title, lv_color_black(), 0);
        lv_label_set_long_mode(current->books[slot].cover_title, LV_LABEL_LONG_WRAP);
        lv_obj_remove_flag(current->books[slot].cover_title, LV_OBJ_FLAG_CLICKABLE);

        current->books[slot].title = label_create(card, "", 152, 22, 442, ui_font_small());
        lv_obj_set_style_text_color(current->books[slot].title, lv_color_black(), 0);
        lv_obj_remove_flag(current->books[slot].title, LV_OBJ_FLAG_CLICKABLE);
        current->books[slot].metadata = label_create(card, "", 152, 68, 442, ui_font_small());
        lv_obj_set_style_text_color(current->books[slot].metadata, lv_color_hex(0x444444), 0);
        lv_obj_remove_flag(current->books[slot].metadata, LV_OBJ_FLAG_CLICKABLE);
        current->books[slot].fill = book_progress_create(card, 152, 115, 442);
        current->books[slot].progress = label_create(card, "", 152, 141, 442, ui_font_caption());
        lv_obj_set_style_text_color(current->books[slot].progress, lv_color_hex(0x444444), 0);
        lv_obj_remove_flag(current->books[slot].progress, LV_OBJ_FLAG_CLICKABLE);
    }
    current->bookshelf_empty = centered_label(screen, "", MARGIN,
        (PAGE_CONTENT_Y + HEIGHT - MARGIN - ui_font_body()->line_height) / 2,
        CONTENT_WIDTH, ui_font_body());

    /* Bloom Capsule Pager (< 1 / N >) */
    current->bookshelf_previous = button_create(screen, 176, HEIGHT - MARGIN - 58, 96, 56, "<", BOOKSHELF_PREVIOUS);
    current->bookshelf_next = button_create(screen, 412, HEIGHT - MARGIN - 58, 96, 56, ">", BOOKSHELF_NEXT);
    current->bookshelf_pager_label = centered_label(screen, "1 / 1", 280, HEIGHT - MARGIN - 44, 124, ui_font_small());
    lv_obj_set_style_text_color(current->bookshelf_pager_label, lv_color_black(), 0);
    lv_obj_t *buttons[] = {current->bookshelf_previous, current->bookshelf_next};
    for (unsigned i = 0; i < 2; ++i)
    {
        lv_obj_set_style_radius(buttons[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(buttons[i], lv_color_white(), 0);
        lv_obj_set_style_border_width(buttons[i], 1, 0);
        lv_obj_set_style_border_color(buttons[i], lv_color_hex(0x555555), 0);
        lv_obj_set_style_border_color(buttons[i], lv_color_hex(0xCCCCCC), LV_STATE_DISABLED);
    }
    bookshelf_update(false);
}

static bool reader_status_render(void)
{
    bool updated = true;
    /* Update with reader operations, never from the periodic status poll. */
    char text[32];
    epd_app_status_t status;
    epd_app_status(&status);
    EPD_FMT_reader_battery(text, sizeof(text), status.battery_percent);
    updated &= epd_app_status_text(current->reader_battery, text);
    updated &= epd_app_status_text(current->reader_clock, status.clock);
    return updated;
}

static bool reader_footer_render(void)
{
    bool updated = true;
    const ui_reader_view_t *reading = ui_reader_view();
    if (!current->reader_footer) return true;
    bool save_failed = document_view_save_failed();
    char text[196];
    if (reading->error[0]) updated &= text_update(current->reader_footer, reading->error);
    else if (!reading->ready)
    {
        if (current->reader_loading_shown && current->reader_has_content)
            updated &= text_update(current->reader_footer, document_view_active() ?
                        epd_get_str(reader_preparing) : epd_get_str(reader_paginating));
        else if (!current->reader_has_content) updated &= text_update(current->reader_footer, "");
    }
    else
    {
        if (!reading->page)
        {
            if (save_failed)
                EPD_FMT_reader_unsaved_progress(text, sizeof(text), reading->percent);
            else
                snprintf(text, sizeof(text), "%u%%", reading->percent);
        }
        else if (save_failed)
            EPD_FMT_reader_unsaved(text, sizeof(text), reading->page);
        else if (reading->pages)
            EPD_FMT_reader_pages(text, sizeof(text), reading->page, reading->pages,
                     reading->percent);
        else
            EPD_FMT_reader_page_unknown(text, sizeof(text), reading->page, reading->percent);
        updated &= text_update(current->reader_footer, text);
    }
    current->reader_rendered_pages = reading->pages;
    reader_save_failed_shown = save_failed;
    return updated;
}

static void reader_render(void)
{
    const ui_reader_view_t *reading = ui_reader_view();
    if (!current->reader_body) return;
    uint32_t render_started = lv_tick_get();
    bool first_content = !current->reader_has_content;
    if (!reading->ready && !reading->error[0])
    {
        if (!current->reader_loading)
        {
            current->reader_loading = true;
            current->reader_loading_shown = false;
            current->reader_loading_tick = lv_tick_get();
        }
    }
    else current->reader_loading = current->reader_loading_shown = false;
    if (current->reader_title && reading->title) text_update(current->reader_title, reading->title);
    reader_status_render();
    if (document_view_active() || ui_reader_preview_active())
    {
        if (reader_bind_body()) {
            current->reader_rotating = false;
            text_update(current->reader_body, "");
            if (ui_reader_preview_active()) current->reader_has_content = true;
        }
        else if (!reading->ready && !reading->error[0] && current->reader_loading_shown && !current->reader_has_content)
            text_update(current->reader_body, epd_get_str(reader_preparing));
    }
    else if (!reading->error[0] && !reading->ready)
    {
        if (current->reader_loading_shown && !current->reader_has_content)
            text_update(current->reader_body, epd_get_str(reader_paginating));
    }
    else if (!reading->error[0])
    {
        text_update(current->reader_body, reading->text[0] ? reading->text : epd_get_str(reader_empty));
    }
    if (current->reader_chapter) {
        char chapter[256] = {0};
        bool named = document_view_active() && epd_reader_chapter_title(chapter, sizeof(chapter), NULL);
        text_update(current->reader_chapter, chapter);
        int width = lv_obj_get_width(current->screen);
        lv_obj_set_width(current->reader_title, named ? width * 46 / 100 : width - 48);
    }
    if (reading->ready && !reading->error[0] && !current->reader_rotating)
    {
        current->reader_has_content = true;
        current->reader_loading = current->reader_loading_shown = false;
        int width = lv_obj_get_width(lv_obj_get_parent(current->reader_progress)) * reading->percent / 100;
        if (width) lv_obj_remove_flag(current->reader_progress, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(current->reader_progress, LV_OBJ_FLAG_HIDDEN);
        if (lv_obj_get_width(current->reader_progress) != width) lv_obj_set_width(current->reader_progress, width);
    }
    reader_footer_render();
    current->reader_revision = reading->revision;
    if (submit_trace.active) {
        uint32_t render_ms = lv_tick_elaps(render_started);
        submit_trace.render_ms += render_ms;
        if (render_ms > submit_trace.max_render_ms) submit_trace.max_render_ms = render_ms;
    }
    if (reading->ready && !reading->error[0] && !ui_reader_waiting())
    {
        if (submit_trace.active)
        {
#if !defined(BUILD_DLMODULE) || (defined(EPD_DEBUG_CONSOLE) && EPD_DEBUG_CONSOLE) || (defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED)
            unsigned elapsed = lv_tick_elaps(submit_trace.started);
            if (first_content || elapsed >= 32)
                rt_kprintf("books submit page=%u observed_ms=%u poll_gap_ms=%u max_gap_ms=%u step_ms=%u commit_call_ms=%u render_ms=%u busy_polls=%u max_step_ms=%u max_render_ms=%u\n",
                    reading->page, elapsed, (unsigned)submit_trace.poll_gap_ms,
                    (unsigned)submit_trace.max_gap_ms, (unsigned)submit_trace.step_ms,
                    (unsigned)submit_trace.last_step_ms, (unsigned)submit_trace.render_ms,
                    submit_trace.busy_polls, (unsigned)submit_trace.max_step_ms, (unsigned)submit_trace.max_render_ms);
#endif
        }
        if (reading->page != refresh_page || submit_trace.active)
        {
            refresh_page = reading->page; refresh_started = lv_tick_get();
            epd_app_font_cache_stats(&refresh_glyphs);
            refresh_pending = true; refresh_busy = false;
        }
        submit_trace.active = false;
    }
    else if (reading->error[0]) submit_trace.active = false;
    if (reading->ready || reading->error[0])
        epd_app_defer_first_frame(current->screen, false);
}

static void reader_update(void)
{
    const ui_reader_view_t *reading = ui_reader_view();
    if (reading->revision != current->reader_revision) reader_render();
    /* Keep existing content intact until its replacement is ready. */
    else if (current->reader_loading && !current->reader_has_content && !current->reader_loading_shown)
    {
        current->reader_loading_shown = true;
        reader_render();
    }
    else if (reading->ready &&
             (document_view_save_failed() != reader_save_failed_shown ||
              (!ui_reader_waiting() && !reading->indexing &&
               reading->pages != current->reader_rendered_pages)))
    {
        /* Save results and completed counts only invalidate the footer. */
        reader_footer_render();
    }
    if (!reading->error[0]) current->reader_error_reported = false;
    else if (!current->reader_error_reported && !current->popup)
    {
        current->reader_rotating = false;
        reader_panel_close();
        popup_show(BOOKS_NOTICE_READER, reading->error_code ? reading->error_code : READER_ERROR_IO, RT_EOK);
        current->reader_error_reported = true;
    }
}

static void reader_touch_event(lv_event_t *event)
{
    if (!reader_view_touch_input(event)) return;
    if (!current || !current->foreground || current->id != UI_PAGE_READER ||
        lv_obj_get_screen(lv_event_get_target_obj(event)) != current->screen ||
        storage_changing() || pending_page != NAV_IDLE || current->reader_rotating || current->reader_rotate_pending ||
        current->reader_panel || current->popup || epd_reader_note_visible() ||
        !ui_settings_enabled(UI_SETTING_TOUCH))
    {
        reader_view_touch_reset(&reader_gesture);
        return;
    }
    lv_event_code_t code = lv_event_get_code(event);
    lv_indev_t *input = lv_event_get_indev(event);
    lv_point_t point = {0};
    if (input) lv_indev_get_point(input, &point);
    reader_touch_phase_t phase = code == LV_EVENT_PRESSED ? READER_TOUCH_DOWN :
        code == LV_EVENT_RELEASED ? READER_TOUCH_UP : code == LV_EVENT_PRESSING ? READER_TOUCH_MOVE : READER_TOUCH_CANCEL;
    reader_touch_action_t action = books_gesture_update_ex(&reader_gesture, phase, point.x, point.y,
        lv_obj_get_width(current->screen), lv_obj_get_height(current->screen),
        books_prefs_get()->tap_zone, books_reader_touch_enabled());
    if (action == READER_TOUCH_SETTINGS) reader_panel_open();
    else if (action == READER_TOUCH_AI)
    {
        pending_page = BOOKS_MENU_AI;
        epd_service_ui_request(books_service, 0);
    }
    else if (books_reader_touch_enabled() && (action == READER_TOUCH_PREVIOUS || action == READER_TOUCH_NEXT))
    {
        /* A page turn can replace the link widgets while the finger is still down. */
        if (phase == READER_TOUCH_MOVE && input) lv_indev_wait_release(input);
        pending_page = action == READER_TOUCH_PREVIOUS ? READER_PREVIOUS : READER_NEXT;
        epd_service_ui_request(books_service, 0);
    }
}

static void reader_create(lv_obj_t *screen)
{
    const ui_reader_view_t *reading = ui_reader_view();
    const lv_font_t *chrome_font = ui_font_caption();
    current->reader_title = label_create(screen, reading->title, PAGE_TITLE_X, (UI_READER_TOP - chrome_font->line_height) / 2,
                                         WIDTH - MARGIN - PAGE_TITLE_X, chrome_font);
    lv_obj_set_style_text_color(current->reader_title, lv_color_hex(0x555555), 0);
    current->reader_chapter = label_create(screen, "", 364, (54 - chrome_font->line_height) / 2, 296, chrome_font);
    lv_obj_set_style_text_color(current->reader_chapter, lv_color_hex(0x555555), 0);
    lv_label_set_long_mode(current->reader_chapter, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(current->reader_chapter, LV_TEXT_ALIGN_RIGHT, 0);
    current->reader_body = label_create(screen, "", reading->margin, UI_READER_TOP,
                                WIDTH - 2 * reading->margin, reading->font);
    lv_label_set_long_mode(current->reader_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(current->reader_body, UI_READER_BOTTOM - UI_READER_TOP);
    lv_obj_set_style_text_line_space(current->reader_body, reading->line_space, 0);
    lv_obj_set_style_text_letter_space(current->reader_body, 0, 0);
    lv_obj_set_style_text_color(current->reader_body, lv_color_black(), 0);
    lv_obj_add_flag(current->reader_body, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(current->reader_body, reader_touch_event, LV_EVENT_ALL, NULL);
    /* Hairline 2px reading progress bar */
    lv_obj_t *track = panel_create(screen, MARGIN, UI_READER_BOTTOM + 8, CONTENT_WIDTH, 2);
    lv_obj_remove_flag(track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(track, 0, 0);
    lv_obj_set_style_border_width(track, 0, 0);
    lv_obj_set_style_bg_color(track, lv_color_hex(0xCCCCCC), 0);
    current->reader_progress = panel_create(track, 0, 0, 0, 2);
    lv_obj_remove_flag(current->reader_progress, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(current->reader_progress, 0, 0);
    lv_obj_set_style_border_width(current->reader_progress, 0, 0);
    lv_obj_set_style_bg_color(current->reader_progress, lv_color_black(), 0);
    int footer_y = HEIGHT - epd_ui_px(8) - chrome_font->line_height;
    current->reader_battery = label_create(screen, "", 16, footer_y, 160, chrome_font);
    lv_obj_set_style_text_color(current->reader_battery, lv_color_hex(0x555555), 0);
    current->reader_footer = centered_label(screen, "", 190, footer_y, WIDTH - 380, chrome_font);
    lv_obj_set_style_text_color(current->reader_footer, lv_color_hex(0x555555), 0);
    current->reader_clock = label_create(screen, "", WIDTH - 176, footer_y, 160, chrome_font);
    lv_obj_set_style_text_color(current->reader_clock, lv_color_hex(0x555555), 0);
    lv_obj_set_style_text_align(current->reader_clock, LV_TEXT_ALIGN_RIGHT, 0);
    /* Geometric vector padlock badge shown when touch-lock is enabled */
    current->reader_lock_badge = panel_create(screen, WIDTH - 208, footer_y, epd_ui_px(24), chrome_font->line_height);
    lv_obj_remove_flag(current->reader_lock_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(current->reader_lock_badge, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(current->reader_lock_badge, 0, 0);
    lv_obj_add_event_cb(current->reader_lock_badge, books_draw_padlock, LV_EVENT_DRAW_MAIN_END, NULL);
    reader_apply_chrome_mode();
    reader_render();
}

static bool reader_option_render(void) { books_menu_process(); return true; }

static void reader_panel_close(void) { books_menu_close(); }

static void reader_panel_open(void) { books_menu_open(); }



static void reader_save_position(void)
{
    const ui_reader_view_t *reading = ui_reader_view();
    if (!reading->ready) return;
    ui_reader_save();
}

static void reader_resume(void)
{
    /* Lifecycle callbacks may run while the panel is still refreshing. */
    epd_reader_suspend(false);
    ui_reader_background_pause((books_menu_active() && !books_menu_pagination_active()) || books_menu_font_pending());
    reader_resume_pending = true;
}

static void reader_resume_prepare(void)
{
    if (books_menu_font_pending() ||
        (current->popup && !lv_obj_has_flag(current->popup, LV_OBJ_FLAG_HIDDEN))) return;
    if (ui_reader_settings_changed())
    {
        /* Busy admission must not wait for drawing or rebind the displayed font. */
        if (!epd_app_reading_font_can_create(6)) return;
        unsigned page = ui_reader_view()->page;
        /* Reflow may release the old font. Detach it before touching the font cache. */
        lv_draw_wait_for_finish();
        lv_obj_set_style_text_font(current->reader_body, ui_font_body(), 0);
        bool prepared = ui_reader_reflow();
        const ui_reader_view_t *reading = ui_reader_view();
        lv_obj_set_style_text_font(current->reader_body,
                                  reading->font ? reading->font : ui_font_body(), 0);
        if (!prepared) return;
        current->reader_reflow_page = page;
        current->reader_reflow_pending = true;
        current->reader_error_reported = false;
        if (!document_view_active())
        {
            lv_obj_set_x(current->reader_body, reading->margin);
            lv_obj_set_width(current->reader_body, reading->content_width);
            lv_obj_set_y(current->reader_body, reading->top);
            lv_obj_set_height(current->reader_body, reading->bottom - reading->top);
            lv_obj_set_style_text_line_space(current->reader_body, reading->line_space, 0);
        }
    }
}

static bool button_text(lv_obj_t *button, const char *text)
{
    return !button || text_update(lv_obj_get_child(button, 0), text);
}

static void bookshelf_layout(void)
{
    lv_area_t area;
    epd_ui_content_area(current->screen, &area);
    int width = area.x2 - area.x1 + 1;
    bool is_grid = books_prefs_get()->shelf_view == BOOKS_VIEW_GRID;

    /* Header row: Back + Title on left, Sort pill + View Toggle pill on right */
    int hdr_y = epd_ui_px(PAGE_TITLE_Y);
    int pill_h = epd_ui_touch(48);
    int view_w = epd_ui_touch(56);
    int sort_w = epd_ui_px(96);
    int ctrl_y = hdr_y + (ui_font_title()->line_height - pill_h) / 2;
    int view_x = area.x2 + 1 - view_w;
    int sort_x = view_x - epd_ui_px(10) - sort_w;
    int title_x = area.x1 + epd_ui_touch(56) + epd_ui_px(14);
    reader_ui_label(current->bookshelf_title, title_x, hdr_y, LV_MAX(epd_ui_px(100), sort_x - title_x - epd_ui_px(12)), EPD_FONT_TITLE);
    if (current->bookshelf_sort_btn)
    {
        reader_ui_button(current->bookshelf_sort_btn, sort_x, ctrl_y, sort_w, pill_h);
        lv_obj_set_style_radius(current->bookshelf_sort_btn, LV_RADIUS_CIRCLE, 0);
        lv_obj_t *sort_lbl = lv_obj_get_child(current->bookshelf_sort_btn, 0);
        if (sort_lbl)
        {
            lv_obj_set_style_text_font(sort_lbl, ui_font_caption(), 0);
            lv_obj_set_size(sort_lbl, sort_w - epd_ui_px(12), LV_SIZE_CONTENT);
            lv_obj_set_style_text_align(sort_lbl, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_center(sort_lbl);
            text_update(sort_lbl, books_sort_label(books_prefs_get()->shelf_sort));
        }
    }
    if (current->bookshelf_view_btn)
    {
        reader_ui_rect(current->bookshelf_view_btn, view_x, ctrl_y, view_w, pill_h);
        lv_obj_set_style_radius(current->bookshelf_view_btn, LV_RADIUS_CIRCLE, 0);
    }

    int pager_h = epd_ui_touch(54);
    int bottom = area.y2 + 1 - pager_h;
    int body_h = bottom - epd_ui_px(14) - area.y1;

    if (is_grid)
    {
        /* 3x3 Bloom Cover Wall (9 books/page) — bottom-up geometry guarantees zero title/bar overlap */
        int gx = epd_ui_px(14), gy = epd_ui_px(14);
        int cell_w = (width - 2 * gx) / 3;
        int cell_h = (body_h - 2 * gy) / 3;
        int pad = epd_ui_px(8);
        int cap_h = ui_font_caption()->line_height;
        int title_h = ui_font_small()->line_height;
        int bar_h = epd_ui_px(4);
        int prog_y = cell_h - pad - cap_h;
        int bar_y = prog_y - epd_ui_px(7) - bar_h;
        int ty = bar_y - epd_ui_px(8) - title_h;
        int cover_h = LV_MAX(epd_ui_px(100), ty - pad - epd_ui_px(8));
        int cover_w = cell_w - 2 * pad;
        for (unsigned i = 0; i < 9u; ++i)
        {
            int col = (int)(i % 3u), row = (int)(i / 3u);
            int cx = area.x1 + col * (cell_w + gx);
            int cy = area.y1 + row * (cell_h + gy);
            reader_ui_rect(current->books[i].card, cx, cy, cell_w, cell_h);
            lv_obj_set_style_radius(current->books[i].card, epd_ui_px(16), 0);
            lv_obj_set_style_border_width(current->books[i].card, 1, 0);

            reader_ui_rect(current->books[i].cover, pad, pad, cover_w, cover_h);
            lv_obj_set_style_radius(current->books[i].cover, epd_ui_px(10), 0);
            lv_obj_set_style_border_width(current->books[i].cover, 1, 0);

            reader_ui_label(current->books[i].cover_tag, epd_ui_px(22), epd_ui_px(12), cover_w - epd_ui_px(30), EPD_FONT_CAPTION);
            lv_obj_set_pos(current->books[i].cover_title, epd_ui_px(22), epd_ui_px(16) + cap_h + epd_ui_px(8));
            lv_obj_set_size(current->books[i].cover_title, cover_w - epd_ui_px(32),
                            LV_MAX(title_h, cover_h - cap_h - epd_ui_px(48)));
            lv_obj_set_style_text_font(current->books[i].cover_title, ui_font_small(), 0);
            lv_label_set_long_mode(current->books[i].cover_title, LV_LABEL_LONG_WRAP);

            lv_label_set_long_mode(current->books[i].title, LV_LABEL_LONG_DOT);
            reader_ui_label(current->books[i].title, pad, ty, cover_w, EPD_FONT_SMALL);

            lv_obj_t *track = lv_obj_get_parent(current->books[i].fill);
            reader_ui_rect(track, pad, bar_y, cover_w, bar_h);
            lv_obj_set_height(current->books[i].fill, bar_h);
            lv_label_set_long_mode(current->books[i].progress, LV_LABEL_LONG_DOT);
            reader_ui_label(current->books[i].progress, pad, prog_y, cover_w, EPD_FONT_CAPTION);
        }
    }
    else
    {
        /* 4-row Detailed List */
        int gap = epd_ui_px(14);
        int row_height = (body_h - 3 * gap) / 4;
        int inset = epd_ui_px(16), border = 1;
        int cover_height = row_height - 2 * border;
        int cover_width = cover_height * 168 / 220;
        int text_x = cover_width + epd_ui_px(16), text_width = width - 2 * border - text_x - inset;
        for (unsigned i = 0; i < 4u; ++i)
        {
            reader_ui_rect(current->books[i].card, area.x1, area.y1 + (int)i * (row_height + gap), width, row_height);
            lv_obj_set_style_radius(current->books[i].card, epd_ui_px(18), 0);
            lv_obj_set_style_border_width(current->books[i].card, 1, 0);
            reader_ui_rect(current->books[i].cover, 0, 0, cover_width, cover_height);
            lv_obj_set_style_radius(current->books[i].cover, 0, 0);
            lv_obj_set_style_border_width(current->books[i].cover, 0, 0);
            reader_ui_label(current->books[i].cover_tag, epd_ui_px(20), epd_ui_px(14), cover_width - epd_ui_px(28), EPD_FONT_CAPTION);
            lv_obj_set_pos(current->books[i].cover_title, epd_ui_px(20), epd_ui_px(46));
            lv_obj_set_size(current->books[i].cover_title, cover_width - epd_ui_px(28), cover_height - epd_ui_px(72));
            lv_obj_set_style_text_font(current->books[i].cover_title, ui_font_caption(), 0);
            lv_label_set_long_mode(current->books[i].cover_title, LV_LABEL_LONG_WRAP);

            reader_ui_label(current->books[i].title, text_x, inset, text_width, EPD_FONT_TITLE);
            reader_ui_label(current->books[i].metadata, text_x, inset + ui_font_title()->line_height + epd_ui_px(8), text_width, EPD_FONT_SMALL);
            int progress_y = row_height - inset - ui_font_caption()->line_height;
            reader_ui_label(current->books[i].progress, text_x, progress_y, text_width, EPD_FONT_CAPTION);
            lv_obj_t *track = lv_obj_get_parent(current->books[i].fill);
            reader_ui_rect(track, text_x, progress_y - epd_ui_px(16), text_width, epd_ui_px(6));
            lv_obj_set_height(current->books[i].fill, epd_ui_px(6));
            lv_label_set_long_mode(current->books[i].title, LV_LABEL_LONG_DOT);
            lv_label_set_long_mode(current->books[i].metadata, LV_LABEL_LONG_DOT);
            lv_label_set_long_mode(current->books[i].progress, LV_LABEL_LONG_DOT);
        }
    }

    /* Centered Bloom Capsule Pager (< 1 / N >) */
    int pbtn_w = epd_ui_touch(88), plbl_w = epd_ui_px(124), pgap = epd_ui_px(12);
    int ptot = 2 * pbtn_w + plbl_w + 2 * pgap;
    int px0 = area.x1 + (width - ptot) / 2;
    reader_ui_button(current->bookshelf_previous, px0, bottom, pbtn_w, pager_h);
    lv_obj_set_style_radius(current->bookshelf_previous, LV_RADIUS_CIRCLE, 0);
    if (current->bookshelf_pager_label)
        reader_ui_label(current->bookshelf_pager_label, px0 + pbtn_w + pgap,
                        bottom + (pager_h - ui_font_small()->line_height) / 2, plbl_w, EPD_FONT_SMALL);
    reader_ui_button(current->bookshelf_next, px0 + pbtn_w + pgap + plbl_w + pgap, bottom, pbtn_w, pager_h);
    lv_obj_set_style_radius(current->bookshelf_next, LV_RADIUS_CIRCLE, 0);

    reader_ui_label(current->bookshelf_empty, area.x1, (area.y1 + bottom - ui_font_body()->line_height) / 2, width, EPD_FONT_BODY);
    bookshelf_update(false);
}

static void reader_controls_layout(void) { books_menu_process(); }

void books_scale_refresh(void)
{
    if (!current || (current->id == UI_PAGE_READER && !reader_viewport_matches())) return;
    lv_area_t area_now;
    epd_ui_content_area(current->screen, &area_now);
    if (current->scale_revision == epd_ui_scale_revision() &&
        !memcmp(&area_now, &current->content_area, sizeof(area_now))) return;
    lv_obj_set_style_text_font(current->screen, ui_font_body(), 0);
    int margin = epd_ui_px(32);
    if (current->id == UI_PAGE_BOOKSHELF)
    {
        bookshelf_layout();
        epd_app_back_button_layout(current->back, epd_ui_px(24),
            epd_ui_px(PAGE_TITLE_Y) + ui_font_title()->line_height / 2);
    }
    else
    {
        reader_geometry_t area = reader_geometry();
        int width = area.width;
        reader_resume_prepare();
        const ui_reader_view_t *reading = ui_reader_view();
        epd_app_back_button_layout(current->back, epd_ui_px(24), area.top / 2);
        reader_view_touch_controls(current->back);
        int title_x = 24;
        int header_y = (area.top - ui_font_caption()->line_height) / 2;
        reader_ui_label(current->reader_title, title_x, header_y, width - margin - title_x, EPD_FONT_CAPTION);
        lv_label_set_long_mode(current->reader_title, LV_LABEL_LONG_DOT);
        int chapter_x = width / 2 + 22;
        reader_ui_label(current->reader_chapter, chapter_x, header_y, width - chapter_x - 24, EPD_FONT_CAPTION);
        lv_label_set_long_mode(current->reader_chapter, LV_LABEL_LONG_DOT);
        if (!epd_reader_full_picture() || current->reader_rotating)
            reader_ui_rect(current->reader_body, reading->margin, area.top,
                           width - 2 * reading->margin, area.bottom - area.top);
        lv_obj_t *track = lv_obj_get_parent(current->reader_progress);
        reader_ui_rect(track, margin, area.bottom + epd_ui_px(8), width - 2 * margin, 2);
        lv_obj_set_height(current->reader_progress, 2);
        int edge = epd_ui_px(16), side = epd_ui_px(160), footer_y = area.height - epd_ui_px(8) - ui_font_caption()->line_height;
        reader_ui_label(current->reader_battery, edge, footer_y, side, EPD_FONT_CAPTION);
        reader_ui_label(current->reader_clock, width - edge - side, footer_y, side, EPD_FONT_CAPTION);
        reader_ui_label(current->reader_footer, 2 * edge + side, footer_y,
                        width - 4 * edge - 2 * side, EPD_FONT_CAPTION);
        lv_label_set_long_mode(current->reader_footer, LV_LABEL_LONG_DOT);
        if (current->reader_lock_badge)
            reader_ui_rect(current->reader_lock_badge, width - edge - side - epd_ui_px(28),
                           footer_y, epd_ui_px(24), ui_font_caption()->line_height);
        reader_apply_chrome_mode();
        reader_controls_layout();
        reader_render();
    }
    popup_layout();
    current->scale_revision = epd_ui_scale_revision();
    current->content_area = area_now;
}

static void books_locale_refresh(void)
{
    bool updated = true;
    if (current->id == UI_PAGE_BOOKSHELF)
    {
        updated &= text_update(current->bookshelf_title, epd_get_str(books_title));
        updated &= text_update(current->bookshelf_empty, epd_get_str(books_empty));
        updated &= button_text(current->bookshelf_sort_btn, books_sort_label(books_prefs_get()->shelf_sort));
        updated &= bookshelf_update(false);
    }
    else
    {
        const ui_reader_view_t *reading = ui_reader_view();
        updated &= reader_status_render();
        updated &= reader_footer_render();
        if (!reading->ready && !reading->error[0] && current->reader_loading_shown && !current->reader_has_content)
            updated &= text_update(current->reader_body, document_view_active() ?
                        epd_get_str(reader_preparing) : epd_get_str(reader_paginating));
        else if (!document_view_active() && !reading->error[0] && reading->text && !reading->text[0])
            updated &= text_update(current->reader_body, epd_get_str(reader_empty));
        if (current->reader_panel_title)
            updated &= text_update(current->reader_panel_title, current->reader_toc_panel ?
                        epd_get_str(reader_contents) : epd_get_str(reader_settings));
        updated &= button_text(current->reader_confirm, epd_get_str(reader_confirm));
        updated &= button_text(current->reader_contents, epd_get_str(reader_contents));
        updated &= button_text(current->reader_text_settings, epd_get_str(reader_text_settings));
        updated &= button_text(current->reader_toc_previous, epd_get_str(reader_previous_group));
        updated &= button_text(current->reader_toc_close, epd_get_str(reader_close));
        updated &= button_text(current->reader_toc_next, epd_get_str(reader_next_group));
        if (current->reader_panel) updated &= reader_option_render();
    }
    updated &= popup_refresh();
    if (updated) current->locale_revision = epd_locale_revision();
}
