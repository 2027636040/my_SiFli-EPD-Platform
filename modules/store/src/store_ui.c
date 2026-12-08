/* SPDX-License-Identifier: Apache-2.0 */
#include "store_ui.h"
#include "store_model.h"
#include "store_png.h"
#include "store_service.h"
#include "platform/epd_i18n.h"
#include "platform/epd_keyboard.h"
#include "platform/epd_locale.h"
#include "platform/epd_pkg_service.h"
#include <stdio.h>
#include <string.h>

#define STORE_PAGE_ROWS   5u
#define STORE_CAT_BUTTONS 7u

typedef struct
{
    lv_obj_t *card;
    lv_obj_t *icon;
    lv_obj_t *name_lbl;
    lv_obj_t *meta_lbl;
    lv_obj_t *sum_lbl;
    lv_obj_t *action_btn;
    lv_obj_t *action_lbl;
    char app_id[EPD_PKG_ID_MAX];
} store_row_ui_t;

typedef struct
{
    store_page_kind_t kind;
    lv_obj_t *screen;
    lv_obj_t *back_btn;
    lv_obj_t *title_lbl;
    bool foreground;

    /* Home page widgets */
    lv_obj_t *btn_search;
    lv_obj_t *btn_refresh;
    lv_obj_t *btn_settings;
    lv_obj_t *tab_btns[STORE_TAB_COUNT];
    lv_obj_t *tab_lbls[STORE_TAB_COUNT];
    lv_obj_t *cat_btns[STORE_CAT_BUTTONS];
    lv_obj_t *cat_lbls[STORE_CAT_BUTTONS];
    lv_obj_t *btn_update_all;
    lv_obj_t *status_bar;
    lv_obj_t *status_lbl;
    lv_obj_t *status_prog_bg;
    lv_obj_t *status_prog_fill;
    lv_obj_t *status_act_btn;
    lv_obj_t *empty_lbl;
    store_row_ui_t rows[STORE_PAGE_ROWS];
    lv_obj_t *btn_prev;
    lv_obj_t *pager_lbl;
    lv_obj_t *btn_next;

    /* Home filter state */
    store_tab_t tab;
    unsigned cat_index; /* 0 = all, 1..6 = categories */
    char search_query[48];
    unsigned page_index;
    unsigned filtered_count;
    unsigned filtered[STORE_MAX_APPS];

    /* Detail page widgets */
    char detail_id[EPD_PKG_ID_MAX];
    lv_obj_t *detail_icon;
    lv_obj_t *detail_name;
    lv_obj_t *detail_meta;
    lv_obj_t *detail_sizes;
    lv_obj_t *detail_primary_btn;
    lv_obj_t *detail_primary_lbl;
    lv_obj_t *detail_remove_btn;
    lv_obj_t *detail_remove_lbl;
    lv_obj_t *detail_prog_lbl;
    lv_obj_t *detail_prog_bg;
    lv_obj_t *detail_prog_fill;
    lv_obj_t *detail_caps_lbl;
    lv_obj_t *detail_desc_hdr;
    lv_obj_t *detail_desc_lbl;
    lv_obj_t *detail_log_hdr;
    lv_obj_t *detail_log_lbl;
    bool uninstall_armed;

    /* Settings page widgets */
    lv_obj_t *set_url_hdr;
    lv_obj_t *set_url_ta;
    lv_obj_t *set_save_btn;
    lv_obj_t *set_reset_btn;
    lv_obj_t *set_info_lbl;
    lv_obj_t *set_clear_btn;
    lv_obj_t *set_kb;

    /* Shared modals (Volume chooser & Search keyboard) */
    lv_obj_t *vol_modal;
    char vol_app_id[EPD_PKG_ID_MAX];
    lv_obj_t *search_modal;
    lv_obj_t *search_ta;
    lv_obj_t *search_kb;

    /* Cached snapshots & revisions */
    store_catalog_t *cat_snap;
    uint32_t last_cat_rev;
    uint32_t last_pkg_rev;
    uint32_t last_status_rev;
    uint32_t last_icon_rev;
    uint32_t last_toast_rev;
    uint32_t last_locale_rev;
    uint32_t last_scale_rev;
} store_page_t;

static store_page_t *active_page;
static char pending_detail_id[EPD_PKG_ID_MAX];

static const char *const cat_keys[STORE_CAT_BUTTONS] = {
    "", "reading", "productivity", "media", "learning", "tools", "other"
};

size_t store_ui_page_memory_size(void)
{
    return sizeof(store_page_t);
}

/* ---------- Styling Helpers (Pure-White Bloom Editorial Style) ---------- */

static void style_clean_box(lv_obj_t *obj, int radius, int border_w, uint32_t border_hex)
{
    epd_app_object_init(obj);
    lv_obj_set_style_bg_color(obj, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_border_width(obj, border_w, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(border_hex), 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
}

static lv_obj_t *make_pill_btn(lv_obj_t *parent, int x, int y, int w, int h,
                               const char *text, const lv_font_t *font,
                               bool primary, lv_event_cb_t cb, void *user,
                               lv_obj_t **out_lbl)
{
    lv_obj_t *btn = lv_button_create(parent);
    epd_app_object_init(btn);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, epd_ui_px(10), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(0x141414), 0);
    lv_obj_set_style_border_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn, primary ? lv_color_hex(0x141414) : lv_color_white(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);

    lv_obj_t *lbl = lv_label_create(btn);
    epd_app_object_init(lbl);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, primary ? lv_color_white() : lv_color_hex(0x141414), 0);
    lv_label_set_text(lbl, text ? text : "");
    lv_obj_center(lbl);
    if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void set_pill_primary(lv_obj_t *btn, lv_obj_t *lbl, bool primary, bool disabled)
{
    if (!btn || !lbl) return;
    if (disabled)
    {
        lv_obj_add_state(btn, LV_STATE_DISABLED);
        lv_obj_set_style_bg_color(btn, lv_color_white(), 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(0x999999), 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(0x888888), 0);
    }
    else
    {
        lv_obj_remove_state(btn, LV_STATE_DISABLED);
        lv_obj_set_style_bg_color(btn, primary ? lv_color_hex(0x141414) : lv_color_white(), 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(0x141414), 0);
        lv_obj_set_style_text_color(lbl, primary ? lv_color_white() : lv_color_hex(0x141414), 0);
    }
}

static const char *cat_display_name(unsigned idx)
{
    switch (idx)
    {
    case 0: return epd_get_str(store_cat_all);
    case 1: return epd_get_str(store_cat_reading);
    case 2: return epd_get_str(store_cat_productivity);
    case 3: return epd_get_str(store_cat_media);
    case 4: return epd_get_str(store_cat_learning);
    case 5: return epd_get_str(store_cat_tools);
    default: return epd_get_str(store_cat_other);
    }
}

static void sync_catalog_snapshot(store_page_t *page)
{
    if (!page->cat_snap)
    {
        page->cat_snap = epd_app_alloc(sizeof(*page->cat_snap), EPD_APP_PSRAM);
        if (page->cat_snap) memset(page->cat_snap, 0, sizeof(*page->cat_snap));
    }
    if (!page->cat_snap) return;

    store_status_t st;
    store_service_get_status(&st);
    epd_pkg_installed_t inst[STORE_MAX_APPS];
    uint32_t pkg_rev = 0;
    size_t inst_count = epd_pkg_list_installed(inst, STORE_MAX_APPS, &pkg_rev);

    if (st.catalog_rev != page->last_cat_rev || !page->cat_snap->loaded)
    {
        (void)store_service_get_catalog(page->cat_snap);
        page->last_cat_rev = st.catalog_rev;
    }
    store_catalog_merge_installed(page->cat_snap, inst, inst_count);
    page->last_pkg_rev = pkg_rev;
}

static void render_home(store_page_t *page);
static void render_detail(store_page_t *page);
static void render_settings(store_page_t *page);

/* ---------- Install Target Volume Chooser Modal ---------- */

static void close_vol_modal(store_page_t *page)
{
    if (page->vol_modal)
    {
        lv_obj_delete(page->vol_modal);
        page->vol_modal = NULL;
    }
    page->vol_app_id[0] = '\0';
}

static void vol_choose_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    lv_obj_t *btn = lv_event_get_target(e);
    if (!page || !page->vol_app_id[0]) return;
    int choice = (int)(intptr_t)lv_obj_get_user_data(btn);

    if (choice >= 0 && page->cat_snap)
    {
        const store_app_t *app = store_catalog_find(page->cat_snap, page->vol_app_id);
        if (app)
        {
            storage_volume_t vol = (choice == 1) ? STORAGE_FLASH : STORAGE_SD;
            if (store_service_enqueue_install(app, vol))
                epd_app_toast(epd_get_str(store_toast_queued), 1800);
        }
    }
    close_vol_modal(page);
    if (page->kind == STORE_PAGE_HOME) render_home(page);
    else if (page->kind == STORE_PAGE_DETAIL) render_detail(page);
}

