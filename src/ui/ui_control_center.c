#include "storage_internal.h"
#include "platform/epd_system_internal.h"
#include "storage_file.h"
#include "platform/app_image.h"
#include "platform/app_icon_cache.h"
#include "platform/epd_locale.h"
#include "bloom_style.h"
#include "ui_control_center.h"
#include "ui_shell.h"
#include "ui_navigation.h"
#include "ui_settings.h"
#include "ui_internal.h"
#include "frontlight.h"
#ifdef RT_USING_WIFI
#include "portal.h"
#include "wlan_service.h"
#endif
#ifndef _WIN32
#include "bt_pan.h"
#endif
#include "platform/epd_app.h"
#include "platform/epd_refresh.h"
#include "platform/epd_system.h"
#include "platform/epd_sound.h"
#include "platform/epd_i18n.h"
#include "platform/epd_input.h"
#include "platform/app_catalog.h"
#include "platform/app_recovery.h"
#include "icons/ui_icons.h"
#include <rtdevice.h>
#include "mem_section.h"
#include <stdio.h>
#include <string.h>

enum {
    SCREEN_W = 684,
    SCREEN_H = 1216,
    NOTICE_ROWS = 8,
    TILE_COUNT = 6,
    CONTROLS_NOTICE_PREVIEW = 2
};

typedef enum {
    TILE_WIFI = 0,
    TILE_BT,
    TILE_TONE,
    TILE_REFRESH,
    TILE_PORTAL,
    TILE_TOUCH_GUARD
} tile_id_t;

typedef enum {
    ACTION_NONE,
    ACTION_CLOSE,
    ACTION_CONTROLS,
    ACTION_NOTICES,
    ACTION_LOCK,
    ACTION_SETTINGS,
    ACTION_WIFI,
    ACTION_BLUETOOTH,
    ACTION_WIFI_SETTINGS,
    ACTION_BT_SETTINGS,
    ACTION_TONE_CYCLE,
    ACTION_FRONTLIGHT_PAGE,
    ACTION_FULL_REFRESH,
    ACTION_PORTAL_OPEN,
    ACTION_TOUCH_GUARD,
    ACTION_LIGHT_TOGGLE,
    ACTION_VOLUME_TOGGLE,
    ACTION_PREVIOUS,
    ACTION_PLAY,
    ACTION_NEXT,
    ACTION_OPEN_NOTICE,
    ACTION_DISMISS_NOTICE,
    ACTION_CLEAR_ALL_NOTICES,
    ACTION_PAGE_PREV,
    ACTION_PAGE_NEXT
} action_t;

typedef struct {
    lv_obj_t *panel, *badge, *icon, *title, *sub;
    bool active, styled;
} tile_t;

typedef struct {
    lv_obj_t *panel, *icon, *name, *text, *remove;
    char app_id[EPD_SYSTEM_APP_ID_SIZE], id[EPD_NOTIFICATION_ID_SIZE];
    bool populated;
} notice_row_t;

typedef struct {
    lv_obj_t *root, *content, *error, *empty;
    lv_obj_t *tabs[2], *tab_labels[2], *tab_bars[2];
    lv_obj_t *lock, *settings, *clear_all;
    tile_t tiles[TILE_COUNT];
    lv_obj_t *light_slider, *volume_slider;
    lv_obj_t *light_button, *volume_button;
    lv_obj_t *light_value, *volume_value;
    lv_obj_t *media_panel, *media_badge, *media_icon, *artist, *title;
    lv_obj_t *previous, *play, *next, *play_icon;
    lv_obj_t *pager, *page_prev, *page_label, *page_next;
    lv_obj_t *handle;
    notice_row_t rows[NOTICE_ROWS];
    epd_media_t media;
    char media_navigation[EPD_SYSTEM_APP_ID_SIZE];
    bool notifications, visible, has_media, dirty, failed, text_retry;
    bool light_dragging, volume_dragging;
    size_t page, total, page_rows;
    int page_delta;
    int light_preview_req, light_commit_req, volume_commit_req;
    unsigned light_percent, light_restore, volume_level, volume_max, layout_volume_max;
    frontlight_mode_t light_mode;
    bool light_available, light_mode_available, light_save_failed, volume_muted;
    uint32_t notices_revision, media_revision, locale_revision, catalog_revision, scale_revision;
    char wifi_sub[40], bt_sub[48];
    uint8_t wifi_sub_state, bt_sub_state;
    rt_tick_t radio_poll_tick;
    bool radio_polled;
    action_t action;
    char action_app[EPD_SYSTEM_APP_ID_SIZE], action_id[EPD_NOTIFICATION_ID_SIZE];
} center_t;

L2_RET_BSS_SECT_BEGIN(control_center_views)
static center_t views[2] L2_RET_BSS_SECT(control_center_views);
static struct {
    lv_obj_t *screen;
    lv_style_value_t opacity;
    bool had_opacity;
} covered_page L2_RET_BSS_SECT(control_center_views);
L2_RET_BSS_SECT_END
static center_t *selected = &views[0];
static void tile_refresh_draw(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    int32_t cx = (area.x1 + area.x2) / 2;
    int32_t cy = (area.y1 + area.y2) / 2;
    int32_t r = LV_MAX(epd_ui_px(10), (lv_area_get_width(&area) * 29) / 100);

    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.color = BLOOM_COLOR_INK;
    arc.width = epd_ui_px(3);
    arc.rounded = 1;
    arc.center.x = cx;
    arc.center.y = cy;
    arc.radius = (uint16_t)r;
    arc.start_angle = 35;
    arc.end_angle = 320;
    lv_draw_arc(layer, &arc);

    int32_t tip_x = cx + (r * 77) / 100;
    int32_t tip_y = cy - (r * 64) / 100;
    int32_t head = LV_MAX(epd_ui_px(6), r / 2);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = BLOOM_COLOR_INK;
    line.width = epd_ui_px(3);
    line.round_start = 1;
    line.round_end = 1;
    line.p1 = (lv_point_precise_t){tip_x, tip_y};
    line.p2 = (lv_point_precise_t){tip_x, tip_y - head};
    lv_draw_line(layer, &line);
    line.p2 = (lv_point_precise_t){tip_x - head, tip_y};
    lv_draw_line(layer, &line);
}

static void tile_touch_guard_draw(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    int32_t cx = (area.x1 + area.x2) / 2;
    int32_t cy = (area.y1 + area.y2) / 2;
    int32_t rw = LV_MAX(epd_ui_px(18), (lv_area_get_width(&area) * 38) / 100);
    int32_t rh = LV_MAX(epd_ui_px(24), (lv_area_get_height(&area) * 52) / 100);

    lv_area_t scr = {cx - rw / 2, cy - rh / 2, cx + rw / 2, cy + rh / 2};
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_opa = LV_OPA_TRANSP;
    rect.border_color = BLOOM_COLOR_INK;
    rect.border_width = epd_ui_px(2);
    rect.radius = epd_ui_px(5);
    lv_draw_rect(layer, &rect, &scr);

    lv_draw_arc_dsc_t ring;
    lv_draw_arc_dsc_init(&ring);
    ring.color = BLOOM_COLOR_INK_SUB;
    ring.width = epd_ui_px(2);
    ring.center.x = cx;
    ring.center.y = cy;
    ring.radius = (uint16_t)LV_MAX(epd_ui_px(4), rw / 4);
    ring.start_angle = 0;
    ring.end_angle = 360;
    lv_draw_arc(layer, &ring);

    int32_t sx = rw / 2 + epd_ui_px(4);
    int32_t sy = rh / 2 + epd_ui_px(1);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.round_start = 1;
    line.round_end = 1;
    line.color = BLOOM_COLOR_PAPER;
    line.width = epd_ui_px(6);
    line.p1 = (lv_point_precise_t){cx - sx, cy - sy};
    line.p2 = (lv_point_precise_t){cx + sx, cy + sy};
    lv_draw_line(layer, &line);

    line.color = BLOOM_COLOR_INK;
    line.width = epd_ui_px(3);
    lv_draw_line(layer, &line);
}

#define center (*selected)

static int center_storage_init(void)
{
    memset(views, 0, sizeof(views));
    memset(&covered_page, 0, sizeof(covered_page));
    return RT_EOK;
}
INIT_COMPONENT_EXPORT(center_storage_init);

static void build(void);
static void center_layout(void);

static void covered_page_deleted(lv_event_t *event)
{
    if (lv_event_get_target(event) == covered_page.screen) covered_page.screen = NULL;
}

