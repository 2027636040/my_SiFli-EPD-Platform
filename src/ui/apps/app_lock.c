#include "storage.h"
#include "platform/app_image.h"
#include "platform/app_icon_cache.h"
#include "platform/epd_locale.h"
#include "bloom_style.h"
#include "ui_internal.h"
#include "platform/app_catalog.h"
#include "platform/epd_app.h"
#include "platform/epd_refresh.h"
#include "platform/epd_lock.h"
#include "platform/epd_lock_internal.h"
#include "ui_shell.h"
#include "ui_shell_battery.h"
#include "app_service.h"
#include "storage_file.h"
#include "system_time.h"
#include <time.h>

#define LOCK_SUMMARY_COUNT 5u
#define LOCK_UNLOCK_THRESHOLD_PCT 85
#define LOCK_INSTANT_UNLOCK_PCT 95
#define LOCK_CLOCK_WIDTH (WIDTH - 2 * epd_ui_px(24) + 1)
#define LOCK_CLOCK_HEIGHT epd_ui_px(201)
#define LOCK_CLOCK_SIZE ((unsigned)epd_ui_px(180))
#define LOCK_CLOCK_MIN_SIZE 64u

extern const lv_image_dsc_t ui_icon_flash;

typedef struct
{
    lv_obj_t *date, *clock, *battery, *percent, *flash, *summaries;
    lv_obj_t *unlock, *slide_label, *thumb;
    lv_obj_t *summary_icons[LOCK_SUMMARY_COUNT], *summary_labels[LOCK_SUMMARY_COUNT];
    lv_font_t *clock_font, *clock_fallback;
    char clock_text[32];
    unsigned clock_size, shown;
    bool clock_ready, clock_retry, clock_hour24, clock_chinese;
    uint32_t status_tick, summary_revision, catalog_revision, locale_revision, scale_revision;
    lv_indev_t *pressed_indev;
    int32_t drag_origin_x, thumb_origin_x, thumb_min_x, thumb_max_x;
    bool dragging, spring_anim, motion_held, summary_ready;
} lock_state_t;

static lock_state_t *prepared_lock;

static void lock_layout(lock_state_t *lock);

static lock_state_t *lock_state(void)
{
    return current && current->id == UI_PAGE_LOCK ? current->feature : NULL;
}

bool epd_lock_builtin_prepare(void)
{
    if (lock_state()) return true;
    if (!prepared_lock) prepared_lock = lv_malloc_zeroed(sizeof(*prepared_lock));
    return prepared_lock != NULL;
}

void epd_lock_builtin_cancel(void)
{
    lv_free(prepared_lock);
    prepared_lock = NULL;
}

bool epd_lock_builtin_ready(void)
{
    lock_state_t *lock = lock_state();
    return lock && lock->unlock && current->foreground;
}

static void thumb_anim_exec(void *var, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void lock_release_motion(lock_state_t *lock)
{
    if (!lock) return;
    if (lock->thumb) lv_anim_delete(lock->thumb, thumb_anim_exec);
    lock->spring_anim = false;
    lock->dragging = false;
    lock->pressed_indev = NULL;
    if (lock->motion_held)
    {
        lock->motion_held = false;
        epd_refresh_set_animation(false);
        epd_refresh_set_lock_hold(false);
    }
}

static void lock_reset_thumb(lock_state_t *lock)
{
    lock_release_motion(lock);
    if (lock->thumb) lv_obj_set_x(lock->thumb, lock->thumb_min_x);
    if (lock->slide_label) object_visible(lock->slide_label, true);
}

static void thumb_spring_done(lv_anim_t *anim)
{
    (void)anim;
    lock_state_t *lock = lock_state();
    if (!lock) return;
    lock->spring_anim = false;
    if (lock->thumb) lv_obj_set_x(lock->thumb, lock->thumb_min_x);
    if (lock->slide_label) object_visible(lock->slide_label, true);
    if (lock->motion_held)
    {
        lock->motion_held = false;
        epd_refresh_set_animation(false);
        epd_refresh_set_lock_hold(false);
    }
}

static void lock_spring_back(lock_state_t *lock)
{
    if (!lock->thumb) { lock_release_motion(lock); return; }
    int32_t cur_x = lv_obj_get_x(lock->thumb);
    lock->dragging = false;
    lock->pressed_indev = NULL;
    if (cur_x <= lock->thumb_min_x)
    {
        lock_reset_thumb(lock);
        return;
    }
    lock->spring_anim = true;
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, lock->thumb);
    lv_anim_set_values(&anim, cur_x, lock->thumb_min_x);
    lv_anim_set_duration(&anim, 160);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&anim, thumb_anim_exec);
    lv_anim_set_completed_cb(&anim, thumb_spring_done);
    lv_anim_start(&anim);
}

