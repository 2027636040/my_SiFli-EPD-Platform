/* SPDX-License-Identifier: Apache-2.0 */
#include "ui_firmware_update.h"
#include "ui_internal.h"
#include "bloom_style.h"
#include "ui_shell.h"
#include "services/cloud/epd_cloud.h"
#include "services/cloud/epd_ota.h"
#include "services/epd_dfu_request.h"
#include "services/system_info.h"
#include "services/storage.h"
#include "services/storage_internal.h"
#include "services/usb_card_reader.h"
#include "services/system_reset.h"
#include "platform/epd_app.h"
#include "platform/epd_file_picker.h"
#include "platform/app_installer.h"
#include "boards/board_service.h"
#include <stdio.h>
#include <string.h>

enum
{
    OTA_ACT_PRIMARY   = -7500,
    OTA_ACT_SECONDARY = -7501,
    OTA_ACT_LOCAL_ZIP = -7502,
    OTA_ACT_RECOVERY  = -7503,
    OTA_ACT_CONFIRM_ZIP    = -7504,
    OTA_ACT_CONFIRM_MANUAL = -7505,
};

typedef struct
{
    lv_obj_t *title;
    lv_obj_t *hero_card;
    lv_obj_t *hero_status;
    lv_obj_t *hero_version;
    lv_obj_t *hero_detail;
    lv_obj_t *progress_bar;
    lv_obj_t *notes_card;
    lv_obj_t *notes_title;
    lv_obj_t *notes_body;
    lv_obj_t *btn_primary;
    lv_obj_t *btn_secondary;
    lv_obj_t *footer_zip;
    lv_obj_t *footer_recovery;

    uint32_t last_ota_rev;
    uint8_t last_pct;
    uint32_t last_draw_tick;
    int32_t bottom;

    char *dfu_path;
    uint32_t dfu_card_session;
    uint32_t dfu_popup_serial;
    int dfu_confirmation;
} fw_update_view_t;

static fw_update_view_t *fw_view(void)
{
    return (current && current->id == UI_PAGE_FIRMWARE_UPDATE) ? (fw_update_view_t *)current->feature : NULL;
}

static void fw_clear_dfu(fw_update_view_t *v)
{
    if (!v) return;
    lv_free(v->dfu_path);
    v->dfu_path = NULL;
    v->dfu_confirmation = 0;
}

static void fw_clicked(lv_event_t *event)
{
    if (!current || !current->foreground || current->popup || storage_changing() || pending_page != NAV_IDLE) return;
    pending_page = (int)(intptr_t)lv_event_get_user_data(event);
}