static void open_vol_modal(store_page_t *page, const store_app_t *app)
{
    if (!page || !app) return;
    close_vol_modal(page);

    epd_pkg_env_t env;
    epd_pkg_get_env(&env);
    if (!env.sd_ready)
    {
        epd_app_toast(epd_get_str(store_status_no_sd), 2400);
        return;
    }

    snprintf(page->vol_app_id, sizeof(page->vol_app_id), "%s", app->id);

    lv_obj_t *backdrop = lv_obj_create(page->screen);
    epd_app_object_init(backdrop);
    lv_obj_set_pos(backdrop, 0, 0);
    lv_obj_set_size(backdrop, lv_obj_get_width(page->screen), lv_obj_get_height(page->screen));
    lv_obj_set_style_bg_color(backdrop, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(backdrop, LV_OPA_80, 0);
    page->vol_modal = backdrop;

    int mw = epd_ui_px(560);
    int mh = epd_ui_px(500);
    int mx = (lv_obj_get_width(page->screen) - mw) / 2;
    int my = (lv_obj_get_height(page->screen) - mh) / 2;

    lv_obj_t *box = lv_obj_create(backdrop);
    style_clean_box(box, epd_ui_px(16), 3, 0x141414);
    lv_obj_set_pos(box, mx, my);
    lv_obj_set_size(box, mw, mh);

    const lv_font_t *f_title = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *f_body = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *f_small = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *f_cap = epd_app_font_role(EPD_FONT_CAPTION);

    int pad = epd_ui_px(28);
    int cw = mw - pad * 2;
    int y = pad;

    epd_app_label(box, epd_get_str(store_vol_title), pad, y, cw, f_title);
    y += lv_font_get_line_height(f_title) + epd_ui_px(10);

    char pkg_sz[24], inst_sz[24], sub[128];
    store_format_bytes(app->archive_bytes, pkg_sz, sizeof(pkg_sz));
    store_format_bytes(app->installed_bytes, inst_sz, sizeof(inst_sz));
    snprintf(sub, sizeof(sub), "%s  (%s / %s)", app->name, pkg_sz, inst_sz);
    epd_app_label(box, sub, pad, y, cw, f_small);
    y += lv_font_get_line_height(f_small) + epd_ui_px(22);

    /* Option 1: TF Card */
    char sd_free[24], sd_txt[96];
    store_format_bytes(env.sd_free_bytes, sd_free, sizeof(sd_free));
    uint64_t sd_need = app->archive_bytes + app->installed_bytes + (4ull * 1024u * 1024u);
    bool sd_ok = env.sd_ready && env.sd_free_bytes >= sd_need;
    snprintf(sd_txt, sizeof(sd_txt), "%s  (%s)",
             epd_get_str(store_vol_sd),
             sd_ok ? sd_free : epd_get_str(store_vol_no_space));
    lv_obj_t *sd_lbl = NULL;
    lv_obj_t *sd_btn = make_pill_btn(box, pad, y, cw, epd_ui_touch(88),
                                     sd_txt, f_body, sd_ok, vol_choose_cb, page, &sd_lbl);
    lv_obj_set_user_data(sd_btn, (void *)(intptr_t)0);
    set_pill_primary(sd_btn, sd_lbl, sd_ok, !sd_ok);
    y += epd_ui_touch(88) + epd_ui_px(16);

    /* Option 2: Internal Flash */
    char fl_free[24], fl_txt[96];
    store_format_bytes(env.flash_free_bytes, fl_free, sizeof(fl_free));
    uint64_t fl_need = app->installed_bytes + (256ull * 1024u);
    bool fl_ok = env.flash_ready && env.flash_free_bytes >= fl_need;
    snprintf(fl_txt, sizeof(fl_txt), "%s  (%s)",
             epd_get_str(store_vol_flash),
             !env.flash_ready ? epd_get_str(store_vol_unavail) :
             fl_ok ? fl_free : epd_get_str(store_vol_no_space));
    lv_obj_t *fl_lbl = NULL;
    lv_obj_t *fl_btn = make_pill_btn(box, pad, y, cw, epd_ui_touch(88),
                                     fl_txt, f_body, false, vol_choose_cb, page, &fl_lbl);
    lv_obj_set_user_data(fl_btn, (void *)(intptr_t)1);
    set_pill_primary(fl_btn, fl_lbl, false, !fl_ok);
    y += epd_ui_touch(88) + epd_ui_px(18);

    lv_obj_t *note = epd_app_label(box, epd_get_str(store_vol_note), pad, y, cw, f_cap);
    lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(note, lv_font_get_line_height(f_cap) * 2 + epd_ui_px(8));
    y += lv_font_get_line_height(f_cap) * 2 + epd_ui_px(18);

    lv_obj_t *cancel_btn = make_pill_btn(box, pad, mh - pad - epd_ui_touch(66), cw, epd_ui_touch(66),
                                         epd_get_str(store_btn_cancel), f_body, false,
                                         vol_choose_cb, page, NULL);
    lv_obj_set_user_data(cancel_btn, (void *)(intptr_t)-1);
}

/* ---------- Search Overlay with Platform Keyboard ---------- */

static void close_search_modal(store_page_t *page)
{
    if (page->search_modal)
    {
        lv_obj_delete(page->search_modal);
        page->search_modal = NULL;
        page->search_ta = NULL;
        page->search_kb = NULL;
    }
}

static void search_apply_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    if (!page || !page->search_ta) return;
    snprintf(page->search_query, sizeof(page->search_query), "%s",
             lv_textarea_get_text(page->search_ta));
    page->page_index = 0;
    close_search_modal(page);
    render_home(page);
}

static void search_clear_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    if (!page) return;
    page->search_query[0] = '\0';
    page->page_index = 0;
    close_search_modal(page);
    render_home(page);
}

static void search_cancel_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    if (!page) return;
    close_search_modal(page);
}