static void page_draw_restore(void)
{
    lv_obj_t *screen = covered_page.screen;
    covered_page.screen = NULL;
    if (!screen) return;
    lv_obj_remove_event_cb(screen, covered_page_deleted);
    if (covered_page.had_opacity)
        lv_obj_set_local_style_prop(screen, LV_STYLE_OPA_LAYERED, covered_page.opacity, 0);
    else
        lv_obj_remove_local_style_prop(screen, LV_STYLE_OPA_LAYERED, 0);
}

static void page_draw_suspend(void)
{
    lv_obj_t *screen = lv_screen_active();
    if (covered_page.screen == screen) return;
    page_draw_restore();
    if (!screen || !lv_obj_add_event_cb(screen, covered_page_deleted, LV_EVENT_DELETE, NULL)) return;
    covered_page.had_opacity = lv_obj_get_local_style_prop(screen, LV_STYLE_OPA_LAYERED,
        &covered_page.opacity, 0) == LV_STYLE_RES_FOUND;
    covered_page.screen = screen;
    lv_obj_set_style_opa_layered(screen, LV_OPA_TRANSP, 0);
}

static void center_text(lv_obj_t *label, const char *text)
{
    if (!label) return;
    if (!epd_app_text(label, text ? text : "")) center.text_retry = true;
}

static const epd_app_entry_t *catalog_entry(const char *id)
{
    return app_icon_find_entry(id);
}

static bool consume_move(const epd_input_event_t *events, unsigned count)
{ (void)events; (void)count; return true; }

static bool consume_key(uint32_t key)
{
    if (key == LV_KEY_ESC) center.action = ACTION_CLOSE;
    return true;
}

static const epd_input_ops_t center_keys = {.move = consume_move, .key = consume_key};

static void disable(lv_obj_t *obj, bool disabled)
{
    if (!obj) return;
    if (disabled != lv_obj_has_state(obj, LV_STATE_DISABLED))
    {
        if (disabled) lv_obj_add_state(obj, LV_STATE_DISABLED);
        else lv_obj_remove_state(obj, LV_STATE_DISABLED);
        lv_obj_t *image = lv_obj_get_child(obj, 0);
        if (image && lv_obj_check_type(image, &lv_image_class))
            lv_obj_set_style_image_opa(image, disabled ? LV_OPA_60 : LV_OPA_COVER, 0);
    }
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *obj = epd_app_panel(parent, x, y, w, h);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    return obj;
}

static void picture_fit(lv_obj_t *image, int side)
{
    lv_obj_set_size(image, side, side);
    lv_image_set_inner_align(image, LV_IMAGE_ALIGN_CONTAIN);
}

static lv_obj_t *picture(lv_obj_t *parent, const lv_image_dsc_t *src, int x, int y, int side)
{
    lv_obj_t *image = epd_app_icon(parent, src, x, y);
    lv_obj_remove_flag(image, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(image, LV_OBJ_FLAG_GESTURE_BUBBLE);
    picture_fit(image, side);
    return image;
}

static void action_event(lv_event_t *event)
{
    action_t action = (action_t)(uintptr_t)lv_event_get_user_data(event);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_SHORT_CLICKED) center.action = action;
    else if (code == LV_EVENT_LONG_PRESSED)
    {
        if (action == ACTION_WIFI) center.action = ACTION_WIFI_SETTINGS;
        else if (action == ACTION_BLUETOOTH) center.action = ACTION_BT_SETTINGS;
        else if (action == ACTION_TONE_CYCLE) center.action = ACTION_FRONTLIGHT_PAGE;
    }
}

static void click_action_event(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED)
        center.action = (action_t)(uintptr_t)lv_event_get_user_data(event);
}

