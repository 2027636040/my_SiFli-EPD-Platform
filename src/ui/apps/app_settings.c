#include "storage_internal.h"
#include "system_time_internal.h"
#include "platform/epd_locale_internal.h"
#include "ui_settings_internal.h"
#include "ui_internal.h"
#include "platform/epd_file_picker.h"
#include "platform/epd_keyboard.h"
#include "ui_settings_list.h"
#include "ui_shell.h"
#include "bloom_style.h"
#include "platform/epd_app.h"
#include "platform/epd_sound.h"
#include "platform/app_card.h"
#include "platform/app_catalog.h"
#include "platform/app_installer.h"
#include "wallpaper.h"
#include "storage.h"
#include "network.h"
#include "bt_pan.h"
#include "system_time.h"
#include "system_info.h"
#include "reading_font.h"
#include "device_identity.h"
#include "settings_wireless.h"
#include "frontlight.h"
#include "usb_card_reader.h"
#include "system_reset.h"
#include "epd_dfu_request.h"
#include "boards/board_service.h"
#include "platform/epd_device_id.h"
#include "services/cloud/epd_cloud.h"
#include "services/cloud/epd_eval.h"
#include "services/cloud/epd_ota.h"
#include "network.h"

#define LOAD_CARD_APPS (-198)
#define LANGUAGE_CHINESE (-220)
#define LANGUAGE_ENGLISH (-221)
#define TIME_AUTOMATIC (-4000)
#define TIME_HOUR24 (-4001)
#define USB_CARD_READER (-4002)
#define RESET_FACTORY (-4100)
#define RESET_NETWORK (-4101)
#define RESET_CARD (-4102)
#define RESET_CONFIRM (-4103)
#define RESET_RETRY (-4104)
#define RESET_FINISH (-4105)
#define RESET_FINISH_CONFIRM (-4106)
#define RESET_DISMISS (-4107)
#define RESET_STATUS (-4108)
#define OPTION_BASE (-5000)
#define TIMEZONE_BASE (-7000)
#define DEVICE_RENAME (-7200)
#define DEVICE_NAME_SAVE (-7201)
#define DEVICE_NAME_CANCEL (-7202)
#define DFU_OPEN (-7300)
#define DFU_PICK_ZIP (-7301)
#define DFU_MANUAL (-7302)
#define DFU_CONFIRM_ZIP (-7303)
#define DFU_CONFIRM_MANUAL (-7304)
#define AI_HUB_OPEN (-7310)
#define AI_HUB_OPTION ((ui_setting_id_t)(UI_SETTING_COUNT + 1))
#define PRIVACY_TELEMETRY (-7320)
#define ABOUT_VERSION_TAP (-7321)
#define EVAL_ACTION_CONFIRM (-7322)

enum { HERO_ROW_COUNT = 8 };

typedef struct
{
    lv_obj_t *row, *badge, *icon, *title, *value, *divider;
    int target;
} hero_row_t;

typedef struct
{
    lv_obj_t *body, *title;
    ui_settings_list_t *list;
    /* Bloom Hero Settings Home widgets (UI_PAGE_SETTINGS only) */
    lv_obj_t *hero_card, *hero_art, *hero_name, *hero_sub;
    lv_obj_t *group_cards[3];
    hero_row_t hero_rows[HERO_ROW_COUNT];
    ui_setting_id_t option;
    int32_t bottom;
    uint32_t poll_tick;
    system_info_t info;
    bool info_valid;
    bool initial_position_pending;
    lv_obj_t *device_name, *rename, *name_editor, *name_input, *name_keyboard;
    system_reset_target_t reset_target;
    uint32_t reset_revision, reset_locale, reset_scale, reset_popup_serial;
    rt_err_t reset_error;
    int reset_confirmation;
    bool reset_valid, reset_prepare_failed, reset_start_failed;
    char *dfu_path;
    uint32_t dfu_card_session, dfu_popup_serial;
    int dfu_confirmation;
    uint8_t ver_tap_count;
    uint32_t ver_tap_tick;
    int eval_pending_op; /* 1=request, 2=sync, 3=exit */
    uint32_t eval_popup_serial;
    bool eval_waiting;
} settings_page_t;
static ui_setting_id_t option_to_open;
static bool settings_open_update_pending;
static void device_name_layout(settings_page_t *view);
static void device_name_edit(settings_page_t *view, bool open);
static void hero_settings_layout(settings_page_t *view);
static void hero_settings_update(settings_page_t *view);

static bool is_settings_list(ui_page_id_t id)
{
    switch (id)
    {
    case UI_PAGE_SETTINGS: case UI_PAGE_DISPLAY_SETTINGS: case UI_PAGE_TEXT_SETTINGS:
    case UI_PAGE_NETWORK_SETTINGS: case UI_PAGE_APP_MANAGEMENT:
    case UI_PAGE_ABOUT: case UI_PAGE_MORE_SETTINGS: case UI_PAGE_TIME_SETTINGS:
    case UI_PAGE_TIMEZONE_SETTINGS: case UI_PAGE_STATUS_INFO: case UI_PAGE_LOCK_OPTIONS:
    case UI_PAGE_NETWORK_STATUS: case UI_PAGE_SETTING_OPTIONS:
    case UI_PAGE_USB_SETTINGS: case UI_PAGE_RESET_SETTINGS:
        return true;
    default: return false;
    }
}

static settings_page_t *settings_page(void)
{
    return current && is_settings_list(current->id) ? current->feature : NULL;
}

static bool firmware_update_page(const settings_page_t *view)
{
    return view && current->id == UI_PAGE_SETTING_OPTIONS && view->option == UI_SETTING_COUNT;
}

static bool ai_hub_page(const settings_page_t *view)
{
    return view && current->id == UI_PAGE_SETTING_OPTIONS && view->option == AI_HUB_OPTION;
}

static void hero_clicked(lv_event_t *event)
{
    if (!current || !current->foreground || current->popup || storage_changing() || pending_page != NAV_IDLE) return;
    pending_page = (int)(intptr_t)lv_event_get_user_data(event);
}

static void hero_chevron_draw(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &area);
    int32_t right = area.x2 - epd_ui_px(24);
    int32_t cy = (area.y1 + area.y2) / 2;
    int32_t arm = epd_ui_px(9);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = BLOOM_COLOR_INK_MUTED;
    line.width = 2;
    line.round_start = 1;
    line.round_end = 1;
    lv_layer_t *layer = lv_event_get_layer(event);
    line.p1 = (lv_point_precise_t){right - arm, cy - arm};
    line.p2 = (lv_point_precise_t){right, cy};
    lv_draw_line(layer, &line);
    line.p1 = line.p2;
    line.p2 = (lv_point_precise_t){right - arm, cy + arm};
    lv_draw_line(layer, &line);
}

/* Crisp 4.7" Bloom E-Ink device wireframe badge for the top Hero Card */
static void hero_device_art_draw(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);

    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_color = BLOOM_COLOR_PAPER;
    rect.bg_opa = LV_OPA_COVER;
    rect.border_color = BLOOM_COLOR_INK;
    rect.border_width = 2;
    rect.radius = epd_ui_px(10);
    lv_draw_rect(layer, &rect, &area);

    int32_t inset = epd_ui_px(6);
    int32_t top_in = epd_ui_px(7);
    int32_t bot_in = epd_ui_px(12);
    lv_area_t scr = {area.x1 + inset, area.y1 + top_in, area.x2 - inset, area.y2 - bot_in};
    rect.border_color = BLOOM_COLOR_BORDER_CRISP;
    rect.border_width = 1;
    rect.radius = epd_ui_px(4);
    lv_draw_rect(layer, &rect, &scr);

    /* Minimalist 3-line editorial page motif inside wireframe screen */
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = BLOOM_COLOR_INK;
    line.width = 2;
    line.round_start = 1;
    line.round_end = 1;
    int32_t lx1 = scr.x1 + epd_ui_px(6);
    int32_t lx2 = scr.x2 - epd_ui_px(6);
    int32_t ly = scr.y1 + epd_ui_px(12);
    for (unsigned i = 0; i < 3; ++i)
    {
        line.color = i == 0 ? BLOOM_COLOR_INK : BLOOM_COLOR_BORDER_CRISP;
        line.p1 = (lv_point_precise_t){lx1, ly + (int32_t)i * epd_ui_px(10)};
        line.p2 = (lv_point_precise_t){i == 2 ? (lx1 + lx2) / 2 + epd_ui_px(4) : lx2,
                                       ly + (int32_t)i * epd_ui_px(10)};
        lv_draw_line(layer, &line);
    }

    /* Tiny bottom gesture pill on the wireframe bezel */
    line.color = BLOOM_COLOR_INK;
    line.width = 2;
    int32_t cx = (area.x1 + area.x2) / 2;
    int32_t gy = area.y2 - epd_ui_px(6);
    line.p1 = (lv_point_precise_t){cx - epd_ui_px(9), gy};
    line.p2 = (lv_point_precise_t){cx + epd_ui_px(9), gy};
    lv_draw_line(layer, &line);
}