static void open_search_modal(store_page_t *page)
{
    if (!page) return;
    close_search_modal(page);

    lv_obj_t *overlay = lv_obj_create(page->screen);
    style_clean_box(overlay, 0, 0, 0xFFFFFF);
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_set_size(overlay, lv_obj_get_width(page->screen), lv_obj_get_height(page->screen));
    page->search_modal = overlay;

    lv_area_t area;
    epd_ui_content_area(page->screen, &area);
    int w = area.x2 - area.x1 + 1;
    const lv_font_t *f_title = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *f_body = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *f_small = epd_app_font_role(EPD_FONT_SMALL);

    epd_app_label(overlay, epd_get_str(store_search_title), area.x1, epd_ui_px(84), w - epd_ui_px(120), f_title);
    make_pill_btn(overlay, area.x2 - epd_ui_px(108), epd_ui_px(80), epd_ui_px(108), epd_ui_touch(54),
                  epd_get_str(store_btn_cancel), f_small, false, search_cancel_cb, page, NULL);

    int y = area.y1 + epd_ui_px(20);
    lv_obj_t *ta = lv_textarea_create(overlay);
    style_clean_box(ta, epd_ui_px(10), 2, 0x141414);
    lv_obj_set_pos(ta, area.x1, y);
    lv_obj_set_size(ta, w, epd_ui_touch(72));
    lv_obj_set_style_text_font(ta, f_body, 0);
    lv_obj_set_style_text_color(ta, lv_color_hex(0x141414), 0);
    lv_obj_set_style_pad_left(ta, epd_ui_px(14), 0);
    lv_obj_set_style_pad_top(ta, epd_ui_px(14), 0);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, sizeof(page->search_query) - 1u);
    lv_textarea_set_placeholder_text(ta, epd_get_str(store_search_hint));
    lv_textarea_set_text(ta, page->search_query);
    page->search_ta = ta;

    y += epd_ui_touch(72) + epd_ui_px(16);
    int bw = (w - epd_ui_px(16)) / 2;
    make_pill_btn(overlay, area.x1, y, bw, epd_ui_touch(64),
                  epd_get_str(store_btn_search), f_body, true, search_apply_cb, page, NULL);
    make_pill_btn(overlay, area.x1 + bw + epd_ui_px(16), y, bw, epd_ui_touch(64),
                  epd_get_str(store_btn_clear), f_body, false, search_clear_cb, page, NULL);

    epd_keyboard_config_t kb_cfg = {EPD_KEYBOARD_TEXT, true, false};
    lv_obj_t *kb = epd_keyboard_create(overlay, ta, &kb_cfg);
    if (kb)
    {
        epd_keyboard_refresh(kb);
        int32_t kb_h = epd_keyboard_preferred_height(kb);
        lv_obj_set_size(kb, lv_obj_get_width(page->screen), kb_h);
        lv_obj_set_pos(kb, 0, area.y2 + 1 - kb_h);
        lv_obj_add_event_cb(kb, search_apply_cb, LV_EVENT_READY, page);
        lv_obj_add_event_cb(kb, search_cancel_cb, LV_EVENT_CANCEL, page);
        page->search_kb = kb;
    }
}

/* ---------- Home Page Event Handlers ---------- */

static void home_tab_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    lv_obj_t *btn = lv_event_get_target(e);
    store_tab_t next = (store_tab_t)(uintptr_t)lv_obj_get_user_data(btn);
    if (next != page->tab)
    {
        page->tab = next;
        page->page_index = 0;
        render_home(page);
    }
}

static void home_cat_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    lv_obj_t *btn = lv_event_get_target(e);
    unsigned idx = (unsigned)(uintptr_t)lv_obj_get_user_data(btn);
    if (idx != page->cat_index)
    {
        page->cat_index = idx;
        page->page_index = 0;
        render_home(page);
    }
}

static void home_refresh_cb(lv_event_t *e)
{
    (void)e;
    store_service_request_refresh(false);
}

static void home_search_cb(lv_event_t *e)
{
    open_search_modal(lv_event_get_user_data(e));
}

static void home_settings_cb(lv_event_t *e)
{
    (void)e;
    store_ui_open_settings();
}

static void home_update_all_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    unsigned n = store_service_enqueue_update_all();
    if (n > 0) epd_app_toast(epd_get_str(store_toast_queued), 1800);
    render_home(page);
}

static void home_prev_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    if (page->page_index > 0)
    {
        --page->page_index;
        render_home(page);
    }
}

static void home_next_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    unsigned pages = (page->filtered_count + STORE_PAGE_ROWS - 1u) / STORE_PAGE_ROWS;
    if (page->page_index + 1u < pages)
    {
        ++page->page_index;
        render_home(page);
    }
}

static void home_key_cb(epd_app_key_t key, epd_app_key_event_t ev, void *data)
{
    store_page_t *page = data;
    if (!page || ev != EPD_APP_KEY_CLICKED || page->vol_modal || page->search_modal) return;
    unsigned pages = (page->filtered_count + STORE_PAGE_ROWS - 1u) / STORE_PAGE_ROWS;
    if (key == EPD_APP_KEY2 && page->page_index > 0)
    {
        --page->page_index;
        render_home(page);
    }
    else if (key == EPD_APP_KEY3 && page->page_index + 1u < pages)
    {
        ++page->page_index;
        render_home(page);
    }
}

static void home_card_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    lv_obj_t *card = lv_event_get_target(e);
    unsigned row = (unsigned)(uintptr_t)lv_obj_get_user_data(card);
    if (row < STORE_PAGE_ROWS && page->rows[row].app_id[0])
        store_ui_open_detail(page->rows[row].app_id);
}

static void trigger_app_primary_action(store_page_t *page, const store_app_t *app)
{
    if (!page || !app) return;
    if (store_service_is_queued_or_active(app->id))
    {
        if (page->kind == STORE_PAGE_HOME) store_ui_open_detail(app->id);
        else
        {
            store_service_cancel_task(app->id);
            render_detail(page);
        }
        return;
    }
    if (!app->installed)
    {
        open_vol_modal(page, app);
        return;
    }
    if (app->has_update)
    {
        if (store_service_enqueue_install(app, app->installed_volume))
            epd_app_toast(epd_get_str(store_toast_queued), 1800);
        if (page->kind == STORE_PAGE_HOME) render_home(page);
        else render_detail(page);
        return;
    }
    if (strcmp(app->id, "store") == 0) return;
    epd_pkg_err_t err = epd_pkg_launch(app->id);
    if (err != EPD_PKG_OK)
        epd_app_toast(epd_get_str(store_toast_failed), 2000);
}

static void home_row_action_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    store_page_t *page = lv_event_get_user_data(e);
    lv_obj_t *btn = lv_event_get_target(e);
    unsigned row = (unsigned)(uintptr_t)lv_obj_get_user_data(btn);
    if (!page || !page->cat_snap || row >= STORE_PAGE_ROWS || !page->rows[row].app_id[0]) return;
    const store_app_t *app = store_catalog_find(page->cat_snap, page->rows[row].app_id);
    if (app) trigger_app_primary_action(page, app);
}

/* ---------- Home Page Construction & Rendering ---------- */