static lv_obj_t *icon_button(lv_obj_t *parent, const lv_image_dsc_t *src,
                             int side, bool card, action_t action)
{
    lv_obj_t *button = box(parent, 0, 0, 1, 1);
    if (card) bloom_style_card(button, BLOOM_RADIUS_CTRL);
    else {
        lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(button, BLOOM_COLOR_SURFACE_MID, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_radius(button, epd_ui_px(BLOOM_RADIUS_CTRL), 0);
    }
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *img = picture(button, src, 0, 0, side);
    lv_obj_center(img);
    lv_obj_add_event_cb(button, action_event, LV_EVENT_ALL, (void *)(uintptr_t)action);
    return button;
}

static void tile_create(tile_t *t, lv_obj_t *parent, const lv_image_dsc_t *icon_src,
                        lv_event_cb_t vector_cb, action_t action)
{
    t->panel = box(parent, 0, 0, 1, 1);
    bloom_style_card(t->panel, BLOOM_RADIUS_CARD);
    lv_obj_add_flag(t->panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(t->panel, action_event, LV_EVENT_ALL, (void *)(uintptr_t)action);

    t->badge = box(t->panel, 0, 0, 1, 1);
    lv_obj_remove_flag(t->badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(t->badge, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_bg_opa(t->badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(t->badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(t->badge, 1, 0);
    lv_obj_set_style_border_color(t->badge, BLOOM_COLOR_BORDER_CRISP, 0);

    if (icon_src) {
        t->icon = picture(t->badge, icon_src, 0, 0, epd_ui_px(34));
        lv_obj_center(t->icon);
    } else {
        t->icon = NULL;
        if (vector_cb) lv_obj_add_event_cb(t->badge, vector_cb, LV_EVENT_DRAW_MAIN_END, NULL);
    }

    t->title = epd_app_label(t->panel, "", 0, 0, 1, epd_app_font_role(EPD_FONT_BODY));
    lv_label_set_long_mode(t->title, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(t->title, LV_OBJ_FLAG_CLICKABLE);

    t->sub = epd_app_label(t->panel, "", 0, 0, 1, epd_app_font_role(EPD_FONT_CAPTION));
    lv_label_set_long_mode(t->sub, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(t->sub, LV_OBJ_FLAG_CLICKABLE);
    t->active = false;
    t->styled = false;
}

static void tile_set_active(tile_t *t, bool active)
{
    if (!t->panel) return;
    if (t->styled && t->active == active) return;
    t->styled = true;
    t->active = active;
    if (active) {
        lv_obj_set_style_bg_color(t->panel, BLOOM_COLOR_INK, 0);
        lv_obj_set_style_bg_color(t->panel, BLOOM_COLOR_INK_PRESS, LV_STATE_PRESSED);
        lv_obj_set_style_border_color(t->panel, BLOOM_COLOR_INK, 0);
        lv_obj_set_style_border_width(t->panel, 1, 0);
        lv_obj_set_style_border_width(t->badge, 0, 0);
        lv_obj_set_style_text_color(t->title, BLOOM_COLOR_PAPER, 0);
        lv_obj_set_style_text_color(t->sub, BLOOM_COLOR_SURFACE_MID, 0);
    } else {
        lv_obj_set_style_bg_color(t->panel, BLOOM_COLOR_PAPER, 0);
        lv_obj_set_style_bg_color(t->panel, BLOOM_COLOR_SURFACE_LOW, LV_STATE_PRESSED);
        lv_obj_set_style_border_color(t->panel, BLOOM_COLOR_BORDER_CRISP, 0);
        lv_obj_set_style_border_width(t->panel, 1, 0);
        lv_obj_set_style_border_width(t->badge, 1, 0);
        lv_obj_set_style_text_color(t->title, BLOOM_COLOR_INK, 0);
        lv_obj_set_style_text_color(t->sub, BLOOM_COLOR_INK_MUTED, 0);
    }
}

static void light_slider_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    lv_obj_t *s = lv_event_get_current_target_obj(event);
    int val = (int)lv_slider_get_value(s);
    if (code == LV_EVENT_PRESSED) {
        center.light_dragging = true;
    } else if (code == LV_EVENT_VALUE_CHANGED) {
        center.light_preview_req = val;
        char txt[16];
        if (val > 0) snprintf(txt, sizeof(txt), "%d%%", val);
        else snprintf(txt, sizeof(txt), "%s", epd_get_str(center_off));
        center_text(center.light_value, txt);
        if (!center.light_dragging) center.light_commit_req = val;
    } else if (code == LV_EVENT_RELEASED) {
        center.light_dragging = false;
        center.light_commit_req = val;
    } else if (code == LV_EVENT_PRESS_LOST) {
        center.light_dragging = false;
        frontlight_cancel_preview();
        center.light_preview_req = -1;
    }
}

static void volume_slider_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    lv_obj_t *s = lv_event_get_current_target_obj(event);
    int val = (int)lv_slider_get_value(s);
    if (code == LV_EVENT_PRESSED) {
        center.volume_dragging = true;
    } else if (code == LV_EVENT_VALUE_CHANGED) {
        unsigned pct = center.volume_max ? ((unsigned)val * 100u + center.volume_max / 2u) / center.volume_max : 0;
        char txt[16];
        snprintf(txt, sizeof(txt), "%u%%", pct);
        center_text(center.volume_value, txt);
        if (!center.volume_dragging) center.volume_commit_req = val;
    } else if (code == LV_EVENT_RELEASED) {
        center.volume_dragging = false;
        center.volume_commit_req = val;
    } else if (code == LV_EVENT_PRESS_LOST) {
        center.volume_dragging = false;
    }
}

static void read_controls(void)
{
    frontlight_snapshot_t light;
    frontlight_get(&light);
    center.light_save_failed = light.store_status == FRONTLIGHT_STORE_SAVE_ERROR;
    center.light_available = light.available && !light.locked;
    center.light_mode_available = light.available && light.mode_available && light.preference_valid && !light.locked;
    center.light_mode = light.mode;
    center.light_percent = light.output_valid ? (unsigned)light.output_percent : 0;
    if (center.light_percent > 100) center.light_percent = 100;
    if (center.light_percent > 0) center.light_restore = center.light_percent;

    epd_sound_snapshot_t sound = {0};
    epd_sound_read(&sound);
    center.volume_max = sound.initialized && sound.available && sound.output_ready ? sound.max_level : 0;
    center.volume_level = center.volume_max ? ((unsigned)sound.volume[EPD_SOUND_MASTER] * center.volume_max + 50u) / 100u : 0;
    center.volume_muted = sound.muted;
}

static void gesture(lv_event_t *event)
{
    if (!center.notifications || lv_event_get_code(event) != LV_EVENT_GESTURE) return;
    lv_indev_t *input = lv_indev_active();
    if (!input) return;
    lv_dir_t direction = lv_indev_get_gesture_dir(input);
    if (direction == LV_DIR_LEFT) center.page_delta = 1;
    else if (direction == LV_DIR_RIGHT) center.page_delta = -1;
    else return;
    lv_indev_wait_release(input);
    lv_event_stop_bubbling(event);
}

static void notice_event(lv_event_t *event)
{
    notice_row_t *row = lv_event_get_user_data(event);
    if (!row->populated) return;
    if (lv_event_get_code(event) == LV_EVENT_SHORT_CLICKED)
    {
        center.action = lv_event_get_current_target(event) == row->remove ?
                        ACTION_DISMISS_NOTICE : ACTION_OPEN_NOTICE;
        strcpy(center.action_app, row->app_id);
        strcpy(center.action_id, row->id);
    }
}

static void notice_create(unsigned index)
{
    notice_row_t *row = &center.rows[index];
    row->panel = box(center.content, 0, 0, 1, 1);
    bloom_style_card(row->panel, BLOOM_RADIUS_CARD);
    lv_obj_add_flag(row->panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row->panel, notice_event, LV_EVENT_SHORT_CLICKED, row);

    row->icon = picture(row->panel, &ui_icon_quick, 0, 0, epd_ui_px(64));
    row->name = epd_app_label(row->panel, "", 0, 0, 1, epd_app_font_role(EPD_FONT_BODY));
    lv_label_set_long_mode(row->name, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(row->name, LV_OBJ_FLAG_CLICKABLE);

    row->text = epd_app_label(row->panel, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
    lv_label_set_long_mode(row->text, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(row->text, BLOOM_COLOR_INK_SUB, 0);
    lv_obj_remove_flag(row->text, LV_OBJ_FLAG_CLICKABLE);

    /* Permanent visible dismiss button — no hidden long-press discovery needed. */
    row->remove = box(row->panel, 0, 0, 1, 1);
    lv_obj_set_style_bg_opa(row->remove, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(row->remove, BLOOM_COLOR_SURFACE_MID, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(row->remove, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_radius(row->remove, epd_ui_px(BLOOM_RADIUS_CTRL), 0);
    lv_obj_t *ximg = picture(row->remove, &ui_icon_notice_close, 0, 0, epd_ui_px(40));
    lv_obj_center(ximg);
    lv_obj_add_flag(row->remove, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row->remove, notice_event, LV_EVENT_SHORT_CLICKED, row);
}

static void notices_render(void)
{
    epd_notification_t values[NOTICE_ROWS];
    size_t count = center.notifications ? center.page_rows : CONTROLS_NOTICE_PREVIEW;
    if (count > NOTICE_ROWS) count = NOTICE_ROWS;
    size_t copied = epd_notification_read(center.notifications ? center.page * count : 0,
                                         values, count, &center.total, &center.notices_revision);
    size_t pages = center.total && count ? (center.total - 1) / count + 1 : 1;
    if (center.page >= pages)
    {
        center.page = pages - 1;
        copied = epd_notification_read(center.page * count, values, count,
                                       &center.total, &center.notices_revision);
    }
    int icon_side = epd_ui_px(64);
    for (size_t i = 0; i < NOTICE_ROWS; ++i)
    {
        notice_row_t *row = &center.rows[i];
        if (!row->panel) continue;
        bool populated = i < copied;
        row->populated = populated;
        if (!populated)
        {
            lv_obj_add_flag(row->panel, LV_OBJ_FLAG_HIDDEN);
            center_text(row->name, "");
            center_text(row->text, "");
            epd_app_image_release(row->icon);
            lv_obj_add_flag(row->icon, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(row->panel, LV_OBJ_FLAG_HIDDEN);
        strcpy(row->app_id, values[i].app_id);
        strcpy(row->id, values[i].id);
        const epd_app_entry_t *entry = catalog_entry(row->app_id);
        center_text(row->name, app_icon_display_name(row->app_id));
        center_text(row->text, values[i].text[0] ? values[i].text : values[i].title);
        app_icon_bind(row->icon, entry, LV_MIN(icon_side, lv_obj_get_height(row->panel) - epd_ui_px(28)), NULL);
        lv_obj_remove_flag(row->icon, LV_OBJ_FLAG_HIDDEN);
    }
    if (center.clear_all)
    {
        if (center.total > 0) lv_obj_remove_flag(center.clear_all, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(center.clear_all, LV_OBJ_FLAG_HIDDEN);
    }
    if (center.empty)
    {
        if (copied) lv_obj_add_flag(center.empty, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(center.empty, LV_OBJ_FLAG_HIDDEN);
    }
    if (center.pager)
    {
        if (pages <= 1) lv_obj_add_flag(center.pager, LV_OBJ_FLAG_HIDDEN);
        else {
            lv_obj_remove_flag(center.pager, LV_OBJ_FLAG_HIDDEN);
            char page_txt[24];
            snprintf(page_txt, sizeof(page_txt), "%u / %u", (unsigned)(center.page + 1), (unsigned)pages);
            center_text(center.page_label, page_txt);
            disable(center.page_prev, center.page == 0);
            disable(center.page_next, center.page + 1 >= pages);
        }
    }
}

static bool media_pause_control(void)
{
    return center.has_media && (center.media.playing ||
        (!(center.media.capabilities & EPD_MEDIA_CAN_PLAY) &&
          (center.media.capabilities & EPD_MEDIA_CAN_PAUSE)));
}

static const char *tone_name(frontlight_mode_t mode)
{
    if (mode == FRONTLIGHT_COOL) return epd_get_str(settings_frontlight_cool);
    if (mode == FRONTLIGHT_WARM) return epd_get_str(settings_frontlight_warm);
    return epd_get_str(settings_frontlight_mixed);
}

static void controls_render(void)
{
    if (center.notifications) return;

    /* 6 Quick Tiles */
    rt_tick_t now_tick = rt_tick_get();
    bool refresh_radio = !center.radio_polled || center.dirty ||
                         center.wifi_sub_state != (uint8_t)status.wifi ||
                         center.bt_sub_state != (uint8_t)status.bluetooth ||
                         (rt_tick_t)(now_tick - center.radio_poll_tick) >= rt_tick_from_millisecond(500);
    if (refresh_radio) {
        center.radio_polled = true;
        center.radio_poll_tick = now_tick;
        center.wifi_sub_state = (uint8_t)status.wifi;
        center.bt_sub_state = (uint8_t)status.bluetooth;
        center.wifi_sub[0] = '\0';
        center.bt_sub[0] = '\0';
#ifdef RT_USING_WIFI
        if (status.wifi == UI_RADIO_CONNECTED) {
            wlan_snapshot_t ws;
            memset(&ws, 0, sizeof(ws));
            if (wlan_service_snapshot(&ws) == RT_EOK) {
                if (ws.connected && ws.current.id.ssid[0])
                    snprintf(center.wifi_sub, sizeof(center.wifi_sub), "%s", ws.current.id.ssid);
                wlan_service_snapshot_free(&ws);
            }
        }
#endif
#ifndef _WIN32
        if (status.bluetooth == UI_RADIO_CONNECTED) {
            btpan_snapshot_t bs;
            memset(&bs, 0, sizeof(bs));
            if (btpan_snapshot(&bs) == RT_EOK) {
                for (unsigned i = 0; i < bs.count; ++i) {
                    if (bs.devices[i].connected && bs.devices[i].name && bs.devices[i].name[0]) {
                        snprintf(center.bt_sub, sizeof(center.bt_sub), "%s", bs.devices[i].name);
                        if (bs.devices[i].earphone || bs.devices[i].pan_connected) break;
                    }
                }
                btpan_snapshot_free(&bs);
            }
        }
#endif
    }

    bool wifi_on = ui_settings_enabled(UI_SETTING_WIFI);
    tile_set_active(&center.tiles[TILE_WIFI], wifi_on);
    center_text(center.tiles[TILE_WIFI].title, epd_get_str(center_wifi));
    center_text(center.tiles[TILE_WIFI].sub,
        center.wifi_sub[0] ? center.wifi_sub :
        status.wifi == UI_RADIO_CONNECTED ? epd_get_str(center_connected) :
        wifi_on ? epd_get_str(center_on) : epd_get_str(center_off));

    bool bt_on = ui_settings_enabled(UI_SETTING_BLUETOOTH);
    tile_set_active(&center.tiles[TILE_BT], bt_on);
    center_text(center.tiles[TILE_BT].title, epd_get_str(center_bluetooth));
    center_text(center.tiles[TILE_BT].sub,
        center.bt_sub[0] ? center.bt_sub :
        status.bluetooth == UI_RADIO_CONNECTED ? epd_get_str(center_connected) :
        bt_on ? epd_get_str(center_on) : epd_get_str(center_off));

    bool tone_lit = center.light_available && center.light_percent > 0;
    tile_set_active(&center.tiles[TILE_TONE], tone_lit);
    disable(center.tiles[TILE_TONE].panel, !center.light_mode_available);
    center_text(center.tiles[TILE_TONE].title, epd_get_str(center_frontlight_temp));
    center_text(center.tiles[TILE_TONE].sub, center.light_mode_available ? tone_name(center.light_mode) : "--");

    tile_set_active(&center.tiles[TILE_REFRESH], false);
    center_text(center.tiles[TILE_REFRESH].title, epd_get_str(center_full_refresh));
    center_text(center.tiles[TILE_REFRESH].sub, epd_get_str(center_refresh_action));

    bool portal_active = false;
#ifdef RT_USING_WIFI
    portal_snapshot_t ps;
    portal_snapshot(&ps);
    portal_active = (ps.phase == PORTAL_ON || ps.hotspot_requested);
#endif
    tile_set_active(&center.tiles[TILE_PORTAL], portal_active);
    center_text(center.tiles[TILE_PORTAL].title, epd_get_str(center_portal));
    center_text(center.tiles[TILE_PORTAL].sub, portal_active ? epd_get_str(center_on) : epd_get_str(center_off));

    bool guard_on = !ui_settings_enabled(UI_SETTING_TOUCH);
    tile_set_active(&center.tiles[TILE_TOUCH_GUARD], guard_on);
    center_text(center.tiles[TILE_TOUCH_GUARD].title, epd_get_str(center_touch_guard));
    center_text(center.tiles[TILE_TOUCH_GUARD].sub, guard_on ? epd_get_str(center_on) : epd_get_str(center_off));

    /* Pill Sliders */
    disable(center.light_slider, !center.light_available);
    disable(center.light_button, !center.light_available);
    if (!center.light_dragging) {
        if (lv_slider_get_value(center.light_slider) != (int32_t)center.light_percent)
            lv_slider_set_value(center.light_slider, (int32_t)center.light_percent, LV_ANIM_OFF);
        char ltxt[16];
        if (!center.light_available) snprintf(ltxt, sizeof(ltxt), "--");
        else if (center.light_percent > 0) snprintf(ltxt, sizeof(ltxt), "%u%%", center.light_percent);
        else snprintf(ltxt, sizeof(ltxt), "%s", epd_get_str(center_off));
        center_text(center.light_value, ltxt);
    }

    disable(center.volume_slider, !center.volume_max);
    disable(center.volume_button, !center.volume_max);
    if (!center.volume_dragging) {
        int32_t vval = center.volume_muted ? 0 : (int32_t)center.volume_level;
        if (lv_slider_get_max_value(center.volume_slider) != (int32_t)(center.volume_max ? center.volume_max : 1))
            lv_slider_set_range(center.volume_slider, 0, center.volume_max ? (int32_t)center.volume_max : 1);
        if (lv_slider_get_value(center.volume_slider) != vval)
            lv_slider_set_value(center.volume_slider, vval, LV_ANIM_OFF);
        char vtxt[16];
        if (!center.volume_max) snprintf(vtxt, sizeof(vtxt), "--");
        else if (center.volume_muted) snprintf(vtxt, sizeof(vtxt), "%s", epd_get_str(settings_sound_mute));
        else snprintf(vtxt, sizeof(vtxt), "%u%%",
                      ((unsigned)center.volume_level * 100u + center.volume_max / 2u) / center.volume_max);
        center_text(center.volume_value, vtxt);
    }

    /* Full-width Media Card */
    const char *artist = center.has_media ? center.media.artist : "";
    if (center.has_media && strcmp(center.media_navigation, center.media.app_id))
    {
        const epd_app_entry_t *entry = catalog_entry(center.media_navigation);
        artist = entry ? entry->name : center.media_navigation;
    }
    center_text(center.title, center.has_media ? center.media.title : epd_get_str(platform_no_media));
    center_text(center.artist, artist);
    const lv_image_dsc_t *source = media_pause_control() ? &ui_icon_pause : &ui_icon_play;
    if (lv_image_get_src(center.play_icon) != source) lv_image_set_src(center.play_icon, source);
    uint32_t flags = center.has_media ? center.media.capabilities : 0;
    disable(center.previous, !(flags & EPD_MEDIA_CAN_PREVIOUS));
    disable(center.next, !(flags & EPD_MEDIA_CAN_NEXT));
    disable(center.play, !(flags & (media_pause_control() ? EPD_MEDIA_CAN_PAUSE : EPD_MEDIA_CAN_PLAY)));
}

static void center_button_layout(lv_obj_t *button, int x, int y, int w, int h, int icon)
{
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, w, h);
    lv_obj_t *child = lv_obj_get_child(button, 0);
    if (child && lv_obj_check_type(child, &lv_image_class)) {
        picture_fit(child, icon);
        lv_obj_center(child);
    }
}

static void center_notice_layout(notice_row_t *row, int x, int y, int width, int height)
{
    int icon = LV_MIN(epd_ui_px(64), height - epd_ui_px(28));
    int pad_x = epd_ui_px(20);
    int remove_w = epd_ui_touch(60);
    int text_x = pad_x + icon + epd_ui_px(16);
    int text_w = LV_MAX(1, width - text_x - remove_w - epd_ui_px(14));
    const lv_font_t *name_f = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *body_f = epd_app_font_role(EPD_FONT_SMALL);

    lv_obj_set_pos(row->panel, x, y);
    lv_obj_set_size(row->panel, width, height);
    lv_obj_set_style_radius(row->panel, epd_ui_px(BLOOM_RADIUS_CARD), 0);
    picture_fit(row->icon, icon);
    lv_obj_set_pos(row->icon, pad_x, (height - icon) / 2);

    int total_text_h = name_f->line_height + epd_ui_px(6) + body_f->line_height;
    int text_top = LV_MAX(epd_ui_px(12), (height - total_text_h) / 2);
    lv_obj_set_style_text_font(row->name, name_f, 0);
    lv_obj_set_pos(row->name, text_x, text_top);
    lv_obj_set_size(row->name, text_w, name_f->line_height);

    lv_obj_set_style_text_font(row->text, body_f, 0);
    lv_obj_set_pos(row->text, text_x, text_top + name_f->line_height + epd_ui_px(6));
    lv_obj_set_size(row->text, text_w, LV_MAX(body_f->line_height, height - text_top - name_f->line_height - epd_ui_px(16)));

    lv_obj_set_pos(row->remove, width - remove_w - epd_ui_px(10), (height - remove_w) / 2);
    lv_obj_set_size(row->remove, remove_w, remove_w);
    picture_fit(lv_obj_get_child(row->remove, 0), epd_ui_px(38));
    lv_obj_center(lv_obj_get_child(row->remove, 0));
}

static void center_layout(void)
{
    int margin = epd_ui_px(24);
    int content_w = SCREEN_W - 2 * margin;
    const lv_font_t *tab_font = epd_app_font_role(EPD_FONT_SUBTITLE);
    const lv_font_t *body_font = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *small_font = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *cap_font = epd_app_font_role(EPD_FONT_CAPTION);

    /* Top Header Bar (y = 74) */
    const char *tab_titles[2] = {
        epd_get_str(platform_notification_center),
        epd_get_str(platform_control_center)
    };
    int top = epd_ui_px(74);
    int btn_s = epd_ui_touch(56);
    int header_h = LV_MAX(btn_s, tab_font->line_height + epd_ui_px(20));
    int right_reserved = center.notifications ? epd_ui_px(152) : (2 * btn_s + epd_ui_px(24));
    int tab_area = LV_MAX(epd_ui_px(280), content_w - right_reserved);
    int tab_gap = epd_ui_px(24);
    int tab_x = margin;
    for (unsigned i = 0; i < 2; ++i)
    {
        lv_point_t sz = {0};
        lv_text_get_size(&sz, tab_titles[i], tab_font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int max_tw = (tab_area - tab_gap) / 2;
        int tw = LV_CLAMP(LV_MIN(epd_ui_px(120), max_tw), sz.x + epd_ui_px(12), max_tw);
        lv_obj_set_pos(center.tabs[i], tab_x, top);
        lv_obj_set_size(center.tabs[i], tw, header_h);
        lv_obj_set_style_text_font(center.tab_labels[i], tab_font, 0);
        lv_obj_set_style_text_align(center.tab_labels[i], LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_pos(center.tab_labels[i], 0, (header_h - tab_font->line_height) / 2 - epd_ui_px(4));
        lv_obj_set_size(center.tab_labels[i], tw, tab_font->line_height);
        lv_label_set_text(center.tab_labels[i], tab_titles[i]);
        lv_obj_set_pos(center.tab_bars[i], 0, header_h - epd_ui_px(5));
        lv_obj_set_size(center.tab_bars[i], LV_MAX(epd_ui_px(32), LV_MIN(sz.x, tw - epd_ui_px(6))), epd_ui_px(4));
        tab_x += tw + tab_gap;
    }

    if (!center.notifications) {
        center_button_layout(center.lock, SCREEN_W - margin - 2 * btn_s - epd_ui_px(12),
                             top + (header_h - btn_s) / 2, btn_s, btn_s, epd_ui_px(30));
        center_button_layout(center.settings, SCREEN_W - margin - btn_s,
                             top + (header_h - btn_s) / 2, btn_s, btn_s, epd_ui_px(30));
    } else if (center.clear_all) {
        int cw = epd_ui_px(140), ch = epd_ui_touch(48);
        lv_obj_set_pos(center.clear_all, SCREEN_W - margin - cw, top + (header_h - ch) / 2);
        lv_obj_set_size(center.clear_all, cw, ch);
        lv_obj_t *lbl = lv_obj_get_child(center.clear_all, 0);
        lv_obj_set_style_text_font(lbl, cap_font, 0);
        lv_obj_set_size(lbl, cw - epd_ui_px(16), cap_font->line_height);
        lv_label_set_text(lbl, epd_get_str(center_clear_all));
        lv_obj_center(lbl);
    }

    top += header_h + epd_ui_px(16);

    /* Footer error & bottom pill grabber */
    int handle_w = epd_ui_px(180);
    lv_obj_set_pos(center.handle, (SCREEN_W - handle_w) / 2, SCREEN_H - epd_ui_px(20));
    lv_obj_set_size(center.handle, handle_w, epd_ui_px(6));

    int error_y = SCREEN_H - epd_ui_px(56);
    lv_obj_set_style_text_font(center.error, cap_font, 0);
    lv_obj_set_pos(center.error, margin, error_y);
    lv_obj_set_size(center.error, content_w, cap_font->line_height);

    if (center.notifications)
    {
        int pager_h = epd_ui_touch(56);
        int pager_y = error_y - pager_h - epd_ui_px(8);
        lv_obj_set_pos(center.pager, margin, pager_y);
        lv_obj_set_size(center.pager, content_w, pager_h);
        int pbtn_w = epd_ui_touch(72), pbtn_h = epd_ui_touch(48);
        int pmid_w = epd_ui_px(120);
        int ptotal = 2 * pbtn_w + pmid_w + epd_ui_px(24);
        int px0 = (content_w - ptotal) / 2;
        lv_obj_set_pos(center.page_prev, px0, (pager_h - pbtn_h) / 2);
        lv_obj_set_size(center.page_prev, pbtn_w, pbtn_h);
        lv_obj_set_style_text_font(lv_obj_get_child(center.page_prev, 0), body_font, 0);
        lv_obj_set_size(lv_obj_get_child(center.page_prev, 0), pbtn_w - epd_ui_px(12), body_font->line_height);
        lv_label_set_text(lv_obj_get_child(center.page_prev, 0), "<");
        lv_obj_center(lv_obj_get_child(center.page_prev, 0));
        lv_obj_set_style_text_font(center.page_label, small_font, 0);
        lv_obj_set_pos(center.page_label, px0 + pbtn_w + epd_ui_px(12), (pager_h - small_font->line_height) / 2);
        lv_obj_set_size(center.page_label, pmid_w, small_font->line_height);
        lv_obj_set_pos(center.page_next, px0 + pbtn_w + pmid_w + epd_ui_px(24), (pager_h - pbtn_h) / 2);
        lv_obj_set_size(center.page_next, pbtn_w, pbtn_h);
        lv_obj_set_style_text_font(lv_obj_get_child(center.page_next, 0), body_font, 0);
        lv_obj_set_size(lv_obj_get_child(center.page_next, 0), pbtn_w - epd_ui_px(12), body_font->line_height);
        lv_label_set_text(lv_obj_get_child(center.page_next, 0), ">");
        lv_obj_center(lv_obj_get_child(center.page_next, 0));

        int avail_h = pager_y - top - epd_ui_px(12);
        int row_h = LV_MAX(epd_ui_px(116), body_font->line_height + small_font->line_height + epd_ui_px(36));
        int row_gap = epd_ui_px(14);
        int pitch = row_h + row_gap;
        center.page_rows = LV_CLAMP(1, (avail_h + row_gap) / pitch, NOTICE_ROWS);
        for (unsigned i = 0; i < NOTICE_ROWS; ++i)
            center_notice_layout(&center.rows[i], margin, top + (int)i * pitch, content_w, row_h);

        lv_obj_set_style_text_font(center.empty, body_font, 0);
        lv_obj_set_pos(center.empty, margin, top + epd_ui_px(80));
        lv_obj_set_size(center.empty, content_w, LV_SIZE_CONTENT);
        lv_label_set_long_mode(center.empty, LV_LABEL_LONG_WRAP);
        lv_label_set_text(center.empty, epd_get_str(platform_no_notifications));
    }
    else
    {
        /* 2x3 Quick Tiles */
        int tile_gap = epd_ui_px(12);
        int tile_w = (content_w - tile_gap) / 2;
        int tile_h = LV_MAX(epd_ui_px(102), body_font->line_height + cap_font->line_height + epd_ui_px(34));
        int badge_s = LV_MIN(epd_ui_px(56), tile_h - epd_ui_px(26));
        int icon_s = badge_s * 60 / 100;
        for (unsigned i = 0; i < TILE_COUNT; ++i)
        {
            int col = (int)(i % 2), row = (int)(i / 2);
            tile_t *t = &center.tiles[i];
            lv_obj_set_pos(t->panel, margin + col * (tile_w + tile_gap), top + row * (tile_h + tile_gap));
            lv_obj_set_size(t->panel, tile_w, tile_h);
            lv_obj_set_style_radius(t->panel, epd_ui_px(BLOOM_RADIUS_CARD), 0);
            lv_obj_set_pos(t->badge, epd_ui_px(14), (tile_h - badge_s) / 2);
            lv_obj_set_size(t->badge, badge_s, badge_s);
            if (t->icon) {
                picture_fit(t->icon, icon_s);
                lv_obj_center(t->icon);
            }
            int tx = epd_ui_px(14) + badge_s + epd_ui_px(12);
            int tw = LV_MAX(1, tile_w - tx - epd_ui_px(12));
            int th = body_font->line_height + epd_ui_px(4) + cap_font->line_height;
            int ty = LV_MAX(epd_ui_px(8), (tile_h - th) / 2);
            lv_obj_set_style_text_font(t->title, body_font, 0);
            lv_obj_set_pos(t->title, tx, ty);
            lv_obj_set_size(t->title, tw, body_font->line_height);
            lv_obj_set_style_text_font(t->sub, cap_font, 0);
            lv_obj_set_pos(t->sub, tx, ty + body_font->line_height + epd_ui_px(4));
            lv_obj_set_size(t->sub, tw, cap_font->line_height);
        }
        top += 3 * tile_h + 2 * tile_gap + epd_ui_px(18);

        /* Two 68px Thick Pill Sliders */
        int slider_h = epd_ui_touch(66);
        int sbtn_w = epd_ui_touch(64);
        int val_w = epd_ui_px(76);
        int sgap = epd_ui_px(12);
        int track_w = LV_MAX(epd_ui_px(120), content_w - sbtn_w - val_w - 2 * sgap);

        center_button_layout(center.light_button, margin, top, sbtn_w, slider_h, epd_ui_px(36));
        lv_obj_set_pos(center.light_slider, margin + sbtn_w + sgap, top);
        lv_obj_set_size(center.light_slider, track_w, slider_h);
        lv_obj_set_style_text_font(center.light_value, small_font, 0);
        lv_obj_set_pos(center.light_value, margin + sbtn_w + sgap + track_w + sgap,
                       top + (slider_h - small_font->line_height) / 2);
        lv_obj_set_size(center.light_value, val_w, small_font->line_height);
        top += slider_h + epd_ui_px(14);

        center_button_layout(center.volume_button, margin, top, sbtn_w, slider_h, epd_ui_px(36));
        lv_obj_set_pos(center.volume_slider, margin + sbtn_w + sgap, top);
        lv_obj_set_size(center.volume_slider, track_w, slider_h);
        lv_obj_set_style_text_font(center.volume_value, small_font, 0);
        lv_obj_set_pos(center.volume_value, margin + sbtn_w + sgap + track_w + sgap,
                       top + (slider_h - small_font->line_height) / 2);
        lv_obj_set_size(center.volume_value, val_w, small_font->line_height);
        top += slider_h + epd_ui_px(18);

        /* Full-width Compact Media Card */
        int media_h = LV_MAX(epd_ui_px(128), body_font->line_height + cap_font->line_height + epd_ui_px(44));
        lv_obj_set_pos(center.media_panel, margin, top);
        lv_obj_set_size(center.media_panel, content_w, media_h);
        lv_obj_set_style_radius(center.media_panel, epd_ui_px(BLOOM_RADIUS_CARD), 0);

        int m_badge = LV_MIN(epd_ui_px(64), media_h - epd_ui_px(32));
        lv_obj_set_pos(center.media_badge, epd_ui_px(18), (media_h - m_badge) / 2);
        lv_obj_set_size(center.media_badge, m_badge, m_badge);
        picture_fit(center.media_icon, m_badge * 60 / 100);
        lv_obj_center(center.media_icon);

        int tr_s = epd_ui_touch(64);
        int tr_gap = epd_ui_px(6);
        int tr_total = 3 * tr_s + 2 * tr_gap;
        int tr_x = content_w - tr_total - epd_ui_px(14);
        lv_obj_t *transport[] = {center.previous, center.play, center.next};
        for (unsigned i = 0; i < 3; ++i)
            center_button_layout(transport[i], tr_x + (int)i * (tr_s + tr_gap),
                                 (media_h - tr_s) / 2, tr_s, tr_s, epd_ui_px(40));

        int mt_x = epd_ui_px(18) + m_badge + epd_ui_px(14);
        int mt_w = LV_MAX(1, tr_x - mt_x - epd_ui_px(10));
        int mt_h = body_font->line_height + epd_ui_px(6) + cap_font->line_height;
        int mt_y = LV_MAX(epd_ui_px(12), (media_h - mt_h) / 2);
        lv_obj_set_style_text_font(center.title, body_font, 0);
        lv_obj_set_pos(center.title, mt_x, mt_y);
        lv_obj_set_size(center.title, mt_w, body_font->line_height);
        lv_obj_set_style_text_font(center.artist, cap_font, 0);
        lv_obj_set_pos(center.artist, mt_x, mt_y + body_font->line_height + epd_ui_px(6));
        lv_obj_set_size(center.artist, mt_w, cap_font->line_height);

        top += media_h + epd_ui_px(18);

        /* Up to 2 latest notification preview cards below media */
        int avail = error_y - top - epd_ui_px(10);
        int n_gap = epd_ui_px(12);
        int n_h = LV_MIN(epd_ui_px(116), LV_MAX(epd_ui_px(84), (avail - n_gap) / CONTROLS_NOTICE_PREVIEW));
        for (unsigned i = 0; i < CONTROLS_NOTICE_PREVIEW; ++i)
            center_notice_layout(&center.rows[i], margin, top + (int)i * (n_h + n_gap), content_w, n_h);
    }

    center.layout_volume_max = center.volume_max;
    center.scale_revision = epd_ui_scale_revision();
}

static void build(void)
{
    center.text_retry = false;
    memset(center.rows, 0, sizeof(center.rows));
    memset(center.tiles, 0, sizeof(center.tiles));
    center.pager = center.empty = center.clear_all = NULL;
    center.light_slider = center.volume_slider = NULL;

    center.content = box(center.root, 0, 0, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_opa(center.content, LV_OPA_TRANSP, 0);
    lv_obj_move_to_index(center.content, 0);
    lv_obj_remove_flag(center.content, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(center.content, gesture, LV_EVENT_GESTURE, NULL);

    /* Top Tabs: Notifications | Controls (text set after layout sizing) */
    for (unsigned i = 0; i < 2; ++i)
    {
        bool active = (i == 0) == center.notifications;
        lv_obj_t *btn = box(center.content, 0, 0, 1, 1);
        lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(btn, action_event, LV_EVENT_SHORT_CLICKED,
                             (void *)(uintptr_t)(i ? ACTION_CONTROLS : ACTION_NOTICES));
        lv_obj_t *lbl = epd_app_label(btn, "", 0, 0, epd_ui_px(180), epd_app_font_role(EPD_FONT_SUBTITLE));
        lv_obj_set_style_text_color(lbl, active ? BLOOM_COLOR_INK : BLOOM_COLOR_INK_MUTED, 0);
        lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *bar = box(btn, 0, 0, 1, 4);
        lv_obj_set_style_bg_color(bar, BLOOM_COLOR_INK, 0);
        lv_obj_set_style_bg_opa(bar, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        center.tabs[i] = btn;
        center.tab_labels[i] = lbl;
        center.tab_bars[i] = bar;
    }

    if (center.notifications)
    {
        center.clear_all = epd_app_button(center.content, 0, 0, epd_ui_px(140), epd_ui_touch(48),
                                          "", click_action_event,
                                          (void *)(uintptr_t)ACTION_CLEAR_ALL_NOTICES);
        bloom_style_card(center.clear_all, BLOOM_RADIUS_PILL);
        lv_obj_add_flag(center.clear_all, LV_OBJ_FLAG_GESTURE_BUBBLE);

        for (unsigned i = 0; i < NOTICE_ROWS; ++i) notice_create(i);

        center.empty = epd_app_centered_label(center.content, "",
                                               0, 0, epd_ui_px(600), epd_app_font_role(EPD_FONT_BODY));
        lv_obj_set_style_text_color(center.empty, BLOOM_COLOR_INK_SUB, 0);

        center.pager = box(center.content, 0, 0, 1, 1);
        lv_obj_set_style_bg_opa(center.pager, LV_OPA_TRANSP, 0);
        center.page_prev = epd_app_button(center.pager, 0, 0, epd_ui_touch(72), epd_ui_touch(48), "<", click_action_event,
                                          (void *)(uintptr_t)ACTION_PAGE_PREV);
        bloom_style_card(center.page_prev, BLOOM_RADIUS_PILL);
        center.page_label = epd_app_centered_label(center.pager, "", 0, 0, epd_ui_px(120),
                                                   epd_app_font_role(EPD_FONT_SMALL));
        center.page_next = epd_app_button(center.pager, 0, 0, epd_ui_touch(72), epd_ui_touch(48), ">", click_action_event,
                                          (void *)(uintptr_t)ACTION_PAGE_NEXT);
        bloom_style_card(center.page_next, BLOOM_RADIUS_PILL);
    }
    else
    {
        center.lock = icon_button(center.content, &ui_icon_lock, 30, true, ACTION_LOCK);
        center.settings = icon_button(center.content, &ui_icon_center_settings, 30, true, ACTION_SETTINGS);

        tile_create(&center.tiles[TILE_WIFI], center.content, &ui_icon_wifi_entry, NULL, ACTION_WIFI);
        tile_create(&center.tiles[TILE_BT], center.content, &ui_icon_bt_entry, NULL, ACTION_BLUETOOTH);
        tile_create(&center.tiles[TILE_TONE], center.content, &ui_icon_light, NULL, ACTION_TONE_CYCLE);
        tile_create(&center.tiles[TILE_REFRESH], center.content, NULL, tile_refresh_draw, ACTION_FULL_REFRESH);
        tile_create(&center.tiles[TILE_PORTAL], center.content, &ui_icon_portal_app, NULL, ACTION_PORTAL_OPEN);
        tile_create(&center.tiles[TILE_TOUCH_GUARD], center.content, NULL, tile_touch_guard_draw, ACTION_TOUCH_GUARD);

        center.light_button = icon_button(center.content, &ui_icon_light, 36, true, ACTION_LIGHT_TOGGLE);
        center.light_slider = lv_slider_create(center.content);
        bloom_style_pill_slider(center.light_slider);
        lv_slider_set_range(center.light_slider, 0, 100);
        lv_obj_add_event_cb(center.light_slider, light_slider_event, LV_EVENT_ALL, NULL);
        center.light_value = epd_app_label(center.content, "--", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
        lv_obj_set_style_text_align(center.light_value, LV_TEXT_ALIGN_RIGHT, 0);

        center.volume_button = icon_button(center.content, &ui_icon_volume, 36, true, ACTION_VOLUME_TOGGLE);
        center.volume_slider = lv_slider_create(center.content);
        bloom_style_pill_slider(center.volume_slider);
        lv_slider_set_range(center.volume_slider, 0, 16);
        lv_obj_add_event_cb(center.volume_slider, volume_slider_event, LV_EVENT_ALL, NULL);
        center.volume_value = epd_app_label(center.content, "--", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
        lv_obj_set_style_text_align(center.volume_value, LV_TEXT_ALIGN_RIGHT, 0);

        center.media_panel = box(center.content, 0, 0, 1, 1);
        bloom_style_card(center.media_panel, BLOOM_RADIUS_CARD);
        center.media_badge = box(center.media_panel, 0, 0, 1, 1);
        lv_obj_set_style_bg_color(center.media_badge, BLOOM_COLOR_PAPER, 0);
        lv_obj_set_style_bg_opa(center.media_badge, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(center.media_badge, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(center.media_badge, 1, 0);
        lv_obj_set_style_border_color(center.media_badge, BLOOM_COLOR_BORDER_CRISP, 0);
        center.media_icon = picture(center.media_badge, &ui_icon_music, 0, 0, 38);
        lv_obj_center(center.media_icon);
        center.title = epd_app_label(center.media_panel, "", 0, 0, 1, epd_app_font_role(EPD_FONT_BODY));
        lv_label_set_long_mode(center.title, LV_LABEL_LONG_DOT);
        center.artist = epd_app_label(center.media_panel, "", 0, 0, 1, epd_app_font_role(EPD_FONT_CAPTION));
        lv_label_set_long_mode(center.artist, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(center.artist, BLOOM_COLOR_INK_MUTED, 0);
        center.previous = icon_button(center.media_panel, &ui_icon_previous, 40, false, ACTION_PREVIOUS);
        center.play = icon_button(center.media_panel, &ui_icon_play, 40, false, ACTION_PLAY);
        center.play_icon = lv_obj_get_child(center.play, 0);
        center.next = icon_button(center.media_panel, &ui_icon_next, 40, false, ACTION_NEXT);

        for (unsigned i = 0; i < CONTROLS_NOTICE_PREVIEW; ++i) notice_create(i);
    }

    center.error = epd_app_centered_label(center.content, "", 0, 0, 1,
                                           epd_app_font_role(EPD_FONT_CAPTION));
    lv_obj_set_style_text_color(center.error, BLOOM_COLOR_INK_MUTED, 0);

    center.handle = box(center.content, 0, 0, 180, 6);
    lv_obj_set_style_radius(center.handle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(center.handle, BLOOM_COLOR_BORDER_CRISP, 0);

    center_layout();
    read_controls();
    notices_render();
    controls_render();
    center.locale_revision = epd_locale_revision();
    center.dirty = false;
}

void ui_control_center_init(void)
{
    center_t *previous = selected;
    for (unsigned i = 0; i < 2; ++i) {
        selected = &views[i];
        if (center.root) continue;
        center.notifications = i != 0;
        center.light_preview_req = center.light_commit_req = center.volume_commit_req = -1;
        center.light_restore = 45;
        center.root = box(lv_layer_top(), 0, 0, SCREEN_W, SCREEN_H);
        lv_obj_set_style_bg_color(center.root, BLOOM_COLOR_PAPER, 0);
        lv_obj_set_style_bg_opa(center.root, LV_OPA_COVER, 0);
        lv_obj_add_flag(center.root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
        lv_group_t *group = epd_app_input_group(center.root);
        if (!group) { lv_obj_delete(center.root); center.root = NULL; continue; }
        epd_input_set_ops(group, &center_keys);
        build();
    }
    selected = previous;
}

static void center_hide_immediate(void)
{
    if (!center.visible) return;
    if (center.light_dragging) {
        center.light_dragging = false;
        frontlight_cancel_preview();
    }
    center.volume_dragging = false;
    lv_obj_add_flag(center.root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(center.root, SCREEN_H);
    center.visible = false;
    page_draw_restore();
    center.action = ACTION_NONE;
    center.light_preview_req = center.light_commit_req = center.volume_commit_req = -1;
    center.page_delta = 0;
}

void ui_control_center_open(bool notifications)
{
    if (ui_shell_locked()) return;
    center_t *next = &views[notifications ? 1 : 0];
    if (!next->root) return;
    bool was_visible = center.visible;
    bool tab_switch = was_visible && selected != next;
    if (tab_switch) {
        center_hide_immediate();
    } else if (was_visible) {
        return;
    }
    selected = next;
    center.visible = true;
    center.dirty = true;
    center.radio_polled = false;
    center.page = 0;
    center.failed = false;
    center.action = ACTION_NONE;
    center.page_delta = 0;
    center.light_preview_req = center.light_commit_req = center.volume_commit_req = -1;
    center.light_dragging = center.volume_dragging = false;
    if (center.locale_revision != epd_locale_revision() || center.scale_revision != epd_ui_scale_revision()) {
        center_layout();
        center.locale_revision = epd_locale_revision();
    }
    read_controls();
    notices_render();
    controls_render();
    center_text(center.error, "");
    lv_obj_set_height(center.root, SCREEN_H);
    lv_obj_remove_flag(center.root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(center.root);
    page_draw_suspend();
    epd_refresh_request_interaction();
}

void ui_control_center_close(void)
{
    if (!center.visible) return;
    center_hide_immediate();
    epd_refresh_request_interaction();
}

bool ui_control_center_visible(void) { return center.visible; }

static bool open_notification(const char *app_id, const char *id)
{
    epd_notification_t notice;
    if (!epd_notification_find(app_id, id, &notice) || !catalog_entry(app_id) ||
        app_recovery_check_dynamic() != RT_EOK || storage_changing()) return false;
    intent_t intent = intent_init(app_id);
    if (!intent) return false;
    bool ok = true;
    if (notice.page[0])
    {
        ok = intent_set_string(intent, "page", notice.page) == RT_EOK;
        const char *readback = ok ? intent_get_string(intent, "page") : NULL;
        ok = readback && !strcmp(readback, notice.page);
    }
    if (ok) ok = ui_navigation_request(intent) == RT_EOK;
    intent_deinit(intent);
    if (ok) center_hide_immediate();
    return ok;
}

static bool clear_all_notifications(void)
{
    epd_notification_t batch[NOTICE_ROWS];
    size_t total = 0;
    uint32_t rev = 0;
    for (unsigned round = 0; round < 8; ++round) {
        size_t n = epd_notification_read(0, batch, NOTICE_ROWS, &total, &rev);
        if (!n) break;
        bool any = false;
        for (size_t i = 0; i < n; ++i)
            any |= epd_notification_dismiss(batch[i].app_id, batch[i].id);
        if (!any) break;
    }
    center.page = 0;
    center.dirty = true;
    return true;
}

static bool perform(action_t action)
{
    switch (action)
    {
    case ACTION_CLOSE: ui_control_center_close(); return true;
    case ACTION_CONTROLS: case ACTION_NOTICES:
        ui_control_center_open(action == ACTION_NOTICES);
        return true;
    case ACTION_LOCK: center_hide_immediate(); ui_shell_lock(); return true;
    case ACTION_SETTINGS:
        if (!ui_navigation_run("settings")) return false;
        center_hide_immediate();
        return true;
    case ACTION_WIFI_SETTINGS: case ACTION_BT_SETTINGS:
        center_hide_immediate();
        return ui_navigation_run_page("settings", action == ACTION_WIFI_SETTINGS ?
                                      UI_PAGE_WIFI_SETTINGS : UI_PAGE_BLUETOOTH_SETTINGS);
    case ACTION_FRONTLIGHT_PAGE:
        center_hide_immediate();
        return ui_navigation_run_page("settings", UI_PAGE_FRONTLIGHT);
    case ACTION_WIFI: return ui_settings_cycle(UI_SETTING_WIFI);
    case ACTION_BLUETOOTH: return ui_settings_cycle(UI_SETTING_BLUETOOTH);
    case ACTION_TONE_CYCLE:
    {
        frontlight_mode_t next_mode = center.light_mode == FRONTLIGHT_COOL ? FRONTLIGHT_MIXED :
                                      center.light_mode == FRONTLIGHT_MIXED ? FRONTLIGHT_WARM : FRONTLIGHT_COOL;
        return frontlight_set_mode(next_mode);
    }
    case ACTION_FULL_REFRESH:
        center_hide_immediate();
        epd_refresh_request_full();
        return true;
    case ACTION_PORTAL_OPEN:
#ifdef RT_USING_WIFI
        if (!ui_navigation_run("portal")) return false;
        center_hide_immediate();
        return true;
#else
        return false;
#endif
    case ACTION_TOUCH_GUARD:
    {
        bool ok = ui_settings_cycle(UI_SETTING_TOUCH);
        if (ok && !ui_settings_enabled(UI_SETTING_TOUCH))
        {
            center_hide_immediate();
            epd_app_toast(epd_get_str(center_touch_guard_hint), 3000);
        }
        return ok;
    }
    case ACTION_LIGHT_TOGGLE:
        center.light_commit_req = center.light_percent ? 0 : (int)(center.light_restore ? center.light_restore : 45);
        return true;
    case ACTION_VOLUME_TOGGLE:
        return epd_sound_set_muted(!center.volume_muted);
    case ACTION_PREVIOUS: return epd_media_send(center.media.app_id, EPD_MEDIA_PREVIOUS);
    case ACTION_NEXT: return epd_media_send(center.media.app_id, EPD_MEDIA_NEXT);
    case ACTION_PLAY: return epd_media_send(center.media.app_id, media_pause_control() ? EPD_MEDIA_PAUSE : EPD_MEDIA_PLAY);
    case ACTION_OPEN_NOTICE: return open_notification(center.action_app, center.action_id);
    case ACTION_DISMISS_NOTICE: return epd_notification_dismiss(center.action_app, center.action_id);
    case ACTION_CLEAR_ALL_NOTICES: return clear_all_notifications();
    case ACTION_PAGE_PREV: center.page_delta = -1; return true;
    case ACTION_PAGE_NEXT: center.page_delta = 1; return true;
    default: return true;
    }
}

void ui_control_center_storage_changed(void)
{
    for (unsigned v = 0; v < 2; ++v) {
        views[v].dirty = true;
        for (unsigned i = 0; i < NOTICE_ROWS; ++i)
            if (views[v].rows[i].icon) epd_app_image_release(views[v].rows[i].icon);
    }
    size_t count = app_catalog_count(), used = 0;
    if (count > SIZE_MAX / EPD_SYSTEM_APP_ID_SIZE) return;
    char (*ids)[EPD_SYSTEM_APP_ID_SIZE] = count ? rt_malloc(count * EPD_SYSTEM_APP_ID_SIZE) : NULL;
    if (count && !ids) { center.dirty = true; return; }
    for (size_t i = 0; i < count; ++i)
    {
        const epd_app_entry_t *entry = app_catalog_get((unsigned)i);
        if (!entry || strlen(entry->id) >= EPD_SYSTEM_APP_ID_SIZE) continue;
        if (entry->volume == STORAGE_SD && (!storage_available(STORAGE_SD) || !storage_apps_enabled(STORAGE_SD))) continue;
        strcpy(ids[used++], entry->id);
    }
    epd_system_reconcile_apps((const char (*)[EPD_SYSTEM_APP_ID_SIZE])ids, used);
    rt_free(ids);
    views[0].catalog_revision = views[1].catalog_revision = app_catalog_revision();
    center.dirty = true;
}

static void maintain_views(void)
{
    if (!epd_refresh_idle()) return;
    center_t *previous = selected;
    for (unsigned i = 0; i < 2; ++i) {
        selected = &views[i];
        if (!center.root) continue;
        bool locale = center.locale_revision != epd_locale_revision();
        if (locale || center.scale_revision != epd_ui_scale_revision() ||
            center.layout_volume_max != center.volume_max) {
            if (locale) {
                center_text(center.tab_labels[0], epd_get_str(platform_notification_center));
                center_text(center.tab_labels[1], epd_get_str(platform_control_center));
                if (center.empty) center_text(center.empty, epd_get_str(platform_no_notifications));
                if (center.clear_all) center_text(lv_obj_get_child(center.clear_all, 0), epd_get_str(center_clear_all));
                center.locale_revision = epd_locale_revision();
            }
            center_layout();
            center.dirty = true;
        }
    }
    selected = previous;
}

void ui_control_center_process(void)
{
    if (center.catalog_revision != app_catalog_revision()) ui_control_center_storage_changed();
    maintain_views();
    if (!center.visible) return;
    if (ui_shell_locked()) { center_hide_immediate(); return; }
    page_draw_suspend();

    action_t action = center.action;
    center.action = ACTION_NONE;
    if (action != ACTION_NONE) {
        bool ok = perform(action);
        center.failed = !ok;
    }
    if (!center.visible) return;

    if (center.light_commit_req >= 0)
    {
        uint8_t pct = (uint8_t)LV_CLAMP(0, center.light_commit_req, 100);
        center.light_commit_req = -1;
        center.light_preview_req = -1;
        center.failed = !frontlight_commit(pct);
    }
    else if (center.light_preview_req >= 0)
    {
        uint8_t pct = (uint8_t)LV_CLAMP(0, center.light_preview_req, 100);
        center.light_preview_req = -1;
        frontlight_preview(pct);
    }

    if (center.volume_commit_req >= 0)
    {
        int req = center.volume_commit_req;
        center.volume_commit_req = -1;
        if (center.volume_max) {
            if (req > 0 && center.volume_muted) epd_sound_set_muted(false);
            center.failed = !epd_sound_set_volume(EPD_SOUND_MASTER,
                ((unsigned)req * 100u + center.volume_max / 2u) / center.volume_max);
        } else {
            center.failed = true;
        }
    }

    uint32_t previous_media = center.media_revision;
    if (!center.notifications) {
        center.has_media = epd_media_read_display(&center.media, &center.media_revision,
            center.media_navigation, sizeof(center.media_navigation));
        read_controls();
    }
    if (center.page_delta)
    {
        size_t pages = center.total && center.page_rows ? (center.total - 1) / center.page_rows + 1 : 1;
        if (center.page_delta > 0 && center.page + 1 < pages) ++center.page;
        else if (center.page_delta < 0 && center.page) --center.page;
        center.page_delta = 0;
        notices_render();
    }
    bool retry = center.text_retry;
    center.text_retry = false;
    maintain_views();
    if (center.dirty || retry || center.notices_revision != epd_notification_revision()) notices_render();
    if (retry || previous_media != center.media_revision || !center.notifications) controls_render();
    center.dirty = false;
    bool failed = center.failed || (!center.notifications &&
        (center.light_save_failed || epd_sound_save_status() == EPD_SOUND_SAVE_FAILED));
    center_text(center.error, failed ? epd_get_str(platform_control_failed) : "");
}