static void thumb_arrow_draw(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &area);
    int32_t cx = (area.x1 + area.x2) / 2;
    int32_t cy = (area.y1 + area.y2) / 2;
    int32_t arm = epd_ui_px(12);
    int32_t shaft = epd_ui_px(16);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = BLOOM_COLOR_PAPER;
    line.width = epd_ui_px(4);
    line.round_start = 1;
    line.round_end = 1;
    lv_layer_t *layer = lv_event_get_layer(event);
    /* Crisp classic white right-arrow glyph inside solid black thumb */
    line.p1 = (lv_point_precise_t){cx - shaft, cy};
    line.p2 = (lv_point_precise_t){cx + arm, cy};
    lv_draw_line(layer, &line);
    line.p1 = (lv_point_precise_t){cx + arm - epd_ui_px(10), cy - arm};
    line.p2 = (lv_point_precise_t){cx + arm, cy};
    lv_draw_line(layer, &line);
    line.p1 = (lv_point_precise_t){cx + arm, cy};
    line.p2 = (lv_point_precise_t){cx + arm - epd_ui_px(10), cy + arm};
    lv_draw_line(layer, &line);
}

static void lock_trigger_unlock(lock_state_t *lock, lv_indev_t *indev, bool wait_release)
{
    lock->motion_held = false;
    lock->dragging = false;
    lock->pressed_indev = NULL;
    epd_refresh_abort_animation();
    lock_release_motion(lock);
    if (wait_release && indev)
    {
        lv_indev_reset(indev, NULL);
        lv_indev_wait_release(indev);
    }
    if (!epd_lock_unlock())
    {
        if (!epd_lock_active()) pending_page = NAV_BACK;
        else lock_reset_thumb(lock);
    }
}

static void lock_slider_event(lv_event_t *event)
{
    lock_state_t *lock = lock_state();
    if (!lock || !current->foreground) return;
    lv_event_code_t code = lv_event_get_code(event);

    if (code == LV_EVENT_PRESSED)
    {
        if (current->popup || ui_shell_modal_visible() || pending_page != NAV_IDLE) return;
        lv_indev_t *indev = lv_event_get_indev(event);
        if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) return;
        lv_point_t pt;
        lv_indev_get_point(indev, &pt);
        lv_area_t track_area, thumb_area;
        lv_obj_get_coords(lock->unlock, &track_area);
        lv_obj_get_coords(lock->thumb, &thumb_area);
        /* Require grabbing near the thumb so accidental right-edge touches don't jump-unlock. */
        if (pt.x > thumb_area.x2 + epd_ui_px(56)) return;
        if (lock->spring_anim) {
            lv_anim_delete(lock->thumb, thumb_anim_exec);
            lock->spring_anim = false;
        }
        lock->dragging = true;
        lock->pressed_indev = indev;
        lock->drag_origin_x = pt.x;
        lock->thumb_origin_x = lv_obj_get_x(lock->thumb);
        if (lock->slide_label) object_visible(lock->slide_label, false);
        if (!lock->motion_held)
        {
            lock->motion_held = true;
            epd_refresh_set_lock_hold(true);
            epd_refresh_set_animation(true);
        }
        epd_refresh_request_interaction();
    }
    else if (code == LV_EVENT_PRESSING && lock->dragging && lv_event_get_indev(event) == lock->pressed_indev)
    {
        lv_point_t pt;
        lv_indev_get_point(lock->pressed_indev, &pt);
        int32_t nx = LV_CLAMP(lock->thumb_min_x, lock->thumb_origin_x + (pt.x - lock->drag_origin_x), lock->thumb_max_x);
        int32_t span = LV_MAX(1, lock->thumb_max_x - lock->thumb_min_x);
        if (!current->popup && !ui_shell_modal_visible() && pending_page == NAV_IDLE &&
            (nx - lock->thumb_min_x) * 100 >= span * LOCK_INSTANT_UNLOCK_PCT)
        {
            lock_trigger_unlock(lock, lock->pressed_indev, true);
            return;
        }
        if (lv_obj_get_x(lock->thumb) != nx)
            lv_obj_set_x(lock->thumb, nx);
    }
    else if (code == LV_EVENT_RELEASED && lock->dragging && lv_event_get_indev(event) == lock->pressed_indev)
    {
        int32_t cur_x = lv_obj_get_x(lock->thumb);
        int32_t span = LV_MAX(1, lock->thumb_max_x - lock->thumb_min_x);
        bool unlocked = !current->popup && !ui_shell_modal_visible() && pending_page == NAV_IDLE &&
                        (cur_x - lock->thumb_min_x) * 100 >= span * LOCK_UNLOCK_THRESHOLD_PCT;
        if (unlocked)
            lock_trigger_unlock(lock, lock->pressed_indev, false);
        else
            lock_spring_back(lock);
    }
    else if (code == LV_EVENT_PRESS_LOST && lock->dragging)
    {
        lock_spring_back(lock);
    }
}