static void hero_settings_create(settings_page_t *view)
{
    /* Top "My Device" Hero Card -> UI_PAGE_ABOUT */
    view->hero_card = panel_create(view->body, 0, 0, 1, 1);
    bloom_style_card(view->hero_card, BLOOM_RADIUS_SHEET);
    lv_obj_set_style_border_width(view->hero_card, 2, 0);
    lv_obj_set_style_border_color(view->hero_card, BLOOM_COLOR_INK_PRESS, 0);
    lv_obj_add_flag(view->hero_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_outline_color(view->hero_card, BLOOM_COLOR_INK, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(view->hero_card, 3, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_pad(view->hero_card, -4, LV_STATE_FOCUS_KEY);
    lv_obj_add_event_cb(view->hero_card, hero_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)UI_PAGE_ABOUT);
    lv_obj_add_event_cb(view->hero_card, hero_chevron_draw, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_group_add_obj(current->group, view->hero_card);
    if (current->focus_count < FOCUS_CAPACITY) current->focus_items[current->focus_count++] = view->hero_card;

    view->hero_art = panel_create(view->hero_card, 0, 0, 1, 1);
    lv_obj_set_style_bg_opa(view->hero_art, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(view->hero_art, 0, 0);
    lv_obj_remove_flag(view->hero_art, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(view->hero_art, hero_device_art_draw, LV_EVENT_DRAW_MAIN, NULL);

    view->hero_name = label_create(view->hero_card, "", 0, 0, 1, epd_app_font_role(EPD_FONT_TITLE));
    lv_label_set_long_mode(view->hero_name, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(view->hero_name, LV_OBJ_FLAG_CLICKABLE);

    view->hero_sub = label_create(view->hero_card, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
    lv_label_set_long_mode(view->hero_sub, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(view->hero_sub, BLOOM_COLOR_INK_SUB, 0);
    lv_obj_remove_flag(view->hero_sub, LV_OBJ_FLAG_CLICKABLE);

    /* Symmetrical 4-2-2 Rounded Card Groups */
    static const unsigned group_counts[3] = {4, 2, 2};
    static const int targets[HERO_ROW_COUNT] = {
        UI_PAGE_NETWORK_SETTINGS, UI_PAGE_DISPLAY_SETTINGS, UI_PAGE_LOCK_OPTIONS, UI_PAGE_SOUND,
        AI_HUB_OPEN, UI_PAGE_APP_MANAGEMENT,
        UI_PAGE_MORE_SETTINGS, UI_PAGE_FIRMWARE_UPDATE
    };
    const lv_image_dsc_t *icons[HERO_ROW_COUNT] = {
        &ui_icon_wifi_entry, &ui_icon_settings_display, &ui_icon_settings_lock, &ui_icon_volume,
        &ui_icon_microphone, &ui_icon_settings_apps,
        &ui_icon_settings_more, &ui_icon_settings_update
    };

    unsigned idx = 0;
    for (unsigned g = 0; g < 3; ++g)
    {
        lv_obj_t *card = panel_create(view->body, 0, 0, 1, 1);
        bloom_style_card(card, BLOOM_RADIUS_CARD);
        lv_obj_set_style_border_width(card, 2, 0);
        lv_obj_set_style_border_color(card, BLOOM_COLOR_INK_PRESS, 0);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
        view->group_cards[g] = card;

        for (unsigned r = 0; r < group_counts[g]; ++r, ++idx)
        {
            hero_row_t *hr = &view->hero_rows[idx];
            hr->target = targets[idx];
            hr->row = panel_create(card, 0, 0, 1, 1);
            lv_obj_set_style_bg_opa(hr->row, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(hr->row, 0, 0);
            lv_obj_set_style_radius(hr->row, epd_ui_px(BLOOM_RADIUS_CARD) - 2, LV_STATE_PRESSED);
            lv_obj_set_style_bg_color(hr->row, BLOOM_COLOR_SURFACE_MID, LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(hr->row, LV_OPA_COVER, LV_STATE_PRESSED);
            lv_obj_set_style_outline_color(hr->row, BLOOM_COLOR_INK, LV_STATE_FOCUS_KEY);
            lv_obj_set_style_outline_width(hr->row, 2, LV_STATE_FOCUS_KEY);
            lv_obj_set_style_outline_pad(hr->row, -3, LV_STATE_FOCUS_KEY);
            lv_obj_add_flag(hr->row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(hr->row, hero_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)hr->target);
            lv_obj_add_event_cb(hr->row, hero_chevron_draw, LV_EVENT_DRAW_MAIN_END, NULL);
            lv_group_add_obj(current->group, hr->row);
            if (current->focus_count < FOCUS_CAPACITY) current->focus_items[current->focus_count++] = hr->row;

            hr->badge = panel_create(hr->row, 0, 0, 1, 1);
            lv_obj_set_style_bg_color(hr->badge, BLOOM_COLOR_PAPER, 0);
            lv_obj_set_style_bg_opa(hr->badge, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(hr->badge, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_border_width(hr->badge, 1, 0);
            lv_obj_set_style_border_color(hr->badge, BLOOM_COLOR_BORDER_CRISP, 0);
            lv_obj_remove_flag(hr->badge, LV_OBJ_FLAG_CLICKABLE);

            hr->icon = icon_create(hr->badge, icons[idx], 0, 0);
            lv_obj_remove_flag(hr->icon, LV_OBJ_FLAG_CLICKABLE);
            lv_image_set_inner_align(hr->icon, LV_IMAGE_ALIGN_CONTAIN);

            hr->title = label_create(hr->row, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SUBTITLE));
            lv_label_set_long_mode(hr->title, LV_LABEL_LONG_DOT);
            lv_obj_remove_flag(hr->title, LV_OBJ_FLAG_CLICKABLE);

            hr->value = label_create(hr->row, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
            lv_label_set_long_mode(hr->value, LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_align(hr->value, LV_TEXT_ALIGN_RIGHT, 0);
            lv_obj_set_style_text_color(hr->value, BLOOM_COLOR_INK_SUB, 0);
            lv_obj_remove_flag(hr->value, LV_OBJ_FLAG_CLICKABLE);

            if (r + 1 < group_counts[g])
            {
                hr->divider = panel_create(hr->row, 0, 0, 1, 1);
                lv_obj_set_style_bg_color(hr->divider, BLOOM_COLOR_DIVIDER, 0);
                lv_obj_set_style_bg_opa(hr->divider, LV_OPA_COVER, 0);
                lv_obj_set_style_border_width(hr->divider, 0, 0);
                lv_obj_set_style_radius(hr->divider, 0, 0);
                lv_obj_remove_flag(hr->divider, LV_OBJ_FLAG_CLICKABLE);
            }
        }
    }
}

static void hero_settings_layout(settings_page_t *view)
{
    if (!view || !view->hero_card) return;
    int32_t width = lv_obj_get_width(view->body);
    int32_t avail_h = lv_obj_get_height(view->body);
    int32_t margin = epd_ui_px(24);
    int32_t card_w = LV_MAX(1, width - 2 * margin);
    int32_t group_gap = epd_ui_px(16);

    const lv_font_t *name_f = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *body_f = epd_app_font_role(EPD_FONT_SUBTITLE);
    const lv_font_t *cap_f = epd_app_font_role(EPD_FONT_SMALL);

    /* Adapt row height smoothly so Hero + 8 rows fit single-screen without clipping */
    int32_t hero_h = LV_MAX(epd_ui_px(128), name_f->line_height + cap_f->line_height + epd_ui_px(44));
    int32_t max_row_h = (avail_h - hero_h - 3 * group_gap - epd_ui_px(12)) / HERO_ROW_COUNT;
    int32_t row_h = LV_CLAMP(epd_ui_px(72), LV_MIN(epd_ui_px(88), max_row_h), epd_ui_px(96));
    if (hero_h + 8 * row_h + 3 * group_gap > avail_h)
        lv_obj_add_flag(view->body, LV_OBJ_FLAG_SCROLLABLE);
    else
        lv_obj_remove_flag(view->body, LV_OBJ_FLAG_SCROLLABLE);

    /* Top Hero Card */
    lv_obj_set_pos(view->hero_card, margin, 0);
    lv_obj_set_size(view->hero_card, card_w, hero_h);
    lv_obj_set_style_radius(view->hero_card, epd_ui_px(BLOOM_RADIUS_SHEET), 0);

    int32_t art_h = LV_MIN(epd_ui_px(84), hero_h - epd_ui_px(32));
    int32_t art_w = art_h * 60 / 100;
    lv_obj_set_pos(view->hero_art, epd_ui_px(26), (hero_h - art_h) / 2);
    lv_obj_set_size(view->hero_art, art_w, art_h);

    int32_t tx = epd_ui_px(26) + art_w + epd_ui_px(22);
    int32_t tw = LV_MAX(1, card_w - tx - epd_ui_px(48));
    int32_t th = name_f->line_height + epd_ui_px(8) + cap_f->line_height;
    int32_t ty = LV_MAX(epd_ui_px(12), (hero_h - th) / 2);
    lv_obj_set_style_text_font(view->hero_name, name_f, 0);
    lv_obj_set_pos(view->hero_name, tx, ty);
    lv_obj_set_size(view->hero_name, tw, name_f->line_height);
    lv_obj_set_style_text_font(view->hero_sub, cap_f, 0);
    lv_obj_set_pos(view->hero_sub, tx, ty + name_f->line_height + epd_ui_px(8));
    lv_obj_set_size(view->hero_sub, tw, cap_f->line_height);

    /* 4-2-2 Card Groups */
    static const unsigned group_counts[3] = {4, 2, 2};
    int32_t y = hero_h + group_gap;
    int32_t badge_s = LV_MIN(epd_ui_px(48), row_h - epd_ui_px(20));
    int32_t icon_s = badge_s * 66 / 100;
    int32_t rx = epd_ui_px(20) + badge_s + epd_ui_px(16);
    int32_t val_w = epd_ui_px(196);
    int32_t title_w = LV_MAX(1, card_w - rx - val_w - epd_ui_px(50));

    unsigned idx = 0;
    for (unsigned g = 0; g < 3; ++g)
    {
        int32_t gh = (int32_t)group_counts[g] * row_h;
        lv_obj_set_pos(view->group_cards[g], margin, y);
        lv_obj_set_size(view->group_cards[g], card_w, gh);
        lv_obj_set_style_radius(view->group_cards[g], epd_ui_px(BLOOM_RADIUS_CARD), 0);

        for (unsigned r = 0; r < group_counts[g]; ++r, ++idx)
        {
            hero_row_t *hr = &view->hero_rows[idx];
            int32_t row_inset = 2;
            int32_t row_top = (int32_t)r * row_h + (r == 0 ? row_inset : 0);
            int32_t row_height = row_h - (r == 0 ? row_inset : 0) - (r + 1 == group_counts[g] ? row_inset : 0);
            lv_obj_set_pos(hr->row, row_inset, row_top);
            lv_obj_set_size(hr->row, LV_MAX(1, card_w - 2 * row_inset), LV_MAX(1, row_height));

            lv_obj_set_pos(hr->badge, epd_ui_px(20), (row_h - badge_s) / 2);
            lv_obj_set_size(hr->badge, badge_s, badge_s);
            lv_obj_set_size(hr->icon, icon_s, icon_s);
            lv_obj_center(hr->icon);

            lv_obj_set_style_text_font(hr->title, body_f, 0);
            lv_obj_set_pos(hr->title, rx, (row_h - body_f->line_height) / 2);
            lv_obj_set_size(hr->title, title_w, body_f->line_height);

            lv_obj_set_style_text_font(hr->value, cap_f, 0);
            lv_obj_set_pos(hr->value, card_w - val_w - epd_ui_px(44), (row_h - cap_f->line_height) / 2);
            lv_obj_set_size(hr->value, val_w, cap_f->line_height);

            if (hr->divider)
            {
                lv_obj_set_pos(hr->divider, rx, row_h - 1);
                lv_obj_set_size(hr->divider, card_w - rx - epd_ui_px(20), 1);
            }
        }
        y += gh + group_gap;
    }
}

static const char *frontlight_mode_name(frontlight_mode_t mode);

static void hero_settings_update(settings_page_t *view)
{
    if (!view || !view->hero_card) return;
    char dev_name[DEVICE_IDENTITY_NAME_CAPACITY] = "Bloom E-Ink";
    device_identity_get_name(dev_name, sizeof(dev_name));
    if (!dev_name[0]) strcpy(dev_name, "Bloom E-Ink");
    text_update(view->hero_name, dev_name);

    storage_info_t sinfo = {0};
    char free_str[32] = "";
    char sub[96];
    if (storage_info(STORAGE_FLASH, &sinfo) && sinfo.mounted && sinfo.total >= sinfo.used)
    {
        storage_format_size(sinfo.total - sinfo.used, free_str, sizeof(free_str));
        EPD_FMT_settings_my_device_sub_mem(sub, sizeof(sub), status.battery_percent, free_str);
    }
    else
    {
        EPD_FMT_settings_my_device_sub(sub, sizeof(sub), status.battery_percent);
    }
    text_update(view->hero_sub, sub);

    /* Live right-side status summaries for all 8 symmetrical rows */
    network_snapshot_t net;
    network_snapshot(&net);
    const char *net_val = !net.ready ? epd_get_str(settings_no_network) :
                          net.source == NETWORK_WIFI ? "WLAN" : "BT PAN";

    frontlight_snapshot_t fl;
    frontlight_get(&fl);
    char fl_val[40];
    if (!fl.output_valid) strcpy(fl_val, "--");
    else if (fl.output_percent == 0) snprintf(fl_val, sizeof(fl_val), "%s", epd_get_str(settings_frontlight_off));
    else snprintf(fl_val, sizeof(fl_val), "%u%% · %s", (unsigned)fl.output_percent, frontlight_mode_name(fl.mode));

    char lock_val[48];
    snprintf(lock_val, sizeof(lock_val), "%s", ui_settings_value(UI_SETTING_TIMEOUT));

    epd_sound_snapshot_t snd = {0};
    epd_sound_read(&snd);
    char snd_val[24];
    if (!snd.initialized || !snd.available) strcpy(snd_val, "--");
    else if (snd.muted) snprintf(snd_val, sizeof(snd_val), "%s", epd_get_str(settings_sound_mute));
    else snprintf(snd_val, sizeof(snd_val), "%u%%", (unsigned)snd.volume[EPD_SOUND_MASTER]);

    system_info_t info;
    system_info_identity(&info);

    const char *lang_val = strcmp(epd_locale_get(), "en_us") == 0 ? "English" : "简体中文";
    bool ota_ready = false;
    bool ota_badge = epd_ota_has_badge(&ota_ready);
    const char *upd_val = ota_badge
                          ? (ota_ready ? epd_get_str(ota_badge_ready) : epd_get_str(ota_badge_available))
                          : info.ui_version;

    const char *titles[HERO_ROW_COUNT] = {
        epd_get_str(settings_wireless),
        epd_get_str(settings_display_light),
        epd_get_str(settings_home_lock),
        epd_get_str(settings_sound_alerts),
        epd_get_str(settings_ai_speech),
        epd_get_str(settings_apps_storage),
        epd_get_str(settings_general_time),
        epd_get_str(settings_update)
    };
    const char *vals[HERO_ROW_COUNT] = {
        net_val, fl_val, lock_val, snd_val,
        "", free_str,
        lang_val, upd_val
    };
    for (unsigned i = 0; i < HERO_ROW_COUNT; ++i)
    {
        text_update(view->hero_rows[i].title, titles[i]);
        text_update(view->hero_rows[i].value, vals[i]);
    }
    /* Highlight L2 Firmware Update badge cleanly in ink black when update is waiting */
    lv_obj_set_style_text_color(view->hero_rows[7].value,
                                ota_badge ? BLOOM_COLOR_INK : BLOOM_COLOR_INK_SUB, 0);
}

static void list_selected(int key, void *context)
{
    if (!current || current != context || !current->foreground || current->popup ||
        (storage_changing() && current->id != UI_PAGE_RESET_SETTINGS) || pending_page != NAV_IDLE) return;
    pending_page = key;
}

static void settings_layout(settings_page_t *view)
{
    int32_t bottom = ui_shell_content_bottom();
    int32_t width = lv_obj_get_width(current->screen);
    int32_t top = LV_MAX(SETTINGS_CONTENT_Y, SETTINGS_TITLE_Y + ui_font_settings_title()->line_height + epd_ui_px(32));
    if (view->title)
    {
        if (lv_obj_get_style_text_font(view->title, 0) != ui_font_settings_title())
            lv_obj_set_style_text_font(view->title, ui_font_settings_title(), 0);
        lv_obj_set_pos(view->title, SETTINGS_TITLE_X, SETTINGS_TITLE_Y);
        lv_obj_set_size(view->title, width - MARGIN - SETTINGS_TITLE_X, ui_font_settings_title()->line_height);
    }
    if (view->device_name)
    {
        int32_t name_y = top + epd_ui_px(26);
        if (lv_obj_get_style_text_font(view->device_name, 0) != ui_font_settings_title())
            lv_obj_set_style_text_font(view->device_name, ui_font_settings_title(), 0);
        lv_obj_set_pos(view->device_name, MARGIN, name_y);
        lv_obj_set_width(view->device_name, width - 2 * MARGIN);
        lv_obj_set_height(view->device_name, LV_SIZE_CONTENT);
        lv_obj_update_layout(view->device_name);
        int32_t rename_y = LV_MAX(epd_ui_px(328), name_y + lv_obj_get_height(view->device_name) + epd_ui_px(40));
        lv_obj_t *label = lv_obj_get_child(view->rename, 0);
        if (lv_obj_get_style_text_font(label, 0) != ui_font_settings_value())
            lv_obj_set_style_text_font(label, ui_font_settings_value(), 0);
        text_update(label, epd_get_str(settings_rename));
        lv_point_t text_size;
        lv_text_get_size(&text_size, epd_get_str(settings_rename), ui_font_settings_value(), 0, 0,
                         width - 2 * MARGIN, LV_TEXT_FLAG_NONE);
        int32_t button_width = LV_MIN(width - 2 * MARGIN, LV_MAX(epd_ui_px(185), text_size.x + epd_ui_px(48)));
        int32_t button_height = LV_MAX(epd_ui_touch(55), ui_font_settings_value()->line_height + epd_ui_px(16));
        lv_obj_set_pos(view->rename, (width - button_width) / 2, rename_y);
        lv_obj_set_size(view->rename, button_width, button_height);
        lv_obj_set_size(label, button_width - epd_ui_px(24), ui_font_settings_value()->line_height);
        if (lv_obj_get_style_align(label, 0) != LV_ALIGN_CENTER)
            lv_obj_center(label);
        top = LV_MAX(epd_ui_px(454), rename_y + button_height + epd_ui_px(71));
    }
    lv_obj_set_pos(view->body, 0, top);
    lv_obj_set_size(view->body, width, LV_MAX(1, bottom - top));
    view->bottom = bottom;
    if (view->hero_card)
    {
        lv_obj_update_layout(view->body);
        hero_settings_layout(view);
    }
    if (view->name_editor) {
        lv_obj_update_layout(view->body);
        device_name_layout(view);
    }
}

static void device_name_event(lv_event_t *event)
{
    if (!current || !current->foreground || current->popup || storage_changing() || pending_page != NAV_IDLE) return;
    if (lv_event_get_code(event) == LV_EVENT_READY) pending_page = DEVICE_NAME_SAVE;
    else if (lv_event_get_code(event) == LV_EVENT_CLICKED)
        pending_page = (int)(intptr_t)lv_event_get_user_data(event);
}

static lv_obj_t *device_name_button(lv_obj_t *parent, const char *text, int action)
{
    lv_obj_t *button = lv_button_create(parent);
    epd_obj_init(button);
    lv_obj_set_style_border_width(button, 2, 0);
    lv_obj_set_style_border_color(button, lv_color_black(), 0);
    lv_obj_set_style_bg_color(button, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(button, 8, 0);
    lv_obj_set_style_outline_width(button, 2, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_pad(button, -3, LV_STATE_FOCUS_KEY);
    lv_obj_add_event_cb(button, device_name_event, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    lv_obj_t *label = label_create(button, text, 0, 0, 1, ui_font_settings_value());
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_group_add_obj(current->group, button);
    return button;
}

static void device_name_layout(settings_page_t *view)
{
    int32_t width = lv_obj_get_width(current->screen), bottom = ui_shell_content_bottom();
    int32_t top = LV_MAX(SETTINGS_CONTENT_Y, SETTINGS_TITLE_Y + ui_font_settings_title()->line_height + epd_ui_px(32));
    lv_obj_set_pos(view->name_editor, 0, top);
    lv_obj_set_size(view->name_editor, width, LV_MAX(1, bottom - top));
    int32_t height = LV_MAX(epd_ui_touch(72), ui_font_settings_body()->line_height + epd_ui_px(24));
    lv_obj_set_style_text_font(view->name_input, ui_font_settings_body(), 0);
    lv_obj_set_pos(view->name_input, MARGIN, 0);
    lv_obj_set_size(view->name_input, width - 2 * MARGIN, height);
    lv_textarea_set_placeholder_text(view->name_input, epd_get_str(settings_device_name));
    int32_t y = height + epd_ui_px(24), button_width = (width - 2 * MARGIN - epd_ui_px(20)) / 2;
    for (unsigned i = 0; i < 2; ++i)
    {
        lv_obj_t *button = lv_obj_get_child(view->name_editor, i + 1);
        lv_obj_set_pos(button, MARGIN + i * (button_width + epd_ui_px(20)), y);
        lv_obj_set_size(button, button_width, height);
        lv_obj_t *label = lv_obj_get_child(button, 0);
        text_update(label, i ? epd_get_str(settings_save) : epd_get_str(platform_cancel));
        lv_obj_set_style_text_font(label, ui_font_settings_value(), 0);
        lv_obj_set_size(label, button_width - epd_ui_px(24), ui_font_settings_value()->line_height);
        lv_obj_center(label);
    }
    epd_keyboard_refresh(view->name_keyboard);
    int32_t available = LV_MAX(1, bottom - top - y - height - epd_ui_px(32));
    int32_t keyboard_height = LV_MIN(epd_keyboard_preferred_height(view->name_keyboard), available);
    lv_obj_set_size(view->name_keyboard, width, keyboard_height);
    lv_obj_align(view->name_keyboard, LV_ALIGN_BOTTOM_MID, 0, -epd_ui_px(16));
    text_update(view->title, epd_get_str(settings_device_name));
}

static void device_name_edit(settings_page_t *view, bool open)
{
    if (open == (view->name_editor != NULL)) return;
    if (open)
    {
        char name[DEVICE_IDENTITY_NAME_CAPACITY];
        if (device_identity_get_name(name, sizeof(name)) != RT_EOK) return;
        ui_settings_list_set_group(view->list, NULL);
        lv_group_remove_obj(view->rename);
        object_visible(view->body, false);
        object_visible(view->device_name, false);
        object_visible(view->rename, false);
        view->name_editor = lv_obj_create(current->screen);
        epd_obj_init(view->name_editor);
        view->name_input = lv_textarea_create(view->name_editor);
        lv_textarea_set_one_line(view->name_input, true);
        lv_textarea_set_max_length(view->name_input, DEVICE_IDENTITY_NAME_MAX);
        lv_textarea_set_text(view->name_input, name);
        lv_obj_set_style_border_width(view->name_input, 2, 0);
        lv_obj_set_style_border_color(view->name_input, lv_color_black(), 0);
        lv_obj_set_style_shadow_width(view->name_input, 0, LV_STATE_FOCUSED);
        lv_obj_set_style_anim_duration(view->name_input, 0, LV_PART_CURSOR);
        lv_group_add_obj(current->group, view->name_input);
        device_name_button(view->name_editor, epd_get_str(platform_cancel), DEVICE_NAME_CANCEL);
        device_name_button(view->name_editor, epd_get_str(settings_save), DEVICE_NAME_SAVE);
        view->name_keyboard = epd_keyboard_create(view->name_editor, view->name_input, NULL);
        lv_obj_add_event_cb(view->name_keyboard, device_name_event, LV_EVENT_READY, NULL);
        lv_group_focus_obj(view->name_input);
        device_name_layout(view);
    }
    else
    {
        lv_obj_delete(view->name_editor);
        view->name_editor = view->name_input = view->name_keyboard = NULL;
        object_visible(view->body, true);
        object_visible(view->device_name, true);
        object_visible(view->rename, true);
        text_update(view->title, epd_get_str(settings_about));
        lv_group_add_obj(current->group, view->rename);
        ui_settings_list_set_group(view->list, current->group);
        lv_group_focus_obj(view->rename);
    }
}

static void settings_list_create(lv_obj_t *screen)
{
    settings_page_t *view = lv_malloc_zeroed(sizeof(*view));
    current->feature = view;
    if (!view)
    {
        centered_label_i18n(screen, LV_EXT_STR_ID(platform_no_memory), MARGIN, 300, CONTENT_WIDTH, ui_font_settings_body());
        return;
    }
    view->option = option_to_open;
    bool firmware_update = firmware_update_page(view);
    bool ai_hub = ai_hub_page(view);
    view->initial_position_pending = current->id == UI_PAGE_TIMEZONE_SETTINGS ||
                                     (current->id == UI_PAGE_SETTING_OPTIONS && !firmware_update && !ai_hub);
    view->title = current->id == UI_PAGE_SETTING_OPTIONS && !firmware_update && !ai_hub ?
        label_create(screen, ui_settings_label(view->option), SETTINGS_TITLE_X, SETTINGS_TITLE_Y,
                     WIDTH - MARGIN - SETTINGS_TITLE_X, ui_font_settings_title()) :
        page_title_create(screen, firmware_update ? LV_EXT_STR_ID(settings_update) :
                          ai_hub ? LV_EXT_STR_ID(settings_ai_speech) :
                          current->id == UI_PAGE_RESET_SETTINGS ? LV_EXT_STR_ID(settings_reset) :
                          page_title_id(current->id), ui_font_settings_title());
    view->body = lv_obj_create(screen);
    epd_obj_init(view->body);
    if (current->id == UI_PAGE_SETTINGS)
    {
        hero_settings_create(view);
        settings_layout(view);
        hero_settings_update(view);
        return;
    }
    if (current->id == UI_PAGE_ABOUT)
    {
        char name[DEVICE_IDENTITY_NAME_CAPACITY] = "";
        device_identity_get_name(name, sizeof(name));
        view->device_name = centered_label(screen, name, 0, 0, 1, ui_font_settings_title());
        lv_label_set_long_mode(view->device_name, LV_LABEL_LONG_WRAP);
        view->rename = device_name_button(screen, epd_get_str(settings_rename), DEVICE_RENAME);
        lv_obj_set_style_border_width(view->rename, 0, 0);
        lv_obj_set_style_bg_color(view->rename, lv_color_hex(0xffffff), 0);
        lv_obj_set_style_radius(view->rename, LV_RADIUS_CIRCLE, 0);
    }
    settings_layout(view);
    view->list = ui_settings_list_create(view->body, ui_font_settings_body(), ui_font_settings_value(), list_selected, current);
    if (!view->list)
    {
        centered_label_i18n(view->body, LV_EXT_STR_ID(platform_no_memory), 0, 80,
                            lv_obj_get_width(view->body), ui_font_settings_body());
        return;
    }
    ui_settings_list_set_group(view->list, current->group);
}

#define LINK(key_, text_, icon_) \
    {.key=(key_), .kind=UI_SETTINGS_ROW_LINK, .title=(text_), .icon=(icon_), .enabled=true}
#define DISABLED(key_, text_, icon_) \
    {.key=(key_), .kind=UI_SETTINGS_ROW_LINK, .title=(text_), .icon=(icon_), .enabled=false}
#define INFO(key_, title_, value_) \
    {.key=(key_), .kind=UI_SETTINGS_ROW_INFO, .title=(title_), .value=(value_), .enabled=true}
#define SWITCH_ROW(key_, title_, checked_) \
    {.key=(key_), .kind=UI_SETTINGS_ROW_SWITCH, .title=(title_), .checked=(checked_), .enabled=true}
#define CHOICE_ROW(key_, title_, checked_) \
    {.key=(key_), .kind=UI_SETTINGS_ROW_CHOICE, .title=(title_), .checked=(checked_), .enabled=true}
#define SHOW(rows_) settings_rows(view, (rows_), sizeof(rows_) / sizeof((rows_)[0]))

static void settings_rows(settings_page_t *view, const ui_settings_list_row_t *rows, size_t count)
{
    if (view->initial_position_pending)
    {
        for (size_t i = 0; i < count; ++i)
            if (rows[i].checked)
            {
                if (ui_settings_list_set_initial_rows(view->list, rows, count, rows[i].key))
                    view->initial_position_pending = false;
                else current->locale_retry = true;
                return;
            }
    }
    if (ui_settings_list_set_rows(view->list, rows, count))
        view->initial_position_pending = false;
    else current->locale_retry = true;
}

static void firmware_update_clear(settings_page_t *view)
{
    lv_free(view->dfu_path);
    view->dfu_path = NULL;
    view->dfu_confirmation = 0;
}

static bool firmware_zip_selected(const char *path, void *context)
{
    settings_page_t *view = context;
    if (strcmp(storage_path_root(path), STORAGE_SD_ROOT))
    {
        popup_open_i18n(LV_EXT_STR_ID(settings_dfu_tf_only), NULL);
        return false;
    }
    char *selected = lv_strdup(path);
    if (!selected)
    {
        popup_open_i18n(LV_EXT_STR_ID(platform_no_memory), NULL);
        return false;
    }
    firmware_update_clear(view);
    view->dfu_path = selected;
    view->dfu_card_session = storage_card_session();
    return true;
}

static void firmware_update_confirm(settings_page_t *view, int target)
{
    const char *name = view->dfu_path ? strrchr(view->dfu_path, '/') + 1 : NULL;
    popup_confirm_i18n(target == DFU_CONFIRM_ZIP ? LV_EXT_STR_ID(settings_dfu_confirm_zip) :
                      LV_EXT_STR_ID(settings_dfu_confirm_manual), name, target);
    if (!current->popup) return;
    view->dfu_confirmation = target;
    view->dfu_popup_serial = current->popup_serial;
}

static bool firmware_update_action(settings_page_t *view, int target)
{
    if (current->popup)
    {
        if (target == POPUP_CLOSE || target == NAV_BACK)
        {
            popup_close();
            firmware_update_clear(view);
        }
        else if (view->dfu_confirmation && target == view->dfu_confirmation &&
                 current->popup_serial == view->dfu_popup_serial)
        {
            popup_close();
            if (storage_changing() || storage_release_requested() || usb_card_reader_active() ||
                app_installer_busy() || system_reset_busy() || board_power_pending())
                popup_open_i18n(LV_EXT_STR_ID(settings_dfu_busy), NULL);
            else if (target == DFU_CONFIRM_ZIP &&
                     (!view->dfu_path || !storage_session_valid(STORAGE_SD, view->dfu_card_session)))
                popup_open_i18n(LV_EXT_STR_ID(settings_dfu_card_changed), NULL);
            else
            {
                rt_err_t error = epd_dfu_request(target == DFU_CONFIRM_ZIP ? view->dfu_path : NULL);
                if (error == -RT_ENOSYS)
                    popup_open_i18n(LV_EXT_STR_ID(settings_dfu_loader_missing), NULL);
                else if (error == -RT_EBUSY)
                    popup_open_i18n(LV_EXT_STR_ID(settings_dfu_busy), NULL);
                else if (error == -RT_EINVAL && target == DFU_CONFIRM_ZIP)
                    popup_open_i18n(LV_EXT_STR_ID(settings_dfu_package_unavailable), NULL);
                else if (error != RT_EOK)
                    popup_open_i18n(LV_EXT_STR_ID(settings_dfu_request_failed), NULL);
            }
            firmware_update_clear(view);
        }
        return true;
    }
    if (target == DFU_PICK_ZIP)
    {
        firmware_update_clear(view);
        if (!storage_available(STORAGE_SD))
            popup_open_i18n(LV_EXT_STR_ID(platform_insert_card), NULL);
        else if (!epd_file_picker_open(current->screen, ".zip", firmware_zip_selected, view))
            popup_open_i18n(LV_EXT_STR_ID(platform_page_open_failed), NULL);
        return true;
    }
    if (target == DFU_MANUAL)
    {
        firmware_update_clear(view);
        firmware_update_confirm(view, DFU_CONFIRM_MANUAL);
        return true;
    }
    return target == DFU_CONFIRM_ZIP || target == DFU_CONFIRM_MANUAL;
}

static bool reset_can_finish(const system_reset_status_t *state)
{
    return state->kind == SYSTEM_RESET_FACTORY && state->factory_pending && state->internal_done && state->card_pending &&
        (state->phase == SYSTEM_RESET_WAIT_CARD || state->phase == SYSTEM_RESET_FAILED);
}

static void reset_rows(settings_page_t *view)
{
    system_reset_status_t state;
    system_reset_get_status(&state);
    if (view->reset_valid && view->reset_revision != state.revision)
    {
        view->reset_error = RT_EOK;
        if (state.phase != SYSTEM_RESET_IDLE)
            view->reset_prepare_failed = view->reset_start_failed = false;
    }
    bool idle = state.phase == SYSTEM_RESET_IDLE && !state.factory_pending && !view->reset_error;
    ui_settings_list_row_t rows[6] = {
        LINK(RESET_FACTORY, epd_get_str(settings_reset_factory), NULL),
        LINK(RESET_NETWORK, epd_get_str(settings_reset_network), NULL),
        LINK(RESET_CARD, epd_get_str(settings_reset_card), NULL)
    };
    for (unsigned i = 0; i < 3; ++i) rows[i].enabled = idle;
    size_t count = 3;
    const char *message = NULL;
    if (view->reset_error) message = epd_get_str(settings_reset_failed);
    else switch (state.phase)
    {
    case SYSTEM_RESET_PREPARING: message = epd_get_str(settings_reset_preparing); break;
    case SYSTEM_RESET_RUNNING: message = epd_get_str(settings_reset_running); break;
    case SYSTEM_RESET_WAIT_CARD: message = epd_get_str(settings_reset_wait_card); break;
    case SYSTEM_RESET_FAILED: message = epd_get_str(settings_reset_failed); break;
    case SYSTEM_RESET_DONE:
        message = state.card_cancelled ? epd_get_str(settings_reset_ended) : epd_get_str(settings_reset_done); break;
    default: break;
    }
    if (reset_can_finish(&state)) message = epd_get_str(settings_reset_partial);
    if (message) rows[count++] = (ui_settings_list_row_t)INFO(RESET_STATUS, epd_get_str(settings_status), message);
    bool failed = state.phase == SYSTEM_RESET_FAILED || state.phase == SYSTEM_RESET_WAIT_CARD || view->reset_error;
    if (failed)
    {
        rows[count++] = (ui_settings_list_row_t)LINK(RESET_RETRY,
            state.card_pending ? epd_get_str(settings_reset_retry_card) : epd_get_str(settings_reset_retry), NULL);
        if (reset_can_finish(&state))
            rows[count++] = (ui_settings_list_row_t)LINK(RESET_FINISH, epd_get_str(settings_reset_finish), NULL);
        else if (!state.factory_pending && (state.kind != SYSTEM_RESET_FACTORY ||
                 state.phase == SYSTEM_RESET_IDLE || state.phase == SYSTEM_RESET_FAILED))
            rows[count++] = (ui_settings_list_row_t)LINK(RESET_DISMISS, epd_get_str(settings_reset_back), NULL);
    }
    else if (state.phase == SYSTEM_RESET_DONE)
        rows[count++] = (ui_settings_list_row_t)LINK(RESET_DISMISS,
            state.kind == SYSTEM_RESET_FACTORY ? epd_get_str(settings_reset_restart) : epd_get_str(settings_reset_done), NULL);
    if (!ui_settings_list_set_rows(view->list, rows, count))
    { current->locale_retry = true; return; }
    view->reset_revision = state.revision;
    view->reset_locale = epd_locale_revision();
    view->reset_scale = epd_ui_scale_revision();
    view->reset_valid = true;
}

static void reset_prepare(settings_page_t *view, system_reset_kind_t kind)
{
    view->reset_confirmation = 0;
    view->reset_start_failed = false;
    view->reset_error = system_reset_prepare(kind, &view->reset_target);
    view->reset_prepare_failed = view->reset_error != RT_EOK;
    if (view->reset_prepare_failed)
    {
        view->reset_target.kind = kind;
        settings_resume();
        return;
    }
    char capacity[32], message[640];
    if (kind == SYSTEM_RESET_CARD)
    {
        storage_format_size(view->reset_target.card_bytes, capacity, sizeof(capacity));
        EPD_FMT_settings_reset_card_confirm(message, sizeof(message), capacity);
        popup_confirm(message, NULL, RESET_CONFIRM);
    }
    else popup_confirm_i18n(kind == SYSTEM_RESET_NETWORK ? LV_EXT_STR_ID(settings_reset_network_confirm) :
        view->reset_target.include_card ? LV_EXT_STR_ID(settings_reset_factory_card_confirm) :
        LV_EXT_STR_ID(settings_reset_factory_confirm), NULL, RESET_CONFIRM);
    view->reset_confirmation = RESET_CONFIRM;
    view->reset_popup_serial = current->popup_serial;
}

static bool reset_action(settings_page_t *view, int target)
{
    if (!view || !current->foreground) return true;
    system_reset_status_t state;
    system_reset_get_status(&state);
    if (current->popup)
    {
        if (target == POPUP_CLOSE || target == NAV_BACK)
        {
            view->reset_confirmation = 0;
            popup_close();
            settings_resume();
            return true;
        }
        if (!view->reset_confirmation || target != view->reset_confirmation || current->popup_serial != view->reset_popup_serial)
            return true;
        view->reset_confirmation = 0;
        popup_close();
        if (target == RESET_CONFIRM && state.phase == SYSTEM_RESET_IDLE && !state.factory_pending)
        {
            view->reset_error = system_reset_start(&view->reset_target);
            view->reset_start_failed = view->reset_error != RT_EOK;
        }
        else if (target == RESET_FINISH_CONFIRM && reset_can_finish(&state))
            view->reset_error = system_reset_finish_without_card();
        settings_resume();
        return true;
    }
    if (target == RESET_FACTORY || target == RESET_NETWORK || target == RESET_CARD)
    {
        if (state.phase == SYSTEM_RESET_IDLE && !state.factory_pending && !view->reset_error && !storage_changing())
            reset_prepare(view, target == RESET_FACTORY ? SYSTEM_RESET_FACTORY :
                          target == RESET_NETWORK ? SYSTEM_RESET_NETWORK : SYSTEM_RESET_CARD);
        return true;
    }
    if (target == RESET_RETRY)
    {
        if (view->reset_prepare_failed && state.phase == SYSTEM_RESET_IDLE)
            reset_prepare(view, view->reset_target.kind);
        else
        {
            if (view->reset_start_failed && state.phase == SYSTEM_RESET_IDLE)
            {
                view->reset_error = system_reset_start(&view->reset_target);
                view->reset_start_failed = view->reset_error != RT_EOK;
            }
            else if (state.phase == SYSTEM_RESET_FAILED || state.phase == SYSTEM_RESET_WAIT_CARD)
                view->reset_error = system_reset_retry();
            settings_resume();
        }
        return true;
    }
    if (target == RESET_FINISH)
    {
        if (reset_can_finish(&state))
        {
            popup_confirm_i18n(LV_EXT_STR_ID(settings_reset_finish_confirm), NULL, RESET_FINISH_CONFIRM);
            view->reset_confirmation = RESET_FINISH_CONFIRM;
            view->reset_popup_serial = current->popup_serial;
        }
        return true;
    }
    if (target == RESET_DISMISS)
    {
        if (state.phase == SYSTEM_RESET_DONE || (!state.factory_pending &&
            (state.phase == SYSTEM_RESET_IDLE || state.phase == SYSTEM_RESET_FAILED)))
        {
            system_reset_dismiss();
            view->reset_error = RT_EOK;
            view->reset_prepare_failed = view->reset_start_failed = false;
            settings_resume();
        }
        return true;
    }
    if (target == RESET_CONFIRM || target == RESET_FINISH_CONFIRM) return true;
    return false;
}

static ui_settings_list_row_t setting_item(ui_setting_id_t id, char *value, size_t size)
{
    const ui_setting_t *setting = ui_settings_item(id);
    ui_settings_list_row_t row = {.key=SETTING_CHANGE_BASE + id, .title=ui_settings_label(id), .enabled=true};
    row.kind = setting->is_switch ? UI_SETTINGS_ROW_SWITCH : UI_SETTINGS_ROW_LINK;
    row.checked = ui_settings_enabled(id);
    if (!setting->is_switch)
    {
        snprintf(value, size, "%s", ui_settings_value(id));
        row.value = value;
    }
    return row;
}

static void timezone_text(int minutes, char *text, size_t size)
{
    unsigned absolute = minutes < 0 ? (unsigned)-minutes : (unsigned)minutes;
    snprintf(text, size, "UTC%c%02u:%02u", minutes < 0 ? '-' : '+', absolute / 60, absolute % 60);
}

static void timezone_rows(settings_page_t *view)
{
    system_time_settings_t settings;
    system_time_get_settings(&settings);
    unsigned count = (840 + 720) / 15 + 1;
    bool extra = settings.timezone_minutes % 15 != 0;
    if (extra) ++count;
    ui_settings_list_row_t *rows = lv_malloc_zeroed(count * sizeof(*rows));
    char (*names)[16] = lv_malloc(count * sizeof(*names));
    if (!rows || !names)
    { lv_free(rows); lv_free(names); current->locale_retry = true; return; }
    for (unsigned i = 0; i < count; ++i)
    {
        int minutes = extra && i == count - 1 ? settings.timezone_minutes : -720 + (int)i * 15;
        timezone_text(minutes, names[i], sizeof(names[i]));
        rows[i] = (ui_settings_list_row_t)CHOICE_ROW(TIMEZONE_BASE + minutes + 720, names[i], minutes == settings.timezone_minutes);
    }
    settings_rows(view, rows, count);
    lv_free(names); lv_free(rows);
}

static const char *frontlight_mode_name(frontlight_mode_t mode)
{
    if (mode == FRONTLIGHT_COOL) return epd_get_str(settings_frontlight_cool);
    if (mode == FRONTLIGHT_WARM) return epd_get_str(settings_frontlight_warm);
    return epd_get_str(settings_frontlight_mixed);
}

static void option_rows(settings_page_t *view)
{
    const ui_setting_t *setting = ui_settings_item(view->option);
    text_update(view->title, ui_settings_label(view->option));
    ui_settings_list_row_t *rows = lv_malloc_zeroed(setting->option_count * sizeof(*rows));
    char (*names)[64] = lv_malloc(setting->option_count * sizeof(*names));
    if (!rows || !names)
    { lv_free(rows); lv_free(names); current->locale_retry = true; return; }
    for (unsigned i = 0; i < setting->option_count; ++i)
    {
        snprintf(names[i], sizeof(names[i]), "%s", ui_settings_option(view->option, i));
        rows[i] = (ui_settings_list_row_t)CHOICE_ROW(OPTION_BASE + (int)i, names[i], i == ui_settings_index(view->option));
        if (view->option == UI_SETTING_NAVIGATION && i == 1)
            rows[i].value = epd_get_str(settings_config_navigation_help);
    }
    settings_rows(view, rows, setting->option_count);
    lv_free(names); lv_free(rows);
}

static void information_rows(settings_page_t *view)
{
    system_info_t info;
    if (current->id == UI_PAGE_ABOUT) system_info_identity(&info);
    else system_info_snapshot(&info);
    if (current->id == UI_PAGE_ABOUT)
    {
        char rtos[32];
        snprintf(rtos, sizeof(rtos), "%ld.%ld.%ld", RT_VERSION, RT_SUBVERSION, RT_REVISION);
        ui_settings_list_row_t rows[] = {
            INFO(-1, epd_get_str(settings_product), info.product),
            INFO(-2, epd_get_str(settings_model), info.model),
            {.key=ABOUT_VERSION_TAP, .kind=UI_SETTINGS_ROW_LINK,
             .title=epd_get_str(settings_ui_version), .value=info.ui_version,
             .enabled=true, .no_chevron=true, .no_separator=true},
            INFO(-4, epd_get_str(settings_rtos_version), rtos),
            INFO(-5, epd_get_str(settings_sdk_version), info.sdk[0] ? info.sdk : "--"),
            INFO(-6, epd_get_str(settings_build_date), info.build_date),
            LINK(UI_PAGE_STATUS_INFO, epd_get_str(settings_status), NULL)
        };
        for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i)
        {
            if (rows[i].kind == UI_SETTINGS_ROW_INFO) rows[i].kind = UI_SETTINGS_ROW_INLINE_INFO;
            rows[i].no_separator = true;
        }
        SHOW(rows);
    }
    else
    {
        char addresses[SYSTEM_INFO_ADDRESS_CAPACITY * (IPADDR_STRLEN_MAX + 1) + 1];
        addresses[0] = 0;
        for (unsigned i = 0; i < info.address_count; ++i)
        {
            if (i) strcat(addresses, "\n");
            strcat(addresses, info.addresses[i]);
        }
        char uptime[96];
        EPD_FMT_settings_uptime_value(uptime, sizeof(uptime), (unsigned)(info.uptime_minutes / 1440),
                                     (unsigned)(info.uptime_minutes / 60 % 24), (unsigned)(info.uptime_minutes % 60));
        ui_settings_list_row_t rows[] = {
            INFO(-1, epd_get_str(settings_ip), addresses[0] ? addresses : "--"),
            INFO(-2, epd_get_str(settings_wifi_mac), info.mac[0] ? info.mac : "--"),
            INFO(-3, epd_get_str(settings_bt_addr), info.bt[0] ? info.bt : "--"),
            INFO(-4, epd_get_str(settings_uptime), uptime)
        };
        SHOW(rows);
    }
}

void settings_resume(void)
{
    if (current && settings_wireless_handles(current->id)) { settings_wireless_resume(); return; }
    settings_page_t *view = settings_page();
    if (!view) return;
    if (current->id == UI_PAGE_SETTINGS && view->hero_card)
    {
        if (current->popup) { current->locale_retry = true; return; }
        settings_layout(view);
        hero_settings_update(view);
        view->poll_tick = lv_tick_get();
        return;
    }
    if (!view->list) return;
    if (current->popup) { current->locale_retry = true; return; }
    bool scale_changed = current->scale_revision != epd_ui_scale_revision();
    if (view->name_editor || scale_changed || view->bottom != ui_shell_content_bottom() ||
        lv_obj_get_width(view->body) != lv_obj_get_width(current->screen) ||
        (view->device_name && current->locale_revision != epd_locale_revision()))
        settings_layout(view);
    if (view->name_editor) return;
    if (scale_changed &&
        !ui_settings_list_refresh_fonts(view->list, ui_font_settings_body(), ui_font_settings_value()))
        current->locale_retry = true;
    switch (current->id)
    {
    case UI_PAGE_DISPLAY_SETTINGS:
    {
        char refresh[64], brightness[48], navigation[64];
        reading_font_info_t font;
        bool found = reading_font_get(READING_FONT_BUILTIN, &font);
        frontlight_snapshot_t light;
        frontlight_get(&light);
        if (!light.output_valid) strcpy(brightness, "--");
        else if (light.output_percent == 0) snprintf(brightness, sizeof(brightness), "%s", epd_get_str(settings_frontlight_off));
        else snprintf(brightness, sizeof(brightness), "%u%% · %s", (unsigned)light.output_percent, frontlight_mode_name(light.mode));
        ui_settings_list_row_t rows[] = {
            {.key=UI_PAGE_FRONTLIGHT, .kind=UI_SETTINGS_ROW_LINK,
             .title=epd_get_str(settings_frontlight), .value=brightness, .enabled=light.available},
            {.key=UI_PAGE_READING_FONTS, .kind=UI_SETTINGS_ROW_LINK,
             .title=epd_get_str(reading_fonts_title), .value=found && font.available ? font.name : "MiSans", .enabled=true},
            {.key=UI_PAGE_UI_SCALE, .kind=UI_SETTINGS_ROW_LINK,
             .title=ui_settings_label(UI_SETTING_UI_SCALE), .value=ui_settings_value(UI_SETTING_UI_SCALE), .enabled=true},
            setting_item(UI_SETTING_FULL_REFRESH, refresh, sizeof(refresh)),
            setting_item(UI_SETTING_NAVIGATION, navigation, sizeof(navigation))
        };
        SHOW(rows); break;
    }
    case UI_PAGE_TEXT_SETTINGS:
    {
        ui_settings_list_row_t rows[UI_SETTING_ENCODING - UI_SETTING_FONT_SIZE + 2];
        char values[UI_SETTING_ENCODING - UI_SETTING_FONT_SIZE + 2][64];
        rows[0] = setting_item(UI_SETTING_TOUCH, values[0], sizeof(values[0]));
        for (unsigned i = UI_SETTING_FONT_SIZE; i <= UI_SETTING_ENCODING; ++i)
            rows[i - UI_SETTING_FONT_SIZE + 1] = setting_item(i, values[i - UI_SETTING_FONT_SIZE + 1], sizeof(values[0]));
        SHOW(rows); break;
    }
    case UI_PAGE_NETWORK_SETTINGS:
    {
        ui_settings_list_row_t rows[] = {
            LINK(UI_PAGE_WIFI_SETTINGS, "WLAN", &ui_icon_wifi_entry),
            LINK(UI_PAGE_BLUETOOTH_SETTINGS, ui_settings_label(UI_SETTING_BLUETOOTH), &ui_icon_bt_entry),
            LINK(UI_PAGE_USB_SETTINGS, "USB", &ui_icon_usb),
            LINK(UI_PAGE_NETWORK_STATUS, epd_get_str(settings_network), &ui_icon_settings_network)
        };
        for (unsigned i = 0; i < sizeof(rows)/sizeof(rows[0]); ++i)
        {
            rows[i].no_chevron = true;
            bool last = i + 1 == sizeof(rows)/sizeof(rows[0]);
            rows[i].min_height = epd_ui_touch(last ? 60 : 110);
            rows[i].icon_size = epd_ui_px(60);
            rows[i].bottom_gap = epd_ui_px(last ? 0 : 50);
        }
        SHOW(rows); break;
    }
    case UI_PAGE_NETWORK_STATUS:
    {
        network_snapshot_t network;
        network_snapshot(&network);
        ui_settings_list_row_t rows[] = {
            INFO(-2, epd_get_str(settings_active_network), !network.ready ? epd_get_str(settings_no_network) :
                 network.source == NETWORK_WIFI ? "WLAN" : "Bluetooth PAN")
        };
        SHOW(rows); break;
    }
    case UI_PAGE_USB_SETTINGS:
    {
        usb_card_reader_status_t usb;
        usb_card_reader_status(&usb);
        const char *state = !usb.supported ? epd_get_str(settings_usb_unavailable) :
            usb.error ? epd_get_str(platform_setting_failed) :
            usb.busy ? epd_get_str(settings_usb_preparing) :
            usb.ready ? epd_get_str(settings_usb_shared) :
            usb.enabled ? epd_get_str(settings_usb_waiting) :
            !usb.connected ? epd_get_str(settings_no_network) :
            !storage_available(STORAGE_SD) ? epd_get_str(platform_insert_card) : epd_get_str(settings_usb_local);
        ui_settings_list_row_t rows[] = {
            {.key=USB_CARD_READER, .kind=UI_SETTINGS_ROW_SWITCH,
             .title=epd_get_str(settings_usb_card_reader), .checked=usb.enabled,
             .enabled=usb.supported && !usb.busy && (usb.enabled || (usb.connected && storage_available(STORAGE_SD)))},
            INFO(-1, epd_get_str(settings_status), state)
        };
        SHOW(rows); break;
    }
    case UI_PAGE_APP_MANAGEMENT:
    {
        ui_settings_list_row_t rows[] = {
            LINK(UI_PAGE_APP_INSTALL, epd_get_str(platform_title_install), NULL),
            LINK(UI_PAGE_APP_UNINSTALL, epd_get_str(platform_title_uninstall), NULL),
            LINK(UI_PAGE_APP_SETTINGS, epd_get_str(platform_title_app_settings), NULL),
            LINK(LOAD_CARD_APPS, epd_get_str(platform_load_card_apps), NULL),
            LINK(UI_PAGE_STORAGE, epd_get_str(platform_title_storage), NULL),
            LINK(UI_PAGE_MEMORY, epd_get_str(platform_title_memory), NULL)
        };
        SHOW(rows); break;
    }
    case UI_PAGE_MORE_SETTINGS:
    {
        ui_settings_list_row_t rows[] = {
            LINK(UI_PAGE_AI_SETTINGS, epd_get_str(ai_title), NULL),
            LINK(UI_PAGE_SPEECH_SETTINGS, epd_get_str(speech_title), NULL),
            LINK(UI_PAGE_LANGUAGE_SETTINGS, epd_get_str(platform_title_language), NULL),
            LINK(UI_PAGE_MEMORY, epd_get_str(platform_title_memory), NULL),
            LINK(UI_PAGE_TIME_SETTINGS, epd_get_str(settings_time), NULL),
            LINK(UI_PAGE_STORAGE, epd_get_str(platform_title_storage), NULL),
            SWITCH_ROW(PRIVACY_TELEMETRY, epd_get_str(settings_privacy_telemetry), epd_cloud_telemetry_enabled()),
            LINK(UI_PAGE_RESET_SETTINGS, epd_get_str(settings_reset), NULL)
        };
        SHOW(rows); break;
    }
    case UI_PAGE_LOCK_OPTIONS:
    {
        char timeout[64], sleep[64], cover_id[32] = "";
        const char *cover_label = epd_get_str(wallpaper_cover_system);
        wallpaper_get_cover_source(cover_id, sizeof(cover_id));
        if (cover_id[0])
        {
            app_catalog_refresh();
            cover_label = cover_id;
            for (unsigned i = 0; i < app_catalog_count(); ++i)
            {
                const epd_app_entry_t *e = app_catalog_get(i);
                if (e && !strcmp(e->id, cover_id))
                {
                    if (e->name[0]) cover_label = e->name;
                    break;
                }
            }
        }
        ui_settings_list_row_t rows[] = {
            LINK(UI_PAGE_LOCK_SETTINGS, epd_get_str(shell_lockscreen), NULL),
            {.key=UI_PAGE_WALLPAPER, .kind=UI_SETTINGS_ROW_LINK,
             .title=epd_get_str(wallpaper_title), .value=cover_label, .enabled=true},
            setting_item(UI_SETTING_TIMEOUT, timeout, sizeof(timeout)),
            setting_item(UI_SETTING_SYSTEM_SLEEP, sleep, sizeof(sleep))
        };
        SHOW(rows); break;
    }
    case UI_PAGE_TIME_SETTINGS:
    {
        system_time_settings_t settings;
        system_time_get_settings(&settings);
        char time[48], zone[16];
        system_time_format(system_time_get_utc(), epd_locale_get(), true, time, sizeof(time));
        timezone_text(settings.timezone_minutes, zone, sizeof(zone));
        ui_settings_list_row_t rows[] = {
            SWITCH_ROW(TIME_AUTOMATIC, epd_get_str(settings_time_auto), settings.automatic),
            {.key=UI_PAGE_TIME_EDIT, .kind=UI_SETTINGS_ROW_LINK, .title=epd_get_str(settings_time), .value=time, .enabled=!settings.automatic},
            {.key=UI_PAGE_TIMEZONE_SETTINGS, .kind=UI_SETTINGS_ROW_LINK, .title=epd_get_str(settings_timezone), .value=zone, .enabled=true},
            SWITCH_ROW(TIME_HOUR24, epd_get_str(settings_hour24), settings.hour24)
        };
        SHOW(rows); break;
    }
    case UI_PAGE_RESET_SETTINGS: reset_rows(view); break;
    case UI_PAGE_TIMEZONE_SETTINGS: timezone_rows(view); break;
    case UI_PAGE_SETTING_OPTIONS:
        if (firmware_update_page(view))
        {
            ui_settings_list_row_t rows[] = {
                LINK(DFU_PICK_ZIP, epd_get_str(settings_dfu_pick_zip), NULL),
                LINK(DFU_MANUAL, epd_get_str(settings_dfu_manual), NULL)
            };
            SHOW(rows);
        }
        else if (ai_hub_page(view))
        {
            ui_settings_list_row_t rows[] = {
                LINK(UI_PAGE_AI_SETTINGS, epd_get_str(ai_title), NULL),
                LINK(UI_PAGE_SPEECH_SETTINGS, epd_get_str(speech_title), NULL)
            };
            SHOW(rows);
        }
        else option_rows(view);
        break;
    case UI_PAGE_ABOUT: case UI_PAGE_STATUS_INFO: information_rows(view); break;
    default: break;
    }
    view->poll_tick = lv_tick_get();
}

bool settings_action(int *request)
{
    if (settings_wireless_handles(current->id)) return settings_wireless_action(request);
    int target = *request;
    if (current->id == UI_PAGE_RESET_SETTINGS) return reset_action(settings_page(), target);
    settings_page_t *view = settings_page();
    if (firmware_update_page(view)) return firmware_update_action(view, target);
    if (current->popup)
    {
        if (current->id == UI_PAGE_ABOUT && view && view->eval_pending_op &&
            current->popup_serial == view->eval_popup_serial)
        {
            if (target == POPUP_CLOSE || target == NAV_BACK)
            {
                view->eval_pending_op = 0;
                popup_close();
                return true;
            }
            if (target == EVAL_ACTION_CONFIRM)
            {
                int op = view->eval_pending_op;
                view->eval_pending_op = 0;
                popup_close();
                if (op == 1) epd_cloud_request_eval_async();
                else if (op == 2) epd_cloud_sync_eval_async();
                else if (op == 3) epd_cloud_exit_eval_async();
                view->eval_waiting = true;
                popup_open_i18n(op == 3 ? LV_EXT_STR_ID(eval_modal_exited) : LV_EXT_STR_ID(eval_modal_submitted),
                                epd_device_id_short());
                return true;
            }
        }
        return false;
    }
    if (current->id == UI_PAGE_SETTINGS && (target == DFU_OPEN || target == AI_HUB_OPEN))
    {
        if (target == DFU_OPEN) { *request = UI_PAGE_FIRMWARE_UPDATE; return false; }
        option_to_open = AI_HUB_OPTION;
        *request = UI_PAGE_SETTING_OPTIONS;
        return false;
    }
    if (current->id == UI_PAGE_MORE_SETTINGS && target == PRIVACY_TELEMETRY)
    {
        bool ok_p = epd_cloud_set_telemetry_enabled(!epd_cloud_telemetry_enabled());
        settings_resume();
        if (!ok_p) popup_open_i18n(LV_EXT_STR_ID(platform_setting_failed), NULL);
        return true;
    }
    if (current->id == UI_PAGE_ABOUT)
    {
        if (target == ABOUT_VERSION_TAP)
        {
            uint32_t now = lv_tick_get();
            if (view->ver_tap_count > 0 && lv_tick_elaps(view->ver_tap_tick) > 3000u)
                view->ver_tap_count = 0;
            view->ver_tap_tick = now;
            if (++view->ver_tap_count >= 5u)
            {
                view->ver_tap_count = 0;
                const char *sid = epd_device_id_short();
                char msg[256];
                epd_eval_snapshot_t ev;
                epd_eval_get_snapshot(&ev);
                if (ev.active)
                {
                    EPD_FMT_eval_modal_active(msg, sizeof(msg), (unsigned)ev.config_version, sid);
                    popup_confirm(msg, epd_device_id_get(), EVAL_ACTION_CONFIRM);
                    view->eval_pending_op = 3;
                    view->eval_popup_serial = current->popup_serial;
                }
                else if (!epd_cloud_is_configured())
                {
                    EPD_FMT_eval_modal_unconfigured(msg, sizeof(msg), sid);
                    popup_open(msg, epd_device_id_get());
                }
                else if (!network_ready())
                {
                    EPD_FMT_eval_modal_offline(msg, sizeof(msg), sid);
                    popup_open(msg, epd_device_id_get());
                }
                else if (ev.status == EPD_EVAL_PENDING)
                {
                    EPD_FMT_eval_modal_pending(msg, sizeof(msg), sid);
                    popup_confirm(msg, epd_device_id_get(), EVAL_ACTION_CONFIRM);
                    view->eval_pending_op = 2;
                    view->eval_popup_serial = current->popup_serial;
                }
                else if (ev.status == EPD_EVAL_REJECTED)
                {
                    EPD_FMT_eval_modal_rejected(msg, sizeof(msg), sid);
                    popup_confirm(msg, epd_device_id_get(), EVAL_ACTION_CONFIRM);
                    view->eval_pending_op = 1;
                    view->eval_popup_serial = current->popup_serial;
                }
                else
                {
                    EPD_FMT_eval_modal_apply(msg, sizeof(msg), sid);
                    popup_confirm(msg, epd_device_id_get(), EVAL_ACTION_CONFIRM);
                    view->eval_pending_op = 1;
                    view->eval_popup_serial = current->popup_serial;
                }
            }
            return true;
        }
        if (target == DEVICE_RENAME) { device_name_edit(view, true); return true; }
        if (view->name_editor)
        {
            if (target == DEVICE_NAME_CANCEL || target == NAV_BACK) device_name_edit(view, false);
            else if (target == DEVICE_NAME_SAVE)
            {
                const char *name = lv_textarea_get_text(view->name_input);
                rt_err_t result = device_identity_request_name(name);
                if (result != RT_EOK)
                    popup_open_i18n(result == -RT_EINVAL ? LV_EXT_STR_ID(settings_name_invalid) :
                                   LV_EXT_STR_ID(platform_setting_failed), NULL);
                else
                {
                    rt_err_t bluetooth = btpan_set_local_name(name);
                    text_update(view->device_name, name);
                    device_name_edit(view, false);
                    settings_resume();
                    if (bluetooth != RT_EOK && bluetooth != -RT_ENOSYS)
                        popup_open_i18n(LV_EXT_STR_ID(settings_name_bluetooth_failed), NULL);
                }
            }
            return true;
        }
    }
    ui_page_id_t page = current->id;
    bool ok;
    if (page == UI_PAGE_USB_SETTINGS && target == USB_CARD_READER)
    {
        usb_card_reader_status_t usb;
        usb_card_reader_status(&usb);
        ok = !app_installer_busy() && !board_power_pending() &&
             usb_card_reader_set_enabled(!usb.enabled);
        settings_resume();
        if (!ok) popup_open_i18n(LV_EXT_STR_ID(platform_setting_failed), NULL);
        return true;
    }
    if (page == UI_PAGE_LANGUAGE_SETTINGS && (target == LANGUAGE_CHINESE || target == LANGUAGE_ENGLISH))
    {
        if (!epd_locale_request(target == LANGUAGE_CHINESE ? "zh_cn" : "en_us"))
            popup_open_i18n(LV_EXT_STR_ID(platform_language_save_failed), NULL);
        else { language_settings_resume(); page_retranslate(); }
        return true;
    }
    if (page == UI_PAGE_APP_MANAGEMENT && target == LOAD_CARD_APPS)
    {
        if (!storage_available(STORAGE_SD)) popup_open_i18n(LV_EXT_STR_ID(platform_insert_card), NULL);
        else app_card_request();
        return true;
    }
    if (page == UI_PAGE_TIME_SETTINGS && (target == TIME_AUTOMATIC || target == TIME_HOUR24))
    {
        system_time_settings_t settings;
        system_time_get_settings(&settings);
        ok = target == TIME_AUTOMATIC ? system_time_request_automatic(!settings.automatic) : system_time_request_hour24(!settings.hour24);
    }
    else if (page == UI_PAGE_TIMEZONE_SETTINGS && target >= TIMEZONE_BASE && target <= TIMEZONE_BASE + 1560)
        ok = system_time_request_timezone(target - TIMEZONE_BASE - 720);
    else if (page == UI_PAGE_SETTING_OPTIONS && view && !ai_hub_page(view) &&
             ui_settings_item(view->option) && target >= OPTION_BASE &&
             target < OPTION_BASE + (int)ui_settings_item(view->option)->option_count)
    {
        ok = ui_settings_set(view->option, target - OPTION_BASE);
    }
    else if (target >= SETTING_CHANGE_BASE && target < SETTING_CHANGE_BASE + UI_SETTING_COUNT)
    {
        ui_setting_id_t id = target - SETTING_CHANGE_BASE;
        bool allowed = (page == UI_PAGE_TEXT_SETTINGS && (id == UI_SETTING_TOUCH || (id >= UI_SETTING_FONT && id <= UI_SETTING_ENCODING))) ||
                       (page == UI_PAGE_DISPLAY_SETTINGS && (id == UI_SETTING_FULL_REFRESH ||
                         id == UI_SETTING_NAVIGATION)) ||
                       (page == UI_PAGE_LOCK_OPTIONS && (id == UI_SETTING_TIMEOUT || id == UI_SETTING_SYSTEM_SLEEP)) ||
                       (page == UI_PAGE_BLUETOOTH_SETTINGS && id == UI_SETTING_BLUETOOTH);
        if (!allowed) return true;
        if (id == UI_SETTING_FONT) { *request = UI_PAGE_READING_FONTS; return false; }
        if (!ui_settings_item(id)->is_switch)
        { option_to_open = id; *request = UI_PAGE_SETTING_OPTIONS; return false; }
        ok = ui_settings_cycle(id);
    }
    else return false;
    settings_resume();
    if (!ok) popup_open_i18n(LV_EXT_STR_ID(platform_setting_failed), NULL);
    return true;
}

void settings_process(void)
{
    if (!current || !current->foreground) return;
    if (settings_wireless_handles(current->id)) { settings_wireless_process(); return; }
    app_list_process();
    lock_settings_process();
    memory_page_process();
    settings_time_edit_process();
    frontlight_page_process();
    sound_page_process();
    scale_page_process();
    ui_firmware_update_process();
    if (current->id == UI_PAGE_SETTINGS && settings_open_update_pending && !current->popup && pending_page == NAV_IDLE)
    {
        settings_open_update_pending = false;
        pending_page = UI_PAGE_FIRMWARE_UPDATE;
        return;
    }
    settings_page_t *view = settings_page();
    if (!view || current->popup) return;
    if (view->hero_card)
    {
        if (view->bottom != ui_shell_content_bottom()) settings_layout(view);
        if (lv_tick_elaps(view->poll_tick) >= 1500 && lv_refreshing_done())
        {
            hero_settings_update(view);
            view->poll_tick = lv_tick_get();
        }
        return;
    }
    if (!view->list) return;
    if (view->bottom != ui_shell_content_bottom()) settings_layout(view);
    if (firmware_update_page(view))
    {
        if (view->dfu_confirmation) firmware_update_clear(view);
        else if (view->dfu_path && lv_refreshing_done()) firmware_update_confirm(view, DFU_CONFIRM_ZIP);
        return;
    }
    if (current->id == UI_PAGE_RESET_SETTINGS)
    {
        system_reset_status_t state;
        system_reset_get_status(&state);
        if (lv_refreshing_done() && (!view->reset_valid || view->reset_revision != state.revision ||
            view->reset_locale != epd_locale_revision() || view->reset_scale != epd_ui_scale_revision()))
            settings_resume();
        return;
    }
    if (lv_tick_elaps(view->poll_tick) >= 1000 && lv_refreshing_done() &&
        (current->id == UI_PAGE_TIME_SETTINGS || current->id == UI_PAGE_STATUS_INFO ||
         current->id == UI_PAGE_NETWORK_STATUS || current->id == UI_PAGE_BLUETOOTH_SETTINGS ||
         current->id == UI_PAGE_USB_SETTINGS || current->id == UI_PAGE_TEXT_SETTINGS ||
         current->id == UI_PAGE_DISPLAY_SETTINGS)) settings_resume();
}

void settings_pause(void)
{
    if (current && settings_wireless_handles(current->id)) settings_wireless_pause();
}

void settings_stop(void)
{
    if (current && settings_wireless_handles(current->id)) { settings_wireless_stop(); return; }
    settings_page_t *view = settings_page();
    if (!view) return;
    if (firmware_update_page(view))
    {
        epd_file_picker_cancel(current->screen);
        firmware_update_clear(view);
    }
    if (view->list) ui_settings_list_destroy(view->list);
    lv_free(view);
    current->feature = NULL;
}

void settings_restore_focus(void)
{
    if (current && settings_wireless_handles(current->id)) { settings_wireless_restore_focus(); return; }
    settings_page_t *view = settings_page();
    if (!view) return;
    if (view->name_editor)
    {
        lv_group_add_obj(current->group, view->name_input);
        for (unsigned i = 1; i <= 2; ++i)
            lv_group_add_obj(current->group, lv_obj_get_child(view->name_editor, i));
    }
    else if (view->hero_card)
    {
        lv_group_add_obj(current->group, view->hero_card);
        for (unsigned i = 0; i < HERO_ROW_COUNT; ++i)
            if (view->hero_rows[i].row) lv_group_add_obj(current->group, view->hero_rows[i].row);
    }
    else
    {
        if (view->rename) lv_group_add_obj(current->group, view->rename);
        if (view->list) ui_settings_list_set_group(view->list, current->group);
    }
}

static int app_main(intent_t intent)
{
    const char *page = intent ? intent_get_string(intent, "page") : NULL;
    settings_open_update_pending = (page && strcmp(page, "update") == 0);
    return ui_navigation_start("settings", UI_PAGE_SETTINGS);
}
BUILTIN_APP_EXPORT(LV_EXT_STR_ID(platform_app_settings), &ui_icon_settings_app, "settings", app_main, 1);

void settings_create(lv_obj_t *screen) { settings_list_create(screen); }
void display_settings_create(lv_obj_t *screen) { settings_list_create(screen); }
void network_settings_create(lv_obj_t *screen) { settings_list_create(screen); }
void wifi_settings_create(lv_obj_t *screen) { settings_wireless_create(screen); }
void app_management_create(lv_obj_t *screen) { settings_list_create(screen); }
void text_settings_create(lv_obj_t *screen) { settings_list_create(screen); }
void about_create(lv_obj_t *screen) { settings_list_create(screen); }
void settings_more_create(lv_obj_t *screen) { settings_list_create(screen); }
void settings_time_create(lv_obj_t *screen) { settings_list_create(screen); }
void settings_timezone_create(lv_obj_t *screen) { settings_list_create(screen); }
void settings_status_create(lv_obj_t *screen) { settings_list_create(screen); }
void settings_lock_options_create(lv_obj_t *screen) { settings_list_create(screen); }
void settings_network_status_create(lv_obj_t *screen) { settings_list_create(screen); }
void settings_bluetooth_create(lv_obj_t *screen) { settings_wireless_create(screen); }
void settings_usb_create(lv_obj_t *screen) { settings_list_create(screen); }
void settings_reset_create(lv_obj_t *screen) { settings_list_create(screen); }
void settings_options_create(lv_obj_t *screen) { settings_list_create(screen); }

void language_settings_resume(void)
{
    bool english = strcmp(epd_locale_get(), "en_us") == 0;
    for (unsigned i = 0; i < 2; ++i)
    {
        lv_obj_t *option = current->language_options[i];
        if (!option) continue;
        lv_obj_set_pos(option, MARGIN, epd_ui_px(194) + (int)i * epd_ui_px(108));
        lv_obj_set_size(option, CONTENT_WIDTH, epd_ui_touch(80));
        lv_obj_t *label = lv_obj_get_child(option, 0);
        lv_obj_set_style_text_font(label, ui_font_settings_body(), 0);
        lv_obj_set_size(label, CONTENT_WIDTH - epd_ui_px(96), ui_font_settings_body()->line_height);
        lv_obj_set_pos(label, epd_ui_px(72), (epd_ui_touch(80) - ui_font_settings_body()->line_height) / 2);
        lv_obj_t *radio = lv_obj_get_child(option, 1);
        lv_obj_set_size(radio, epd_ui_px(24), epd_ui_px(24));
        lv_obj_set_pos(radio, epd_ui_px(24), (epd_ui_touch(80) - epd_ui_px(24)) / 2);
        if ((i == 1) == english) lv_obj_add_state(option, LV_STATE_CHECKED);
        else lv_obj_remove_state(option, LV_STATE_CHECKED);
    }
}

void language_settings_create(lv_obj_t *screen)
{
    page_title_create(screen, LV_EXT_STR_ID(platform_title_language), ui_font_settings_title());
    static const char *const names[] = {"简体中文", "English"};
    for (unsigned i = 0; i < 2; ++i)
    {
        lv_obj_t *row = button_create(screen, MARGIN, 194 + (int)i * 108,
                                     CONTENT_WIDTH, 80, NULL, i ? LANGUAGE_ENGLISH : LANGUAGE_CHINESE);
        current->language_options[i] = row;
        label_create(row, names[i], 72, 20, CONTENT_WIDTH - 96, ui_font_settings_body());
        lv_obj_t *radio = panel_create(row, 24, 28, 24, 24);
        lv_obj_remove_flag(radio, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(radio, LV_OBJ_FLAG_STATE_TRICKLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_STATE_TRICKLE);
        lv_obj_set_style_radius(radio, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(radio, lv_color_black(), LV_STATE_CHECKED);
        lv_obj_set_style_border_color(radio, lv_color_black(), 0);
    }
    language_settings_resume();
}