static lv_obj_t *fw_make_btn(lv_obj_t *parent, int action, bool primary)
{
    lv_obj_t *btn = lv_button_create(parent);
    epd_obj_init(btn);
    lv_obj_t *lbl = label_create(btn, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SUBTITLE));
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    if (primary) bloom_style_button_primary(btn, BLOOM_RADIUS_CTRL);
    else bloom_style_button_secondary(btn, BLOOM_RADIUS_CTRL);
    lv_obj_set_style_outline_color(btn, BLOOM_COLOR_INK, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(btn, 3, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_pad(btn, 2, LV_STATE_FOCUS_KEY);
    lv_obj_add_event_cb(btn, fw_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    lv_group_add_obj(current->group, btn);
    if (current->focus_count < FOCUS_CAPACITY) current->focus_items[current->focus_count++] = btn;
    return btn;
}

static lv_obj_t *fw_make_footer_link(lv_obj_t *parent, int action)
{
    lv_obj_t *btn = lv_button_create(parent);
    epd_obj_init(btn);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_bg_color(btn, BLOOM_COLOR_SURFACE_LOW, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_radius(btn, epd_ui_px(BLOOM_RADIUS_CHIP), 0);
    lv_obj_set_style_outline_color(btn, BLOOM_COLOR_INK, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(btn, 2, LV_STATE_FOCUS_KEY);
    lv_obj_t *lbl = label_create(btn, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
    lv_obj_set_style_text_color(lbl, BLOOM_COLOR_INK_MUTED, 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn, fw_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    lv_group_add_obj(current->group, btn);
    if (current->focus_count < FOCUS_CAPACITY) current->focus_items[current->focus_count++] = btn;
    return btn;
}

static void fw_layout(fw_update_view_t *v)
{
    if (!v || !current) return;
    int32_t w = lv_obj_get_width(current->screen);
    int32_t bottom = ui_shell_content_bottom();
    v->bottom = bottom;

    int32_t margin = epd_ui_px(28);
    int32_t card_w = LV_MAX(1, w - 2 * margin);
    int32_t top = LV_MAX(SETTINGS_CONTENT_Y, SETTINGS_TITLE_Y + ui_font_settings_title()->line_height + epd_ui_px(28));

    if (v->title)
    {
        lv_obj_set_style_text_font(v->title, ui_font_settings_title(), 0);
        lv_obj_set_pos(v->title, SETTINGS_TITLE_X, SETTINGS_TITLE_Y);
        lv_obj_set_size(v->title, w - MARGIN - SETTINGS_TITLE_X, ui_font_settings_title()->line_height);
    }

    const lv_font_t *title_f = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *sub_f   = epd_app_font_role(EPD_FONT_SUBTITLE);
    const lv_font_t *small_f = epd_app_font_role(EPD_FONT_SMALL);

    /* Hero Card */
    int32_t hero_h = epd_ui_px(250);
    lv_obj_set_pos(v->hero_card, margin, top);
    lv_obj_set_size(v->hero_card, card_w, hero_h);
    int32_t pad = epd_ui_px(24);
    int32_t iw = LV_MAX(1, card_w - 2 * pad);
    lv_obj_set_style_text_font(v->hero_status, title_f, 0);
    lv_obj_set_pos(v->hero_status, pad, pad);
    lv_obj_set_size(v->hero_status, iw, title_f->line_height + epd_ui_px(6));

    lv_obj_set_style_text_font(v->hero_version, sub_f, 0);
    lv_obj_set_pos(v->hero_version, pad, pad + title_f->line_height + epd_ui_px(14));
    lv_obj_set_size(v->hero_version, iw, sub_f->line_height + epd_ui_px(4));

    lv_obj_set_style_text_font(v->hero_detail, small_f, 0);
    lv_obj_set_pos(v->hero_detail, pad, pad + title_f->line_height + sub_f->line_height + epd_ui_px(28));
    lv_obj_set_size(v->hero_detail, iw, small_f->line_height * 2 + epd_ui_px(8));

    lv_obj_set_pos(v->progress_bar, pad, hero_h - epd_ui_px(36));
    lv_obj_set_size(v->progress_bar, iw, epd_ui_px(16));

    /* Low-contrast Footer Links at bottom */
    int32_t link_h = epd_ui_touch(48);
    int32_t foot_y = bottom - link_h - epd_ui_px(16);
    int32_t half_w = (card_w - epd_ui_px(16)) / 2;
    lv_obj_set_pos(v->footer_zip, margin, foot_y);
    lv_obj_set_size(v->footer_zip, half_w, link_h);
    lv_obj_t *fl1 = lv_obj_get_child(v->footer_zip, 0);
    lv_obj_set_size(fl1, half_w - epd_ui_px(12), small_f->line_height);
    lv_obj_center(fl1);

    lv_obj_set_pos(v->footer_recovery, margin + half_w + epd_ui_px(16), foot_y);
    lv_obj_set_size(v->footer_recovery, half_w, link_h);
    lv_obj_t *fl2 = lv_obj_get_child(v->footer_recovery, 0);
    lv_obj_set_size(fl2, half_w - epd_ui_px(12), small_f->line_height);
    lv_obj_center(fl2);

    /* Action Buttons above footer */
    int32_t btn_h = epd_ui_touch(72);
    int32_t btn_y = foot_y - btn_h - epd_ui_px(20);
    bool show_sec = !lv_obj_has_flag(v->btn_secondary, LV_OBJ_FLAG_HIDDEN);
    if (show_sec)
    {
        int32_t bw = (card_w - epd_ui_px(16)) / 2;
        lv_obj_set_pos(v->btn_secondary, margin, btn_y);
        lv_obj_set_size(v->btn_secondary, bw, btn_h);
        lv_obj_t *sl = lv_obj_get_child(v->btn_secondary, 0);
        lv_obj_set_size(sl, bw - epd_ui_px(16), sub_f->line_height);
        lv_obj_center(sl);

        lv_obj_set_pos(v->btn_primary, margin + bw + epd_ui_px(16), btn_y);
        lv_obj_set_size(v->btn_primary, bw, btn_h);
        lv_obj_t *pl = lv_obj_get_child(v->btn_primary, 0);
        lv_obj_set_size(pl, bw - epd_ui_px(16), sub_f->line_height);
        lv_obj_center(pl);
    }
    else
    {
        lv_obj_set_pos(v->btn_primary, margin, btn_y);
        lv_obj_set_size(v->btn_primary, card_w, btn_h);
        lv_obj_t *pl = lv_obj_get_child(v->btn_primary, 0);
        lv_obj_set_size(pl, card_w - epd_ui_px(24), sub_f->line_height);
        lv_obj_center(pl);
    }

    /* Editorial Changelog Card between Hero and Action Buttons */
    int32_t notes_y = top + hero_h + epd_ui_px(20);
    int32_t notes_h = LV_MAX(epd_ui_px(120), btn_y - notes_y - epd_ui_px(20));
    lv_obj_set_pos(v->notes_card, margin, notes_y);
    lv_obj_set_size(v->notes_card, card_w, notes_h);
    lv_obj_set_style_text_font(v->notes_title, sub_f, 0);
    lv_obj_set_pos(v->notes_title, pad, epd_ui_px(18));
    lv_obj_set_size(v->notes_title, iw, sub_f->line_height + epd_ui_px(4));
    lv_obj_set_style_text_font(v->notes_body, small_f, 0);
    lv_obj_set_pos(v->notes_body, pad, epd_ui_px(24) + sub_f->line_height + epd_ui_px(8));
    lv_obj_set_width(v->notes_body, iw);
}

static const char *ota_error_text(epd_ota_error_t err)
{
    switch (err)
    {
    case EPD_OTA_ERR_UNCONFIGURED: return epd_get_str(ota_status_unconfigured);
    case EPD_OTA_ERR_OFFLINE:      return epd_get_str(ota_status_offline);
    case EPD_OTA_ERR_NO_SDCARD:    return epd_get_str(ota_err_no_sdcard);
    case EPD_OTA_ERR_NO_SPACE:     return epd_get_str(ota_err_no_space);
    case EPD_OTA_ERR_LOW_BATTERY:  return epd_get_str(ota_err_low_battery);
    case EPD_OTA_ERR_SHA256:
    case EPD_OTA_ERR_SIGNATURE:    return epd_get_str(ota_err_verify);
    case EPD_OTA_ERR_UNOFFICIAL:   return epd_get_str(ota_status_unofficial);
    case EPD_OTA_ERR_NETWORK:      return epd_get_str(ota_status_offline);
    default:                       return epd_get_str(settings_dfu_request_failed);
    }
}

static void fw_render(fw_update_view_t *v)
{
    if (!v) return;
    epd_ota_snapshot_t snap;
    epd_ota_get_snapshot(&snap);
    system_info_t si;
    system_info_identity(&si);

    char ver_line[96];
    snprintf(ver_line, sizeof(ver_line), "Bloom UI %s (code %lu)",
             si.ui_version, (unsigned long)epd_cloud_fw_version_code());
    text_update(v->hero_version, ver_line);

    const char *status_txt = epd_get_str(ota_status_up_to_date);
    char detail_txt[160] = "";
    const char *pri_txt = epd_get_str(ota_btn_check);
    const char *sec_txt = NULL;
    bool show_bar = false;
    bool show_notes = snap.has_offer;

    if (!epd_cloud_is_configured() && !snap.has_offer)
    {
        status_txt = epd_get_str(ota_status_up_to_date);
        snprintf(detail_txt, sizeof(detail_txt), "%s", epd_get_str(ota_status_unconfigured));
        pri_txt = epd_get_str(ota_btn_check);
    }
    else
    {
        switch (snap.state)
        {
        case EPD_OTA_CHECKING:
            status_txt = epd_get_str(ota_status_checking);
            pri_txt = epd_get_str(ota_status_checking);
            break;
        case EPD_OTA_AVAILABLE:
        {
            unsigned long mb10 = (unsigned long)(((uint64_t)snap.offer.package_size * 10u + 524288u) / 1048576u);
            status_txt = epd_get_str(ota_status_available);
            snprintf(detail_txt, sizeof(detail_txt), "%s · %lu.%lu MB",
                     snap.offer.version_name, mb10 / 10u, mb10 % 10u);
            pri_txt = epd_get_str(ota_btn_download);
            break;
        }
        case EPD_OTA_DOWNLOADING:
        {
            unsigned long dl10 = (unsigned long)(((uint64_t)snap.downloaded_bytes * 10u + 524288u) / 1048576u);
            unsigned long tot10 = (unsigned long)(((uint64_t)snap.total_bytes * 10u + 524288u) / 1048576u);
            status_txt = epd_get_str(ota_status_downloading);
            snprintf(detail_txt, sizeof(detail_txt), "%s · %u%% (%lu.%lu / %lu.%lu MB)",
                     snap.offer.version_name, (unsigned)snap.progress_pct,
                     dl10 / 10u, dl10 % 10u, tot10 / 10u, tot10 % 10u);
            pri_txt = epd_get_str(ota_btn_pause);
            sec_txt = epd_get_str(ota_btn_cancel);
            show_bar = true;
            break;
        }
        case EPD_OTA_PAUSED:
            status_txt = epd_get_str(ota_status_paused);
            snprintf(detail_txt, sizeof(detail_txt), "%s · %u%%",
                     snap.offer.version_name, (unsigned)snap.progress_pct);
            pri_txt = epd_get_str(ota_btn_resume);
            sec_txt = epd_get_str(ota_btn_cancel);
            show_bar = true;
            break;
        case EPD_OTA_VERIFYING:
            status_txt = epd_get_str(ota_status_verifying);
            pri_txt = epd_get_str(ota_status_verifying);
            show_bar = true;
            break;
        case EPD_OTA_READY_TO_INSTALL:
        {
            unsigned long mb10 = (unsigned long)(((uint64_t)snap.offer.package_size * 10u + 524288u) / 1048576u);
            status_txt = epd_get_str(ota_status_ready);
            snprintf(detail_txt, sizeof(detail_txt), "%s · %lu.%lu MB",
                     snap.offer.version_name, mb10 / 10u, mb10 % 10u);
            pri_txt = epd_get_str(ota_btn_restart_install);
            break;
        }
        case EPD_OTA_REBOOTING:
            status_txt = epd_get_str(ota_status_rebooting);
            pri_txt = epd_get_str(ota_status_rebooting);
            break;
        case EPD_OTA_ERROR:
            status_txt = epd_get_str(ota_status_offline);
            snprintf(detail_txt, sizeof(detail_txt), "%s", ota_error_text(snap.error));
            pri_txt = epd_get_str(ota_btn_retry);
            break;
        case EPD_OTA_IDLE:
        case EPD_OTA_UP_TO_DATE:
        default:
            status_txt = epd_get_str(ota_status_up_to_date);
            pri_txt = epd_get_str(ota_btn_check);
            break;
        }
    }

    text_update(v->hero_status, status_txt);
    text_update(v->hero_detail, detail_txt);
    object_visible(v->progress_bar, show_bar);
    if (show_bar)
        lv_bar_set_value(v->progress_bar, snap.state == EPD_OTA_VERIFYING ? 100 : (int32_t)snap.progress_pct, LV_ANIM_OFF);

    object_visible(v->notes_card, show_notes);
    if (show_notes)
    {
        char ntitle[80];
        snprintf(ntitle, sizeof(ntitle), "%s · %s", epd_get_str(ota_changelog_title), snap.offer.version_name);
        text_update(v->notes_title, ntitle);
        text_update(v->notes_body, snap.offer.changelog[0] ? snap.offer.changelog : "--");
    }

    text_update(lv_obj_get_child(v->btn_primary, 0), pri_txt);
    bool busy_btn = (snap.state == EPD_OTA_CHECKING || snap.state == EPD_OTA_VERIFYING || snap.state == EPD_OTA_REBOOTING);
    if (busy_btn) lv_obj_add_state(v->btn_primary, LV_STATE_DISABLED);
    else lv_obj_remove_state(v->btn_primary, LV_STATE_DISABLED);

    object_visible(v->btn_secondary, sec_txt != NULL);
    if (sec_txt) text_update(lv_obj_get_child(v->btn_secondary, 0), sec_txt);

    text_update(lv_obj_get_child(v->footer_zip, 0), epd_get_str(settings_dfu_pick_zip));
    text_update(lv_obj_get_child(v->footer_recovery, 0), epd_get_str(settings_dfu_manual));

    fw_layout(v);
    v->last_ota_rev = snap.revision;
    v->last_pct = snap.progress_pct;
    v->last_draw_tick = lv_tick_get();
}

static bool fw_zip_selected(const char *path, void *context)
{
    fw_update_view_t *v = (fw_update_view_t *)context;
    if (strcmp(storage_path_root(path), STORAGE_SD_ROOT))
    {
        popup_open_i18n(LV_EXT_STR_ID(settings_dfu_tf_only), NULL);
        return false;
    }
    char *copy = lv_strdup(path);
    if (!copy) { popup_open_i18n(LV_EXT_STR_ID(platform_no_memory), NULL); return false; }
    fw_clear_dfu(v);
    v->dfu_path = copy;
    v->dfu_card_session = storage_card_session();
    return true;
}

static void fw_confirm_local(fw_update_view_t *v, int action)
{
    const char *name = v->dfu_path ? strrchr(v->dfu_path, '/') + 1 : NULL;
    popup_confirm_i18n(action == OTA_ACT_CONFIRM_ZIP ? LV_EXT_STR_ID(settings_dfu_confirm_zip) :
                       LV_EXT_STR_ID(settings_dfu_confirm_manual), name, action);
    if (!current->popup) return;
    v->dfu_confirmation = action;
    v->dfu_popup_serial = current->popup_serial;
}

void ui_firmware_update_create(lv_obj_t *screen)
{
    fw_update_view_t *v = lv_malloc_zeroed(sizeof(*v));
    current->feature = v;
    if (!v) return;

    v->title = page_title_create(screen, LV_EXT_STR_ID(settings_update), ui_font_settings_title());

    v->hero_card = panel_create(screen, 0, 0, 1, 1);
    bloom_style_card(v->hero_card, BLOOM_RADIUS_SHEET);
    lv_obj_set_style_border_width(v->hero_card, 2, 0);
    lv_obj_set_style_border_color(v->hero_card, BLOOM_COLOR_INK_PRESS, 0);
    lv_obj_remove_flag(v->hero_card, LV_OBJ_FLAG_CLICKABLE);

    v->hero_status  = label_create(v->hero_card, "", 0, 0, 1, epd_app_font_role(EPD_FONT_TITLE));
    v->hero_version = label_create(v->hero_card, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SUBTITLE));
    v->hero_detail  = label_create(v->hero_card, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
    lv_obj_set_style_text_color(v->hero_version, BLOOM_COLOR_INK_SUB, 0);
    lv_obj_set_style_text_color(v->hero_detail, BLOOM_COLOR_INK_MUTED, 0);
    lv_label_set_long_mode(v->hero_detail, LV_LABEL_LONG_WRAP);

    v->progress_bar = lv_bar_create(v->hero_card);
    lv_bar_set_range(v->progress_bar, 0, 100);
    lv_obj_set_style_radius(v->progress_bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(v->progress_bar, BLOOM_COLOR_SURFACE_LOW, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(v->progress_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(v->progress_bar, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(v->progress_bar, BLOOM_COLOR_BORDER_CRISP, LV_PART_MAIN);
    lv_obj_set_style_radius(v->progress_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(v->progress_bar, BLOOM_COLOR_INK, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(v->progress_bar, LV_OPA_COVER, LV_PART_INDICATOR);

    v->notes_card = panel_create(screen, 0, 0, 1, 1);
    bloom_style_card(v->notes_card, BLOOM_RADIUS_CARD);
    lv_obj_add_flag(v->notes_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(v->notes_card, LV_OBJ_FLAG_CLICKABLE);
    v->notes_title = label_create(v->notes_card, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SUBTITLE));
    v->notes_body  = label_create(v->notes_card, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
    lv_obj_set_style_text_color(v->notes_body, BLOOM_COLOR_INK_SUB, 0);
    lv_label_set_long_mode(v->notes_body, LV_LABEL_LONG_WRAP);

    v->btn_primary     = fw_make_btn(screen, OTA_ACT_PRIMARY, true);
    v->btn_secondary   = fw_make_btn(screen, OTA_ACT_SECONDARY, false);
    v->footer_zip      = fw_make_footer_link(screen, OTA_ACT_LOCAL_ZIP);
    v->footer_recovery = fw_make_footer_link(screen, OTA_ACT_RECOVERY);

    fw_render(v);
}

void ui_firmware_update_resume(void)
{
    fw_update_view_t *v = fw_view();
    if (!v) return;
    fw_render(v);
}

void ui_firmware_update_pause(void) {}

void ui_firmware_update_stop(void)
{
    fw_update_view_t *v = fw_view();
    if (!v) return;
    epd_file_picker_cancel(current->screen);
    fw_clear_dfu(v);
    lv_free(v);
    current->feature = NULL;
}

void ui_firmware_update_process(void)
{
    fw_update_view_t *v = fw_view();
    if (!v || !current->foreground || current->popup) return;
    if (v->dfu_confirmation) { fw_clear_dfu(v); return; }
    if (v->dfu_path && lv_refreshing_done()) { fw_confirm_local(v, OTA_ACT_CONFIRM_ZIP); return; }

    epd_ota_snapshot_t snap;
    epd_ota_get_snapshot(&snap);
    bool layout_changed = (v->bottom != ui_shell_content_bottom());
    bool state_changed  = (snap.revision != v->last_ota_rev);
    if (!layout_changed && !state_changed) return;

    /* Throttle e-ink redraws during download to >= 2% delta or >= 1200 ms. */
    if (!layout_changed && snap.state == EPD_OTA_DOWNLOADING &&
        snap.progress_pct < 100 &&
        (snap.progress_pct < v->last_pct + 2u) &&
        lv_tick_elaps(v->last_draw_tick) < 1200u)
        return;

    if (lv_refreshing_done()) fw_render(v);
}

void ui_firmware_update_restore_focus(void)
{
    fw_update_view_t *v = fw_view();
    if (!v) return;
    if (v->btn_primary)     lv_group_add_obj(current->group, v->btn_primary);
    if (v->btn_secondary)   lv_group_add_obj(current->group, v->btn_secondary);
    if (v->footer_zip)      lv_group_add_obj(current->group, v->footer_zip);
    if (v->footer_recovery) lv_group_add_obj(current->group, v->footer_recovery);
}

bool ui_firmware_update_action(int *target)
{
    fw_update_view_t *v = fw_view();
    if (!v || !target) return false;
    int act = *target;

    if (current->popup)
    {
        if (act == POPUP_CLOSE || act == NAV_BACK)
        {
            popup_close();
            fw_clear_dfu(v);
            return true;
        }
        if (v->dfu_confirmation && act == v->dfu_confirmation &&
            current->popup_serial == v->dfu_popup_serial)
        {
            popup_close();
            if (storage_changing() || storage_release_requested() || usb_card_reader_active() ||
                app_installer_busy() || system_reset_busy() || board_power_pending())
                popup_open_i18n(LV_EXT_STR_ID(settings_dfu_busy), NULL);
            else if (act == OTA_ACT_CONFIRM_ZIP &&
                     (!v->dfu_path || !storage_session_valid(STORAGE_SD, v->dfu_card_session)))
                popup_open_i18n(LV_EXT_STR_ID(settings_dfu_card_changed), NULL);
            else
            {
                rt_err_t err = epd_dfu_request(act == OTA_ACT_CONFIRM_ZIP ? v->dfu_path : NULL);
                if (err == -RT_ENOSYS) popup_open_i18n(LV_EXT_STR_ID(settings_dfu_loader_missing), NULL);
                else if (err == -RT_EBUSY) popup_open_i18n(LV_EXT_STR_ID(settings_dfu_busy), NULL);
                else if (err == -RT_EINVAL && act == OTA_ACT_CONFIRM_ZIP)
                    popup_open_i18n(LV_EXT_STR_ID(settings_dfu_package_unavailable), NULL);
                else if (err != RT_EOK) popup_open_i18n(LV_EXT_STR_ID(settings_dfu_request_failed), NULL);
            }
            fw_clear_dfu(v);
            return true;
        }
        return true;
    }

    if (act == OTA_ACT_PRIMARY)
    {
        epd_ota_snapshot_t snap;
        epd_ota_get_snapshot(&snap);
        switch (snap.state)
        {
        case EPD_OTA_AVAILABLE:
        case EPD_OTA_PAUSED:
            (void)epd_ota_start_download();
            break;
        case EPD_OTA_DOWNLOADING:
            epd_ota_pause_download();
            break;
        case EPD_OTA_READY_TO_INSTALL:
            if (!epd_ota_install_now())
            {
                epd_ota_get_snapshot(&snap);
                popup_open(ota_error_text(snap.error), NULL);
            }
            break;
        case EPD_OTA_ERROR:
            if (snap.has_offer && snap.error == EPD_OTA_ERR_LOW_BATTERY)
            {
                if (!epd_ota_install_now())
                {
                    epd_ota_get_snapshot(&snap);
                    popup_open(ota_error_text(snap.error), NULL);
                }
            }
            else if (snap.has_offer && snap.error != EPD_OTA_ERR_UNCONFIGURED &&
                     snap.error != EPD_OTA_ERR_OFFLINE && snap.error != EPD_OTA_ERR_UNOFFICIAL)
                (void)epd_ota_start_download();
            else
                (void)epd_ota_check_now();
            break;
        default:
            (void)epd_ota_check_now();
            break;
        }
        fw_render(v);
        return true;
    }
    if (act == OTA_ACT_SECONDARY)
    {
        epd_ota_cancel_download();
        fw_render(v);
        return true;
    }
    if (act == OTA_ACT_LOCAL_ZIP)
    {
        fw_clear_dfu(v);
        if (!storage_available(STORAGE_SD))
            popup_open_i18n(LV_EXT_STR_ID(platform_insert_card), NULL);
        else if (!epd_file_picker_open(current->screen, ".zip", fw_zip_selected, v))
            popup_open_i18n(LV_EXT_STR_ID(platform_page_open_failed), NULL);
        return true;
    }
    if (act == OTA_ACT_RECOVERY)
    {
        fw_clear_dfu(v);
        fw_confirm_local(v, OTA_ACT_CONFIRM_MANUAL);
        return true;
    }
    return false;
}