static void lock_summaries(lock_state_t *lock)
{
    if (storage_changing()) return;
    uint32_t catalog = app_catalog_revision();
    bool catalog_ok = true;
    if (!lock->summary_ready || lock->catalog_revision != catalog) catalog_ok = app_catalog_refresh();
    uint32_t revision = epd_app_summary_revision();
    unsigned shown = 0;
    bool text_ok = true;
    for (unsigned i = 0; i < app_catalog_count() && shown < LOCK_SUMMARY_COUNT; ++i)
    {
        const epd_app_entry_t *entry = app_catalog_get(i);
        char summary[256];
        if (!entry || !epd_app_summary_read(entry->id, summary, sizeof(summary)) || !summary[0]) continue;
        app_icon_bind(lock->summary_icons[shown], entry, epd_ui_px(56), NULL);
        text_ok &= text_update(lock->summary_labels[shown], summary);
        ++shown;
    }
    bool layout_changed = lock->shown != shown;
    lock->shown = shown;
    object_visible(lock->summaries, shown != 0);
    for (unsigned i = 0; i < LOCK_SUMMARY_COUNT; ++i)
    {
        object_visible(lock->summary_icons[i], i < shown);
        object_visible(lock->summary_labels[i], i < shown);
        if (i >= shown) epd_app_image_release(lock->summary_icons[i]);
    }
    if (layout_changed) lock_layout(lock);
    lock->summary_ready = catalog_ok && text_ok;
    if (lock->summary_ready)
    {
        lock->summary_revision = revision;
        lock->catalog_revision = catalog;
    }
}