static void build_home_ui(store_page_t *page)
{
    lv_obj_t *scr = page->screen;
    lv_area_t area;
    epd_ui_content_area(scr, &area);
    int w = area.x2 - area.x1 + 1;

    const lv_font_t *f_title = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *f_body = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *f_small = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *f_cap = epd_app_font_role(EPD_FONT_CAPTION);

    int title_y = epd_ui_px(81);
    epd_app_back_button_layout(page->back_btn, epd_ui_px(24), title_y + f_title->line_height / 2);
    int title_x = area.x1 + epd_ui_touch(60) + epd_ui_px(12);
    int btn_w = epd_ui_px(84);
    int btn_h = epd_ui_touch(50);
    int gap = epd_ui_px(8);
    int right_x = area.x2 + 1 - btn_w;

    page->btn_settings = make_pill_btn(scr, right_x, title_y, btn_w, btn_h,
                                       epd_get_str(store_btn_settings), f_cap, false,
                                       home_settings_cb, page, NULL);
    right_x -= (btn_w + gap);
    page->btn_refresh = make_pill_btn(scr, right_x, title_y, btn_w, btn_h,
                                      epd_get_str(store_btn_refresh), f_cap, false,
                                      home_refresh_cb, page, NULL);
    right_x -= (btn_w + gap);
    page->btn_search = make_pill_btn(scr, right_x, title_y, btn_w, btn_h,
                                     epd_get_str(store_btn_search), f_cap, false,
                                     home_search_cb, page, NULL);

    lv_obj_set_pos(page->title_lbl, title_x, title_y);
    lv_obj_set_size(page->title_lbl, right_x - gap - title_x, lv_font_get_line_height(f_title) + epd_ui_px(8));
    epd_app_text(page->title_lbl, epd_get_str(store_title));

    /* Tabs row */
    int y = area.y1 + epd_ui_px(8);
    int tab_gap = epd_ui_px(10);
    int tab_w = (w - tab_gap * 2) / 3;
    int tab_h = epd_ui_touch(54);
    for (unsigned i = 0; i < STORE_TAB_COUNT; ++i)
    {
        page->tab_btns[i] = make_pill_btn(scr, area.x1 + (int)i * (tab_w + tab_gap), y,
                                          tab_w, tab_h, "", f_small, false,
                                          home_tab_cb, page, &page->tab_lbls[i]);
        lv_obj_set_user_data(page->tab_btns[i], (void *)(uintptr_t)i);
    }
    y += tab_h + epd_ui_px(10);

    /* Category filter strip */
    int cat_h = epd_ui_touch(44);
    int cat_gap = epd_ui_px(6);
    int cat_w = (w - cat_gap * (int)(STORE_CAT_BUTTONS - 1u)) / (int)STORE_CAT_BUTTONS;
    for (unsigned i = 0; i < STORE_CAT_BUTTONS; ++i)
    {
        page->cat_btns[i] = make_pill_btn(scr, area.x1 + (int)i * (cat_w + cat_gap), y,
                                          cat_w, cat_h, cat_display_name(i), f_cap, false,
                                          home_cat_cb, page, &page->cat_lbls[i]);
        lv_obj_set_style_border_width(page->cat_btns[i], 1, 0);
        lv_obj_set_user_data(page->cat_btns[i], (void *)(uintptr_t)i);
    }
    y += cat_h + epd_ui_px(10);

    /* Status / Update-All compact strip */
    int st_h = epd_ui_px(44);
    page->status_bar = lv_obj_create(scr);
    style_clean_box(page->status_bar, epd_ui_px(8), 1, 0xCCCCCC);
    lv_obj_set_pos(page->status_bar, area.x1, y);
    lv_obj_set_size(page->status_bar, w, st_h);

    page->status_lbl = epd_app_label(page->status_bar, "", epd_ui_px(12), epd_ui_px(6),
                                     w - epd_ui_px(160), f_cap);
    page->status_prog_bg = lv_obj_create(page->status_bar);
    style_clean_box(page->status_prog_bg, 3, 1, 0x141414);
    lv_obj_set_pos(page->status_prog_bg, epd_ui_px(12), st_h - epd_ui_px(10));
    lv_obj_set_size(page->status_prog_bg, w - epd_ui_px(164), epd_ui_px(6));

    page->status_prog_fill = lv_obj_create(page->status_prog_bg);
    epd_app_object_init(page->status_prog_fill);
    lv_obj_set_style_bg_color(page->status_prog_fill, lv_color_hex(0x141414), 0);
    lv_obj_set_style_bg_opa(page->status_prog_fill, LV_OPA_COVER, 0);
    lv_obj_set_pos(page->status_prog_fill, 0, 0);
    lv_obj_set_size(page->status_prog_fill, 0, epd_ui_px(4));

    page->btn_update_all = make_pill_btn(page->status_bar, w - epd_ui_px(142), epd_ui_px(4),
                                         epd_ui_px(134), st_h - epd_ui_px(8),
                                         epd_get_str(store_btn_update_all), f_cap, true,
                                         home_update_all_cb, page, NULL);
    page->status_act_btn = make_pill_btn(page->status_bar, w - epd_ui_px(110), epd_ui_px(4),
                                         epd_ui_px(102), st_h - epd_ui_px(8),
                                         epd_get_str(store_btn_clear), f_cap, false,
                                         search_clear_cb, page, NULL);
    y += st_h + epd_ui_px(10);

    /* Footer geometry reserved at bottom */
    int footer_h = epd_ui_touch(60);
    int footer_y = area.y2 + 1 - footer_h;
    int list_h = footer_y - y - epd_ui_px(10);
    int row_gap = epd_ui_px(10);
    int row_h = (list_h - row_gap * (int)(STORE_PAGE_ROWS - 1u)) / (int)STORE_PAGE_ROWS;

    page->empty_lbl = epd_app_centered_label(scr, "", area.x1, y + list_h / 3, w, f_body);

    int act_w = epd_ui_px(116);
    int act_h = epd_ui_touch(54);
    int icon_sz = (int)STORE_ICON_CARD_PX;

    for (unsigned i = 0; i < STORE_PAGE_ROWS; ++i)
    {
        store_row_ui_t *r = &page->rows[i];
        int ry = y + (int)i * (row_h + row_gap);
        r->card = lv_obj_create(scr);
        style_clean_box(r->card, epd_ui_px(12), 2, 0x1C1C1C);
        lv_obj_set_pos(r->card, area.x1, ry);
        lv_obj_set_size(r->card, w, row_h);
        lv_obj_add_flag(r->card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(r->card, (void *)(uintptr_t)i);
        lv_obj_add_event_cb(r->card, home_card_cb, LV_EVENT_CLICKED, page);

        int ix = epd_ui_px(14);
        int iy = (row_h - icon_sz) / 2;
        lv_obj_t *frame = lv_obj_create(r->card);
        style_clean_box(frame, epd_ui_px(8), 1, 0xCCCCCC);
        lv_obj_set_pos(frame, ix - 2, iy - 2);
        lv_obj_set_size(frame, icon_sz + 4, icon_sz + 4);
        lv_obj_remove_flag(frame, LV_OBJ_FLAG_CLICKABLE);

        r->icon = lv_image_create(frame);
        epd_app_object_init(r->icon);
        lv_obj_set_pos(r->icon, 1, 1);
        lv_obj_remove_flag(r->icon, LV_OBJ_FLAG_CLICKABLE);

        int tx = ix + icon_sz + epd_ui_px(16);
        int tw = w - tx - act_w - epd_ui_px(24);
        int ty = epd_ui_px(12);
        r->name_lbl = epd_app_label(r->card, "", tx, ty, tw, f_body);
        lv_obj_remove_flag(r->name_lbl, LV_OBJ_FLAG_CLICKABLE);
        ty += lv_font_get_line_height(f_body) + epd_ui_px(4);
        r->meta_lbl = epd_app_label(r->card, "", tx, ty, tw, f_cap);
        lv_obj_set_style_text_color(r->meta_lbl, lv_color_hex(0x444444), 0);
        lv_obj_remove_flag(r->meta_lbl, LV_OBJ_FLAG_CLICKABLE);
        ty += lv_font_get_line_height(f_cap) + epd_ui_px(6);
        r->sum_lbl = epd_app_label(r->card, "", tx, ty, tw, f_small);
        lv_obj_set_style_text_color(r->sum_lbl, lv_color_hex(0x333333), 0);
        lv_obj_remove_flag(r->sum_lbl, LV_OBJ_FLAG_CLICKABLE);

        r->action_btn = make_pill_btn(r->card, w - act_w - epd_ui_px(14), (row_h - act_h) / 2,
                                      act_w, act_h, "", f_small, true,
                                      home_row_action_cb, page, &r->action_lbl);
        lv_obj_set_user_data(r->action_btn, (void *)(uintptr_t)i);
    }

    /* Footer pagination */
    int pbtn_w = epd_ui_px(150);
    page->btn_prev = make_pill_btn(scr, area.x1, footer_y, pbtn_w, footer_h,
                                   epd_get_str(store_btn_prev), f_small, false,
                                   home_prev_cb, page, NULL);
    page->pager_lbl = epd_app_centered_label(scr, "1 / 1",
                                             area.x1 + pbtn_w + epd_ui_px(10),
                                             footer_y + (footer_h - lv_font_get_line_height(f_small)) / 2,
                                             w - pbtn_w * 2 - epd_ui_px(20), f_small);
    page->btn_next = make_pill_btn(scr, area.x2 + 1 - pbtn_w, footer_y, pbtn_w, footer_h,
                                   epd_get_str(store_btn_next), f_small, false,
                                   home_next_cb, page, NULL);

    epd_app_input_listen(scr, home_key_cb, page);
}

static void render_home(store_page_t *page)
{
    if (!page || page->kind != STORE_PAGE_HOME) return;
    sync_catalog_snapshot(page);

    store_status_t st;
    store_service_get_status(&st);

    if (st.toast_rev != page->last_toast_rev && st.toast_text[0])
    {
        page->last_toast_rev = st.toast_rev;
        epd_app_toast(st.toast_text, 2200);
    }

    unsigned upd_cnt = store_catalog_update_count(page->cat_snap);

    /* Tabs text & highlight */
    char t_upd[48];
    if (upd_cnt > 0) snprintf(t_upd, sizeof(t_upd), "%s (%u)", epd_get_str(store_tab_updates), upd_cnt);
    else snprintf(t_upd, sizeof(t_upd), "%s", epd_get_str(store_tab_updates));

    const char *tab_texts[STORE_TAB_COUNT] = {
        epd_get_str(store_tab_all), t_upd, epd_get_str(store_tab_installed)
    };
    for (unsigned i = 0; i < STORE_TAB_COUNT; ++i)
    {
        epd_app_text(page->tab_lbls[i], tab_texts[i]);
        bool sel = ((store_tab_t)i == page->tab);
        lv_obj_set_style_border_width(page->tab_btns[i], sel ? 3 : 1, 0);
        lv_obj_set_style_border_color(page->tab_btns[i], lv_color_hex(sel ? 0x141414 : 0xAAAAAA), 0);
        lv_obj_set_style_bg_color(page->tab_btns[i], sel ? lv_color_hex(0x141414) : lv_color_white(), 0);
        lv_obj_set_style_text_color(page->tab_lbls[i], sel ? lv_color_white() : lv_color_hex(0x141414), 0);
    }

    /* Categories highlight */
    for (unsigned i = 0; i < STORE_CAT_BUTTONS; ++i)
    {
        bool sel = (i == page->cat_index);
        lv_obj_set_style_border_width(page->cat_btns[i], sel ? 2 : 1, 0);
        lv_obj_set_style_border_color(page->cat_btns[i], lv_color_hex(sel ? 0x141414 : 0xCCCCCC), 0);
    }

    /* Filter catalog */
    page->filtered_count = store_catalog_filter(
        page->cat_snap, page->tab, cat_keys[page->cat_index], page->search_query,
        page->filtered, STORE_MAX_APPS);
    unsigned total_pages = (page->filtered_count + STORE_PAGE_ROWS - 1u) / STORE_PAGE_ROWS;
    if (total_pages == 0) total_pages = 1;
    if (page->page_index >= total_pages) page->page_index = total_pages - 1u;

    /* Status bar */
    bool show_prog = false;
    bool show_upd_all = (page->tab == STORE_TAB_UPDATES && upd_cnt > 0 && st.activity < STORE_ACT_DOWNLOADING);
    bool show_clear_search = (page->search_query[0] != '\0');
    char st_line[144] = {0};

    if (st.activity == STORE_ACT_DOWNLOADING || st.activity == STORE_ACT_INSTALLING ||
        st.activity == STORE_ACT_UNINSTALLING)
    {
        unsigned pct = (st.total_bytes > 0)
                           ? (unsigned)((st.done_bytes * 100ull) / st.total_bytes)
                           : 0u;
        if (pct > 100u) pct = 100u;
        const char *act_str = st.activity == STORE_ACT_DOWNLOADING ? epd_get_str(store_status_downloading) :
                              st.activity == STORE_ACT_INSTALLING ? epd_get_str(store_status_installing) :
                                                                    epd_get_str(store_status_uninstalling);
        if (st.queue_count > 0)
            snprintf(st_line, sizeof(st_line), "%s %s %u%% (+%u)", act_str, st.app_name, pct, st.queue_count);
        else
            snprintf(st_line, sizeof(st_line), "%s %s %u%%", act_str, st.app_name, pct);
        show_prog = true;
        int pw = lv_obj_get_width(page->status_prog_bg) - 2;
        epd_app_status_begin();
        lv_obj_set_width(page->status_prog_fill, (pw * (int)pct) / 100);
        epd_app_status_text(page->status_lbl, st_line);
        epd_app_status_end();
    }
    else
    {
        if (show_clear_search)
            snprintf(st_line, sizeof(st_line), "%s: %s", epd_get_str(store_btn_search), page->search_query);
        else if (st.refreshing)
            snprintf(st_line, sizeof(st_line), "%s", epd_get_str(store_status_loading));
        else if (st.last_error[0])
            snprintf(st_line, sizeof(st_line), "%s", st.last_error);
        else if (page->cat_snap && page->cat_snap->from_cache)
            snprintf(st_line, sizeof(st_line), "%s", epd_get_str(store_status_offline));
        else
            snprintf(st_line, sizeof(st_line), "%s: %u", epd_get_str(store_tab_all), page->filtered_count);
        epd_app_text(page->status_lbl, st_line);
    }

    if (show_prog) lv_obj_remove_flag(page->status_prog_bg, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(page->status_prog_bg, LV_OBJ_FLAG_HIDDEN);

    if (show_upd_all) lv_obj_remove_flag(page->btn_update_all, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(page->btn_update_all, LV_OBJ_FLAG_HIDDEN);

    if (show_clear_search && !show_upd_all) lv_obj_remove_flag(page->status_act_btn, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(page->status_act_btn, LV_OBJ_FLAG_HIDDEN);

    /* Render visible 5 rows + collect icon prefetch hints */
    unsigned first = page->page_index * STORE_PAGE_ROWS;
    char want_ids[STORE_PAGE_ROWS][EPD_PKG_ID_MAX];
    unsigned want_n = 0;

    if (page->filtered_count == 0)
    {
        const char *msg = st.refreshing ? epd_get_str(store_status_loading) :
                          (page->tab == STORE_TAB_UPDATES) ? epd_get_str(store_status_no_updates) :
                          epd_get_str(store_status_empty);
        epd_app_text(page->empty_lbl, msg);
        lv_obj_remove_flag(page->empty_lbl, LV_OBJ_FLAG_HIDDEN);
    }
    else
    {
        lv_obj_add_flag(page->empty_lbl, LV_OBJ_FLAG_HIDDEN);
    }

    for (unsigned i = 0; i < STORE_PAGE_ROWS; ++i)
    {
        store_row_ui_t *r = &page->rows[i];
        unsigned pos = first + i;
        if (pos >= page->filtered_count || !page->cat_snap)
        {
            r->app_id[0] = '\0';
            lv_obj_add_flag(r->card, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        const store_app_t *a = &page->cat_snap->apps[page->filtered[pos]];
        snprintf(r->app_id, sizeof(r->app_id), "%s", a->id);
        snprintf(want_ids[want_n++], EPD_PKG_ID_MAX, "%s", a->id);
        lv_obj_remove_flag(r->card, LV_OBJ_FLAG_HIDDEN);

        /* Icon */
        char icon_path[EPD_PKG_PATH_MAX] = {0};
        (void)store_icon_cache_path(a, icon_path, sizeof(icon_path));
        const lv_image_dsc_t *dsc = store_icon_cache_get(a->id, icon_path, a->icon_sha256, STORE_ICON_CARD_PX);
        if (dsc) lv_image_set_src(r->icon, dsc);

        /* Texts */
        epd_app_text(r->name_lbl, a->name);
        char sz[24], meta[96];
        store_format_bytes(a->archive_bytes, sz, sizeof(sz));
        if (a->has_update)
            snprintf(meta, sizeof(meta), "v%lu -> v%lu · %s",
                     (unsigned long)a->installed_version, (unsigned long)a->version, sz);
        else if (a->installed)
            snprintf(meta, sizeof(meta), "%s · %s · %s",
                     a->version_name[0] ? a->version_name : "v1",
                     sz, a->installed_volume == STORAGE_FLASH ? "Flash" : "TF");
        else
            snprintf(meta, sizeof(meta), "%s · %s",
                     a->version_name[0] ? a->version_name : "v1", sz);
        epd_app_text(r->meta_lbl, meta);
        epd_app_text(r->sum_lbl, a->summary[0] ? a->summary : a->id);

        /* Action button state */
        bool is_active = (st.activity >= STORE_ACT_DOWNLOADING && strcmp(st.app_id, a->id) == 0);
        bool is_queued = false;
        for (unsigned q = 0; q < st.queue_count; ++q)
            if (strcmp(st.queued_ids[q], a->id) == 0) { is_queued = true; break; }

        char btn_txt[24];
        bool primary = false;
        if (is_active)
        {
            if (st.activity == STORE_ACT_DOWNLOADING && st.total_bytes > 0)
                snprintf(btn_txt, sizeof(btn_txt), "%u%%", (unsigned)((st.done_bytes * 100ull) / st.total_bytes));
            else if (st.activity == STORE_ACT_INSTALLING)
                snprintf(btn_txt, sizeof(btn_txt), "%s", epd_get_str(store_status_installing));
            else
                snprintf(btn_txt, sizeof(btn_txt), "%s", epd_get_str(store_status_uninstalling));
        }
        else if (is_queued)
        {
            snprintf(btn_txt, sizeof(btn_txt), "%s", epd_get_str(store_status_queued));
        }
        else if (a->has_update)
        {
            snprintf(btn_txt, sizeof(btn_txt), "%s", epd_get_str(store_btn_update));
            primary = true;
        }
        else if (a->installed)
        {
            snprintf(btn_txt, sizeof(btn_txt), "%s", epd_get_str(store_btn_open));
        }
        else
        {
            snprintf(btn_txt, sizeof(btn_txt), "%s", epd_get_str(store_btn_install));
            primary = true;
        }
        epd_app_text(r->action_lbl, btn_txt);
        set_pill_primary(r->action_btn, r->action_lbl, primary,
                         a->installed && !a->has_update && strcmp(a->id, "store") == 0);
    }

    if (want_n > 0) store_service_want_icons(want_ids, want_n);

    /* Footer */
    char ptxt[48];
    snprintf(ptxt, sizeof(ptxt), "%u / %u", page->page_index + 1u, total_pages);
    epd_app_text(page->pager_lbl, ptxt);
    set_pill_primary(page->btn_prev, lv_obj_get_child(page->btn_prev, 0), false, page->page_index == 0);
    set_pill_primary(page->btn_next, lv_obj_get_child(page->btn_next, 0), false, page->page_index + 1u >= total_pages);

    page->last_status_rev = st.status_rev;
    page->last_icon_rev = st.icon_rev;
}

/* ---------- Detail Page ---------- */

static void detail_primary_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    if (!page || !page->cat_snap) return;
    page->uninstall_armed = false;
    const store_app_t *app = store_catalog_find(page->cat_snap, page->detail_id);
    if (app) trigger_app_primary_action(page, app);
}

static void detail_remove_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    if (!page || !page->cat_snap) return;
    const store_app_t *app = store_catalog_find(page->cat_snap, page->detail_id);
    if (!app || !app->installed || app->builtin || strcmp(app->id, "store") == 0) return;

    if (!page->uninstall_armed)
    {
        page->uninstall_armed = true;
        epd_app_text(page->detail_remove_lbl, epd_get_str(store_confirm_uninstall));
        return;
    }
    page->uninstall_armed = false;
    if (store_service_enqueue_uninstall(app->id, app->name, app->installed_volume))
        epd_app_toast(epd_get_str(store_status_uninstalling), 1800);
    render_detail(page);
}

static void build_detail_ui(store_page_t *page)
{
    lv_obj_t *scr = page->screen;
    lv_area_t area;
    epd_ui_content_area(scr, &area);
    int w = area.x2 - area.x1 + 1;

    const lv_font_t *f_title = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *f_body = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *f_small = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *f_cap = epd_app_font_role(EPD_FONT_CAPTION);

    int title_y = epd_ui_px(81);
    epd_app_back_button_layout(page->back_btn, epd_ui_px(24), title_y + f_title->line_height / 2);
    int title_x = area.x1 + epd_ui_touch(60) + epd_ui_px(16);
    lv_obj_set_pos(page->title_lbl, title_x, title_y);
    lv_obj_set_size(page->title_lbl, area.x2 + 1 - title_x, lv_font_get_line_height(f_title) + epd_ui_px(8));

    int y = area.y1 + epd_ui_px(16);
    int isz = (int)STORE_ICON_DETAIL_PX;
    lv_obj_t *frame = lv_obj_create(scr);
    style_clean_box(frame, epd_ui_px(12), 2, 0x1C1C1C);
    lv_obj_set_pos(frame, area.x1, y);
    lv_obj_set_size(frame, isz + 8, isz + 8);
    page->detail_icon = lv_image_create(frame);
    epd_app_object_init(page->detail_icon);
    lv_obj_set_pos(page->detail_icon, 2, 2);

    int hx = area.x1 + isz + epd_ui_px(24);
    int hw = w - (isz + epd_ui_px(24));
    page->detail_name = epd_app_label(scr, "", hx, y, hw, f_title);
    page->detail_meta = epd_app_label(scr, "", hx, y + lv_font_get_line_height(f_title) + epd_ui_px(6), hw, f_small);
    page->detail_sizes = epd_app_label(scr, "", hx, y + lv_font_get_line_height(f_title) + lv_font_get_line_height(f_small) + epd_ui_px(12), hw, f_cap);

    y += isz + epd_ui_px(48);
    int btn_h = epd_ui_touch(72);
    int rm_w = epd_ui_px(180);
    page->detail_primary_btn = make_pill_btn(scr, area.x1, y, w - rm_w - epd_ui_px(14), btn_h,
                                             "", f_body, true, detail_primary_cb, page, &page->detail_primary_lbl);
    page->detail_remove_btn = make_pill_btn(scr, area.x2 + 1 - rm_w, y, rm_w, btn_h,
                                            epd_get_str(store_btn_uninstall), f_small, false,
                                            detail_remove_cb, page, &page->detail_remove_lbl);
    y += btn_h + epd_ui_px(16);

    page->detail_prog_lbl = epd_app_label(scr, "", area.x1, y, w, f_cap);
    page->detail_prog_bg = lv_obj_create(scr);
    style_clean_box(page->detail_prog_bg, 4, 1, 0x141414);
    lv_obj_set_pos(page->detail_prog_bg, area.x1, y + lv_font_get_line_height(f_cap) + epd_ui_px(6));
    lv_obj_set_size(page->detail_prog_bg, w, epd_ui_px(10));
    page->detail_prog_fill = lv_obj_create(page->detail_prog_bg);
    epd_app_object_init(page->detail_prog_fill);
    lv_obj_set_style_bg_color(page->detail_prog_fill, lv_color_hex(0x141414), 0);
    lv_obj_set_style_bg_opa(page->detail_prog_fill, LV_OPA_COVER, 0);
    lv_obj_set_pos(page->detail_prog_fill, 0, 0);
    lv_obj_set_size(page->detail_prog_fill, 0, epd_ui_px(8));

    y += lv_font_get_line_height(f_cap) + epd_ui_px(28);
    page->detail_caps_lbl = epd_app_label(scr, "", area.x1, y, w, f_cap);
    y += lv_font_get_line_height(f_cap) + epd_ui_px(18);

    page->detail_desc_hdr = epd_app_label(scr, epd_get_str(store_detail_desc), area.x1, y, w, f_body);
    y += lv_font_get_line_height(f_body) + epd_ui_px(8);
    page->detail_desc_lbl = epd_app_label(scr, "", area.x1, y, w, f_small);
    lv_label_set_long_mode(page->detail_desc_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(page->detail_desc_lbl, epd_ui_px(230));
    y += epd_ui_px(244);

    page->detail_log_hdr = epd_app_label(scr, epd_get_str(store_detail_changelog), area.x1, y, w, f_body);
    y += lv_font_get_line_height(f_body) + epd_ui_px(8);
    page->detail_log_lbl = epd_app_label(scr, "", area.x1, y, w, f_small);
    lv_label_set_long_mode(page->detail_log_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(page->detail_log_lbl, area.y2 + 1 - y);
}

static void render_detail(store_page_t *page)
{
    if (!page || page->kind != STORE_PAGE_DETAIL) return;
    sync_catalog_snapshot(page);

    store_status_t st;
    store_service_get_status(&st);
    if (st.toast_rev != page->last_toast_rev && st.toast_text[0])
    {
        page->last_toast_rev = st.toast_rev;
        epd_app_toast(st.toast_text, 2200);
    }

    const store_app_t *a = page->cat_snap ? store_catalog_find(page->cat_snap, page->detail_id) : NULL;
    if (!a) return;

    char want[1][EPD_PKG_ID_MAX];
    snprintf(want[0], sizeof(want[0]), "%s", a->id);
    store_service_want_icons(want, 1);

    char icon_path[EPD_PKG_PATH_MAX] = {0};
    (void)store_icon_cache_path(a, icon_path, sizeof(icon_path));
    const lv_image_dsc_t *dsc = store_icon_cache_get(a->id, icon_path, a->icon_sha256, STORE_ICON_DETAIL_PX);
    if (dsc) lv_image_set_src(page->detail_icon, dsc);

    epd_app_text(page->title_lbl, a->name);
    epd_app_text(page->detail_name, a->name);

    char meta[128], p_sz[24], i_sz[24], sizes[128];
    snprintf(meta, sizeof(meta), "%s · %s · %s",
             a->author[0] ? a->author : "Community",
             a->version_name[0] ? a->version_name : "v1",
             a->id);
    epd_app_text(page->detail_meta, meta);

    store_format_bytes(a->archive_bytes, p_sz, sizeof(p_sz));
    store_format_bytes(a->installed_bytes, i_sz, sizeof(i_sz));
    if (a->installed)
        snprintf(sizes, sizeof(sizes), "v%lu -> v%lu · %s / %s · %s",
                 (unsigned long)a->installed_version, (unsigned long)a->version,
                 p_sz, i_sz, a->installed_volume == STORAGE_FLASH ? "Flash" : "TF");
    else
        snprintf(sizes, sizeof(sizes), "v%lu · %s / %s",
                 (unsigned long)a->version, p_sz, i_sz);
    epd_app_text(page->detail_sizes, sizes);

    bool is_active = (st.activity >= STORE_ACT_DOWNLOADING && strcmp(st.app_id, a->id) == 0);
    bool is_queued = false;
    for (unsigned q = 0; q < st.queue_count; ++q)
        if (strcmp(st.queued_ids[q], a->id) == 0) { is_queued = true; break; }

    char ptxt[48];
    bool primary = false;
    if (is_active)
    {
        if (st.activity == STORE_ACT_DOWNLOADING)
            snprintf(ptxt, sizeof(ptxt), "%s", epd_get_str(store_btn_cancel));
        else if (st.activity == STORE_ACT_INSTALLING)
            snprintf(ptxt, sizeof(ptxt), "%s...", epd_get_str(store_status_installing));
        else
            snprintf(ptxt, sizeof(ptxt), "%s...", epd_get_str(store_status_uninstalling));
    }
    else if (is_queued)
    {
        snprintf(ptxt, sizeof(ptxt), "%s (%s)", epd_get_str(store_status_queued), epd_get_str(store_btn_cancel));
    }
    else if (a->has_update)
    {
        snprintf(ptxt, sizeof(ptxt), "%s", epd_get_str(store_btn_update));
        primary = true;
    }
    else if (a->installed)
    {
        snprintf(ptxt, sizeof(ptxt), "%s", epd_get_str(store_btn_open));
    }
    else
    {
        snprintf(ptxt, sizeof(ptxt), "%s", epd_get_str(store_btn_install));
        primary = true;
    }
    epd_app_text(page->detail_primary_lbl, ptxt);
    set_pill_primary(page->detail_primary_btn, page->detail_primary_lbl, primary,
                     (is_active && st.activity != STORE_ACT_DOWNLOADING) ||
                     (a->installed && !a->has_update && strcmp(a->id, "store") == 0));

    bool can_remove = a->installed && !a->builtin && strcmp(a->id, "store") != 0 && !is_active && !is_queued;
    if (can_remove)
    {
        lv_obj_remove_flag(page->detail_remove_btn, LV_OBJ_FLAG_HIDDEN);
        if (!page->uninstall_armed) epd_app_text(page->detail_remove_lbl, epd_get_str(store_btn_uninstall));
    }
    else
    {
        lv_obj_add_flag(page->detail_remove_btn, LV_OBJ_FLAG_HIDDEN);
    }

    if (is_active)
    {
        unsigned pct = st.total_bytes > 0 ? (unsigned)((st.done_bytes * 100ull) / st.total_bytes) : 0u;
        if (pct > 100u) pct = 100u;
        char d_sz[24], t_sz[24], pline[96];
        store_format_bytes(st.done_bytes, d_sz, sizeof(d_sz));
        store_format_bytes(st.total_bytes, t_sz, sizeof(t_sz));
        snprintf(pline, sizeof(pline), "%s %u%% (%s / %s)",
                 st.phase[0] ? st.phase : "...", pct, d_sz, t_sz);
        lv_obj_remove_flag(page->detail_prog_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(page->detail_prog_bg, LV_OBJ_FLAG_HIDDEN);
        int pw = lv_obj_get_width(page->detail_prog_bg) - 2;
        epd_app_status_begin();
        lv_obj_set_width(page->detail_prog_fill, (pw * (int)pct) / 100);
        epd_app_status_text(page->detail_prog_lbl, pline);
        epd_app_status_end();
    }
    else
    {
        lv_obj_add_flag(page->detail_prog_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(page->detail_prog_bg, LV_OBJ_FLAG_HIDDEN);
    }

    char caps[128] = {0};
    int pos = snprintf(caps, sizeof(caps), "%s: ", epd_get_str(store_detail_caps));
    bool any_cap = false;
    if (a->cap_background) { pos += snprintf(caps + pos, sizeof(caps) - (size_t)pos, "%sBG", any_cap ? " · " : ""); any_cap = true; }
    if (a->cap_settings)   { pos += snprintf(caps + pos, sizeof(caps) - (size_t)pos, "%sSettings", any_cap ? " · " : ""); any_cap = true; }
    if (a->cap_widgets)    { pos += snprintf(caps + pos, sizeof(caps) - (size_t)pos, "%sWidget x%u", any_cap ? " · " : "", a->cap_widgets); any_cap = true; }
    if (a->cap_lockscreen) { pos += snprintf(caps + pos, sizeof(caps) - (size_t)pos, "%sLock", any_cap ? " · " : ""); any_cap = true; }
    if (a->cap_sleep_cover){ pos += snprintf(caps + pos, sizeof(caps) - (size_t)pos, "%sCover", any_cap ? " · " : ""); any_cap = true; }
    if (!any_cap) snprintf(caps + pos, sizeof(caps) - (size_t)pos, "Standard");
    epd_app_text(page->detail_caps_lbl, caps);

    epd_app_text(page->detail_desc_lbl, a->description[0] ? a->description : a->summary);
    epd_app_text(page->detail_log_lbl, a->changelog[0] ? a->changelog : "-");

    page->last_status_rev = st.status_rev;
    page->last_icon_rev = st.icon_rev;
}

/* ---------- Store Settings Page ---------- */

static void settings_save_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    if (!page || !page->set_url_ta) return;
    const char *text = lv_textarea_get_text(page->set_url_ta);
    epd_pkg_err_t err = epd_pkg_repo_url_set(text ? text : "");
    if (err == EPD_PKG_OK)
    {
        epd_app_toast(epd_get_str(store_toast_saved), 2000);
        store_service_request_refresh(true);
        render_settings(page);
    }
    else
    {
        epd_app_toast(epd_get_str(store_toast_url_invalid), 2400);
    }
}

static void settings_reset_cb(lv_event_t *e)
{
    store_page_t *page = lv_event_get_user_data(e);
    if (!page) return;
    if (epd_pkg_repo_url_set("") == EPD_PKG_OK)
    {
        lv_textarea_set_text(page->set_url_ta, STORE_DEFAULT_URL);
        epd_app_toast(epd_get_str(store_toast_saved), 2000);
        store_service_request_refresh(true);
        render_settings(page);
    }
}

static void settings_clear_cache_cb(lv_event_t *e)
{
    (void)e;
    store_icon_cache_clear();
    store_service_request_clear_cache();
    epd_app_toast(epd_get_str(store_toast_cache_cleared), 2000);
}

static void build_settings_ui(store_page_t *page)
{
    lv_obj_t *scr = page->screen;
    lv_area_t area;
    epd_ui_content_area(scr, &area);
    int w = area.x2 - area.x1 + 1;

    const lv_font_t *f_title = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *f_body = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *f_small = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *f_cap = epd_app_font_role(EPD_FONT_CAPTION);

    int title_y = epd_ui_px(81);
    epd_app_back_button_layout(page->back_btn, epd_ui_px(24), title_y + f_title->line_height / 2);
    int title_x = area.x1 + epd_ui_touch(60) + epd_ui_px(16);
    lv_obj_set_pos(page->title_lbl, title_x, title_y);
    lv_obj_set_size(page->title_lbl, area.x2 + 1 - title_x, lv_font_get_line_height(f_title) + epd_ui_px(8));
    epd_app_text(page->title_lbl, epd_get_str(store_settings_title));

    int y = area.y1 + epd_ui_px(16);
    page->set_url_hdr = epd_app_label(scr, epd_get_str(store_settings_url), area.x1, y, w, f_small);
    y += lv_font_get_line_height(f_small) + epd_ui_px(8);

    lv_obj_t *ta = lv_textarea_create(scr);
    style_clean_box(ta, epd_ui_px(10), 2, 0x141414);
    lv_obj_set_pos(ta, area.x1, y);
    lv_obj_set_size(ta, w, epd_ui_touch(68));
    lv_obj_set_style_text_font(ta, f_small, 0);
    lv_obj_set_style_text_color(ta, lv_color_hex(0x141414), 0);
    lv_obj_set_style_pad_left(ta, epd_ui_px(12), 0);
    lv_obj_set_style_pad_top(ta, epd_ui_px(14), 0);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, EPD_PKG_URL_MAX - 1u);
    lv_textarea_set_placeholder_text(ta, epd_get_str(store_settings_url_hint));
    page->set_url_ta = ta;
    y += epd_ui_touch(68) + epd_ui_px(14);

    int bw = (w - epd_ui_px(16)) / 2;
    page->set_save_btn = make_pill_btn(scr, area.x1, y, bw, epd_ui_touch(60),
                                       epd_get_str(store_btn_save), f_body, true,
                                       settings_save_cb, page, NULL);
    page->set_reset_btn = make_pill_btn(scr, area.x1 + bw + epd_ui_px(16), y, bw, epd_ui_touch(60),
                                        epd_get_str(store_btn_reset), f_body, false,
                                        settings_reset_cb, page, NULL);
    y += epd_ui_touch(60) + epd_ui_px(18);

    page->set_info_lbl = epd_app_label(scr, "", area.x1, y, w, f_cap);
    lv_label_set_long_mode(page->set_info_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(page->set_info_lbl, epd_ui_px(130));
    y += epd_ui_px(136);

    page->set_clear_btn = make_pill_btn(scr, area.x1, y, w, epd_ui_touch(60),
                                        epd_get_str(store_btn_clear_cache), f_small, false,
                                        settings_clear_cache_cb, page, NULL);

    epd_keyboard_config_t kb_cfg = {EPD_KEYBOARD_ASCII, false, false};
    lv_obj_t *kb = epd_keyboard_create(scr, ta, &kb_cfg);
    if (kb)
    {
        epd_keyboard_refresh(kb);
        int32_t kb_h = epd_keyboard_preferred_height(kb);
        lv_obj_set_size(kb, lv_obj_get_width(scr), kb_h);
        lv_obj_set_pos(kb, 0, area.y2 + 1 - kb_h);
        lv_obj_add_event_cb(kb, settings_save_cb, LV_EVENT_READY, page);
        page->set_kb = kb;
    }
}

static void render_settings(store_page_t *page)
{
    if (!page || page->kind != STORE_PAGE_SETTINGS) return;
    char url[EPD_PKG_URL_MAX];
    store_effective_repo_url(url, sizeof(url));
    if (page->set_url_ta && strcmp(lv_textarea_get_text(page->set_url_ta), url) != 0)
        lv_textarea_set_text(page->set_url_ta, url);

    epd_pkg_env_t env;
    epd_pkg_get_env(&env);
    char sd_free[24], fl_free[24], info[256];
    store_format_bytes(env.sd_free_bytes, sd_free, sizeof(sd_free));
    store_format_bytes(env.flash_free_bytes, fl_free, sizeof(fl_free));
    snprintf(info, sizeof(info), "Target: %s\nABI: v%lu · Locale: %s\nTF Free: %s · Flash Free: %s",
             env.target, (unsigned long)env.abi, env.locale,
             env.sd_ready ? sd_free : "-", env.flash_ready ? fl_free : "-");
    epd_app_text(page->set_info_lbl, info);
}

/* ---------- Page Lifecycle & Service UI Callback ---------- */

static void system_ui_event_cb(uint32_t events, void *user)
{
    (void)events;
    store_page_t *page = user;
    if (!page || !page->foreground) return;
    if (page->kind == STORE_PAGE_HOME) render_home(page);
    else if (page->kind == STORE_PAGE_DETAIL) render_detail(page);
    else if (page->kind == STORE_PAGE_SETTINGS) render_settings(page);
}

void store_ui_notify_from_service(void)
{
    store_page_t *page = active_page;
    if (!page || !page->foreground) return;
    if (page->kind == STORE_PAGE_HOME) render_home(page);
    else if (page->kind == STORE_PAGE_DETAIL) render_detail(page);
}

void store_ui_open_detail(const char *app_id)
{
    if (!app_id || !*app_id) return;
    snprintf(pending_detail_id, sizeof(pending_detail_id), "%s", app_id);
    gui_app_create_page_for_app_ext("store", "detail", store_ui_detail_message,
                                    NULL, sizeof(store_page_t));
}

void store_ui_open_settings(void)
{
    gui_app_create_page_for_app_ext("store", "settings", store_ui_settings_message,
                                    NULL, sizeof(store_page_t));
}

static void store_ui_handle_message(store_page_kind_t kind, gui_app_msg_type_t message)
{
    store_page_t *page = gui_app_this_page_memory();

    if (message == GUI_APP_MSG_ONSTART)
    {
        memset(page, 0, sizeof(*page));
        page->kind = kind;
        gui_app_close_anim();

        lv_obj_t *scr = lv_screen_active();
        lv_obj_remove_style_all(scr);
        lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(scr, lv_color_hex(0x141414), 0);
        lv_obj_set_style_text_font(scr, epd_app_font(), 0);
        epd_app_header(scr);

        page->screen = scr;
        page->back_btn = epd_app_back_button(scr);
        page->title_lbl = epd_app_label(scr, "", 104, 81, 460, epd_app_font_role(EPD_FONT_TITLE));
        page->foreground = true;
        active_page = page;

        store_service_set_ui_notify(store_ui_notify_from_service);
        store_service_ensure_started();

        if (kind == STORE_PAGE_HOME)
        {
            build_home_ui(page);
            render_home(page);
            store_service_request_refresh(false);
        }
        else if (kind == STORE_PAGE_DETAIL)
        {
            snprintf(page->detail_id, sizeof(page->detail_id), "%s", pending_detail_id);
            build_detail_ui(page);
            render_detail(page);
        }
        else
        {
            build_settings_ui(page);
            render_settings(page);
        }

        epd_app_ui_listen(scr, EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_STORAGE,
                          system_ui_event_cb, page);
    }
    else if (message == GUI_APP_MSG_ONRESUME)
    {
        page->foreground = true;
        active_page = page;
        if (page->kind == STORE_PAGE_HOME) render_home(page);
        else if (page->kind == STORE_PAGE_DETAIL) render_detail(page);
        else render_settings(page);
    }
    else if (message == GUI_APP_MSG_ONPAUSE)
    {
        page->foreground = false;
        if (active_page == page) active_page = NULL;
    }
    else if (message == GUI_APP_MSG_ONSTOP)
    {
        page->foreground = false;
        if (active_page == page) active_page = NULL;
        epd_app_input_unlisten(page->screen);
        epd_app_ui_listen(page->screen, 0, NULL, NULL);
        close_vol_modal(page);
        close_search_modal(page);
        if (page->cat_snap)
        {
            epd_app_free(page->cat_snap);
            page->cat_snap = NULL;
        }
    }
}

void store_ui_home_message(gui_app_msg_type_t message, void *parameter)
{
    (void)parameter;
    store_ui_handle_message(STORE_PAGE_HOME, message);
}

void store_ui_detail_message(gui_app_msg_type_t message, void *parameter)
{
    (void)parameter;
    store_ui_handle_message(STORE_PAGE_DETAIL, message);
}

void store_ui_settings_message(gui_app_msg_type_t message, void *parameter)
{
    (void)parameter;
    store_ui_handle_message(STORE_PAGE_SETTINGS, message);
}