static int32_t lock_clock_width(const lv_font_t *font, bool hour24, bool chinese, int32_t *bottom)
{
    int32_t hour_width = 0, minute_width = 0, overhang = 0;
    *bottom = 0;
    const uint32_t letters[] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', ':', '-',
                               ' ', chinese ? 0x4e0a : 'A', chinese ? 0x4e0b : 'P',
                               chinese ? 0x5348 : 'M'};
    for (unsigned i = 0; i < (hour24 ? 12u : sizeof(letters) / sizeof(letters[0])); ++i)
    {
        lv_font_glyph_dsc_t glyph;
        if (!lv_font_get_glyph_dsc(font, &glyph, letters[i], 0) ||
            glyph.is_placeholder || glyph.resolved_font != font) return 0;
        overhang = LV_MAX(overhang, -glyph.ofs_x);
        overhang = LV_MAX(overhang, glyph.ofs_x + (int32_t)glyph.box_w - glyph.adv_w);
        if (glyph.box_w && glyph.box_h)
        {
            int32_t y = font->line_height - font->base_line - glyph.ofs_y;
            if (y - glyph.box_h < 0) return 0;
            *bottom = LV_MAX(*bottom, y);
        }
    }
    lv_point_t extent;
    char text[32];
    for (unsigned period = 0; period < (hour24 ? 1u : 2u); ++period)
    {
        const char *prefix = hour24 ? "" : chinese ? (period ? "下午 " : "上午 ") :
                                                                  (period ? "PM " : "AM ");
        for (unsigned hour = hour24 ? 0u : 1u; hour < (hour24 ? 24u : 13u); ++hour)
        {
            snprintf(text, sizeof(text), "%s%02u:", prefix, hour);
            lv_text_get_size(&extent, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            hour_width = LV_MAX(hour_width, extent.x);
        }
    }
    for (unsigned minute = 0; minute < 60; ++minute)
    {
        snprintf(text, sizeof(text), "%02u", minute);
        lv_text_get_size(&extent, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        minute_width = LV_MAX(minute_width, extent.x);
    }
    lv_text_get_size(&extent, "--:--", font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return *bottom ? LV_MAX(hour_width + minute_width, extent.x) + 2 * overhang : 0;
}

static void lock_clock_layout(lock_state_t *lock, bool hour24, bool chinese)
{
    if (lock->clock_ready && lock->clock_hour24 == hour24 && lock->clock_chinese == chinese) return;
    lv_font_t *font = NULL, *fallback = NULL;
    unsigned size = LOCK_CLOCK_SIZE;
    bool fitted = false;
    while (size >= LOCK_CLOCK_MIN_SIZE)
    {
        uint32_t identity;
        font = size == lock->clock_size ? lock->clock_font :
            ui_font_reader_create(0, size, 1, &identity, &fallback);
        if (!font) break;
        int32_t bottom;
        int32_t width = lock_clock_width(font, hour24, chinese, &bottom);
        if (width && width <= LOCK_CLOCK_WIDTH && bottom <= LOCK_CLOCK_HEIGHT)
        {
            fitted = true;
            break;
        }
        unsigned next = width ? LV_MIN(size * LOCK_CLOCK_WIDTH / (unsigned)width,
                                      size * LOCK_CLOCK_HEIGHT / (unsigned)bottom) : 0;
        if (font != lock->clock_font)
        {
            ui_font_reader_destroy(font);
            ui_font_reader_destroy(fallback);
        }
        font = fallback = NULL;
        if (!next || size == LOCK_CLOCK_MIN_SIZE) break;
        size = LV_MAX(LOCK_CLOCK_MIN_SIZE, LV_MIN(size - 1, next));
    }
    if (!fitted)
    {
        int32_t bottom = 0;
        int32_t width = lock->clock_font ? lock_clock_width(lock->clock_font, hour24, chinese, &bottom) : 0;
        font = width && width <= LOCK_CLOCK_WIDTH && bottom <= LOCK_CLOCK_HEIGHT ?
               lock->clock_font : NULL;
        size = font ? lock->clock_size : 0;
    }
    const lv_font_t *display_font = font ? font : ui_font_temperature();
    lv_font_t *old_font = lock->clock_font, *old_fallback = lock->clock_fallback;
    lv_obj_set_style_text_font(lock->clock, display_font, 0);
    lv_obj_set_style_pad_top(lock->clock, size == LOCK_CLOCK_SIZE ? 0 :
                           LV_MAX(0, (LOCK_CLOCK_HEIGHT - display_font->line_height) / 2), 0);
    if (font != old_font)
    {
        lock->clock_font = font;
        lock->clock_fallback = fallback;
        lv_draw_wait_for_finish();
        ui_font_reader_destroy(old_font);
        ui_font_reader_destroy(old_fallback);
    }
    lock->clock_size = size;
    lock->clock_hour24 = hour24;
    lock->clock_chinese = chinese;
    lock->clock_ready = true;
    lock->clock_retry = !fitted;
}

static void lock_clock_update(lock_state_t *lock)
{
    system_time_settings_t settings;
    system_time_get_settings(&settings);
    const char *locale = epd_locale_get();
    char text[sizeof(lock->clock_text)];
    system_time_format(system_time_get_utc(), locale, false, text, sizeof(text));
    lock_clock_layout(lock, settings.hour24, !strncmp(locale, "zh", 2));
    if (strcmp(lock->clock_text, text))
    {
        lv_draw_wait_for_finish();
        memcpy(lock->clock_text, text, strlen(text) + 1);
        lv_label_set_text_static(lock->clock, lock->clock_text);
    }
}

static void lock_layout(lock_state_t *lock)
{
    if (lock->scale_revision != epd_ui_scale_revision())
        lock->clock_ready = false;

    const lv_font_t *date_font = epd_app_font_role(EPD_FONT_HEADLINE);
    const lv_font_t *summary_font = epd_app_font_role(EPD_FONT_SUBTITLE);
    const lv_font_t *slide_font = epd_app_font_role(EPD_FONT_SMALL);

    /* Classic Horizontal Slide-to-Unlock Pill Track at bottom.
     * LVGL positions children inside the border box (inner_w x inner_h). */
    int track_w = LV_MIN(epd_ui_px(520), WIDTH - epd_ui_px(96));
    int track_h = epd_ui_touch(88);
    int track_x = (WIDTH - track_w) / 2;
    int track_y = HEIGHT - epd_ui_px(48) - track_h;
    int track_bw = 2;
    int inner_w = track_w - 2 * track_bw;
    int inner_h = track_h - 2 * track_bw;
    int pad = epd_ui_px(6);
    int thumb_w = epd_ui_px(108);
    int thumb_h = inner_h - 2 * pad;
    int thumb_y = (inner_h - thumb_h) / 2;

    int pitch = LV_MAX(epd_ui_px(lock->shown > 3 ? 64 : 84), summary_font->line_height + epd_ui_px(16));
    int summary_h = lock->shown ? (int)lock->shown * pitch + epd_ui_px(32) : 0;
    int summary_y = LV_MIN(epd_ui_px(672), track_y - epd_ui_px(28) - summary_h);
    int battery_y = LV_MIN(epd_ui_px(524), summary_y - epd_ui_px(32 + 51));
    int clock_y = LV_MIN(epd_ui_px(290), battery_y - epd_ui_px(32) - LOCK_CLOCK_HEIGHT);
    int date_h = LV_MAX(epd_ui_px(68), date_font->line_height);

    lv_obj_set_style_text_font(lock->date, date_font, 0);
    lv_obj_set_pos(lock->date, epd_ui_px(24), clock_y - date_h - epd_ui_px(8));
    lv_obj_set_size(lock->date, LOCK_CLOCK_WIDTH, date_h);

    lv_obj_set_pos(lock->clock, epd_ui_px(24), clock_y);
    lv_obj_set_size(lock->clock, LOCK_CLOCK_WIDTH, LOCK_CLOCK_HEIGHT);

    lv_obj_set_y(lock->battery, battery_y);
    ui_shell_battery_layout(lock->battery, lock->percent, ui_font_title(),
                           epd_ui_px(91), epd_ui_px(51), epd_ui_px(8));
    lv_obj_set_y(lock->flash, battery_y);
    lv_obj_set_size(lock->flash, epd_ui_px(50), epd_ui_px(50));

    /* Option A Summary Card (#EEEEEE + 1px #666666, R=24) */
    lv_obj_set_pos(lock->summaries, epd_ui_px(24), summary_y);
    lv_obj_set_size(lock->summaries, LOCK_CLOCK_WIDTH, summary_h);
    bloom_style_card(lock->summaries, BLOOM_RADIUS_CARD);
    for (unsigned i = 0; i < LOCK_SUMMARY_COUNT; ++i)
    {
        int y = epd_ui_px(16) + (int)i * pitch;
        lv_obj_set_pos(lock->summary_icons[i], epd_ui_px(28), y + (pitch - epd_ui_px(56)) / 2);
        lv_obj_set_size(lock->summary_icons[i], epd_ui_px(56), epd_ui_px(56));
        lv_obj_set_style_text_font(lock->summary_labels[i], summary_font, 0);
        lv_obj_set_pos(lock->summary_labels[i], epd_ui_px(108), y + (pitch - summary_font->line_height) / 2);
        lv_obj_set_size(lock->summary_labels[i], LOCK_CLOCK_WIDTH - epd_ui_px(140), summary_font->line_height);
    }

    /* Slide-to-Unlock Geometry */
    lv_obj_set_pos(lock->unlock, track_x, track_y);
    lv_obj_set_size(lock->unlock, track_w, track_h);
    lv_obj_set_ext_click_area(lock->unlock, epd_ui_px(20));

    lv_obj_set_style_text_font(lock->slide_label, slide_font, 0);
    text_update(lock->slide_label, epd_get_str(shell_slide_unlock));
    int label_x = pad + thumb_w;
    lv_obj_set_pos(lock->slide_label, label_x, (inner_h - slide_font->line_height) / 2);
    lv_obj_set_size(lock->slide_label, LV_MAX(1, inner_w - label_x - epd_ui_px(20)), slide_font->line_height);

    lock->thumb_min_x = pad;
    lock->thumb_max_x = LV_MAX(pad, inner_w - thumb_w - pad);
    lv_obj_set_size(lock->thumb, thumb_w, thumb_h);
    lv_obj_set_y(lock->thumb, thumb_y);
    if (!lock->dragging && !lock->spring_anim)
        lv_obj_set_x(lock->thumb, lock->thumb_min_x);

    lv_area_t status_area = {0, clock_y - date_h - epd_ui_px(12), WIDTH - 1, battery_y + epd_ui_px(63)};
    epd_refresh_status_area(current->screen, &status_area);
    lock->scale_revision = epd_ui_scale_revision();
}

static void lock_status(lock_state_t *lock)
{
    launcher_status_t snapshot = status;
    epd_refresh_status_begin();
    lock_clock_update(lock);
    struct tm calendar;
    char date[96];
    if (system_time_get_local(&calendar) &&
        calendar.tm_wday >= 0 && calendar.tm_wday < 7)
    {
        static const lv_ext_str_id_t weekdays[] = {
            LV_EXT_STR_ID(platform_weekday_sun), LV_EXT_STR_ID(platform_weekday_mon),
            LV_EXT_STR_ID(platform_weekday_tue), LV_EXT_STR_ID(platform_weekday_wed),
            LV_EXT_STR_ID(platform_weekday_thu), LV_EXT_STR_ID(platform_weekday_fri),
            LV_EXT_STR_ID(platform_weekday_sat)
        };
        EPD_FMT_platform_lock_date(date, sizeof(date), (unsigned)calendar.tm_mon + 1,
                                   (unsigned)calendar.tm_mday, LV_EXT_STR_GET(weekdays[calendar.tm_wday]));
    }
    else snprintf(date, sizeof(date), "---- -- --");
    text_update(lock->date, date);
    text_update(lock->slide_label, epd_get_str(shell_slide_unlock));
    ui_shell_battery_text(lock->percent, snapshot.battery_percent);
    int group_width = epd_ui_px(snapshot.charging ? 149 : 91);
    int x = (WIDTH - group_width + 1) / 2;
    lv_obj_set_x(lock->battery, x);
    lv_obj_set_x(lock->flash, x + epd_ui_px(99));
    object_visible(lock->flash, snapshot.charging);
    epd_refresh_status_end();
    lock->locale_revision = epd_locale_revision();
    lock->status_tick = lv_tick_get();
}

void lock_resume(void)
{
    lock_state_t *lock = lock_state();
    if (!lock) return;
    lock_reset_thumb(lock);
    if (lock->clock_retry) lock->clock_ready = false;
    lock_layout(lock);
    lock_status(lock);
    lock_summaries(lock);
}

void lock_pause(void)
{
    lock_state_t *lock = lock_state();
    if (!lock) return;
    lock_reset_thumb(lock);
    for (unsigned i = 0; i < LOCK_SUMMARY_COUNT; ++i) epd_app_image_release(lock->summary_icons[i]);
    lock->summary_ready = false;
}

void lock_stop(void)
{
    lock_state_t *lock = lock_state();
    if (!lock) return;
    lock_pause();
    lv_draw_wait_for_finish();
    lv_obj_delete(lock->clock);
    lv_obj_delete(lock->date);
    lv_obj_remove_event_cb(lock->unlock, lock_slider_event);
    ui_font_reader_destroy(lock->clock_font);
    ui_font_reader_destroy(lock->clock_fallback);
    lv_free(lock);
    current->feature = NULL;
}

void lock_process(void)
{
    lock_state_t *lock = lock_state();
    if (!lock || !current->foreground) return;
    if (lock->scale_revision != epd_ui_scale_revision())
    {
        lock_layout(lock);
        lock_status(lock);
    }
    if (lock->dragging || lock->spring_anim) return;
    if (!lv_refreshing_done() || !epd_refresh_update_due()) return;
    if (lv_tick_elaps(lock->status_tick) >= 1000 || lock->locale_revision != epd_locale_revision())
        lock_status(lock);
    if (!lock->summary_ready || lock->summary_revision != epd_app_summary_revision() ||
        lock->catalog_revision != app_catalog_revision()) lock_summaries(lock);
}

void lock_create(lv_obj_t *screen)
{
    lock_state_t *lock = prepared_lock ? prepared_lock : lv_malloc_zeroed(sizeof(*lock));
    prepared_lock = NULL;
    current->feature = lock;
    if (!lock)
    {
        centered_label_i18n(screen, LV_EXT_STR_ID(platform_no_memory), MARGIN, 300, CONTENT_WIDTH, ui_font_body());
        return;
    }
    lock->date = centered_label(screen, "", 49, 216, 587, epd_app_font_role(EPD_FONT_HEADLINE));
    lv_obj_set_height(lock->date, 78);
    lock->clock = centered_label(screen, "", 24, 294, LOCK_CLOCK_WIDTH, ui_font_temperature());
    lv_label_set_long_mode(lock->clock, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_letter_space(lock->clock, 0, 0);
    lv_obj_set_height(lock->clock, LOCK_CLOCK_HEIGHT);

    lock->battery = panel_create(screen, 0, 527, 91, 51);
    lv_obj_remove_flag(lock->battery, LV_OBJ_FLAG_CLICKABLE);
    lock->percent = centered_label(lock->battery, "", 3, 4, 78, ui_font_title());
    lv_obj_set_height(lock->percent, ui_font_title()->line_height);
    lv_obj_center(lock->percent);
    lock->flash = icon_create(screen, &ui_icon_flash, 0, 527);
    lv_obj_set_size(lock->flash, 50, 50);
    lv_image_set_inner_align(lock->flash, LV_IMAGE_ALIGN_CONTAIN);

    lock->summaries = panel_create(screen, 24, 672, 637, 308);
    lv_obj_remove_flag(lock->summaries, LV_OBJ_FLAG_CLICKABLE);
    bloom_style_card(lock->summaries, BLOOM_RADIUS_CARD);
    for (unsigned i = 0; i < LOCK_SUMMARY_COUNT; ++i)
    {
        lock->summary_icons[i] = icon_create(lock->summaries, &ui_icon_quick, 28, 0);
        lv_image_set_inner_align(lock->summary_icons[i], LV_IMAGE_ALIGN_CONTAIN);
        lock->summary_labels[i] = label_create(lock->summaries, "", 108, 0, 482, epd_app_font_role(EPD_FONT_SUBTITLE));
        lv_label_set_long_mode(lock->summary_labels[i], LV_LABEL_LONG_DOT);
        lv_obj_set_height(lock->summary_labels[i], 46);
    }

    /* Classic Original iPhone Horizontal 42 Hz Slide-to-Unlock */
    lock->unlock = panel_create(screen, 82, 1080, 520, 88);
    lv_obj_set_style_bg_color(lock->unlock, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_bg_opa(lock->unlock, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(lock->unlock, BLOOM_COLOR_INK, 0);
    lv_obj_set_style_border_width(lock->unlock, 2, 0);
    lv_obj_set_style_radius(lock->unlock, LV_RADIUS_CIRCLE, 0);
    lv_obj_add_flag(lock->unlock, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(lock->unlock, LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(lock->unlock, lock_slider_event, LV_EVENT_ALL, NULL);

    lock->slide_label = centered_label(lock->unlock, epd_get_str(shell_slide_unlock), 115, 28, 380,
                                       epd_app_font_role(EPD_FONT_SMALL));
    lv_obj_set_style_text_color(lock->slide_label, BLOOM_COLOR_INK_SUB, 0);
    lv_obj_remove_flag(lock->slide_label, LV_OBJ_FLAG_CLICKABLE);

    lock->thumb = panel_create(lock->unlock, 6, 6, 108, 72);
    lv_obj_set_style_bg_color(lock->thumb, BLOOM_COLOR_INK, 0);
    lv_obj_set_style_bg_opa(lock->thumb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(lock->thumb, 0, 0);
    lv_obj_set_style_radius(lock->thumb, LV_RADIUS_CIRCLE, 0);
    lv_obj_remove_flag(lock->thumb, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(lock->thumb, thumb_arrow_draw, LV_EVENT_DRAW_MAIN, NULL);

    lv_area_t status_area = {0, 200, WIDTH - 1, 590};
    epd_refresh_status_area(screen, &status_area);
    lock_resume();
}
