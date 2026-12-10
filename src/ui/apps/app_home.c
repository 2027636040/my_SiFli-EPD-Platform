/* SPDX-License-Identifier: Apache-2.0 */
#include "storage.h"
#include "storage_internal.h"
#include "epd_memory.h"
#include "bf0_hal.h"
#include "bloom_style.h"
#include "platform/app_image.h"
#include "platform/app_icon_cache.h"
#include "platform/app_content.h"
#include "platform/epd_locale.h"
#include "platform/epd_widget.h"
#include "platform/epd_system.h"
#include "platform/epd_keyboard.h"
#include "platform/epd_power.h"
#include "platform/epd_refresh.h"
#include "ui_internal.h"
#include "services/cloud/epd_ota.h"
#include "ui_home_model.h"
#include "ui_control_center.h"
#include "platform/app_catalog.h"
#include "platform/app_installer.h"
#include "platform/app_recovery.h"
#include "platform/epd_app.h"
#include "ui_shell.h"
#include "storage_file.h"
#include "system_time.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/misc/cache/instance/lv_image_header_cache.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define HOME_LAYOUT_PATH STORAGE_FLASH_ROOT "/system/home_layout.bin"
#define HOME_LAYOUT_MAGIC 0x324C4D48u /* "HML2" */
#define HOME_LAYOUT_VERSION 2u
#define HOME_DOCK_PATH STORAGE_FLASH_ROOT "/system/home_dock.bin"
#define HOME_DOCK_MAGIC 0x4B434F44u
#define HOME_DOCK_VERSION 1u

#define HOME_MAX_TRACKED_CANVAS 6u

/* Action codes dispatched via pending_page */
#define HOME_ACT_PREV_PAGE      (-410)
#define HOME_ACT_NEXT_PAGE      (-411)
#define HOME_ACT_OPEN_ITEM_BASE (-500)  /* -500 .. -563: grid item idx */
#define HOME_ACT_MENU_ITEM_BASE (-600)  /* -600 .. -663: grid item menu */
#define HOME_ACT_OPEN_DOCK_BASE (-670)  /* -670 .. -673: dock slot */
#define HOME_ACT_MENU_DOCK_BASE (-680)  /* -680 .. -683: dock menu */
#define HOME_ACT_EDIT_ENTER     (-690)
#define HOME_ACT_EDIT_EXIT      (-691)
#define HOME_ACT_WIDGET_PICKER  (-692)
#define HOME_ACT_DESKTOP_CFG    (-693)
#define HOME_ACT_DRAWER_OPEN    (-694)
#define HOME_ACT_PIN            (-700)
#define HOME_ACT_SETTINGS       (-701)
#define HOME_ACT_UNINSTALL      (-702)
#define HOME_ACT_REMOVE_CONFIRM (-703)
#define HOME_ACT_MOVE_START     (-704)
#define HOME_ACT_WIDGET_REMOVE  (-705)
#define HOME_ACT_WIDGET_RESIZE  (-706)
#define HOME_ACT_FOLDER_TOGGLE  (-707)
#define HOME_ACT_FOLDER_MANAGE  (-708)
#define HOME_ACT_FOLDER_RENAME  (-709)
#define HOME_ACT_FOLDER_DISSOLVE (-710)
#define HOME_ACT_FOLDER_ADD_MENU (-711)
#define HOME_ACT_FOLDER_NEW     (-712)
#define HOME_ACT_FOLDER_PICK_BASE (-720) /* -720 .. -731: existing folder index */
#define HOME_ACT_MODE_SINGLE    (-740)
#define HOME_ACT_MODE_DRAWER    (-741)
#define HOME_ACT_RESET_PRESET   (-742)
#define HOME_ACT_CELL_BASE      (-760)   /* -760 .. -779: row*4+col tap during move */
#define HOME_ACT_FAPP_FRONT     (-790)
#define HOME_ACT_FAPP_REMOVE    (-791)
#define HOME_ACT_FAPP_SETTINGS  (-792)

typedef struct
{
    lv_obj_t *img;
    lv_image_dsc_t dsc;
    uint8_t *pixels;
} home_canvas_slot_t;

typedef struct
{
    char app_id[UI_HOME_ID_CAPACITY];
    char widget_id[UI_HOME_WIDGET_ID_MAX];
    char title[48];
    uint8_t tpl;
    uint8_t size_mask;
} home_widget_option_t;

typedef struct
{
    ui_home_layout_t layout;
    bool layout_loaded;

    lv_obj_t *grid_layer;
    lv_obj_t *page_layers[UI_HOME_MAX_PAGES];
    bool page_built[UI_HOME_MAX_PAGES];
    lv_obj_t *dock_bar;
    lv_obj_t *edit_bar;
    lv_obj_t *move_banner;
    lv_obj_t *clock_time_lbl;
    lv_obj_t *clock_date_lbl;
    lv_obj_t *clock_bat_lbl;
    lv_obj_t *media_play_icon;
    lv_obj_t *media_title_lbl;
    lv_obj_t *media_artist_lbl;

    home_canvas_slot_t tracked_canvases[HOME_MAX_TRACKED_CANVAS];
    unsigned tracked_canvas_count;
    epd_widget_snapshot_t scratch_snap;

    unsigned page;
    bool edit_mode;
    int moving_idx; /* >=0 when moving a grid item via tap-to-place */

    /* Active sheet / folder / selection context */
    uint16_t open_folder_id;
    unsigned folder_sheet_page;
    bool folder_manage_mode;
    unsigned folder_manage_page;

    /* Folder inline rename keyboard context */
    lv_obj_t *rename_input;
    lv_obj_t *rename_kb;

    /* Contextual menu selection */
    int selected_item_idx;  /* >=0 for grid item, -1 for dock or folder app */
    int selected_dock_idx;  /* >=0 for dock slot */
    char selected_folder_app[UI_HOME_ID_CAPACITY];
    epd_app_entry_t selected_app;
    uint32_t selected_session, selected_revision;
    uint32_t menu_serial, result_serial;
    uint32_t ticket;
    app_job_message_t result_message;

    /* Widget picker & drawer state */
    home_widget_option_t widget_opts[16];
    unsigned widget_opt_count;
    unsigned widget_picker_page;
    unsigned drawer_page;

    /* Touch tracking for instant horizontal page swipe & pull-down */
    bool touch_tracking;
    bool touch_swiped;
    int32_t touch_start_x, touch_start_y;

    /* Grid geometry & 42 Hz edit-mode direct drag + 350ms hover-to-merge + edge auto-flip */
    int grid_x0, grid_top_y, grid_h, grid_cell_w, grid_cell_h, grid_gap, grid_rows;
    int drag_idx, drag_hover_idx, drag_target_col, drag_target_row, drag_edge_dir;
    int32_t drag_start_x, drag_start_y;
    uint32_t drag_hover_since, drag_suppress_tick, drag_edge_since, drag_edge_wait_ms;
    bool drag_active, drag_anim_active, drag_merge_armed;
    lv_obj_t *drag_ghost, *drag_highlight, *drag_tile, *drag_edge_hint;

    /* Instant keyboard-style monochrome tap feedback before app launch */
    lv_obj_t *press_target;
    bool press_input_reg;
    bool press_is_dock;
    uint32_t press_released_tick;
    int deferred_act;
    uint32_t deferred_sub;
    uint32_t deferred_tick;

    /* Revisions */
    uint32_t revision, locale_revision, scale_revision, layout_external_rev;
    uint32_t storage_revision, card_session, widget_revision, media_revision;
    bool clock_dirty;
    int32_t content_bottom;
    bool ready;
} home_state_t;

static unsigned saved_home_page;
static volatile uint32_t home_layout_external_rev;

void home_layout_invalidate(void)
{
    ++home_layout_external_rev;
}

static void home_rebuild(home_state_t *home);
static void home_rebuild_grid_for_drag(home_state_t *home);
static void home_press_clear(home_state_t *home, bool restore_style);
static void home_item_event(lv_event_t *event);
static void home_open_folder_sheet(home_state_t *home, uint16_t folder_id, bool manage);
static void home_open_widget_picker(home_state_t *home);
static void home_open_desktop_settings(home_state_t *home);
static void home_open_drawer(home_state_t *home);
static void home_open_rename_sheet(home_state_t *home, uint16_t folder_id);

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE) && EPD_DEBUG_CONSOLE
static void home_qa_apply(home_state_t *home);
#endif

static int app_main(intent_t intent)
{
    (void)intent;
    return ui_navigation_start("Main", UI_PAGE_HOME);
}
BUILTIN_APP_EXPORT(LV_EXT_STR_ID(platform_title_home), NULL, "Main", app_main, 1);

static home_state_t *home_state(void)
{
    return current && current->id == UI_PAGE_HOME ? current->feature : NULL;
}

static const epd_app_entry_t *home_find(const char *id)
{
    if (!id || !id[0]) return NULL;
    for (unsigned i = 0; i < app_catalog_count(); ++i)
    {
        const epd_app_entry_t *entry = app_catalog_get(i);
        if (entry && !strcmp(entry->id, id)) return entry;
    }
    return NULL;
}

static bool home_builtin(const char *id)
{
    if (!id || !id[0]) return true;
    const builtin_app_desc_t *item = gui_builtin_app_list_open();
    bool found = false;
    while (item)
    {
        if (!strcmp(item->id, id)) { found = true; break; }
        item = gui_builtin_app_list_get_next(item);
    }
    gui_builtin_app_list_close(item);
    return found;
}

static bool home_sources_changed(const home_state_t *home)
{
    return home->revision != app_catalog_revision() ||
           home->storage_revision != storage_revision() ||
           home->card_session != storage_card_session();
}

static bool home_obj_in_subtree(lv_obj_t *obj, lv_obj_t *root)
{
    if (!obj || !root || !lv_obj_is_valid(obj)) return false;
    for (lv_obj_t *cur = obj; cur; cur = lv_obj_get_parent(cur))
        if (cur == root) return true;
    return false;
}

static void home_release_canvases(home_state_t *home)
{
    if (!home || !home->tracked_canvas_count) return;
    lv_draw_wait_for_finish();
    for (unsigned i = 0; i < home->tracked_canvas_count; ++i)
    {
        home_canvas_slot_t *cs = &home->tracked_canvases[i];
        if (cs->img && lv_obj_is_valid(cs->img)) lv_image_set_src(cs->img, NULL);
        if (cs->pixels)
        {
            lv_image_cache_drop(&cs->dsc);
            lv_image_header_cache_drop(&cs->dsc);
            epd_app_free(cs->pixels);
            cs->pixels = NULL;
        }
        cs->img = NULL;
    }
    home->tracked_canvas_count = 0;
}

/* Detach any cached widget child pointers (clock labels, book cover canvases,
 * press target) before lv_obj_clean() destroys a dragged widget's children. */
static void home_detach_subtree_refs(home_state_t *home, lv_obj_t *root)
{
    if (!home || !root) return;
    if (home->press_target && home_obj_in_subtree(home->press_target, root))
        home_press_clear(home, false);
    if (home_obj_in_subtree(home->clock_time_lbl, root) ||
        home_obj_in_subtree(home->clock_date_lbl, root) ||
        home_obj_in_subtree(home->clock_bat_lbl, root))
    {
        home->clock_time_lbl = home->clock_date_lbl = home->clock_bat_lbl = NULL;
    }
    if (home_obj_in_subtree(home->media_play_icon, root) ||
        home_obj_in_subtree(home->media_title_lbl, root) ||
        home_obj_in_subtree(home->media_artist_lbl, root))
    {
        home->media_play_icon = home->media_title_lbl = home->media_artist_lbl = NULL;
    }
    bool has_canvas = false;
    for (unsigned i = 0; i < home->tracked_canvas_count; ++i)
    {
        if (home->tracked_canvases[i].img &&
            home_obj_in_subtree(home->tracked_canvases[i].img, root))
        {
            has_canvas = true;
            break;
        }
    }
    if (!has_canvas) return;
    lv_draw_wait_for_finish();
    for (unsigned i = 0; i < home->tracked_canvas_count; ++i)
    {
        home_canvas_slot_t *cs = &home->tracked_canvases[i];
        if (!cs->img || !home_obj_in_subtree(cs->img, root)) continue;
        lv_image_set_src(cs->img, NULL);
        if (cs->pixels)
        {
            lv_image_cache_drop(&cs->dsc);
            lv_image_header_cache_drop(&cs->dsc);
            epd_app_free(cs->pixels);
        }
        memset(cs, 0, sizeof(*cs));
    }
}

static void home_press_clear(home_state_t *home, bool restore_style)
{
    if (!home) return;
    if (home->press_target)
    {
        if (restore_style && lv_obj_is_valid(home->press_target))
        {
            lv_obj_set_style_border_width(home->press_target, home->press_is_dock ? 0 : 2, 0);
            lv_obj_set_style_border_color(home->press_target, BLOOM_COLOR_INK_PRESS, 0);
            lv_obj_invalidate(home->press_target);
        }
        if (home->press_input_reg)
        {
            epd_refresh_input_objects(home->press_target, NULL, false);
            home->press_input_reg = false;
        }
        home->press_target = NULL;
        home->press_is_dock = false;
        home->press_released_tick = 0;
    }
}

static void home_press_begin(home_state_t *home, lv_obj_t *visual_obj, bool is_dock)
{
    if (!home || !visual_obj || home->edit_mode || home->drag_active ||
        (current && current->popup) || pending_page != NAV_IDLE || home->deferred_act)
        return;
    if (home->press_target == visual_obj) return;
    home_press_clear(home, true);
    home->press_target = visual_obj;
    home->press_is_dock = is_dock;
    home->press_released_tick = 0;
    /* Register as monochrome input region BEFORE mutating style so LVGL's
     * synchronous invalidation uses fast CHANGE_INPUT instead of 391 ms GL_FAST. */
    epd_refresh_input_objects(visual_obj, NULL, true);
    home->press_input_reg = true;
    lv_obj_set_style_border_width(visual_obj, is_dock ? 3 : 4, 0);
    lv_obj_set_style_border_color(visual_obj, BLOOM_COLOR_INK, 0);
    lv_obj_invalidate(visual_obj);
    epd_refresh_request_interaction();
}

static void home_press_bar_draw(lv_event_t *event)
{
    home_state_t *home = home_state();
    lv_obj_t *obj = lv_event_get_current_target_obj(event);
    if (!home || home->press_target != obj) return;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int32_t inset = epd_ui_px(14);
    int32_t bar_h = LV_MAX(4, epd_ui_px(4));
    lv_area_t bar = {a.x1 + inset, a.y2 - epd_ui_px(9) - bar_h + 1, a.x2 - inset, a.y2 - epd_ui_px(9)};
    if (bar.x1 >= bar.x2 || bar.y1 > bar.y2) return;
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_color = BLOOM_COLOR_INK;
    rect.bg_opa = LV_OPA_COVER;
    rect.radius = LV_RADIUS_CIRCLE;
    lv_draw_rect(lv_event_get_layer(event), &rect, &bar);
}

static void home_drag_cancel_ex(home_state_t *home, bool async_tile)
{
    if (!home) return;
    if (home->drag_ghost)
    {
        lv_obj_t *ghost = home->drag_ghost;
        home->drag_ghost = NULL;
        if (lv_obj_is_valid(ghost)) lv_obj_delete(ghost);
    }
    if (home->drag_edge_hint)
    {
        lv_obj_t *hint = home->drag_edge_hint;
        home->drag_edge_hint = NULL;
        if (lv_obj_is_valid(hint)) lv_obj_delete(hint);
    }
    if (home->drag_highlight)
    {
        lv_obj_t *hl = home->drag_highlight;
        home->drag_highlight = NULL;
        if (lv_obj_is_valid(hl)) lv_obj_delete(hl);
    }
    if (home->drag_tile)
    {
        lv_obj_t *tile = home->drag_tile;
        home->drag_tile = NULL;
        if (lv_obj_is_valid(tile))
        {
            lv_obj_remove_event_cb(tile, home_item_event);
            if (async_tile) lv_obj_delete_async(tile);
            else lv_obj_delete(tile);
        }
    }
    if (home->drag_anim_active)
    {
        home->drag_anim_active = false;
        epd_app_animation_end(current ? current->screen : NULL);
        epd_refresh_clear_fast_polish();
    }
    home->drag_idx = -1;
    home->drag_hover_idx = -1;
    home->drag_target_col = -1;
    home->drag_target_row = -1;
    home->drag_edge_dir = 0;
    home->drag_active = false;
    home->drag_merge_armed = false;
}

static void home_drag_cancel(home_state_t *home)
{
    home_drag_cancel_ex(home, false);
}

static void home_invalidate_page_cache(home_state_t *home)
{
    if (!home) return;
    memset(home->page_layers, 0, sizeof(home->page_layers));
    memset(home->page_built, 0, sizeof(home->page_built));
}

static void home_clear_layers(home_state_t *home)
{
    if (!home) return;
    home_press_clear(home, false);
    home->deferred_act = 0;
    home_drag_cancel_ex(home, false);
    home_release_canvases(home);
    home_invalidate_page_cache(home);
    home->clock_time_lbl = home->clock_date_lbl = home->clock_bat_lbl = NULL;
    home->media_play_icon = home->media_title_lbl = home->media_artist_lbl = NULL;
    if (current) current->popup_previous_focus = NULL;
    if (home->grid_layer) lv_obj_clean(home->grid_layer);
    if (home->dock_bar) lv_obj_clean(home->dock_bar);
    if (home->edit_bar) lv_obj_clean(home->edit_bar);
    if (current && current->home_pager) lv_obj_clean(current->home_pager);
    home->ready = false;
}

static bool home_save_layout(home_state_t *home)
{
    if (!home) return false;
    return storage_record_save(HOME_LAYOUT_PATH, HOME_LAYOUT_MAGIC, HOME_LAYOUT_VERSION,
                               &home->layout, sizeof(home->layout));
}

static void home_collect_catalog_ids(const char **out_ids, unsigned max_ids, unsigned *out_count)
{
    unsigned n = 0;
    for (unsigned i = 0; i < app_catalog_count() && n < max_ids; ++i)
    {
        const epd_app_entry_t *e = app_catalog_get(i);
        if (e && e->id[0] && !e->resources_only) out_ids[n++] = e->id;
    }
    *out_count = n;
}

static void home_ensure_layout(home_state_t *home)
{
    const char *ids[UI_HOME_MAX_ITEMS];
    unsigned count = 0;
    home_collect_catalog_ids(ids, UI_HOME_MAX_ITEMS, &count);

    if (!home->layout_loaded)
    {
        ui_home_layout_t *loaded = epd_app_alloc(sizeof(*loaded), EPD_APP_PSRAM);
        bool ok = false;
        if (loaded)
        {
            ok = storage_record_load(HOME_LAYOUT_PATH, HOME_LAYOUT_MAGIC, HOME_LAYOUT_VERSION,
                                     loaded, sizeof(*loaded)) && ui_home_layout_valid(loaded);
            if (ok) home->layout = *loaded;
            epd_app_free(loaded);
        }
        if (!ok)
        {
            ui_home_model_t legacy = {0};
            bool has_legacy = storage_record_load(HOME_DOCK_PATH, HOME_DOCK_MAGIC, HOME_DOCK_VERSION,
                                                  &legacy, sizeof(legacy)) && ui_home_model_valid(&legacy);
            ui_home_layout_init_preset(&home->layout, ids, count, has_legacy ? &legacy : NULL);
            home_save_layout(home);
        }
        home->layout_loaded = true;
    }

    if (ui_home_layout_reconcile(&home->layout, ids, count))
        home_save_layout(home);

    if (home->page >= home->layout.page_count)
        home->page = home->layout.page_count ? home->layout.page_count - 1u : 0u;
    saved_home_page = home->page;
}

/* ==================== Crisp Geometric Vector Icons (ZERO EMOJI) ==================== */

static void draw_weather_emblem(lv_event_t *event)
{
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &a);
    lv_layer_t *layer = lv_event_get_layer(event);
    int32_t cx = (a.x1 + a.x2) / 2;
    int32_t cy = (a.y1 + a.y2) / 2;
    int32_t s = LV_MIN(lv_area_get_width(&a), lv_area_get_height(&a));

    /* Crisp sun circle at upper-right */
    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.color = BLOOM_COLOR_INK;
    arc.width = epd_ui_px(2);
    arc.center.x = cx + s / 6;
    arc.center.y = cy - s / 6;
    arc.radius = (uint16_t)LV_MAX(epd_ui_px(5), s / 5);
    arc.start_angle = 0;
    arc.end_angle = 360;
    lv_draw_arc(layer, &arc);

    /* Minimal rounded cloud silhouette at lower-left */
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_color = BLOOM_COLOR_PAPER;
    rect.bg_opa = LV_OPA_COVER;
    rect.border_color = BLOOM_COLOR_INK;
    rect.border_width = epd_ui_px(2);
    rect.radius = LV_RADIUS_CIRCLE;
    lv_area_t cl = {cx - s * 38 / 100, cy - s * 2 / 100, cx + s * 26 / 100, cy + s * 32 / 100};
    lv_draw_rect(layer, &rect, &cl);
}

static void draw_book_emblem(lv_event_t *event)
{
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &a);
    lv_layer_t *layer = lv_event_get_layer(event);

    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_color = BLOOM_COLOR_PAPER;
    rect.bg_opa = LV_OPA_COVER;
    rect.border_color = BLOOM_COLOR_INK;
    rect.border_width = epd_ui_px(2);
    rect.radius = epd_ui_px(8);
    lv_draw_rect(layer, &rect, &a);

    /* Spine rule */
    int32_t sx = a.x1 + epd_ui_px(11);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = BLOOM_COLOR_INK;
    line.width = epd_ui_px(2);
    line.p1 = (lv_point_precise_t){sx, a.y1 + epd_ui_px(4)};
    line.p2 = (lv_point_precise_t){sx, a.y2 - epd_ui_px(4)};
    lv_draw_line(layer, &line);

    /* 3 editorial title lines */
    line.round_start = 1;
    line.round_end = 1;
    int32_t lx1 = sx + epd_ui_px(8);
    int32_t lx2 = a.x2 - epd_ui_px(9);
    int32_t ly = a.y1 + epd_ui_px(20);
    for (unsigned i = 0; i < 3; ++i)
    {
        line.color = i == 0 ? BLOOM_COLOR_INK : BLOOM_COLOR_BORDER_CRISP;
        line.p1 = (lv_point_precise_t){lx1, ly + (int32_t)i * epd_ui_px(12)};
        line.p2 = (lv_point_precise_t){i == 2 ? (lx1 + lx2) / 2 + epd_ui_px(4) : lx2,
                                       ly + (int32_t)i * epd_ui_px(12)};
        lv_draw_line(layer, &line);
    }
}

static void draw_drawer_dots(lv_event_t *event)
{
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &a);
    lv_layer_t *layer = lv_event_get_layer(event);
    int32_t cx = (a.x1 + a.x2) / 2;
    int32_t cy = (a.y1 + a.y2) / 2;
    int32_t step = epd_ui_px(13);
    int32_t dot = epd_ui_px(6);
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = BLOOM_COLOR_INK;
    r.bg_opa = LV_OPA_COVER;
    r.radius = LV_RADIUS_CIRCLE;
    for (int gy = -1; gy <= 1; ++gy)
        for (int gx = -1; gx <= 1; ++gx)
        {
            int32_t x = cx + gx * step - dot / 2;
            int32_t y = cy + gy * step - dot / 2;
            lv_area_t d = {x, y, x + dot - 1, y + dot - 1};
            lv_draw_rect(layer, &r, &d);
        }
}

static void draw_check_badge(lv_event_t *event)
{
    bool checked = (uintptr_t)lv_event_get_user_data(event) != 0;
    if (!checked) return;
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &a);
    lv_layer_t *layer = lv_event_get_layer(event);
    int32_t cx = (a.x1 + a.x2) / 2;
    int32_t cy = (a.y1 + a.y2) / 2;
    int32_t r = LV_MIN(lv_area_get_width(&a), lv_area_get_height(&a)) / 4;
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = BLOOM_COLOR_PAPER;
    line.width = epd_ui_px(3);
    line.round_start = 1;
    line.round_end = 1;
    line.p1 = (lv_point_precise_t){cx - r, cy};
    line.p2 = (lv_point_precise_t){cx - r / 4, cy + r * 3 / 4};
    lv_draw_line(layer, &line);
    line.p1 = line.p2;
    line.p2 = (lv_point_precise_t){cx + r, cy - r * 3 / 4};
    lv_draw_line(layer, &line);
}

static void draw_chevron_right(lv_event_t *event)
{
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &a);
    lv_layer_t *layer = lv_event_get_layer(event);
    int32_t rx = a.x2 - epd_ui_px(20);
    int32_t cy = (a.y1 + a.y2) / 2;
    int32_t arm = epd_ui_px(8);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = BLOOM_COLOR_INK_SUB;
    line.width = 2;
    line.round_start = 1;
    line.round_end = 1;
    line.p1 = (lv_point_precise_t){rx - arm, cy - arm};
    line.p2 = (lv_point_precise_t){rx, cy};
    lv_draw_line(layer, &line);
    line.p1 = line.p2;
    line.p2 = (lv_point_precise_t){rx - arm, cy + arm};
    lv_draw_line(layer, &line);
}

/* ==================== Widget Registry & Helpers ==================== */

static void home_collect_widget_options(home_state_t *home)
{
    unsigned n = 0;
    /* 1. Built-in System Clock & Date Widget */
    home_widget_option_t *clk = &home->widget_opts[n++];
    memset(clk, 0, sizeof(*clk));
    strcpy(clk->app_id, "system");
    strcpy(clk->widget_id, "clock");
    snprintf(clk->title, sizeof(clk->title), "%s", epd_get_str(home_widget_clock));
    clk->tpl = EPD_WIDGET_TPL_METRIC;
    clk->size_mask = EPD_WIDGET_SIZE_2X1 | EPD_WIDGET_SIZE_4X1;

    /* 2. Installed apps: declared manifest widgets OR built-in official defaults */
    typedef struct {
        const char *app_id, *widget_id;
        lv_ext_str_id_t title_id;
        uint8_t tpl, size_mask;
    } official_widget_t;
    static const official_widget_t official[] = {
        {"books",   "now_reading", LV_EXT_STR_ID(home_widget_books),   EPD_WIDGET_TPL_PROGRESS, EPD_WIDGET_SIZE_4X1 | EPD_WIDGET_SIZE_4X2},
        {"weather", "current",     LV_EXT_STR_ID(home_widget_weather), EPD_WIDGET_TPL_METRIC,   EPD_WIDGET_SIZE_2X1 | EPD_WIDGET_SIZE_4X1},
        {"calendr", "today",       LV_EXT_STR_ID(home_widget_calendr), EPD_WIDGET_TPL_LIST,     EPD_WIDGET_SIZE_2X1 | EPD_WIDGET_SIZE_2X2 | EPD_WIDGET_SIZE_4X2},
        {"music",   "player",      LV_EXT_STR_ID(home_widget_music),   EPD_WIDGET_TPL_MEDIA,    EPD_WIDGET_SIZE_4X1 | EPD_WIDGET_SIZE_4X2},
        {"notes",   "pin",         LV_EXT_STR_ID(home_widget_notes),   EPD_WIDGET_TPL_LIST,     EPD_WIDGET_SIZE_2X2 | EPD_WIDGET_SIZE_4X2},
    };

    for (unsigned i = 0; i < app_catalog_count() && n < 16u; ++i)
    {
        const epd_app_entry_t *e = app_catalog_get(i);
        if (!e || e->resources_only) continue;
        if (e->widget_count > 0)
        {
            for (unsigned w = 0; w < e->widget_count && n < 16u; ++w)
            {
                home_widget_option_t *o = &home->widget_opts[n++];
                memset(o, 0, sizeof(*o));
                snprintf(o->app_id, sizeof(o->app_id), "%s", e->id);
                snprintf(o->widget_id, sizeof(o->widget_id), "%s", e->widgets[w].id);
                snprintf(o->title, sizeof(o->title), "%s", e->widgets[w].title[0] ? e->widgets[w].title : e->name);
                o->tpl = e->widgets[w].tpl;
                o->size_mask = e->widgets[w].size_mask ? e->widgets[w].size_mask : EPD_WIDGET_SIZE_2X1;
            }
        }
        else
        {
            for (unsigned j = 0; j < sizeof(official) / sizeof(official[0]) && n < 16u; ++j)
            {
                if (!strcmp(e->id, official[j].app_id))
                {
                    home_widget_option_t *o = &home->widget_opts[n++];
                    memset(o, 0, sizeof(*o));
                    snprintf(o->app_id, sizeof(o->app_id), "%s", official[j].app_id);
                    snprintf(o->widget_id, sizeof(o->widget_id), "%s", official[j].widget_id);
                    snprintf(o->title, sizeof(o->title), "%s", LV_EXT_STR_GET(official[j].title_id));
                    o->tpl = official[j].tpl;
                    o->size_mask = official[j].size_mask;
                    break;
                }
            }
        }
    }
    home->widget_opt_count = n;
}

static uint8_t widget_size_mask_for(home_state_t *home, const char *app_id, const char *widget_id)
{
    home_collect_widget_options(home);
    for (unsigned i = 0; i < home->widget_opt_count; ++i)
        if (!strcmp(home->widget_opts[i].app_id, app_id) &&
            !strcmp(home->widget_opts[i].widget_id, widget_id))
            return home->widget_opts[i].size_mask;
    return EPD_WIDGET_SIZE_2X1 | EPD_WIDGET_SIZE_4X1;
}

static void span_from_bit(unsigned bit, uint8_t *sx, uint8_t *sy)
{
    switch (bit)
    {
    case 1: *sx = 2; *sy = 2; break;
    case 2: *sx = 4; *sy = 1; break;
    case 3: *sx = 4; *sy = 2; break;
    default: *sx = 2; *sy = 1; break;
    }
}

static unsigned bit_from_span(uint8_t sx, uint8_t sy)
{
    if (sx == 2 && sy == 2) return 1;
    if (sx == 4 && sy == 1) return 2;
    if (sx == 4 && sy == 2) return 3;
    return 0;
}

/* ==================== App Launch & Deep-Link ==================== */

static void home_launch_app(const char *app_id)
{
    if (!app_id || !app_id[0]) return;
    if (!ui_navigation_run(app_id) && current && current->foreground)
        popup_open_i18n(LV_EXT_STR_ID(platform_app_open_failed), NULL);
}

static void home_launch_widget(const ui_home_item_t *it)
{
    if (!it) return;
    if (!strcmp(it->app_id, "system") && !strcmp(it->widget_id, "clock"))
    {
        ui_navigation_run_page("settings", UI_PAGE_TIME_SETTINGS);
        return;
    }
    if (!home_find(it->app_id))
    {
        epd_app_toast(epd_get_str(home_widget_card_unmounted), 1800);
        return;
    }
    home_state_t *home = home_state();
    epd_widget_snapshot_t *snap = home ? &home->scratch_snap : NULL;
    if (snap && epd_widget_read(it->app_id, it->widget_id, snap))
    {
        if (snap->action_arg[0] == '/' &&
            app_content_open(it->app_id, snap->action_arg) == RT_EOK)
            return;
        if (snap->action_page[0])
        {
            intent_t intent = intent_init(it->app_id);
            if (intent)
            {
                bool ok = intent_set_string(intent, "page", snap->action_page) == RT_EOK &&
                          ui_navigation_request(intent) == RT_EOK;
                intent_deinit(intent);
                if (ok) return;
            }
        }
    }
    home_launch_app(it->app_id);
}

static void home_update_clock_widget(home_state_t *home)
{
    if (!home || !home->clock_time_lbl) return;
    if (!lv_obj_is_valid(home->clock_time_lbl))
    {
        home->clock_time_lbl = home->clock_date_lbl = home->clock_bat_lbl = NULL;
        return;
    }
    char tbuf[32], dbuf[64], bbuf[16];
    const char *clock_str = status.clock_text[0] ? status.clock_text : NULL;
    if (!clock_str)
    {
        const char *locale = epd_locale_get();
        system_time_format(system_time_get_utc(), locale, false, tbuf, sizeof(tbuf));
        clock_str = tbuf;
    }
    text_update(home->clock_time_lbl, clock_str);

    struct tm cal;
    if (system_time_get_local(&cal) && cal.tm_wday >= 0 && cal.tm_wday < 7)
    {
        static const lv_ext_str_id_t wds[] = {
            LV_EXT_STR_ID(platform_weekday_sun), LV_EXT_STR_ID(platform_weekday_mon),
            LV_EXT_STR_ID(platform_weekday_tue), LV_EXT_STR_ID(platform_weekday_wed),
            LV_EXT_STR_ID(platform_weekday_thu), LV_EXT_STR_ID(platform_weekday_fri),
            LV_EXT_STR_ID(platform_weekday_sat)
        };
        EPD_FMT_platform_lock_date(dbuf, sizeof(dbuf), (unsigned)cal.tm_mon + 1,
                                   (unsigned)cal.tm_mday, LV_EXT_STR_GET(wds[cal.tm_wday]));
    }
    else snprintf(dbuf, sizeof(dbuf), "----");
    if (home->clock_date_lbl && lv_obj_is_valid(home->clock_date_lbl))
        text_update(home->clock_date_lbl, dbuf);
    else
        home->clock_date_lbl = NULL;
    if (home->clock_bat_lbl && lv_obj_is_valid(home->clock_bat_lbl))
    {
        snprintf(bbuf, sizeof(bbuf), "%d%%", status.battery_percent);
        text_update(home->clock_bat_lbl, bbuf);
    }
    else
    {
        home->clock_bat_lbl = NULL;
    }
    lv_obj_t *card = lv_obj_get_parent(home->clock_time_lbl);
    if (card) lv_obj_update_layout(card);
    home->clock_dirty = false;
}

void home_status_changed(void)
{
    home_state_t *home = home_state();
    if (!home || !current->foreground || !home->clock_time_lbl) return;
    if (current->popup || home->drag_active || !lv_obj_is_visible(home->clock_time_lbl))
    {
        home->clock_dirty = true;
        return;
    }
    epd_refresh_status_begin();
    home_update_clock_widget(home);
    epd_refresh_status_end();
}

/* ==================== Event Callbacks ==================== */

static int home_find_item_at_cell(const home_state_t *home, unsigned page, int col, int row, int exclude_idx)
{
    if (!home || col < 0 || row < 0 || col >= (int)UI_HOME_COLS || row >= home->grid_rows) return -1;
    for (unsigned i = 0; i < home->layout.item_count; ++i)
    {
        if ((int)i == exclude_idx) continue;
        const ui_home_item_t *it = &home->layout.items[i];
        if (it->page != page) continue;
        if (col >= (int)it->col && col < (int)it->col + (int)it->span_x &&
            row >= (int)it->row && row < (int)it->row + (int)it->span_y)
            return (int)i;
    }
    return -1;
}

static const char *home_item_title(const home_state_t *home, unsigned idx)
{
    if (!home || idx >= home->layout.item_count) return "";
    const ui_home_item_t *it = &home->layout.items[idx];
    if (it->kind == UI_HOME_ITEM_APP)
    {
        const epd_app_entry_t *e = home_find(it->app_id);
        return e && e->name[0] ? e->name : it->app_id;
    }
    if (it->kind == UI_HOME_ITEM_FOLDER)
    {
        const ui_home_folder_t *f = ui_home_layout_find_folder_const(&home->layout, it->folder_id);
        return f && f->name[0] ? f->name : epd_get_str(home_folder_default);
    }
    return it->widget_id[0] ? it->widget_id : it->app_id;
}

static lv_obj_t *home_item_visual(home_state_t *home, unsigned idx, lv_obj_t *target)
{
    if (!home || !target || idx >= home->layout.item_count) return target;
    if (home->layout.items[idx].kind == UI_HOME_ITEM_WIDGET) return target;
    lv_obj_t *plate = lv_obj_get_child(target, 0);
    return plate ? plate : target;
}

static bool home_page_has_other_items(const home_state_t *home, unsigned page, int exclude_idx)
{
    for (unsigned i = 0; i < home->layout.item_count; ++i)
        if ((int)i != exclude_idx && home->layout.items[i].page == page) return true;
    return false;
}

static bool home_move_item_to_page(ui_home_layout_t *layout, unsigned src_idx,
                                   uint8_t page, uint8_t col, uint8_t row, int max_rows)
{
    if (ui_home_layout_move_item(layout, src_idx, page, col, row)) return true;
    if (!layout || src_idx >= layout->item_count) return false;
    const ui_home_item_t *src = &layout->items[src_idx];
    for (int r = 0; r + (int)src->span_y <= max_rows; ++r)
        for (int c = 0; c + (int)src->span_x <= (int)UI_HOME_COLS; ++c)
            if (ui_home_layout_move_item(layout, src_idx, page, (uint8_t)c, (uint8_t)r))
                return true;
    return false;
}

static void home_drag_update_edge_hint(home_state_t *home, int edge_dir)
{
    if (!home || !current || !current->screen) return;
    if (!edge_dir)
    {
        if (home->drag_edge_hint) lv_obj_add_flag(home->drag_edge_hint, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    int hw = epd_ui_px(44), hh = epd_ui_px(120);
    int hx = edge_dir < 0 ? epd_ui_px(6) : WIDTH - hw - epd_ui_px(6);
    int hy = home->grid_top_y + (home->grid_rows * (home->grid_cell_h + home->grid_gap) - hh) / 2;
    if (!home->drag_edge_hint)
    {
        home->drag_edge_hint = panel_create(current->screen, hx, hy, hw, hh);
        lv_obj_remove_flag(home->drag_edge_hint, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(home->drag_edge_hint, BLOOM_COLOR_PAPER, 0);
        lv_obj_set_style_bg_opa(home->drag_edge_hint, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(home->drag_edge_hint, 3, 0);
        lv_obj_set_style_border_color(home->drag_edge_hint, BLOOM_COLOR_INK, 0);
        lv_obj_set_style_radius(home->drag_edge_hint, LV_RADIUS_CIRCLE, 0);
        lv_obj_t *lbl = centered_label(home->drag_edge_hint, "", 0, 0, hw - epd_ui_px(4),
                                       epd_app_font_role(EPD_FONT_TITLE));
        lv_obj_set_style_text_color(lbl, BLOOM_COLOR_INK, 0);
        lv_obj_center(lbl);
    }
    lv_obj_set_pos(home->drag_edge_hint, hx, hy);
    lv_obj_t *lbl = lv_obj_get_child(home->drag_edge_hint, 0);
    if (lbl) text_update(lbl, edge_dir < 0 ? "<" : ">");
    lv_obj_remove_flag(home->drag_edge_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(home->drag_edge_hint);
    if (home->drag_ghost) lv_obj_move_foreground(home->drag_ghost);
}

static bool home_swipe_step(home_state_t *home, lv_event_code_t code, lv_indev_t *indev)
{
    if (!home || !indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) return false;
    if (home->edit_mode || home->drag_active || !current || !current->foreground || current->popup)
        return false;

    if (code == LV_EVENT_PRESSED)
    {
        lv_point_t pt;
        lv_indev_get_point(indev, &pt);
        home->touch_tracking = true;
        home->touch_swiped = false;
        home->touch_start_x = pt.x;
        home->touch_start_y = pt.y;
        return false;
    }
    if (code == LV_EVENT_PRESS_LOST)
    {
        home->touch_tracking = false;
        return home->touch_swiped;
    }
    if ((code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED) && home->touch_tracking)
    {
        lv_point_t pt;
        lv_indev_get_point(indev, &pt);
        int32_t dx = pt.x - home->touch_start_x;
        int32_t dy = pt.y - home->touch_start_y;
        int32_t adx = dx < 0 ? -dx : dx;
        int32_t ady = dy < 0 ? -dy : dy;

        /* Trigger horizontal page flip immediately once finger moves >= 44 px,
         * even when starting on top of an icon or widget at gentle human speed. */
        if (pending_page == NAV_IDLE && adx >= epd_ui_px(44) && adx > ady * 3 / 2)
        {
            home->touch_tracking = false;
            home->touch_swiped = true;
            lv_indev_wait_release(indev);
            if (dx < 0 && home->page + 1u < home->layout.page_count)
                pending_page = HOME_ACT_NEXT_PAGE;
            else if (dx > 0 && home->page > 0)
                pending_page = HOME_ACT_PREV_PAGE;
            if (pending_page != NAV_IDLE) epd_power_notify();
            return true;
        }
        if (pending_page == NAV_IDLE && dy >= epd_ui_px(72) && ady > adx * 3 / 2 &&
            home->touch_start_y >= epd_ui_px(48))
        {
            home->touch_tracking = false;
            home->touch_swiped = true;
            lv_indev_wait_release(indev);
            ui_control_center_open(home->touch_start_x < WIDTH / 2);
            return true;
        }
        if (code == LV_EVENT_RELEASED)
            home->touch_tracking = false;
    }
    return home->touch_swiped;
}

static void home_item_event(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home || !current->foreground || current->popup || storage_changing() || pending_page != NAV_IDLE)
        return;
    unsigned idx = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (idx >= home->layout.item_count) return;
    lv_event_code_t code = lv_event_get_code(event);
    lv_obj_t *target_obj = lv_event_get_current_target_obj(event);

    /* Normal-mode: track swipes immediately without firing premature pressed
     * border EPD scans on touch-down (SHORT_CLICKED handles crisp tap feedback). */
    if (!home->edit_mode && (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING ||
                             code == LV_EVENT_PRESS_LOST || code == LV_EVENT_RELEASED))
    {
        (void)home_swipe_step(home, code, lv_event_get_indev(event));
        return;
    }

    /* Edit-mode 42 Hz direct-drag preview + 350ms hover-to-merge folder + edge auto-page-flip */
    if (home->edit_mode && (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING ||
                            code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST))
    {
        lv_indev_t *indev = lv_event_get_indev(event);
        if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) return;
        lv_point_t pt;
        lv_indev_get_point(indev, &pt);

        if (code == LV_EVENT_PRESSED)
        {
            home_drag_cancel_ex(home, false);
            home->drag_idx = (int)idx;
            home->drag_start_x = pt.x;
            home->drag_start_y = pt.y;
            return;
        }
        if (home->drag_idx != (int)idx) return;

        if (code == LV_EVENT_PRESSING)
        {
            int32_t dx = pt.x - home->drag_start_x;
            int32_t dy = pt.y - home->drag_start_y;
            int32_t adx = dx < 0 ? -dx : dx;
            int32_t ady = dy < 0 ? -dy : dy;
            const ui_home_item_t *src = &home->layout.items[idx];

            if (!home->drag_active && (adx >= epd_ui_px(18) || ady >= epd_ui_px(18)))
            {
                home->drag_active = true;
                home->drag_anim_active = epd_app_animation_begin(current->screen);
                /* Detach pressed tile onto screen so cleaning grid_layer during edge
                 * page flips never deletes LVGL's active pointer target. Clear any
                 * widget child references (clock labels, book cover canvas) BEFORE
                 * lv_obj_clean() frees them so later updates/rebuilds never UAF. */
                home_detach_subtree_refs(home, target_obj);
                home->drag_tile = target_obj;
                lv_obj_set_parent(target_obj, current->screen);
                lv_obj_remove_event_cb(target_obj, home_press_bar_draw);
                lv_obj_remove_event_cb(target_obj, draw_chevron_right);
                lv_obj_clean(target_obj);
                lv_obj_set_pos(target_obj, 0, 0);
                lv_obj_set_size(target_obj, 1, 1);
                lv_obj_set_style_bg_opa(target_obj, LV_OPA_TRANSP, 0);
                lv_obj_set_style_bg_opa(target_obj, LV_OPA_TRANSP, LV_STATE_PRESSED);
                lv_obj_set_style_border_width(target_obj, 0, 0);

                int gw = LV_MIN(epd_ui_px(260), (int)src->span_x * home->grid_cell_w);
                int gh = epd_ui_px(92);
                home->drag_highlight = panel_create(home->grid_layer, 0, 0, home->grid_cell_w, home->grid_cell_h);
                lv_obj_remove_flag(home->drag_highlight, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_style_bg_color(home->drag_highlight, BLOOM_COLOR_PAPER, 0);
                lv_obj_set_style_bg_opa(home->drag_highlight, LV_OPA_COVER, 0);
                lv_obj_set_style_border_width(home->drag_highlight, 2, 0);
                lv_obj_set_style_border_color(home->drag_highlight, BLOOM_COLOR_INK_MUTED, 0);
                lv_obj_set_style_radius(home->drag_highlight, epd_ui_px(BLOOM_RADIUS_CARD), 0);
                lv_obj_add_flag(home->drag_highlight, LV_OBJ_FLAG_HIDDEN);

                home->drag_ghost = panel_create(current->screen, pt.x - gw / 2, pt.y - gh / 2, gw, gh);
                lv_obj_remove_flag(home->drag_ghost, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_style_bg_color(home->drag_ghost, BLOOM_COLOR_PAPER, 0);
                lv_obj_set_style_bg_opa(home->drag_ghost, LV_OPA_COVER, 0);
                lv_obj_set_style_border_width(home->drag_ghost, 3, 0);
                lv_obj_set_style_border_color(home->drag_ghost, BLOOM_COLOR_INK, 0);
                lv_obj_set_style_radius(home->drag_ghost, epd_ui_px(BLOOM_RADIUS_CARD), 0);
                lv_obj_t *gl = centered_label(home->drag_ghost, home_item_title(home, idx),
                                              epd_ui_px(12), 0, gw - epd_ui_px(24),
                                              epd_app_font_role(EPD_FONT_SMALL));
                lv_obj_set_style_text_color(gl, BLOOM_COLOR_INK, 0);
                lv_obj_center(gl);
            }

            if (home->drag_active && home->drag_ghost && home->grid_cell_w > 0 && home->grid_cell_h > 0)
            {
                int gw = lv_obj_get_width(home->drag_ghost);
                int gh = lv_obj_get_height(home->drag_ghost);
                int gx = LV_CLAMP(epd_ui_px(8), pt.x - gw / 2, WIDTH - gw - epd_ui_px(8));
                int gy = LV_CLAMP(epd_ui_px(48), pt.y - gh / 2, HEIGHT - gh - epd_ui_px(8));
                lv_obj_set_pos(home->drag_ghost, gx, gy);

                /* Edge auto-flip (Android launcher style): hold near left/right edge 500ms */
                int edge_w = epd_ui_px(64);
                bool can_prev = home->page > 0;
                bool can_next = (home->page + 1u < home->layout.page_count) ||
                                (home->page + 1u < UI_HOME_MAX_PAGES &&
                                 home_page_has_other_items(home, home->page, (int)idx));
                int edge_dir = (pt.x <= edge_w && can_prev) ? -1 :
                               (pt.x >= WIDTH - edge_w && can_next) ? 1 : 0;
                if (edge_dir != 0)
                {
                    home_drag_update_edge_hint(home, edge_dir);
                    if (home->drag_edge_dir != edge_dir)
                    {
                        home->drag_edge_dir = edge_dir;
                        home->drag_edge_since = lv_tick_get();
                        home->drag_edge_wait_ms = 500u;
                    }
                    else if (lv_tick_elaps(home->drag_edge_since) >= home->drag_edge_wait_ms)
                    {
                        home->page = (unsigned)((int)home->page + edge_dir);
                        saved_home_page = home->page;
                        home->drag_hover_idx = -1;
                        home->drag_merge_armed = false;
                        home->drag_edge_since = lv_tick_get();
                        home->drag_edge_wait_ms = 900u;
                        home_rebuild_grid_for_drag(home);
                        home_drag_update_edge_hint(home, edge_dir);
                    }
                }
                else
                {
                    home->drag_edge_dir = 0;
                    home_drag_update_edge_hint(home, 0);
                }

                int pitch_x = home->grid_cell_w + home->grid_gap;
                int pitch_y = home->grid_cell_h + home->grid_gap;
                int col = (pt.x - home->grid_x0) / pitch_x;
                int row = (pt.y - home->grid_top_y) / pitch_y;
                if (col < 0) col = 0;
                if (col >= (int)UI_HOME_COLS) col = (int)UI_HOME_COLS - 1;
                if (row < 0) row = 0;
                if (row >= home->grid_rows) row = home->grid_rows - 1;

                int hit = home_find_item_at_cell(home, home->page, col, row, (int)idx);
                bool can_merge = false;
                if (hit >= 0 && src->kind == UI_HOME_ITEM_APP)
                {
                    const ui_home_item_t *target = &home->layout.items[hit];
                    can_merge = (target->kind == UI_HOME_ITEM_APP || target->kind == UI_HOME_ITEM_FOLDER);
                }

                if (can_merge)
                {
                    if (home->drag_hover_idx != hit)
                    {
                        home->drag_hover_idx = hit;
                        home->drag_hover_since = lv_tick_get();
                        home->drag_merge_armed = false;
                    }
                    else if (!home->drag_merge_armed && lv_tick_elaps(home->drag_hover_since) >= 350u)
                    {
                        home->drag_merge_armed = true;
                    }
                    const ui_home_item_t *t = &home->layout.items[hit];
                    int hx = home->grid_x0 + (int)t->col * pitch_x;
                    int hy = (int)t->row * pitch_y;
                    int hw = (int)t->span_x * home->grid_cell_w + ((int)t->span_x - 1) * home->grid_gap;
                    int hh = (int)t->span_y * home->grid_cell_h + ((int)t->span_y - 1) * home->grid_gap;
                    if (home->drag_highlight && lv_obj_is_valid(home->drag_highlight))
                    {
                        lv_obj_set_pos(home->drag_highlight, hx, hy);
                        lv_obj_set_size(home->drag_highlight, hw, hh);
                        lv_obj_set_style_border_width(home->drag_highlight, home->drag_merge_armed ? 4 : 2, 0);
                        lv_obj_set_style_border_color(home->drag_highlight,
                            home->drag_merge_armed ? BLOOM_COLOR_INK : BLOOM_COLOR_INK_MUTED, 0);
                        lv_obj_remove_flag(home->drag_highlight, LV_OBJ_FLAG_HIDDEN);
                    }
                }
                else
                {
                    home->drag_hover_idx = -1;
                    home->drag_merge_armed = false;
                    int max_c = (int)UI_HOME_COLS - (int)src->span_x;
                    int max_r = home->grid_rows - (int)src->span_y;
                    if (col > max_c) col = max_c;
                    if (row > max_r) row = max_r;
                    int hx = home->grid_x0 + col * pitch_x;
                    int hy = row * pitch_y;
                    int hw = (int)src->span_x * home->grid_cell_w + ((int)src->span_x - 1) * home->grid_gap;
                    int hh = (int)src->span_y * home->grid_cell_h + ((int)src->span_y - 1) * home->grid_gap;
                    if (home->drag_highlight && lv_obj_is_valid(home->drag_highlight))
                    {
                        lv_obj_set_pos(home->drag_highlight, hx, hy);
                        lv_obj_set_size(home->drag_highlight, hw, hh);
                        lv_obj_set_style_border_width(home->drag_highlight, 2, 0);
                        lv_obj_set_style_border_color(home->drag_highlight, BLOOM_COLOR_INK_MUTED, 0);
                        lv_obj_remove_flag(home->drag_highlight, LV_OBJ_FLAG_HIDDEN);
                    }
                }
                home->drag_target_col = col;
                home->drag_target_row = row;
            }
            return;
        }

        /* LV_EVENT_RELEASED / LV_EVENT_PRESS_LOST */
        if (home->drag_active)
        {
            int src_idx = home->drag_idx;
            int hover_idx = home->drag_hover_idx;
            bool merge = home->drag_merge_armed;
            int tcol = home->drag_target_col;
            int trow = home->drag_target_row;
            home_drag_cancel_ex(home, true);
            home->drag_suppress_tick = lv_tick_get();

            bool applied = false;
            if (code == LV_EVENT_RELEASED && src_idx >= 0 && src_idx < (int)home->layout.item_count)
            {
                if (merge && hover_idx >= 0 && hover_idx < (int)home->layout.item_count)
                {
                    if (ui_home_layout_merge_to_folder(&home->layout, (unsigned)hover_idx,
                                                       (unsigned)src_idx, epd_get_str(home_folder_default)))
                    {
                        home->moving_idx = -1;
                        home_save_layout(home);
                        applied = true;
                    }
                }
                else if (tcol >= 0 && trow >= 0)
                {
                    const ui_home_item_t *src = &home->layout.items[src_idx];
                    if ((int)home->page != (int)src->page || tcol != (int)src->col || trow != (int)src->row)
                    {
                        if (home_move_item_to_page(&home->layout, (unsigned)src_idx,
                                                   (uint8_t)home->page, (uint8_t)tcol, (uint8_t)trow,
                                                   home->grid_rows))
                        {
                            home->moving_idx = -1;
                            home_save_layout(home);
                            applied = true;
                        }
                        else
                        {
                            epd_app_toast(epd_get_str(home_widget_no_space), 1400);
                        }
                    }
                }
            }
            (void)applied;
            if (home->layout.page_count && home->page >= home->layout.page_count)
                home->page = home->layout.page_count - 1u;
            saved_home_page = home->page;
            home_rebuild(home);
            return;
        }
        home->drag_idx = -1;
        return;
    }

    if (home->drag_active || home->touch_swiped ||
        (home->drag_suppress_tick && lv_tick_elaps(home->drag_suppress_tick) < 250u))
        return;

    if (code == LV_EVENT_SHORT_CLICKED)
    {
        int act = HOME_ACT_OPEN_ITEM_BASE - (int)idx;
        if (!home->edit_mode && home->moving_idx < 0 && !home->deferred_act)
        {
            home_press_begin(home, home_item_visual(home, idx, target_obj), false);
            home->deferred_act = act;
            home->deferred_sub = epd_refresh_submission();
            home->deferred_tick = lv_tick_get();
        }
        else
        {
            home_press_clear(home, true);
            pending_page = act;
        }
    }
    else if (code == LV_EVENT_LONG_PRESSED)
    {
        home->touch_tracking = false;
        home_press_clear(home, true);
        pending_page = HOME_ACT_MENU_ITEM_BASE - (int)idx;
        lv_indev_t *indev = lv_event_get_indev(event);
        if (indev) lv_indev_wait_release(indev);
    }
}

static void home_dock_event(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home || !current->foreground || current->popup || storage_changing() || pending_page != NAV_IDLE)
        return;
    unsigned slot = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    lv_event_code_t code = lv_event_get_code(event);
    lv_obj_t *obj = lv_event_get_current_target_obj(event);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_RELEASED)
    {
        if (code == LV_EVENT_PRESS_LOST) home_press_clear(home, true);
        return;
    }
    if (code == LV_EVENT_SHORT_CLICKED)
    {
        int act = HOME_ACT_OPEN_DOCK_BASE - (int)slot;
        if (!home->deferred_act)
        {
            home_press_begin(home, obj, true);
            home->deferred_act = act;
            home->deferred_sub = epd_refresh_submission();
            home->deferred_tick = lv_tick_get();
        }
        else
        {
            home_press_clear(home, true);
            pending_page = act;
        }
    }
    else if (code == LV_EVENT_LONG_PRESSED)
    {
        home_press_clear(home, true);
        pending_page = HOME_ACT_MENU_DOCK_BASE - (int)slot;
        lv_indev_t *indev = lv_event_get_indev(event);
        if (indev) lv_indev_wait_release(indev);
    }
}

static void home_direct_app_click(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home || !current->foreground || current->popup || storage_changing() ||
        pending_page != NAV_IDLE || home->touch_swiped)
        return;
    if (home->edit_mode) return; /* Let folder tile handle edit taps */
    const char *app_id = lv_event_get_user_data(event);
    if (app_id && app_id[0])
    {
        lv_event_stop_bubbling(event);
        home_launch_app(app_id);
    }
}

static void home_media_btn_click(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (home && home->touch_swiped) return;
    epd_media_command_t cmd = (epd_media_command_t)(uintptr_t)lv_event_get_user_data(event);
    epd_media_t m = {0};
    uint32_t rev = 0;
    if (epd_media_read(&m, &rev) && m.app_id[0])
    {
        if (cmd == EPD_MEDIA_PLAY && m.playing) cmd = EPD_MEDIA_PAUSE;
        epd_media_send(m.app_id, cmd);
    }
    else
    {
        home_launch_app("music");
    }
}

static void home_simple_action(lv_event_t *event)
{
    if (!current || !current->foreground || storage_changing() || pending_page != NAV_IDLE) return;
    pending_page = (int)(intptr_t)lv_event_get_user_data(event);
}

static void home_screen_touch(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home || !current->foreground || current->popup) return;
    lv_event_code_t code = lv_event_get_code(event);
    lv_indev_t *indev = lv_event_get_indev(event);
    if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) return;

    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING ||
        code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST)
    {
        (void)home_swipe_step(home, code, indev);
    }
    else if (code == LV_EVENT_LONG_PRESSED)
    {
        home->touch_tracking = false;
        if (!home->edit_mode && !home->touch_swiped &&
            lv_event_get_target_obj(event) == current->screen && pending_page == NAV_IDLE)
        {
            pending_page = HOME_ACT_EDIT_ENTER;
            lv_indev_wait_release(indev);
        }
    }
}

static void home_gesture(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home || !current->foreground || current->popup || home->drag_active ||
        home->touch_swiped || lv_event_get_current_target_obj(event) != current->screen) return;
    lv_indev_t *indev = lv_event_get_indev(event);
    if (!indev || pending_page != NAV_IDLE) return;
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_LEFT && home->page + 1u < home->layout.page_count)
    {
        home->touch_tracking = false;
        home->touch_swiped = true;
        lv_indev_wait_release(indev);
        pending_page = HOME_ACT_NEXT_PAGE;
        epd_power_notify();
    }
    else if (dir == LV_DIR_RIGHT && home->page > 0)
    {
        home->touch_tracking = false;
        home->touch_swiped = true;
        lv_indev_wait_release(indev);
        pending_page = HOME_ACT_PREV_PAGE;
        epd_power_notify();
    }
    else if (dir == LV_DIR_BOTTOM && !home->edit_mode)
    {
        lv_point_t pt;
        lv_indev_get_point(indev, &pt);
        home->touch_tracking = false;
        home->touch_swiped = true;
        lv_indev_wait_release(indev);
        ui_control_center_open(pt.x < WIDTH / 2);
    }
}

static void home_popup_outside(lv_event_t *event)
{
    if (current && current->foreground && current->popup &&
        lv_event_get_target_obj(event) == current->popup && pending_page == NAV_IDLE)
        pending_page = POPUP_CLOSE;
}

static void home_popup_cleanup(lv_event_t *event)
{
    home_state_t *home = lv_event_get_user_data(event);
    if (!home) return;
    home->menu_serial = 0;
    home->rename_input = NULL;
    home->rename_kb = NULL;
}

/* ==================== Grid Item Renderers ==================== */

static lv_obj_t *home_create_box(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *obj = panel_create(parent, x, y, w, h);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    return obj;
}

static lv_obj_t *home_bind_app_icon(home_state_t *home, lv_obj_t *parent,
                                    const epd_app_entry_t *entry, int side)
{
    (void)home;
    lv_obj_t *img = icon_create(parent, &ui_icon_album, 0, 0);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(img, LV_OBJ_FLAG_GESTURE_BUBBLE);
    if (entry) app_icon_bind(img, entry, side, NULL);
    else { lv_obj_set_size(img, side, side); lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CONTAIN); }
    return img;
}

static void home_style_border(lv_obj_t *obj, bool selected)
{
    lv_obj_set_style_border_width(obj, selected ? 3 : 2, 0);
    lv_obj_set_style_border_color(obj, selected ? BLOOM_COLOR_INK : BLOOM_COLOR_INK_PRESS, 0);
}

/* Paper-white card without any LV_STATE_PRESSED style selector: prevents LVGL's
 * lv_obj_style_state_compare() from invalidating clickable Home widget/folder
 * targets on touch-down and firing a bogus 367 ms GL_FAST before swipes. */
static void home_style_card_flat(lv_obj_t *obj, int32_t radius_dp)
{
    lv_obj_set_style_bg_color(obj, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(obj, BLOOM_COLOR_BORDER_CRISP, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_radius(obj, radius_dp == BLOOM_RADIUS_PILL ? LV_RADIUS_CIRCLE : epd_ui_px(radius_dp), 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
}

static void home_render_app_tile(home_state_t *home, lv_obj_t *parent, unsigned item_idx,
                                 int x, int y, int cell_w, int cell_h)
{
    const ui_home_item_t *it = &home->layout.items[item_idx];
    const epd_app_entry_t *entry = home_find(it->app_id);
    if (!entry) return; /* TF-card app unmounted: keep layout intact, hide tile */

    const lv_font_t *name_f = epd_app_font_role(EPD_FONT_SMALL);
    int squircle = LV_MIN(epd_ui_px(110), LV_MIN(cell_w - epd_ui_px(16), cell_h - name_f->line_height - epd_ui_px(16)));
    int icon_s = squircle * 68 / 100;

    lv_obj_t *tile = home_create_box(parent, x, y, cell_w, cell_h);
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_PRESSED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_PRESSING, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_RELEASED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_PRESS_LOST, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)item_idx);

    lv_obj_t *plate = home_create_box(tile, (cell_w - squircle) / 2, epd_ui_px(4), squircle, squircle);
    bloom_style_card(plate, BLOOM_RADIUS_CARD);
    home_style_border(plate, home->moving_idx == (int)item_idx);
    lv_obj_remove_flag(plate, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(plate, home_press_bar_draw, LV_EVENT_DRAW_MAIN_END, NULL);

    lv_obj_t *img = home_bind_app_icon(home, plate, entry, icon_s);
    lv_obj_center(img);

    lv_obj_t *lbl = centered_label(tile, entry->name, epd_ui_px(2),
                                   epd_ui_px(4) + squircle + epd_ui_px(8),
                                   cell_w - epd_ui_px(4), name_f);
    lv_obj_set_style_text_color(lbl, BLOOM_COLOR_INK, 0);
    lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(lbl, LV_OBJ_FLAG_GESTURE_BUBBLE);
}

static void home_render_folder_tile(home_state_t *home, lv_obj_t *parent, unsigned item_idx,
                                    int x, int y, int w, int h, int cell_w, int cell_h)
{
    const ui_home_item_t *it = &home->layout.items[item_idx];
    const ui_home_folder_t *f = ui_home_layout_find_folder_const(&home->layout, it->folder_id);
    if (!f) return;

    /* Collect currently mounted member apps (TF-safe) */
    const epd_app_entry_t *members[UI_HOME_FOLDER_MAX_APPS];
    unsigned mcount = 0;
    for (unsigned i = 0; i < f->count && mcount < UI_HOME_FOLDER_MAX_APPS; ++i)
    {
        const epd_app_entry_t *e = home_find(f->apps[i]);
        if (e) members[mcount++] = e;
    }

    const lv_font_t *name_f = epd_app_font_role(EPD_FONT_SMALL);
    bool is_large = (it->span_x == 2u && it->span_y == 2u);

    lv_obj_t *tile = home_create_box(parent, x, y, w, h);
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_PRESSED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_PRESSING, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_RELEASED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_PRESS_LOST, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(tile, home_item_event, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)item_idx);

    if (!is_large)
    {
        /* HyperOS Form 1: 1x1 Classic Mini Folder (110x110 R=24 with 2x2 bare 40x40 EZIP icons) */
        int sq = LV_MIN(epd_ui_px(110), LV_MIN(cell_w - epd_ui_px(16), cell_h - name_f->line_height - epd_ui_px(16)));
        lv_obj_t *plate = home_create_box(tile, (w - sq) / 2, epd_ui_px(4), sq, sq);
        bloom_style_card(plate, BLOOM_RADIUS_CARD);
        home_style_border(plate, home->moving_idx == (int)item_idx);
        lv_obj_remove_flag(plate, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(plate, home_press_bar_draw, LV_EVENT_DRAW_MAIN_END, NULL);

        int pad = sq * 11 / 100;
        int gap = sq * 7 / 100;
        int mini = (sq - 2 * pad - gap) / 2;
        for (unsigned i = 0; i < 4u && i < mcount; ++i)
        {
            lv_obj_t *img = home_bind_app_icon(home, plate, members[i], mini);
            lv_obj_set_pos(img, pad + (int)(i % 2) * (mini + gap),
                           pad + (int)(i / 2) * (mini + gap));
        }

        lv_obj_t *lbl = centered_label(tile, f->name, epd_ui_px(2),
                                       epd_ui_px(4) + sq + epd_ui_px(8),
                                       w - epd_ui_px(4), name_f);
        lv_obj_set_style_text_color(lbl, BLOOM_COLOR_INK, 0);
        lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(lbl, LV_OBJ_FLAG_GESTURE_BUBBLE);
    }
    else
    {
        /* HyperOS Form 2: 2x2 Direct-Launch Large Folder (320x310 R=28, 3x3 84x84 slots!)
         * <=9 apps: all direct-launch; >9 apps: slots 0..7 direct-launch + slot 8 auto 2x2 mini-cluster! */
        int sq_h = LV_MIN(epd_ui_px(306), h - name_f->line_height - epd_ui_px(16));
        lv_obj_t *plate = home_create_box(tile, 0, epd_ui_px(4), w, sq_h);
        bloom_style_card(plate, BLOOM_RADIUS_SHEET);
        home_style_border(plate, home->moving_idx == (int)item_idx);
        lv_obj_remove_flag(plate, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(plate, home_press_bar_draw, LV_EVENT_DRAW_MAIN_END, NULL);

        int pad_x = epd_ui_px(14), pad_y = epd_ui_px(12);
        int gap_x = epd_ui_px(14), gap_y = epd_ui_px(12);
        int slot_w = (w - 2 * pad_x - 2 * gap_x) / 3;
        int slot_h = (sq_h - 2 * pad_y - 2 * gap_y) / 3;
        int slot_s = LV_MIN(slot_w, slot_h);
        int ox = (w - (3 * slot_s + 2 * gap_x)) / 2;
        int oy = (sq_h - (3 * slot_s + 2 * gap_y)) / 2;
        bool overflow = mcount > 9u;
        unsigned direct_count = overflow ? 8u : mcount;

        bool folder_direct = !home->edit_mode && home->moving_idx < 0;
        for (unsigned i = 0; i < direct_count; ++i)
        {
            int sx = ox + (int)(i % 3) * (slot_s + gap_x);
            int sy = oy + (int)(i / 3) * (slot_s + gap_y);
            lv_obj_t *btn = home_create_box(plate, sx, sy, slot_s, slot_s);
            lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
            lv_obj_set_style_radius(btn, epd_ui_px(BLOOM_RADIUS_CTRL), 0);
            if (folder_direct)
            {
                lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(btn, home_screen_touch, LV_EVENT_PRESSED, NULL);
                lv_obj_add_event_cb(btn, home_screen_touch, LV_EVENT_PRESSING, NULL);
                lv_obj_add_event_cb(btn, home_screen_touch, LV_EVENT_RELEASED, NULL);
                lv_obj_add_event_cb(btn, home_screen_touch, LV_EVENT_PRESS_LOST, NULL);
                lv_obj_add_event_cb(btn, home_direct_app_click, LV_EVENT_SHORT_CLICKED, (void *)members[i]->id);
                lv_obj_add_event_cb(btn, home_item_event, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)item_idx);
            }
            else
            {
                lv_obj_remove_flag(btn, LV_OBJ_FLAG_CLICKABLE);
            }

            lv_obj_t *img = home_bind_app_icon(home, btn, members[i], slot_s * 80 / 100);
            lv_obj_center(img);
        }

        if (overflow)
        {
            /* 9th slot: automatic 2x2 mini-cluster badge -> tap expands full folder sheet */
            int sx = ox + 2 * (slot_s + gap_x);
            int sy = oy + 2 * (slot_s + gap_y);
            lv_obj_t *cluster = home_create_box(plate, sx, sy, slot_s, slot_s);
            home_style_card_flat(cluster, BLOOM_RADIUS_CTRL);
            lv_obj_set_style_border_color(cluster, BLOOM_COLOR_BORDER_CRISP, 0);
            if (folder_direct)
            {
                lv_obj_add_flag(cluster, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(cluster, home_screen_touch, LV_EVENT_PRESSED, NULL);
                lv_obj_add_event_cb(cluster, home_screen_touch, LV_EVENT_PRESSING, NULL);
                lv_obj_add_event_cb(cluster, home_screen_touch, LV_EVENT_RELEASED, NULL);
                lv_obj_add_event_cb(cluster, home_screen_touch, LV_EVENT_PRESS_LOST, NULL);
                lv_obj_add_event_cb(cluster, home_item_event, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)item_idx);
                lv_obj_add_event_cb(cluster, home_item_event, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)item_idx);
            }
            else
            {
                lv_obj_remove_flag(cluster, LV_OBJ_FLAG_CLICKABLE);
            }

            int mpad = epd_ui_px(6), mgap = epd_ui_px(4);
            int mini = (slot_s - 2 * mpad - mgap) / 2;
            for (unsigned j = 0; j < 4u && (8u + j) < mcount; ++j)
            {
                lv_obj_t *img = home_bind_app_icon(home, cluster, members[8u + j], mini);
                lv_obj_set_pos(img, mpad + (int)(j % 2) * (mini + mgap),
                               mpad + (int)(j / 2) * (mini + mgap));
            }
        }

        lv_obj_t *lbl = centered_label(tile, f->name, epd_ui_px(4),
                                       epd_ui_px(4) + sq_h + epd_ui_px(8),
                                       w - epd_ui_px(8), name_f);
        lv_obj_set_style_text_color(lbl, BLOOM_COLOR_INK, 0);
        lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(lbl, LV_OBJ_FLAG_GESTURE_BUBBLE);
    }
}

static void home_render_widget_tile(home_state_t *home, lv_obj_t *parent, unsigned item_idx,
                                    int x, int y, int w, int h)
{
    const ui_home_item_t *it = &home->layout.items[item_idx];
    const lv_font_t *head_f = epd_app_font_role(EPD_FONT_HEADLINE);
    const lv_font_t *title_f = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *body_f = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *small_f = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *cap_f = epd_app_font_role(EPD_FONT_CAPTION);

    int card_h = LV_MAX(epd_ui_px(120), h - epd_ui_px(12));
    lv_obj_t *card = home_create_box(parent, x, y + epd_ui_px(4), w, card_h);
    home_style_card_flat(card, it->span_x >= 4u || it->span_y >= 2u ? BLOOM_RADIUS_SHEET : BLOOM_RADIUS_CARD);
    home_style_border(card, home->moving_idx == (int)item_idx);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, home_item_event, LV_EVENT_PRESSED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(card, home_item_event, LV_EVENT_PRESSING, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(card, home_item_event, LV_EVENT_RELEASED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(card, home_item_event, LV_EVENT_PRESS_LOST, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(card, home_item_event, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(card, home_item_event, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)item_idx);
    lv_obj_add_event_cb(card, home_press_bar_draw, LV_EVENT_DRAW_MAIN_END, NULL);

    int pad = epd_ui_px(20);

    /* Built-in System Clock & Date Widget (zero .so, live time) */
    if (!strcmp(it->app_id, "system") && !strcmp(it->widget_id, "clock"))
    {
        lv_obj_t *bat = home_create_box(card, w - pad - epd_ui_px(64), epd_ui_px(16), epd_ui_px(64), epd_ui_px(32));
        bloom_style_card_white(bat, BLOOM_RADIUS_PILL);
        lv_obj_set_style_border_width(bat, 2, 0);
        lv_obj_set_style_border_color(bat, BLOOM_COLOR_INK_SUB, 0);
        lv_obj_remove_flag(bat, LV_OBJ_FLAG_CLICKABLE);
        home->clock_bat_lbl = centered_label(bat, "", 0, 0, epd_ui_px(60), cap_f);
        lv_obj_set_style_text_color(home->clock_bat_lbl, BLOOM_COLOR_INK_SUB, 0);
        lv_obj_center(home->clock_bat_lbl);

        const lv_font_t *tf = (w >= epd_ui_px(300)) ? head_f : title_f;
        home->clock_time_lbl = label_create(card, "", pad, epd_ui_px(24), w - 2 * pad - epd_ui_px(68), tf);
        lv_obj_set_style_text_color(home->clock_time_lbl, BLOOM_COLOR_INK, 0);
        lv_obj_remove_flag(home->clock_time_lbl, LV_OBJ_FLAG_CLICKABLE);

        home->clock_date_lbl = label_create(card, "", pad, card_h - epd_ui_px(16) - small_f->line_height, w - 2 * pad, small_f);
        lv_obj_set_style_text_color(home->clock_date_lbl, BLOOM_COLOR_INK_PRESS, 0);
        lv_obj_remove_flag(home->clock_date_lbl, LV_OBJ_FLAG_CLICKABLE);

        home_update_clock_widget(home);
        return;
    }

    /* Check if owning app is installed (TF-safe graceful placeholder) */
    const epd_app_entry_t *entry = home_find(it->app_id);
    epd_widget_snapshot_t *psnap = &home->scratch_snap;
    bool has_snap = epd_widget_read(it->app_id, it->widget_id, psnap);
    #define snap (*psnap)

    /* Determine default template if no snapshot yet */
    uint8_t tpl = has_snap ? snap.tpl : EPD_WIDGET_TPL_METRIC;
    if (!has_snap)
    {
        if (!strcmp(it->app_id, "books")) tpl = EPD_WIDGET_TPL_PROGRESS;
        else if (!strcmp(it->app_id, "music")) tpl = EPD_WIDGET_TPL_MEDIA;
        else if (!strcmp(it->app_id, "calendr") || !strcmp(it->app_id, "notes")) tpl = EPD_WIDGET_TPL_LIST;
    }

    /* Special-case Media Widget: reads live epd_media_read() directly */
    if (tpl == EPD_WIDGET_TPL_MEDIA)
    {
        epd_media_t m = {0};
        uint32_t mrev = 0;
        bool has_m = epd_media_read(&m, &mrev) && m.app_id[0];
        int badge_s = epd_ui_px(64);
        lv_obj_t *badge = home_create_box(card, pad, (card_h - badge_s) / 2, badge_s, badge_s);
        bloom_style_card_white(badge, BLOOM_RADIUS_PILL);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *mi = icon_create(badge, &ui_icon_music, 0, 0);
        lv_obj_set_size(mi, epd_ui_px(36), epd_ui_px(36));
        lv_image_set_inner_align(mi, LV_IMAGE_ALIGN_CONTAIN);
        lv_obj_center(mi);

        int btn_s = epd_ui_touch(56);
        int btn_gap = epd_ui_px(6);
        int right_w = 3 * btn_s + 2 * btn_gap;
        int bx = w - pad - right_w;
        const lv_image_dsc_t *micons[3] = {
            &ui_icon_previous,
            (has_m && m.playing) ? &ui_icon_pause : &ui_icon_play,
            &ui_icon_next
        };
        const epd_media_command_t mcmds[3] = {EPD_MEDIA_PREVIOUS, EPD_MEDIA_PLAY, EPD_MEDIA_NEXT};
        bool media_direct = !home->edit_mode && home->moving_idx < 0;
        for (unsigned b = 0; b < 3; ++b)
        {
            lv_obj_t *bt = home_create_box(card, bx + (int)b * (btn_s + btn_gap), (card_h - btn_s) / 2, btn_s, btn_s);
            lv_obj_set_style_bg_opa(bt, LV_OPA_TRANSP, 0);
            lv_obj_set_style_radius(bt, epd_ui_px(BLOOM_RADIUS_CTRL), 0);
            if (media_direct)
            {
                lv_obj_add_flag(bt, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(bt, home_screen_touch, LV_EVENT_PRESSED, NULL);
                lv_obj_add_event_cb(bt, home_screen_touch, LV_EVENT_PRESSING, NULL);
                lv_obj_add_event_cb(bt, home_screen_touch, LV_EVENT_RELEASED, NULL);
                lv_obj_add_event_cb(bt, home_screen_touch, LV_EVENT_PRESS_LOST, NULL);
                lv_obj_add_event_cb(bt, home_media_btn_click, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)mcmds[b]);
            }
            else
            {
                lv_obj_remove_flag(bt, LV_OBJ_FLAG_CLICKABLE);
            }
            lv_obj_t *ic = icon_create(bt, micons[b], 0, 0);
            lv_obj_set_size(ic, epd_ui_px(36), epd_ui_px(36));
            lv_image_set_inner_align(ic, LV_IMAGE_ALIGN_CONTAIN);
            lv_obj_center(ic);
            if (b == 1) home->media_play_icon = ic;
        }

        int tx = pad + badge_s + epd_ui_px(16);
        int tw = LV_MAX(epd_ui_px(80), bx - tx - epd_ui_px(10));
        const char *mtitle = has_m && m.title[0] ? m.title :
                             (has_snap && snap.title[0] ? snap.title : epd_get_str(home_widget_music));
        const char *martist = has_m && m.artist[0] ? m.artist :
                              (has_snap && snap.secondary[0] ? snap.secondary : epd_get_str(home_widget_tap_open));
        int ty = (card_h - (body_f->line_height + epd_ui_px(8) + cap_f->line_height)) / 2;
        lv_obj_t *t1 = label_create(card, mtitle, tx, ty, tw, body_f);
        lv_obj_set_style_text_color(t1, BLOOM_COLOR_INK, 0);
        lv_obj_remove_flag(t1, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *t2 = label_create(card, martist, tx, ty + body_f->line_height + epd_ui_px(8), tw, cap_f);
        lv_obj_set_style_text_color(t2, BLOOM_COLOR_INK_SUB, 0);
        lv_obj_remove_flag(t2, LV_OBJ_FLAG_CLICKABLE);
        home->media_title_lbl = t1;
        home->media_artist_lbl = t2;
        return;
    }

    /* Progress Template (Books Now-Reading Hero 4x1 / 4x2) */
    if (tpl == EPD_WIDGET_TPL_PROGRESS)
    {
        int thumb_h = LV_MIN(card_h - 2 * epd_ui_px(18), epd_ui_px(118));
        int thumb_w = thumb_h * 72 / 100;
        lv_obj_t *cover_box = home_create_box(card, pad, (card_h - thumb_h) / 2, thumb_w, thumb_h);
        lv_obj_set_style_bg_opa(cover_box, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(cover_box, LV_OBJ_FLAG_CLICKABLE);

        bool drew_canvas = false;
        if (has_snap && (snap.flags & EPD_WIDGET_FLAG_HAS_THUMB) &&
            home->tracked_canvas_count < HOME_MAX_TRACKED_CANVAS)
        {
            uint8_t *px = NULL;
            uint16_t cw = 0, ch = 0;
            if (epd_widget_read_canvas(it->app_id, it->widget_id, &px, &cw, &ch))
            {
                uint32_t stride = lv_draw_buf_width_to_stride(cw, LV_COLOR_FORMAT_L8);
                if (stride < cw) stride = cw;
                size_t data_size = (size_t)stride * (size_t)ch;
                size_t align = 32u;
#if defined(LV_DRAW_BUF_ALIGN) && (LV_DRAW_BUF_ALIGN > 32)
                align = (size_t)LV_DRAW_BUF_ALIGN;
#endif
                uint8_t *raw = epd_app_alloc(data_size + align - 1u, EPD_APP_PSRAM);
                if (raw)
                {
                    uint8_t *aligned = (uint8_t *)(((uintptr_t)raw + align - 1u) & ~(uintptr_t)(align - 1u));
                    if (stride == cw)
                        memcpy(aligned, px, data_size);
                    else
                    {
                        for (uint16_t row = 0; row < ch; ++row)
                        {
                            memcpy(aligned + (size_t)row * stride, px + (size_t)row * cw, cw);
                            memset(aligned + (size_t)row * stride + cw, 0, stride - cw);
                        }
                    }
#ifdef PSRAM_CACHE_WB
                    mpu_dcache_clean(aligned, data_size);
#endif
                    epd_app_free(px);
                    home_canvas_slot_t *cs = &home->tracked_canvases[home->tracked_canvas_count++];
                    memset(cs, 0, sizeof(*cs));
                    cs->pixels = raw;
                    cs->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
                    cs->dsc.header.cf = LV_COLOR_FORMAT_L8;
                    cs->dsc.header.w = cw;
                    cs->dsc.header.h = ch;
                    cs->dsc.header.stride = stride;
                    cs->dsc.data_size = (uint32_t)data_size;
                    cs->dsc.data = aligned;
                    cs->img = lv_image_create(cover_box);
                    epd_obj_init(cs->img);
                    lv_obj_set_size(cs->img, thumb_w, thumb_h);
                    lv_image_set_src(cs->img, &cs->dsc);
                    lv_image_set_inner_align(cs->img, LV_IMAGE_ALIGN_COVER);
                    lv_obj_set_style_radius(cs->img, epd_ui_px(8), 0);
                    lv_obj_set_style_clip_corner(cs->img, true, 0);
                    lv_obj_set_style_border_width(cs->img, 1, 0);
                    lv_obj_set_style_border_color(cs->img, BLOOM_COLOR_BORDER_CRISP, 0);
                    lv_obj_remove_flag(cs->img, LV_OBJ_FLAG_CLICKABLE);
                    drew_canvas = true;
                }
                else
                {
                    epd_app_free(px);
                }
            }
        }
        if (!drew_canvas)
            lv_obj_add_event_cb(cover_box, draw_book_emblem, LV_EVENT_DRAW_MAIN, NULL);

        int pct_w = has_snap ? epd_ui_px(84) : epd_ui_px(32);
        int tx = pad + thumb_w + epd_ui_px(20);
        int tw = LV_MAX(epd_ui_px(100), w - tx - pad - pct_w - epd_ui_px(12));

        const char *eyebrow = (has_snap && snap.badge[0]) ? snap.badge : epd_get_str(home_widget_books);
        const char *btitle = (has_snap && snap.title[0]) ? snap.title :
                             (!entry ? epd_get_str(home_widget_card_unmounted) : epd_get_str(home_widget_books_empty));
        const char *bsub = (has_snap && snap.secondary[0]) ? snap.secondary : "";

        lv_obj_t *eye = label_create(card, eyebrow, tx, epd_ui_px(18), tw, cap_f);
        lv_obj_set_style_text_color(eye, BLOOM_COLOR_INK_PRESS, 0);
        lv_obj_remove_flag(eye, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *ttl = label_create(card, btitle, tx, epd_ui_px(18) + cap_f->line_height + epd_ui_px(6), tw, body_f);
        lv_obj_set_style_text_color(ttl, entry ? BLOOM_COLOR_INK : BLOOM_COLOR_INK_MUTED, 0);
        lv_obj_remove_flag(ttl, LV_OBJ_FLAG_CLICKABLE);

        if (bsub[0] && it->span_y >= 2u)
        {
            lv_obj_t *sub = label_create(card, bsub, tx,
                                         epd_ui_px(24) + cap_f->line_height + body_f->line_height + epd_ui_px(12),
                                         tw, small_f);
            lv_obj_set_style_text_color(sub, BLOOM_COLOR_INK_SUB, 0);
            lv_obj_remove_flag(sub, LV_OBJ_FLAG_CLICKABLE);
        }

        /* Crisp rounded progress bar at bottom */
        int bar_h = epd_ui_px(8);
        int bar_y = card_h - epd_ui_px(24) - bar_h;
        lv_obj_t *bar = home_create_box(card, tx, bar_y, tw, bar_h);
        lv_obj_set_style_bg_color(bar, BLOOM_COLOR_PAPER, 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(bar, 2, 0);
        lv_obj_set_style_border_color(bar, BLOOM_COLOR_INK_SUB, 0);
        lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        if (has_snap && snap.progress > 0)
        {
            int fw = LV_MAX(bar_h, tw * (int)snap.progress / 100);
            lv_obj_t *fill = home_create_box(bar, 0, 0, fw, bar_h);
            lv_obj_set_style_bg_color(fill, BLOOM_COLOR_INK, 0);
            lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(fill, LV_RADIUS_CIRCLE, 0);
            lv_obj_remove_flag(fill, LV_OBJ_FLAG_CLICKABLE);
        }

        if (has_snap)
        {
            char ptxt[12];
            snprintf(ptxt, sizeof(ptxt), "%u%%", (unsigned)snap.progress);
            int ph = epd_ui_px(44);
            lv_obj_t *pill = home_create_box(card, w - pad - pct_w, (card_h - ph) / 2, pct_w, ph);
            bloom_style_button_primary(pill, BLOOM_RADIUS_PILL);
            lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *pl = centered_label(pill, ptxt, 0, 0, pct_w - epd_ui_px(8), small_f);
            lv_obj_set_style_text_color(pl, BLOOM_COLOR_PAPER, 0);
            lv_obj_center(pl);
        }
        else
        {
            lv_obj_add_event_cb(card, draw_chevron_right, LV_EVENT_DRAW_MAIN_END, NULL);
        }
        return;
    }

    /* List Template (Calendar / Notes 2x2 / 4x2 / 2x1) */
    if (tpl == EPD_WIDGET_TPL_LIST)
    {
        const char *hdr = (has_snap && snap.title[0]) ? snap.title :
                          (entry ? entry->name : it->app_id);
        lv_obj_t *hl = label_create(card, hdr, pad, epd_ui_px(16), w - 2 * pad - epd_ui_px(64), small_f);
        lv_obj_set_style_text_color(hl, BLOOM_COLOR_INK, 0);
        lv_obj_remove_flag(hl, LV_OBJ_FLAG_CLICKABLE);

        if (has_snap && snap.badge[0])
        {
            lv_obj_t *bl = label_create(card, snap.badge, w - pad - epd_ui_px(76), epd_ui_px(18), epd_ui_px(76), cap_f);
            lv_obj_set_style_text_align(bl, LV_TEXT_ALIGN_RIGHT, 0);
            lv_obj_set_style_text_color(bl, BLOOM_COLOR_INK_SUB, 0);
            lv_obj_remove_flag(bl, LV_OBJ_FLAG_CLICKABLE);
        }

        int ry = epd_ui_px(16) + small_f->line_height + epd_ui_px(12);
        unsigned max_rows = (it->span_y >= 2u) ? EPD_WIDGET_ITEM_COUNT : 2u;
        if (has_snap && snap.item_count > 0)
        {
            int step = LV_MAX(cap_f->line_height + epd_ui_px(14), (card_h - ry - epd_ui_px(14)) / (int)max_rows);
            for (unsigned r = 0; r < snap.item_count && r < max_rows; ++r)
            {
                int yrow = ry + (int)r * step;
                lv_obj_t *dot = home_create_box(card, pad, yrow + cap_f->line_height / 2 - epd_ui_px(3),
                                                epd_ui_px(6), epd_ui_px(6));
                lv_obj_set_style_bg_color(dot, BLOOM_COLOR_INK, 0);
                lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
                lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
                lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);

                int tag_w = snap.item_tags[r][0] ? epd_ui_px(68) : 0;
                lv_obj_t *il = label_create(card, snap.items[r], pad + epd_ui_px(14), yrow,
                                            w - 2 * pad - epd_ui_px(18) - tag_w, cap_f);
                lv_obj_set_style_text_color(il, BLOOM_COLOR_INK, 0);
                lv_obj_remove_flag(il, LV_OBJ_FLAG_CLICKABLE);
                if (tag_w)
                {
                    lv_obj_t *tl = label_create(card, snap.item_tags[r], w - pad - tag_w, yrow, tag_w, cap_f);
                    lv_obj_set_style_text_align(tl, LV_TEXT_ALIGN_RIGHT, 0);
                    lv_obj_set_style_text_color(tl, BLOOM_COLOR_INK_SUB, 0);
                    lv_obj_remove_flag(tl, LV_OBJ_FLAG_CLICKABLE);
                }
            }
        }
        else
        {
            const char *empty_msg = !entry ? epd_get_str(home_widget_card_unmounted) : epd_get_str(home_widget_tap_open);
            lv_obj_t *el = label_create(card, empty_msg, pad, ry + epd_ui_px(8), w - 2 * pad, cap_f);
            lv_obj_set_style_text_color(el, BLOOM_COLOR_INK_SUB, 0);
            lv_obj_remove_flag(el, LV_OBJ_FLAG_CLICKABLE);
        }
        return;
    }

    /* Metric / Actions / Canvas Default Template (Weather 2x1, etc.) */
    int emb_s = epd_ui_px(44);
    lv_obj_t *emb = home_create_box(card, w - pad - emb_s, epd_ui_px(16), emb_s, emb_s);
    lv_obj_set_style_bg_opa(emb, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(emb, LV_OBJ_FLAG_CLICKABLE);
    if (!strcmp(it->app_id, "weather"))
        lv_obj_add_event_cb(emb, draw_weather_emblem, LV_EVENT_DRAW_MAIN, NULL);
    else if (entry)
    {
        lv_obj_t *ai = home_bind_app_icon(home, emb, entry, epd_ui_px(36));
        lv_obj_center(ai);
    }

    const char *m_eyebrow = (has_snap && snap.title[0]) ? snap.title :
                            (!strcmp(it->app_id, "weather") ? epd_get_str(home_widget_weather) :
                             (entry ? entry->name : it->app_id));
    const char *m_primary = (has_snap && snap.primary[0]) ? snap.primary :
                            (!strcmp(it->app_id, "weather") ? "--°" : "--");
    const char *m_sub = (has_snap && snap.secondary[0]) ? snap.secondary :
                        (!entry ? epd_get_str(home_widget_card_unmounted) :
                         (!strcmp(it->app_id, "weather") ? epd_get_str(home_widget_weather_empty) :
                          epd_get_str(home_widget_tap_open)));

    lv_obj_t *eb = label_create(card, m_eyebrow, pad, epd_ui_px(16), w - 2 * pad - emb_s - epd_ui_px(6), small_f);
    lv_obj_set_style_text_color(eb, BLOOM_COLOR_INK_PRESS, 0);
    lv_obj_remove_flag(eb, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *pv = label_create(card, m_primary, pad, epd_ui_px(16) + small_f->line_height + epd_ui_px(4),
                                w - 2 * pad - emb_s, title_f);
    lv_obj_set_style_text_color(pv, BLOOM_COLOR_INK, 0);
    lv_obj_remove_flag(pv, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *sv = label_create(card, m_sub, pad, card_h - epd_ui_px(16) - small_f->line_height, w - 2 * pad, small_f);
    lv_obj_set_style_text_color(sv, BLOOM_COLOR_INK_SUB, 0);
    lv_obj_remove_flag(sv, LV_OBJ_FLAG_CLICKABLE);
    #undef snap
}

static void home_render_pager(home_state_t *home, int width, int pager_y, int pager_h, unsigned pages)
{
    if (!current || !current->home_pager) return;
    lv_obj_clean(current->home_pager);
    lv_obj_set_pos(current->home_pager, 0, pager_y);
    lv_obj_set_size(current->home_pager, width, pager_h);
    if (!pages) pages = 1u;
    int dot_s = epd_ui_px(10), pill_w = epd_ui_px(26), dgap = epd_ui_px(12);
    int total_pw = (int)(pages - 1u) * (dot_s + dgap) + pill_w;
    int px = (width - total_pw) / 2;
    for (unsigned p = 0; p < pages; ++p)
    {
        int dw = (p == home->page) ? pill_w : dot_s;
        lv_obj_t *dot = home_create_box(current->home_pager, px, (pager_h - dot_s) / 2, dw, dot_s);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, p == home->page ? BLOOM_COLOR_INK : BLOOM_COLOR_BORDER_CRISP, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        px += dw + dgap;
    }
}

/* Re-render grid and pager mid-drag without cancelling drag_ghost or drag_tile. */
static void home_rebuild_grid_for_drag(home_state_t *home)
{
    if (!home || !current || !current->screen || !home->grid_layer) return;
    home_release_canvases(home);
    home_invalidate_page_cache(home);
    home->clock_time_lbl = home->clock_date_lbl = home->clock_bat_lbl = NULL;
    home->media_play_icon = home->media_title_lbl = home->media_artist_lbl = NULL;
    home->drag_highlight = NULL;
    lv_obj_clean(home->grid_layer);

    int x0 = home->grid_x0;
    int cell_w = home->grid_cell_w;
    int cell_h = home->grid_cell_h;
    int gap = home->grid_gap;
    int rows = home->grid_rows;

    home->drag_highlight = panel_create(home->grid_layer, 0, 0, cell_w, cell_h);
    lv_obj_remove_flag(home->drag_highlight, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(home->drag_highlight, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_bg_opa(home->drag_highlight, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(home->drag_highlight, 2, 0);
    lv_obj_set_style_border_color(home->drag_highlight, BLOOM_COLOR_INK_MUTED, 0);
    lv_obj_set_style_radius(home->drag_highlight, epd_ui_px(BLOOM_RADIUS_CARD), 0);
    lv_obj_add_flag(home->drag_highlight, LV_OBJ_FLAG_HIDDEN);

    for (unsigned i = 0; i < home->layout.item_count; ++i)
    {
        if ((int)i == home->drag_idx) continue;
        const ui_home_item_t *it = &home->layout.items[i];
        if (it->page != home->page) continue;
        if (it->row >= (unsigned)rows) continue;
        int ix = x0 + (int)it->col * (cell_w + gap);
        int iy = (int)it->row * (cell_h + gap);
        int iw = (int)it->span_x * cell_w + ((int)it->span_x - 1) * gap;
        int ih = (int)it->span_y * cell_h + ((int)it->span_y - 1) * gap;

        if (it->kind == UI_HOME_ITEM_APP)
            home_render_app_tile(home, home->grid_layer, i, ix, iy, cell_w, cell_h);
        else if (it->kind == UI_HOME_ITEM_FOLDER)
            home_render_folder_tile(home, home->grid_layer, i, ix, iy, iw, ih, cell_w, cell_h);
        else if (it->kind == UI_HOME_ITEM_WIDGET)
            home_render_widget_tile(home, home->grid_layer, i, ix, iy, iw, ih);
    }

    int width = lv_obj_get_width(current->screen);
    int bottom = ui_shell_content_bottom();
    int dock_h = epd_ui_px(112);
    int dock_y = bottom - epd_ui_px(24) - dock_h;
    int pager_h = epd_ui_px(14);
    int pager_y = dock_y - epd_ui_px(18) - pager_h;
    unsigned pages = LV_MAX((unsigned)home->layout.page_count, home->page + 1u);
    home_render_pager(home, width, pager_y, pager_h, pages);
    if (home->drag_ghost) lv_obj_move_foreground(home->drag_ghost);
}

/* Build a single page container inside grid_layer. When hidden == true (idle
 * pre-warm), invalidation is suppressed while setting HIDDEN so background
 * pre-warming causes zero EPD redraws and makes subsequent page flips < 1 ms. */
static void home_build_page_layer(home_state_t *home, unsigned page, bool hidden)
{
    if (!home || !current || !current->screen || !home->grid_layer ||
        page >= UI_HOME_MAX_PAGES || home->page_built[page])
        return;

    int width = lv_obj_get_width(current->screen);
    int grid_h = home->grid_h > 0 ? home->grid_h : lv_obj_get_height(home->grid_layer);
    lv_display_t *disp = lv_display_get_default();
    if (hidden && disp) lv_display_enable_invalidation(disp, false);
    lv_obj_t *layer = home_create_box(home->grid_layer, 0, 0, width, grid_h);
    lv_obj_set_style_bg_opa(layer, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(layer, LV_OBJ_FLAG_CLICKABLE);
    if (hidden) lv_obj_add_flag(layer, LV_OBJ_FLAG_HIDDEN);
    if (hidden && disp) lv_display_enable_invalidation(disp, true);

    home->page_layers[page] = layer;
    home->page_built[page] = true;

    int x0 = home->grid_x0;
    int cell_w = home->grid_cell_w;
    int cell_h = home->grid_cell_h;
    int gap = home->grid_gap;
    int rows = home->grid_rows;

    /* Subtle clickable cell guides when moving an item in Edit Mode */
    if (home->moving_idx >= 0)
    {
        for (unsigned r = 0; r < (unsigned)rows; ++r)
        {
            for (unsigned c = 0; c < UI_HOME_COLS; ++c)
            {
                int cx = x0 + (int)c * (cell_w + gap);
                int cy = (int)r * (cell_h + gap);
                lv_obj_t *cell = home_create_box(layer, cx + epd_ui_px(14), cy + epd_ui_px(4),
                                                 cell_w - epd_ui_px(28), cell_h - epd_ui_px(36));
                lv_obj_set_style_bg_color(cell, BLOOM_COLOR_PAPER, 0);
                lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
                lv_obj_set_style_border_width(cell, 1, 0);
                lv_obj_set_style_border_color(cell, BLOOM_COLOR_BORDER_CRISP, 0);
                lv_obj_set_style_radius(cell, epd_ui_px(BLOOM_RADIUS_CARD), 0);
                lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
                int cell_code = HOME_ACT_CELL_BASE - (int)(r * UI_HOME_COLS + c);
                lv_obj_add_event_cb(cell, home_simple_action, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)cell_code);
            }
        }
    }

    for (unsigned i = 0; i < home->layout.item_count; ++i)
    {
        const ui_home_item_t *it = &home->layout.items[i];
        if (it->page != page) continue;
        if (it->row >= (unsigned)rows) continue;
        int ix = x0 + (int)it->col * (cell_w + gap);
        int iy = (int)it->row * (cell_h + gap);
        int iw = (int)it->span_x * cell_w + ((int)it->span_x - 1) * gap;
        int ih = (int)it->span_y * cell_h + ((int)it->span_y - 1) * gap;

        if (it->kind == UI_HOME_ITEM_APP)
            home_render_app_tile(home, layer, i, ix, iy, cell_w, cell_h);
        else if (it->kind == UI_HOME_ITEM_FOLDER)
            home_render_folder_tile(home, layer, i, ix, iy, iw, ih, cell_w, cell_h);
        else if (it->kind == UI_HOME_ITEM_WIDGET)
            home_render_widget_tile(home, layer, i, ix, iy, iw, ih);
    }

    /* Pre-compute child layout (e.g. lv_obj_center on icons) immediately so
     * unhiding this page later requires zero layout pass or extra invalidation. */
    lv_obj_update_layout(layer);
}

/* Instant zero-I/O page switch using cached per-page containers inside grid_layer. */
static void home_switch_page(home_state_t *home, unsigned prev_page)
{
    if (!home || !current || !current->screen || !home->grid_layer ||
        home->grid_cell_w <= 0 || home->grid_cell_h <= 0 || home->moving_idx >= 0)
    {
        home_rebuild(home);
        return;
    }
    home_press_clear(home, false);
    home->deferred_act = 0;
    if (current) current->popup_previous_focus = NULL;

    if (prev_page < UI_HOME_MAX_PAGES && home->page_layers[prev_page] &&
        lv_obj_is_valid(home->page_layers[prev_page]))
        lv_obj_add_flag(home->page_layers[prev_page], LV_OBJ_FLAG_HIDDEN);

    if (home->page < UI_HOME_MAX_PAGES)
    {
        if (!home->page_built[home->page])
            home_build_page_layer(home, home->page, false);
        else if (home->page_layers[home->page] && lv_obj_is_valid(home->page_layers[home->page]))
            lv_obj_remove_flag(home->page_layers[home->page], LV_OBJ_FLAG_HIDDEN);
    }

    if (home->clock_dirty && home->clock_time_lbl && lv_obj_is_visible(home->clock_time_lbl))
        home_update_clock_widget(home);

    int width = lv_obj_get_width(current->screen);
    int bottom = ui_shell_content_bottom();
    int dock_h = epd_ui_px(112);
    int dock_y = bottom - epd_ui_px(24) - dock_h;
    int pager_h = epd_ui_px(14);
    int pager_y = dock_y - epd_ui_px(18) - pager_h;
    home_render_pager(home, width, pager_y, pager_h, home->layout.page_count ? home->layout.page_count : 1u);

    /* Invalidate the full screen (matching drv_epic's full-screen ow_area) so
     * LVGL merges grid_layer + home_pager into ONE fast overwrite EPIC pass
     * (~175 ms vs ~340 ms for partial y=60..1063); the EPD shadow-buffer diff
     * still skips unchanged status-bar and Dock pixels on the physical panel. */
    lv_obj_invalidate(current->screen);
}

/* ==================== Main Page Rebuild ==================== */

static void home_rebuild(home_state_t *home)
{
    if (!home || !current || !current->screen) return;
    home_clear_layers(home);

    int width = lv_obj_get_width(current->screen);
    int bottom = ui_shell_content_bottom();
    int margin = epd_ui_px(16);
    int gap = epd_ui_px(12);
    int dock_h = epd_ui_px(112);
    int dock_y = bottom - epd_ui_px(24) - dock_h;
    int pager_h = epd_ui_px(14);
    int pager_y = dock_y - epd_ui_px(18) - pager_h;
    int top_y = epd_ui_px(60);
    int grid_w = width - 2 * margin;
    int grid_h = LV_MAX(epd_ui_px(400), pager_y - epd_ui_px(10) - top_y);
    int rows = epd_ui_scale_percent() > 115u ? 4 : (int)UI_HOME_ROWS;
    int cell_w = (grid_w - ((int)UI_HOME_COLS - 1) * gap) / (int)UI_HOME_COLS;
    int cell_h = (grid_h - (rows - 1) * gap) / rows;
    int x0 = margin + (grid_w - ((int)UI_HOME_COLS * cell_w + ((int)UI_HOME_COLS - 1) * gap)) / 2;
    home->grid_x0 = x0;
    home->grid_top_y = top_y;
    home->grid_h = grid_h;
    home->grid_cell_w = cell_w;
    home->grid_cell_h = cell_h;
    home->grid_gap = gap;
    home->grid_rows = rows;

    lv_obj_set_pos(home->grid_layer, 0, top_y);
    lv_obj_set_size(home->grid_layer, width, grid_h);

    /* Render active page into its cached per-page container (other pages pre-warm when idle) */
    home_build_page_layer(home, home->page, false);

    /* Capsule Pager Indicator (y = 1050..1064) */
    home_render_pager(home, width, pager_y, pager_h, home->layout.page_count ? home->layout.page_count : 1u);

    /* Bottom Zone: Edit Toolbar (during edit_mode) OR Floating Tonal Dock */
    lv_obj_set_pos(home->dock_bar, margin, dock_y);
    lv_obj_set_size(home->dock_bar, grid_w, dock_h);
    bloom_style_card(home->dock_bar, BLOOM_RADIUS_SHEET);
    home_style_border(home->dock_bar, false);

    lv_obj_set_pos(home->edit_bar, margin, dock_y);
    lv_obj_set_size(home->edit_bar, grid_w, dock_h);
    bloom_style_sheet(home->edit_bar);

    object_visible(home->dock_bar, !home->edit_mode);
    object_visible(home->edit_bar, home->edit_mode);

    if (home->edit_mode)
    {
        const lv_font_t *sm = epd_app_font_role(EPD_FONT_SMALL);
        int bgap = epd_ui_px(12), bpad = epd_ui_px(16);
        int bw = (grid_w - 2 * bpad - 2 * bgap) / 3;
        int bh = epd_ui_touch(68);
        int by = (dock_h - bh) / 2;

        lv_obj_t *b1 = epd_app_button(home->edit_bar, bpad, by, bw, bh,
                                      epd_get_str(home_add_widget), home_simple_action,
                                      (void *)(intptr_t)HOME_ACT_WIDGET_PICKER);
        bloom_style_button_secondary(b1, BLOOM_RADIUS_CTRL);
        lv_obj_set_style_border_color(b1, BLOOM_COLOR_BORDER_CRISP, 0);
        lv_obj_set_style_text_font(lv_obj_get_child(b1, 0), sm, 0);
        lv_obj_set_style_text_color(lv_obj_get_child(b1, 0), BLOOM_COLOR_INK, 0);

        lv_obj_t *b2 = epd_app_button(home->edit_bar, bpad + bw + bgap, by, bw, bh,
                                      epd_get_str(home_desktop_settings), home_simple_action,
                                      (void *)(intptr_t)HOME_ACT_DESKTOP_CFG);
        bloom_style_button_secondary(b2, BLOOM_RADIUS_CTRL);
        lv_obj_set_style_border_color(b2, BLOOM_COLOR_BORDER_CRISP, 0);
        lv_obj_set_style_text_font(lv_obj_get_child(b2, 0), sm, 0);
        lv_obj_set_style_text_color(lv_obj_get_child(b2, 0), BLOOM_COLOR_INK, 0);

        lv_obj_t *b3 = epd_app_button(home->edit_bar, bpad + 2 * (bw + bgap), by, bw, bh,
                                      epd_get_str(home_done), home_simple_action,
                                      (void *)(intptr_t)HOME_ACT_EDIT_EXIT);
        bloom_style_button_primary(b3, BLOOM_RADIUS_CTRL);
        lv_obj_set_style_text_font(lv_obj_get_child(b3, 0), sm, 0);
    }
    else
    {
        /* Floating Tonal Dock (up to 4 apps + optional Drawer trigger in drawer mode) */
        const epd_app_entry_t *dapps[UI_HOME_DOCK_MAX];
        unsigned dslots[UI_HOME_DOCK_MAX];
        unsigned dcount = 0;
        for (unsigned i = 0; i < home->layout.dock_count && i < UI_HOME_DOCK_MAX; ++i)
        {
            const epd_app_entry_t *e = home_find(home->layout.dock[i]);
            if (e) { dapps[dcount] = e; dslots[dcount] = i; ++dcount; }
        }
        bool show_drawer = (home->layout.mode == UI_HOME_MODE_DRAWER);
        unsigned total_slots = dcount + (show_drawer ? 1u : 0u);
        int tile_s = epd_ui_px(88);
        int icon_s = epd_ui_px(68);
        int dgap_x = total_slots ? (grid_w - (int)total_slots * tile_s) / ((int)total_slots + 1) : 0;

        for (unsigned i = 0; i < dcount; ++i)
        {
            int dx = dgap_x + (int)i * (tile_s + dgap_x);
            lv_obj_t *dt = home_create_box(home->dock_bar, dx, (dock_h - tile_s) / 2, tile_s, tile_s);
            lv_obj_set_style_bg_opa(dt, LV_OPA_TRANSP, 0);
            lv_obj_set_style_radius(dt, epd_ui_px(BLOOM_RADIUS_CTRL), 0);
            lv_obj_add_flag(dt, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(dt, home_dock_event, LV_EVENT_PRESSED, (void *)(uintptr_t)dslots[i]);
            lv_obj_add_event_cb(dt, home_dock_event, LV_EVENT_RELEASED, (void *)(uintptr_t)dslots[i]);
            lv_obj_add_event_cb(dt, home_dock_event, LV_EVENT_PRESS_LOST, (void *)(uintptr_t)dslots[i]);
            lv_obj_add_event_cb(dt, home_dock_event, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)dslots[i]);
            lv_obj_add_event_cb(dt, home_dock_event, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)dslots[i]);
            lv_obj_add_event_cb(dt, home_press_bar_draw, LV_EVENT_DRAW_MAIN_END, NULL);
            lv_obj_t *img = home_bind_app_icon(home, dt, dapps[i], icon_s);
            lv_obj_center(img);
        }
        if (show_drawer)
        {
            int dx = dgap_x + (int)dcount * (tile_s + dgap_x);
            lv_obj_t *dr = home_create_box(home->dock_bar, dx, (dock_h - tile_s) / 2, tile_s, tile_s);
            bloom_style_card_white(dr, BLOOM_RADIUS_CTRL);
            lv_obj_add_flag(dr, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(dr, home_simple_action, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)HOME_ACT_DRAWER_OPEN);
            lv_obj_add_event_cb(dr, draw_drawer_dots, LV_EVENT_DRAW_MAIN_END, NULL);
        }
    }

    home->scale_revision = epd_ui_scale_revision();
    home->content_bottom = bottom;
    home->widget_revision = epd_widget_revision();
    epd_media_t mtmp;
    epd_media_read(&mtmp, &home->media_revision);
    home->ready = true;
}

/* ==================== Option A Modal / Bottom Sheet Helper ==================== */

static lv_obj_t *home_begin_sheet(home_state_t *home, int w, int h, bool centered)
{
    home_press_clear(home, true);
    bool was_open = (current->popup != NULL);
    if (current->popup) popup_close();
    ++current->popup_serial;
    current->popup_binding_start = current->text_binding_count;
    current->popup_focus_start = current->focus_count;
    current->popup_previous_focus = lv_group_get_focused(current->group);
    lv_group_remove_all_objs(current->group);

    current->popup = panel_create(current->screen, 0, 0, WIDTH, HEIGHT);
    lv_obj_set_style_bg_opa(current->popup, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(current->popup, 0, 0);
    lv_obj_set_style_radius(current->popup, 0, 0);
    lv_obj_remove_flag(current->popup, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(current->popup, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(current->popup, home_popup_outside, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(current->popup, home_popup_cleanup, LV_EVENT_DELETE, home);
    home->selected_revision = app_catalog_revision();
    home->menu_serial = 0;

    int sx = (WIDTH - w) / 2;
    int sy = centered ? (HEIGHT - h) / 2 : (ui_shell_content_bottom() - h - epd_ui_px(20));
    lv_obj_t *sheet = panel_create(current->popup, sx, sy, w, h);
    bloom_style_sheet(sheet);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_GESTURE_BUBBLE);
    bloom_create_grabber(sheet, epd_ui_px(12));
    return sheet;
}

static lv_obj_t *home_sheet_button(lv_obj_t *sheet, int x, int y, int w, int h,
                                   const char *text, bool primary, bool disabled,
                                   lv_event_cb_t cb, void *user)
{
    lv_obj_t *btn = epd_app_button(sheet, x, y, w, h, text, cb, user);
    if (primary) bloom_style_button_primary(btn, BLOOM_RADIUS_CTRL);
    else bloom_style_button_secondary(btn, BLOOM_RADIUS_CTRL);
    lv_obj_t *lbl = lv_obj_get_child(btn, 0);
    const lv_font_t *bf = epd_app_font_role(EPD_FONT_BODY);
    lv_obj_set_style_text_font(lbl, bf, 0);
    lv_obj_set_size(lbl, w - epd_ui_px(28), bf->line_height);
    lv_obj_center(lbl);
    if (disabled)
    {
        lv_obj_add_state(btn, LV_STATE_DISABLED);
        lv_obj_set_style_text_color(lbl, BLOOM_COLOR_BORDER_CRISP, 0);
    }
    return btn;
}

/* ==================== Contextual Long-Press Menus ==================== */

static void home_open_item_menu(home_state_t *home, int item_idx, int dock_idx)
{
    if (current->popup || home->ticket) return;
    home->selected_item_idx = item_idx;
    home->selected_dock_idx = dock_idx;
    home->selected_folder_app[0] = '\0';

    typedef struct { const char *text; int action; bool primary; bool disabled; } act_row_t;
    act_row_t rows[6];
    unsigned rcount = 0;
    const char *header = "";
    const epd_app_entry_t *icon_entry = NULL;

    if (dock_idx >= 0 && dock_idx < (int)home->layout.dock_count)
    {
        const epd_app_entry_t *e = home_find(home->layout.dock[dock_idx]);
        if (!e) return;
        home->selected_app = *e;
        home->selected_session = storage_card_session();
        home->selected_revision = app_catalog_revision();
        header = e->name;
        icon_entry = e;
        rows[rcount++] = (act_row_t){epd_get_str(platform_home_unpin), HOME_ACT_PIN, false, false};
        if (e->has_settings)
            rows[rcount++] = (act_row_t){epd_get_str(platform_home_settings), HOME_ACT_SETTINGS, false, false};
        rows[rcount++] = (act_row_t){epd_get_str(home_edit), HOME_ACT_EDIT_ENTER, false, false};
        if (!home_builtin(e->id))
            rows[rcount++] = (act_row_t){epd_get_str(platform_home_uninstall), HOME_ACT_UNINSTALL, false, app_installer_busy()};
    }
    else if (item_idx >= 0 && item_idx < (int)home->layout.item_count)
    {
        const ui_home_item_t *it = &home->layout.items[item_idx];
        if (it->kind == UI_HOME_ITEM_APP)
        {
            const epd_app_entry_t *e = home_find(it->app_id);
            if (!e) return;
            home->selected_app = *e;
            home->selected_session = storage_card_session();
            home->selected_revision = app_catalog_revision();
            header = e->name;
            icon_entry = e;
            rows[rcount++] = (act_row_t){epd_get_str(home_folder_add_to), HOME_ACT_FOLDER_ADD_MENU, false, false};
            rows[rcount++] = (act_row_t){epd_get_str(home_move), HOME_ACT_MOVE_START, false, false};
            rows[rcount++] = (act_row_t){epd_get_str(platform_home_pin), HOME_ACT_PIN, false,
                                         home->layout.dock_count >= UI_HOME_DOCK_MAX};
            if (e->has_settings)
                rows[rcount++] = (act_row_t){epd_get_str(platform_home_settings), HOME_ACT_SETTINGS, false, false};
            rows[rcount++] = (act_row_t){epd_get_str(home_edit), HOME_ACT_EDIT_ENTER, false, false};
            if (!home_builtin(e->id))
                rows[rcount++] = (act_row_t){epd_get_str(platform_home_uninstall), HOME_ACT_UNINSTALL, false, app_installer_busy()};
        }
        else if (it->kind == UI_HOME_ITEM_FOLDER)
        {
            const ui_home_folder_t *f = ui_home_layout_find_folder_const(&home->layout, it->folder_id);
            if (!f) return;
            header = f->name;
            bool large = (it->span_x == 2u && it->span_y == 2u);
            rows[rcount++] = (act_row_t){large ? epd_get_str(home_folder_to_small) : epd_get_str(home_folder_to_large),
                                         HOME_ACT_FOLDER_TOGGLE, true, false};
            rows[rcount++] = (act_row_t){epd_get_str(home_folder_manage), HOME_ACT_FOLDER_MANAGE, false, false};
            rows[rcount++] = (act_row_t){epd_get_str(home_folder_rename), HOME_ACT_FOLDER_RENAME, false, false};
            rows[rcount++] = (act_row_t){epd_get_str(home_move), HOME_ACT_MOVE_START, false, false};
            rows[rcount++] = (act_row_t){epd_get_str(home_folder_dissolve), HOME_ACT_FOLDER_DISSOLVE, false, false};
        }
        else if (it->kind == UI_HOME_ITEM_WIDGET)
        {
            const epd_app_entry_t *e = home_find(it->app_id);
            header = !strcmp(it->app_id, "system") ? epd_get_str(home_widget_clock) :
                     (e ? e->name : it->app_id);
            uint8_t mask = widget_size_mask_for(home, it->app_id, it->widget_id);
            bool multi_size = (mask & (mask - 1u)) != 0;
            rows[rcount++] = (act_row_t){epd_get_str(home_move), HOME_ACT_MOVE_START, false, false};
            if (multi_size)
                rows[rcount++] = (act_row_t){epd_get_str(home_widget_resize), HOME_ACT_WIDGET_RESIZE, false, false};
            rows[rcount++] = (act_row_t){epd_get_str(home_widget_remove), HOME_ACT_WIDGET_REMOVE, true, false};
            rows[rcount++] = (act_row_t){epd_get_str(home_edit), HOME_ACT_EDIT_ENTER, false, false};
        }
    }
    if (!rcount) return;

    int sw = WIDTH - epd_ui_px(48);
    int pad = epd_ui_px(24), row_h = epd_ui_touch(72), rgap = epd_ui_px(12);
    int head_h = epd_ui_px(76);
    int sh = epd_ui_px(32) + head_h + (int)rcount * row_h + (int)(rcount - 1u) * rgap + pad;
    lv_obj_t *sheet = home_begin_sheet(home, sw, sh, false);
    home->menu_serial = current->popup_serial;

    int hx = pad;
    if (icon_entry)
    {
        lv_obj_t *ic = home_bind_app_icon(home, sheet, icon_entry, epd_ui_px(48));
        lv_obj_set_pos(ic, pad, epd_ui_px(32));
        hx += epd_ui_px(60);
    }
    const lv_font_t *tf = epd_app_font_role(EPD_FONT_SUBTITLE);
    lv_obj_t *hl = label_create(sheet, header, hx, epd_ui_px(32) + (epd_ui_px(48) - tf->line_height) / 2,
                                sw - hx - pad, tf);
    lv_obj_set_style_text_color(hl, BLOOM_COLOR_INK, 0);

    int ry = epd_ui_px(32) + head_h;
    for (unsigned i = 0; i < rcount; ++i)
    {
        home_sheet_button(sheet, pad, ry, sw - 2 * pad, row_h, rows[i].text,
                          rows[i].primary, rows[i].disabled, home_simple_action,
                          (void *)(intptr_t)rows[i].action);
        ry += row_h + rgap;
    }
}

static void home_open_folder_target_menu(home_state_t *home)
{
    int sw = WIDTH - epd_ui_px(48);
    int pad = epd_ui_px(24), row_h = epd_ui_touch(72), rgap = epd_ui_px(12);
    unsigned fcount = home->layout.folder_count;
    if (fcount > 5u) fcount = 5u;
    unsigned rows = 1u + fcount;
    int sh = epd_ui_px(96) + (int)rows * row_h + (int)(rows - 1u) * rgap + pad;
    lv_obj_t *sheet = home_begin_sheet(home, sw, sh, false);

    const lv_font_t *tf = epd_app_font_role(EPD_FONT_SUBTITLE);
    lv_obj_t *hl = label_create(sheet, epd_get_str(home_folder_add_to), pad, epd_ui_px(32), sw - 2 * pad, tf);
    lv_obj_set_style_text_color(hl, BLOOM_COLOR_INK, 0);

    int ry = epd_ui_px(96);
    home_sheet_button(sheet, pad, ry, sw - 2 * pad, row_h, epd_get_str(home_folder_new),
                      true, home->layout.folder_count >= UI_HOME_MAX_FOLDERS,
                      home_simple_action, (void *)(intptr_t)HOME_ACT_FOLDER_NEW);
    ry += row_h + rgap;
    for (unsigned i = 0; i < fcount; ++i)
    {
        home_sheet_button(sheet, pad, ry, sw - 2 * pad, row_h, home->layout.folders[i].name,
                          false, false, home_simple_action,
                          (void *)(intptr_t)(HOME_ACT_FOLDER_PICK_BASE - (int)i));
        ry += row_h + rgap;
    }
}

/* ==================== HyperOS Expanded Folder Floating Sheet ==================== */

static void folder_sheet_app_event(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home || !current->foreground) return;
    const char *app_id = lv_event_get_user_data(event);
    if (!app_id || !app_id[0]) return;
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_SHORT_CLICKED)
    {
        char id[UI_HOME_ID_CAPACITY];
        snprintf(id, sizeof(id), "%s", app_id);
        popup_close();
        home_launch_app(id);
    }
    else if (code == LV_EVENT_LONG_PRESSED)
    {
        lv_indev_t *indev = lv_event_get_indev(event);
        if (indev) lv_indev_wait_release(indev);
        snprintf(home->selected_folder_app, sizeof(home->selected_folder_app), "%s", app_id);
        const epd_app_entry_t *e = home_find(app_id);
        if (!e) return;
        int sw = WIDTH - epd_ui_px(64);
        int pad = epd_ui_px(24), row_h = epd_ui_touch(72), rgap = epd_ui_px(12);
        unsigned rcnt = e->has_settings ? 3u : 2u;
        int sh = epd_ui_px(96) + (int)rcnt * row_h + (int)(rcnt - 1u) * rgap + pad;
        lv_obj_t *sheet = home_begin_sheet(home, sw, sh, false);
        const lv_font_t *tf = epd_app_font_role(EPD_FONT_SUBTITLE);
        lv_obj_t *hl = label_create(sheet, e->name, pad, epd_ui_px(32), sw - 2 * pad, tf);
        lv_obj_set_style_text_color(hl, BLOOM_COLOR_INK, 0);
        int ry = epd_ui_px(96);
        home_sheet_button(sheet, pad, ry, sw - 2 * pad, row_h, epd_get_str(home_folder_pin_front),
                          true, false, home_simple_action, (void *)(intptr_t)HOME_ACT_FAPP_FRONT);
        ry += row_h + rgap;
        home_sheet_button(sheet, pad, ry, sw - 2 * pad, row_h, epd_get_str(home_folder_remove_app),
                          false, false, home_simple_action, (void *)(intptr_t)HOME_ACT_FAPP_REMOVE);
        ry += row_h + rgap;
        if (e->has_settings)
            home_sheet_button(sheet, pad, ry, sw - 2 * pad, row_h, epd_get_str(platform_home_settings),
                              false, false, home_simple_action, (void *)(intptr_t)HOME_ACT_FAPP_SETTINGS);
    }
}

static void folder_sheet_toggle_manage(lv_event_t *event)
{
    (void)event;
    home_state_t *home = home_state();
    if (!home) return;
    home->folder_manage_mode = !home->folder_manage_mode;
    home->folder_manage_page = 0;
    home_open_folder_sheet(home, home->open_folder_id, home->folder_manage_mode);
}

static void folder_sheet_rename_click(lv_event_t *event)
{
    (void)event;
    home_state_t *home = home_state();
    if (!home) return;
    home_open_rename_sheet(home, home->open_folder_id);
}

static void folder_sheet_page_step(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home) return;
    int delta = (int)(intptr_t)lv_event_get_user_data(event);
    if (home->folder_manage_mode)
    {
        if (delta < 0 && home->folder_manage_page > 0) --home->folder_manage_page;
        else if (delta > 0) ++home->folder_manage_page;
    }
    else
    {
        if (delta < 0 && home->folder_sheet_page > 0) --home->folder_sheet_page;
        else if (delta > 0) ++home->folder_sheet_page;
    }
    home_open_folder_sheet(home, home->open_folder_id, home->folder_manage_mode);
}

static void folder_manage_row_click(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home) return;
    const char *app_id = lv_event_get_user_data(event);
    const ui_home_folder_t *f = ui_home_layout_find_folder_const(&home->layout, home->open_folder_id);
    if (!f || !app_id) return;
    bool inside = false;
    for (unsigned i = 0; i < f->count; ++i)
        if (!strcmp(f->apps[i], app_id)) { inside = true; break; }

    if (inside) ui_home_layout_folder_remove_app(&home->layout, home->open_folder_id, app_id);
    else ui_home_layout_folder_add_app(&home->layout, home->open_folder_id, app_id);
    home_save_layout(home);
    home_rebuild(home);
    if (!ui_home_layout_find_folder_const(&home->layout, home->open_folder_id))
        popup_close();
    else
        home_open_folder_sheet(home, home->open_folder_id, true);
}

static void home_open_folder_sheet(home_state_t *home, uint16_t folder_id, bool manage)
{
    const ui_home_folder_t *f = ui_home_layout_find_folder_const(&home->layout, folder_id);
    if (!f) { popup_close(); return; }
    home->open_folder_id = folder_id;
    home->folder_manage_mode = manage;

    int sw = WIDTH - epd_ui_px(64);
    int sh = epd_ui_px(720);
    int pad = epd_ui_px(24);
    lv_obj_t *sheet = home_begin_sheet(home, sw, sh, true);

    const lv_font_t *tf = epd_app_font_role(EPD_FONT_SUBTITLE);
    const lv_font_t *bf = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *sm = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *cap = epd_app_font_role(EPD_FONT_CAPTION);

    /* Header: Tappable Folder Name (rename) + [+ 管理 / 完成] Pill */
    int mbtn_w = epd_ui_px(132), mbtn_h = epd_ui_touch(50);
    lv_obj_t *title_btn = home_create_box(sheet, pad, epd_ui_px(30), sw - 2 * pad - mbtn_w - epd_ui_px(12), mbtn_h);
    lv_obj_set_style_bg_opa(title_btn, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(title_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(title_btn, folder_sheet_rename_click, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_t *tl = label_create(title_btn, f->name, 0, (mbtn_h - tf->line_height) / 2,
                                sw - 2 * pad - mbtn_w - epd_ui_px(16), tf);
    lv_obj_set_style_text_color(tl, BLOOM_COLOR_INK, 0);
    lv_obj_remove_flag(tl, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *mbtn = epd_app_button(sheet, sw - pad - mbtn_w, epd_ui_px(30), mbtn_w, mbtn_h,
                                    manage ? epd_get_str(home_done) : epd_get_str(home_folder_manage),
                                    folder_sheet_toggle_manage, NULL);
    if (manage) bloom_style_button_primary(mbtn, BLOOM_RADIUS_PILL);
    else bloom_style_button_secondary(mbtn, BLOOM_RADIUS_PILL);
    lv_obj_set_style_text_font(lv_obj_get_child(mbtn, 0), cap, 0);

    /* Divider */
    lv_obj_t *div = home_create_box(sheet, pad, epd_ui_px(94), sw - 2 * pad, 1);
    lv_obj_set_style_bg_color(div, BLOOM_COLOR_DIVIDER, 0);
    lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);

    int body_y = epd_ui_px(108);
    int footer_h = epd_ui_touch(56);
    int footer_y = sh - pad - footer_h;
    unsigned pages = 1u, cur_page = 0u;

    if (!manage)
    {
        /* 3x3 Paged Icon Grid */
        const epd_app_entry_t *members[UI_HOME_FOLDER_MAX_APPS];
        unsigned mcount = 0;
        for (unsigned i = 0; i < f->count && mcount < UI_HOME_FOLDER_MAX_APPS; ++i)
        {
            const epd_app_entry_t *e = home_find(f->apps[i]);
            if (e) members[mcount++] = e;
        }
        pages = mcount ? (mcount + 8u) / 9u : 1u;
        if (home->folder_sheet_page >= pages) home->folder_sheet_page = pages - 1u;
        cur_page = home->folder_sheet_page;

        int cols = 3, rows = 3;
        int cw = (sw - 2 * pad) / cols;
        int ch = (footer_y - body_y - epd_ui_px(8)) / rows;
        int sq = LV_MIN(epd_ui_px(104), LV_MIN(cw - epd_ui_px(20), ch - cap->line_height - epd_ui_px(18)));
        unsigned start = cur_page * 9u;
        for (unsigned i = 0; i < 9u && (start + i) < mcount; ++i)
        {
            const epd_app_entry_t *e = members[start + i];
            int gx = pad + (int)(i % 3) * cw;
            int gy = body_y + (int)(i / 3) * ch;
            lv_obj_t *cell = home_create_box(sheet, gx, gy, cw, ch);
            lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
            lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(cell, folder_sheet_app_event, LV_EVENT_SHORT_CLICKED, (void *)e->id);
            lv_obj_add_event_cb(cell, folder_sheet_app_event, LV_EVENT_LONG_PRESSED, (void *)e->id);

            lv_obj_t *pl = home_create_box(cell, (cw - sq) / 2, epd_ui_px(6), sq, sq);
            bloom_style_card(pl, BLOOM_RADIUS_CARD);
            lv_obj_remove_flag(pl, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *im = home_bind_app_icon(home, pl, e, sq * 68 / 100);
            lv_obj_center(im);

            lv_obj_t *lb = centered_label(cell, e->name, epd_ui_px(4), epd_ui_px(6) + sq + epd_ui_px(6),
                                          cw - epd_ui_px(8), cap);
            lv_obj_set_style_text_color(lb, BLOOM_COLOR_INK, 0);
            lv_obj_remove_flag(lb, LV_OBJ_FLAG_CLICKABLE);
        }
    }
    else
    {
        /* Batch Multi-Select Checklist of All Installed Apps */
        const epd_app_entry_t *all[64];
        unsigned acount = 0;
        for (unsigned i = 0; i < app_catalog_count() && acount < 64u; ++i)
        {
            const epd_app_entry_t *e = app_catalog_get(i);
            if (e && !e->resources_only) all[acount++] = e;
        }
        unsigned per_page = 6u;
        pages = acount ? (acount + per_page - 1u) / per_page : 1u;
        if (home->folder_manage_page >= pages) home->folder_manage_page = pages - 1u;
        cur_page = home->folder_manage_page;

        int row_h = (footer_y - body_y - epd_ui_px(12)) / (int)per_page;
        unsigned start = cur_page * per_page;
        for (unsigned i = 0; i < per_page && (start + i) < acount; ++i)
        {
            const epd_app_entry_t *e = all[start + i];
            bool checked = false;
            for (unsigned j = 0; j < f->count; ++j)
                if (!strcmp(f->apps[j], e->id)) { checked = true; break; }

            lv_obj_t *row = home_create_box(sheet, pad, body_y + (int)i * row_h, sw - 2 * pad, row_h - epd_ui_px(8));
            bloom_style_card(row, BLOOM_RADIUS_CTRL);
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(row, folder_manage_row_click, LV_EVENT_SHORT_CLICKED, (void *)e->id);

            int rh = row_h - epd_ui_px(8);
            lv_obj_t *im = home_bind_app_icon(home, row, e, epd_ui_px(44));
            lv_obj_set_pos(im, epd_ui_px(14), (rh - epd_ui_px(44)) / 2);

            lv_obj_t *lb = label_create(row, e->name, epd_ui_px(72), (rh - bf->line_height) / 2,
                                        sw - 2 * pad - epd_ui_px(138), bf);
            lv_obj_set_style_text_color(lb, BLOOM_COLOR_INK, 0);
            lv_obj_remove_flag(lb, LV_OBJ_FLAG_CLICKABLE);

            int cb_s = epd_ui_px(34);
            lv_obj_t *cb = home_create_box(row, sw - 2 * pad - cb_s - epd_ui_px(16), (rh - cb_s) / 2, cb_s, cb_s);
            lv_obj_set_style_radius(cb, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(cb, checked ? BLOOM_COLOR_INK : BLOOM_COLOR_PAPER, 0);
            lv_obj_set_style_bg_opa(cb, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(cb, checked ? 0 : 2, 0);
            lv_obj_set_style_border_color(cb, BLOOM_COLOR_BORDER_CRISP, 0);
            lv_obj_remove_flag(cb, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(cb, draw_check_badge, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)checked);
        }
    }

    /* Footer Pager Capsule (< 1 / N >) */
    if (pages > 1u)
    {
        int bw = epd_ui_touch(68), bh = epd_ui_touch(48), mw = epd_ui_px(110);
        int tot = 2 * bw + mw + epd_ui_px(16);
        int x0 = (sw - tot) / 2;
        lv_obj_t *bp = epd_app_button(sheet, x0, footer_y, bw, bh, "<", folder_sheet_page_step, (void *)(intptr_t)-1);
        bloom_style_button_secondary(bp, BLOOM_RADIUS_PILL);
        if (cur_page == 0) lv_obj_add_state(bp, LV_STATE_DISABLED);

        char ptxt[20];
        snprintf(ptxt, sizeof(ptxt), "%u / %u", cur_page + 1u, pages);
        lv_obj_t *pl = centered_label(sheet, ptxt, x0 + bw + epd_ui_px(8), footer_y + (bh - sm->line_height) / 2, mw, sm);
        lv_obj_set_style_text_color(pl, BLOOM_COLOR_INK, 0);

        lv_obj_t *bn = epd_app_button(sheet, x0 + bw + mw + epd_ui_px(16), footer_y, bw, bh, ">", folder_sheet_page_step, (void *)(intptr_t)1);
        bloom_style_button_secondary(bn, BLOOM_RADIUS_PILL);
        if (cur_page + 1u >= pages) lv_obj_add_state(bn, LV_STATE_DISABLED);
    }
}

/* ==================== Folder Inline Rename Sheet ==================== */

static void rename_kb_event(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home || !home->rename_input) return;
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_READY)
    {
        const char *txt = lv_textarea_get_text(home->rename_input);
        if (txt && txt[0])
        {
            ui_home_layout_folder_rename(&home->layout, home->open_folder_id, txt);
            home_save_layout(home);
            home_rebuild(home);
        }
        popup_close();
    }
    else if (code == LV_EVENT_CANCEL)
    {
        popup_close();
    }
}

static void home_open_rename_sheet(home_state_t *home, uint16_t folder_id)
{
    const ui_home_folder_t *f = ui_home_layout_find_folder_const(&home->layout, folder_id);
    if (!f) return;
    home->open_folder_id = folder_id;
    int kb_h = epd_keyboard_preferred_height(NULL);
    int top_h = epd_ui_px(190);
    int sw = WIDTH - epd_ui_px(32);
    int sh = LV_MIN(HEIGHT - epd_ui_px(120), top_h + kb_h + epd_ui_px(24));
    lv_obj_t *sheet = home_begin_sheet(home, sw, sh, false);
    int pad = epd_ui_px(20);
    const lv_font_t *tf = epd_app_font_role(EPD_FONT_SUBTITLE);
    lv_obj_t *hl = label_create(sheet, epd_get_str(home_folder_rename), pad, epd_ui_px(28), sw - 2 * pad, tf);
    lv_obj_set_style_text_color(hl, BLOOM_COLOR_INK, 0);

    lv_obj_t *ta = lv_textarea_create(sheet);
    epd_obj_init(ta);
    bloom_style_card_white(ta, BLOOM_RADIUS_CTRL);
    lv_obj_set_pos(ta, pad, epd_ui_px(88));
    lv_obj_set_size(ta, sw - 2 * pad, epd_ui_touch(68));
    lv_obj_set_style_pad_hor(ta, epd_ui_px(16), 0);
    lv_obj_set_style_pad_ver(ta, epd_ui_px(14), 0);
    lv_obj_set_style_text_font(ta, epd_app_font_role(EPD_FONT_BODY), 0);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, UI_HOME_FOLDER_NAME_MAX - 1u);
    lv_textarea_set_text(ta, f->name);
    lv_textarea_set_cursor_pos(ta, LV_TEXTAREA_CURSOR_LAST);
    lv_obj_set_style_anim_duration(ta, 0, LV_PART_CURSOR);
    home->rename_input = ta;

    epd_keyboard_config_t cfg = {.mode = EPD_KEYBOARD_TEXT, .chinese = true, .voice = true};
    lv_obj_t *kb = epd_keyboard_create(sheet, ta, &cfg);
    if (kb)
    {
        int32_t real_kb_h = epd_keyboard_preferred_height(kb);
        int32_t real_sh = LV_MIN(HEIGHT - epd_ui_px(100), top_h + real_kb_h + epd_ui_px(16));
        lv_obj_set_size(sheet, sw, real_sh);
        lv_obj_set_y(sheet, ui_shell_content_bottom() - real_sh - epd_ui_px(20));
        lv_obj_set_pos(kb, 0, real_sh - real_kb_h);
        lv_obj_set_size(kb, sw, real_kb_h);
        lv_obj_add_event_cb(kb, rename_kb_event, LV_EVENT_READY, NULL);
        lv_obj_add_event_cb(kb, rename_kb_event, LV_EVENT_CANCEL, NULL);
        home->rename_kb = kb;
    }
}

/* ==================== Widget Picker Sheet ==================== */

static void widget_picker_add_click(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home) return;
    uintptr_t packed = (uintptr_t)lv_event_get_user_data(event);
    unsigned idx = (unsigned)(packed >> 4);
    unsigned bit = (unsigned)(packed & 0xFu);
    if (idx >= home->widget_opt_count) return;
    const home_widget_option_t *o = &home->widget_opts[idx];
    uint8_t sx = 2, sy = 1;
    span_from_bit(bit, &sx, &sy);
    if (ui_home_layout_add_widget(&home->layout, (uint8_t)home->page, o->app_id, o->widget_id, sx, sy))
    {
        home_save_layout(home);
        popup_close();
        home_rebuild(home);
        epd_app_toast(epd_get_str(home_widget_added), 1600);
    }
    else
    {
        epd_app_toast(epd_get_str(home_widget_no_space), 1800);
    }
}

static void widget_picker_page_step(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home) return;
    int delta = (int)(intptr_t)lv_event_get_user_data(event);
    if (delta < 0 && home->widget_picker_page > 0) --home->widget_picker_page;
    else if (delta > 0) ++home->widget_picker_page;
    home_open_widget_picker(home);
}

static void home_open_widget_picker(home_state_t *home)
{
    home_collect_widget_options(home);
    int sw = WIDTH - epd_ui_px(48);
    int sh = epd_ui_px(760);
    int pad = epd_ui_px(24);
    lv_obj_t *sheet = home_begin_sheet(home, sw, sh, true);

    const lv_font_t *tf = epd_app_font_role(EPD_FONT_SUBTITLE);
    const lv_font_t *bf = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *sm = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *cap = epd_app_font_role(EPD_FONT_CAPTION);

    lv_obj_t *hl = label_create(sheet, epd_get_str(home_widget_picker_title), pad, epd_ui_px(32), sw - 2 * pad, tf);
    lv_obj_set_style_text_color(hl, BLOOM_COLOR_INK, 0);

    unsigned per_page = 5u;
    unsigned pages = home->widget_opt_count ? (home->widget_opt_count + per_page - 1u) / per_page : 1u;
    if (home->widget_picker_page >= pages) home->widget_picker_page = pages - 1u;

    int body_y = epd_ui_px(96);
    int footer_h = epd_ui_touch(56);
    int footer_y = sh - pad - footer_h;
    int row_h = (footer_y - body_y - epd_ui_px(8)) / (int)per_page;
    static const char *const sz_labels[4] = {"2×1", "2×2", "4×1", "4×2"};

    unsigned start = home->widget_picker_page * per_page;
    for (unsigned i = 0; i < per_page && (start + i) < home->widget_opt_count; ++i)
    {
        unsigned idx = start + i;
        const home_widget_option_t *o = &home->widget_opts[idx];
        int rw = sw - 2 * pad;
        int rh = row_h - epd_ui_px(10);
        lv_obj_t *row = home_create_box(sheet, pad, body_y + (int)i * row_h, rw, rh);
        bloom_style_card(row, BLOOM_RADIUS_CARD);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);

        unsigned bcount = 0;
        for (unsigned bit = 0; bit < 4u; ++bit)
            if (o->size_mask & (1u << bit)) ++bcount;
        int bw = epd_ui_px(82), bh = epd_ui_touch(48), bgap = epd_ui_px(8);
        int pills_w = bcount ? (int)bcount * bw + (int)(bcount - 1u) * bgap : 0;
        int title_w = LV_MAX(epd_ui_px(120), rw - epd_ui_px(48) - pills_w);

        lv_obj_t *tl = label_create(row, o->title, epd_ui_px(18), (rh - bf->line_height) / 2, title_w, bf);
        lv_obj_set_style_text_color(tl, BLOOM_COLOR_INK, 0);

        int bx = rw - epd_ui_px(16) - pills_w;
        int by = (rh - bh) / 2;
        for (unsigned bit = 0; bit < 4u; ++bit)
        {
            if (!(o->size_mask & (1u << bit))) continue;
            uintptr_t packed = ((uintptr_t)idx << 4) | bit;
            lv_obj_t *sb = epd_app_button(row, bx, by, bw, bh,
                                          sz_labels[bit], widget_picker_add_click, (void *)packed);
            bloom_style_button_primary(sb, BLOOM_RADIUS_PILL);
            lv_obj_set_style_text_font(lv_obj_get_child(sb, 0), cap, 0);
            bx += bw + bgap;
        }
    }

    if (pages > 1u)
    {
        int bw = epd_ui_touch(68), bh = epd_ui_touch(48), mw = epd_ui_px(110);
        int tot = 2 * bw + mw + epd_ui_px(16);
        int x0 = (sw - tot) / 2;
        lv_obj_t *bp = epd_app_button(sheet, x0, footer_y, bw, bh, "<", widget_picker_page_step, (void *)(intptr_t)-1);
        bloom_style_button_secondary(bp, BLOOM_RADIUS_PILL);
        if (home->widget_picker_page == 0) lv_obj_add_state(bp, LV_STATE_DISABLED);

        char ptxt[20];
        snprintf(ptxt, sizeof(ptxt), "%u / %u", home->widget_picker_page + 1u, pages);
        lv_obj_t *pl = centered_label(sheet, ptxt, x0 + bw + epd_ui_px(8), footer_y + (bh - sm->line_height) / 2, mw, sm);
        lv_obj_set_style_text_color(pl, BLOOM_COLOR_INK, 0);

        lv_obj_t *bn = epd_app_button(sheet, x0 + bw + mw + epd_ui_px(16), footer_y, bw, bh, ">", widget_picker_page_step, (void *)(intptr_t)1);
        bloom_style_button_secondary(bn, BLOOM_RADIUS_PILL);
        if (home->widget_picker_page + 1u >= pages) lv_obj_add_state(bn, LV_STATE_DISABLED);
    }
}

/* ==================== Desktop Settings & All-Apps Drawer ==================== */

static void home_open_desktop_settings(home_state_t *home)
{
    int sw = WIDTH - epd_ui_px(48);
    int pad = epd_ui_px(24), row_h = epd_ui_touch(72), rgap = epd_ui_px(12);
    int sh = epd_ui_px(100) + 3 * row_h + 2 * rgap + pad;
    lv_obj_t *sheet = home_begin_sheet(home, sw, sh, false);
    const lv_font_t *tf = epd_app_font_role(EPD_FONT_SUBTITLE);
    lv_obj_t *hl = label_create(sheet, epd_get_str(home_desktop_settings), pad, epd_ui_px(32), sw - 2 * pad, tf);
    lv_obj_set_style_text_color(hl, BLOOM_COLOR_INK, 0);

    int ry = epd_ui_px(100);
    home_sheet_button(sheet, pad, ry, sw - 2 * pad, row_h, epd_get_str(home_mode_single),
                      home->layout.mode == UI_HOME_MODE_SINGLE, false,
                      home_simple_action, (void *)(intptr_t)HOME_ACT_MODE_SINGLE);
    ry += row_h + rgap;
    home_sheet_button(sheet, pad, ry, sw - 2 * pad, row_h, epd_get_str(home_mode_drawer),
                      home->layout.mode == UI_HOME_MODE_DRAWER, false,
                      home_simple_action, (void *)(intptr_t)HOME_ACT_MODE_DRAWER);
    ry += row_h + rgap;
    home_sheet_button(sheet, pad, ry, sw - 2 * pad, row_h, epd_get_str(home_reset_preset),
                      false, false, home_simple_action, (void *)(intptr_t)HOME_ACT_RESET_PRESET);
}

static void drawer_app_click(lv_event_t *event)
{
    const char *id = lv_event_get_user_data(event);
    if (!id || !id[0]) return;
    char copy[UI_HOME_ID_CAPACITY];
    snprintf(copy, sizeof(copy), "%s", id);
    popup_close();
    home_launch_app(copy);
}

static void drawer_page_step(lv_event_t *event)
{
    home_state_t *home = home_state();
    if (!home) return;
    int delta = (int)(intptr_t)lv_event_get_user_data(event);
    if (delta < 0 && home->drawer_page > 0) --home->drawer_page;
    else if (delta > 0) ++home->drawer_page;
    home_open_drawer(home);
}

static void home_open_drawer(home_state_t *home)
{
    const epd_app_entry_t *all[64];
    unsigned acount = 0;
    for (unsigned i = 0; i < app_catalog_count() && acount < 64u; ++i)
    {
        const epd_app_entry_t *e = app_catalog_get(i);
        if (e && !e->resources_only) all[acount++] = e;
    }
    int sw = WIDTH - epd_ui_px(48);
    int sh = epd_ui_px(800);
    int pad = epd_ui_px(24);
    lv_obj_t *sheet = home_begin_sheet(home, sw, sh, true);
    const lv_font_t *tf = epd_app_font_role(EPD_FONT_SUBTITLE);
    const lv_font_t *sm = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *cap = epd_app_font_role(EPD_FONT_CAPTION);

    lv_obj_t *hl = label_create(sheet, epd_get_str(home_all_apps), pad, epd_ui_px(32), sw - 2 * pad, tf);
    lv_obj_set_style_text_color(hl, BLOOM_COLOR_INK, 0);

    unsigned per_page = 12u;
    unsigned pages = acount ? (acount + per_page - 1u) / per_page : 1u;
    if (home->drawer_page >= pages) home->drawer_page = pages - 1u;

    int body_y = epd_ui_px(96);
    int footer_h = epd_ui_touch(56);
    int footer_y = sh - pad - footer_h;
    int cw = (sw - 2 * pad) / 3;
    int ch = (footer_y - body_y - epd_ui_px(8)) / 4;
    int sq = LV_MIN(epd_ui_px(96), LV_MIN(cw - epd_ui_px(18), ch - cap->line_height - epd_ui_px(14)));
    unsigned start = home->drawer_page * per_page;

    for (unsigned i = 0; i < per_page && (start + i) < acount; ++i)
    {
        const epd_app_entry_t *e = all[start + i];
        int gx = pad + (int)(i % 3) * cw;
        int gy = body_y + (int)(i / 3) * ch;
        lv_obj_t *cell = home_create_box(sheet, gx, gy, cw, ch);
        lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(cell, drawer_app_click, LV_EVENT_SHORT_CLICKED, (void *)e->id);

        lv_obj_t *pl = home_create_box(cell, (cw - sq) / 2, epd_ui_px(4), sq, sq);
        bloom_style_card(pl, BLOOM_RADIUS_CARD);
        lv_obj_remove_flag(pl, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *im = home_bind_app_icon(home, pl, e, sq * 68 / 100);
        lv_obj_center(im);

        lv_obj_t *lb = centered_label(cell, e->name, epd_ui_px(2), epd_ui_px(4) + sq + epd_ui_px(6),
                                      cw - epd_ui_px(4), cap);
        lv_obj_set_style_text_color(lb, BLOOM_COLOR_INK, 0);
        lv_obj_remove_flag(lb, LV_OBJ_FLAG_CLICKABLE);
    }

    if (pages > 1u)
    {
        int bw = epd_ui_touch(68), bh = epd_ui_touch(48), mw = epd_ui_px(110);
        int tot = 2 * bw + mw + epd_ui_px(16);
        int x0 = (sw - tot) / 2;
        lv_obj_t *bp = epd_app_button(sheet, x0, footer_y, bw, bh, "<", drawer_page_step, (void *)(intptr_t)-1);
        bloom_style_button_secondary(bp, BLOOM_RADIUS_PILL);
        if (home->drawer_page == 0) lv_obj_add_state(bp, LV_STATE_DISABLED);

        char ptxt[20];
        snprintf(ptxt, sizeof(ptxt), "%u / %u", home->drawer_page + 1u, pages);
        lv_obj_t *pl = centered_label(sheet, ptxt, x0 + bw + epd_ui_px(8), footer_y + (bh - sm->line_height) / 2, mw, sm);
        lv_obj_set_style_text_color(pl, BLOOM_COLOR_INK, 0);

        lv_obj_t *bn = epd_app_button(sheet, x0 + bw + mw + epd_ui_px(16), footer_y, bw, bh, ">", drawer_page_step, (void *)(intptr_t)1);
        bloom_style_button_secondary(bn, BLOOM_RADIUS_PILL);
        if (home->drawer_page + 1u >= pages) lv_obj_add_state(bn, LV_STATE_DISABLED);
    }
}

/* ==================== Lifecycle & Actions ==================== */

static bool home_open_settings(const char *id)
{
    rt_err_t policy = app_recovery_check_dynamic();
    if (policy != RT_EOK) { rt_set_errno(policy); return false; }
    intent_t intent = intent_init(id);
    if (!intent) return false;
    int result = intent_set_string(intent, "page", "settings");
    if (result == RT_EOK) result = ui_navigation_request(intent);
    intent_deinit(intent);
    return result == RT_EOK;
}

static bool home_selection_valid(home_state_t *home)
{
    const epd_app_entry_t *entry = home_find(home->selected_app.id);
    return entry && entry->volume == home->selected_app.volume &&
           home->selected_revision == app_catalog_revision() &&
           (home_builtin(entry->id) || storage_session_valid(entry->volume, home->selected_session));
}

static void home_update_media_widget(home_state_t *home)
{
    epd_media_t m = {0};
    uint32_t mrev = 0;
    bool has_m = epd_media_read(&m, &mrev) && m.app_id[0];
    if (!home) return;
    home->media_revision = mrev;
    if (!home->media_play_icon && !home->media_title_lbl && !home->media_artist_lbl) return;
    if ((home->media_play_icon && !lv_obj_is_valid(home->media_play_icon)) ||
        (home->media_title_lbl && !lv_obj_is_valid(home->media_title_lbl)) ||
        (home->media_artist_lbl && !lv_obj_is_valid(home->media_artist_lbl)))
    {
        home->media_play_icon = home->media_title_lbl = home->media_artist_lbl = NULL;
        return;
    }
    if (home->media_play_icon)
    {
        const lv_image_dsc_t *src = (has_m && m.playing) ? &ui_icon_pause : &ui_icon_play;
        if (lv_image_get_src(home->media_play_icon) != src)
            lv_image_set_src(home->media_play_icon, src);
    }
    if (home->media_title_lbl)
        text_update(home->media_title_lbl,
                    has_m && m.title[0] ? m.title : epd_get_str(home_widget_music));
    if (home->media_artist_lbl)
        text_update(home->media_artist_lbl,
                    has_m && m.artist[0] ? m.artist : epd_get_str(home_widget_tap_open));
}

static void home_refresh(bool restore)
{
    home_state_t *home = home_state();
    if (!home || storage_changing()) return;
    bool changed = home_sources_changed(home);
    uint32_t wrev = epd_widget_revision();

    if (home->ready && !changed && home->locale_revision == epd_locale_revision() &&
        home->widget_revision == wrev)
    {
        if (restore || home->scale_revision != epd_ui_scale_revision() ||
            home->content_bottom != ui_shell_content_bottom())
            home_rebuild(home);
        else
            home_update_media_widget(home);
        return;
    }

    uint32_t revision = app_catalog_revision();
    uint32_t volume_revision = storage_revision(), session = storage_card_session();
    uint32_t locale_revision = epd_locale_revision();
    if (changed) home_clear_layers(home);
    bool refreshed = app_catalog_refresh();
    if (current->popup && home->selected_revision != revision && home->menu_serial)
        popup_close();
    if (!refreshed && home->ready && !restore) return;

    home_ensure_layout(home);
    home_rebuild(home);
    if (refreshed)
    {
        home->revision = revision;
        home->locale_revision = locale_revision;
        home->storage_revision = volume_revision;
        home->card_session = session;
    }
    home->ready = true;
}

void home_resume(void)
{
    home_refresh(true);
}

void home_pause(void)
{
    home_state_t *home = home_state();
    if (!home) return;
    popup_close();
    home_clear_layers(home);
}

void home_stop(void)
{
    home_state_t *home = home_state();
    if (!home) return;
    popup_close();
    home_clear_layers(home);
    lv_draw_wait_for_finish();
    lv_free(home);
    current->feature = NULL;
}

void home_process(void)
{
    home_state_t *home = home_state();
    if (!home || !current->foreground || storage_changing()) return;
    if (home->deferred_act && pending_page == NAV_IDLE &&
        (epd_refresh_submission() != home->deferred_sub || lv_tick_elaps(home->deferred_tick) >= 120u))
    {
        if (home->press_target && home->press_input_reg)
        {
            epd_refresh_input_objects(home->press_target, NULL, false);
            home->press_input_reg = false;
        }
        pending_page = home->deferred_act;
        home->deferred_act = 0;
        return;
    }
    if (home->press_target && !home->deferred_act && home->press_released_tick &&
        lv_tick_elaps(home->press_released_tick) >= 180u)
    {
        home_press_clear(home, true);
    }
    if (!lv_refreshing_done() || pending_page != NAV_IDLE || home->drag_active) return;
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE) && EPD_DEBUG_CONSOLE
    home_qa_apply(home);
    if (pending_page != NAV_IDLE) return;
#endif

    if (home->ticket)
    {
        app_job_result_t result;
        app_installer_result(&result);
        if (result.ticket == home->ticket && result.state != APP_JOB_RUNNING)
        {
            home->ticket = 0;
            popup_close();
            if (result.state == APP_JOB_DONE)
            {
                if (ui_home_layout_remove_app(&home->layout, home->selected_app.id))
                    home_save_layout(home);
            }
            home_resume();
            home->result_message = result.message;
            popup_open(app_installer_message(result.message), NULL);
            home->result_serial = current->popup_serial;
        }
    }
    if (current->popup && home->menu_serial && home->selected_revision != app_catalog_revision())
        popup_close();

    if (!current->popup && home->layout_external_rev != home_layout_external_rev)
    {
        home->layout_external_rev = home_layout_external_rev;
        home->layout_loaded = false;
        home_refresh(true);
        return;
    }

    if (!home->ready || (!current->popup && (home_sources_changed(home) ||
                             home->locale_revision != epd_locale_revision() ||
                             home->widget_revision != epd_widget_revision() ||
                             home->scale_revision != epd_ui_scale_revision() ||
                             home->content_bottom != ui_shell_content_bottom())))
        home_refresh(false);
    else if (!current->popup)
    {
        epd_media_t mtmp;
        uint32_t mrev = 0;
        epd_media_read(&mtmp, &mrev);
        if (home->media_revision != mrev)
            home_update_media_widget(home);
    }

    if (!current->popup && home->clock_time_lbl && home->clock_dirty &&
        lv_obj_is_visible(home->clock_time_lbl))
    {
        epd_refresh_status_begin();
        home_update_clock_widget(home);
        epd_refresh_status_end();
    }
    /* L3 mandatory-only OTA Home prompt (throttled to at most once per 24h). */
    if (!current->popup && pending_page == NAV_IDLE)
    {
        epd_ota_offer_t mand;
        if (epd_ota_consume_mandatory_prompt(&mand))
        {
            char msg[160];
            EPD_FMT_ota_mandatory_prompt(msg, sizeof(msg), mand.version_name);
            popup_confirm(msg, mand.changelog[0] ? mand.changelog : NULL, UI_PAGE_FIRMWARE_UPDATE);
        }
    }

    /* Background idle pre-warming of off-screen pages (hidden, 0 invalidation)
     * so even the very first swipe after boot/resume switches in < 1 ms CPU. */
    if (!current->popup && !home->edit_mode && home->moving_idx < 0 &&
        home->ready && home->grid_layer && home->grid_cell_w > 0 &&
        epd_refresh_idle() && home->layout.page_count > 1u)
    {
        unsigned pc = LV_MIN((unsigned)home->layout.page_count, (unsigned)UI_HOME_MAX_PAGES);
        unsigned target_p = pc;
        unsigned next_p = (home->page + 1u) < pc ? (home->page + 1u) : 0u;
        if (!home->page_built[next_p])
            target_p = next_p;
        else
        {
            for (unsigned p = 0; p < pc; ++p)
            {
                if (!home->page_built[p]) { target_p = p; break; }
            }
        }
        if (target_p < pc)
        {
            home_build_page_layer(home, target_p, true);
            for (unsigned p = 0; p < pc; ++p)
            {
                if (!home->page_built[p]) { epd_power_notify(); break; }
            }
        }
    }

    if (current->popup && home->result_serial == current->popup_serial)
        text_update(current->popup_text, app_installer_message(home->result_message));
}

bool home_action(int target)
{
    home_state_t *home = home_state();
    if (!home) return false;

    if (target == NAV_BACK)
    {
        if (current->popup) { popup_close(); return true; }
        if (home->edit_mode || home->moving_idx >= 0)
        {
            home->edit_mode = false;
            home->moving_idx = -1;
            home_rebuild(home);
            return true;
        }
        return false;
    }

    if (target == UI_PAGE_FIRMWARE_UPDATE)
    {
        if (current->popup) popup_close();
        ui_navigation_run_page("settings", UI_PAGE_FIRMWARE_UPDATE);
        return true;
    }

    if (target == HOME_ACT_PREV_PAGE || target == HOME_ACT_NEXT_PAGE)
    {
        unsigned prev_page = home->page;
        if (target == HOME_ACT_NEXT_PAGE && home->page + 1u < home->layout.page_count) ++home->page;
        else if (target == HOME_ACT_PREV_PAGE && home->page > 0) --home->page;
        if (home->page != prev_page)
        {
            saved_home_page = home->page;
            home_switch_page(home, prev_page);
            /* Single-pass crisp 16-gray GL_FAST over only grid_layer + pager:
             * avoids DU_FAST -> 350 ms settle -> fast_polish flashing the
             * previous page's pixels back in solid black, and skips redrawing
             * the unchanged status bar and bottom Dock. */
            epd_refresh_clear_fast_polish();
            epd_refresh_request_interaction();
        }
        return true;
    }

    /* Cell tap during move mode */
    if (target <= HOME_ACT_CELL_BASE && target > HOME_ACT_CELL_BASE - 20)
    {
        int cell = HOME_ACT_CELL_BASE - target;
        uint8_t row = (uint8_t)(cell / (int)UI_HOME_COLS);
        uint8_t col = (uint8_t)(cell % (int)UI_HOME_COLS);
        if (home->moving_idx >= 0 && home->moving_idx < (int)home->layout.item_count)
        {
            if (ui_home_layout_move_item(&home->layout, (unsigned)home->moving_idx,
                                         (uint8_t)home->page, col, row))
            {
                home->moving_idx = -1;
                home_save_layout(home);
                home_rebuild(home);
            }
            else
            {
                epd_app_toast(epd_get_str(home_widget_no_space), 1400);
            }
        }
        return true;
    }

    /* Tap on Grid Item */
    if (target <= HOME_ACT_OPEN_ITEM_BASE && target > HOME_ACT_OPEN_ITEM_BASE - (int)UI_HOME_MAX_ITEMS)
    {
        unsigned idx = (unsigned)(HOME_ACT_OPEN_ITEM_BASE - target);
        if (idx >= home->layout.item_count) return true;
        if (home->moving_idx >= 0)
        {
            if (home->moving_idx == (int)idx)
            {
                home->moving_idx = -1;
                home_rebuild(home);
                return true;
            }
            /* Merge 1x1 app onto another 1x1 app or folder! */
            if (home->layout.items[home->moving_idx].kind == UI_HOME_ITEM_APP &&
                (home->layout.items[idx].kind == UI_HOME_ITEM_APP ||
                 home->layout.items[idx].kind == UI_HOME_ITEM_FOLDER))
            {
                if (ui_home_layout_merge_to_folder(&home->layout, idx, (unsigned)home->moving_idx,
                                                   epd_get_str(home_folder_default)))
                {
                    home->moving_idx = -1;
                    home_save_layout(home);
                    home_rebuild(home);
                    return true;
                }
            }
            home->moving_idx = (int)idx;
            home_rebuild(home);
            return true;
        }
        if (home->edit_mode)
        {
            home_open_item_menu(home, (int)idx, -1);
            return true;
        }
        const ui_home_item_t *it = &home->layout.items[idx];
        if (it->kind == UI_HOME_ITEM_APP)
            home_launch_app(it->app_id);
        else if (it->kind == UI_HOME_ITEM_WIDGET)
            home_launch_widget(it);
        else if (it->kind == UI_HOME_ITEM_FOLDER)
        {
            home->folder_sheet_page = 0;
            home_open_folder_sheet(home, it->folder_id, false);
        }
        return true;
    }

    /* Long-press on Grid Item */
    if (target <= HOME_ACT_MENU_ITEM_BASE && target > HOME_ACT_MENU_ITEM_BASE - (int)UI_HOME_MAX_ITEMS)
    {
        int idx = HOME_ACT_MENU_ITEM_BASE - target;
        home_open_item_menu(home, idx, -1);
        return true;
    }

    /* Tap / Long-press on Dock Slot */
    if (target <= HOME_ACT_OPEN_DOCK_BASE && target > HOME_ACT_OPEN_DOCK_BASE - (int)UI_HOME_DOCK_MAX)
    {
        unsigned slot = (unsigned)(HOME_ACT_OPEN_DOCK_BASE - target);
        if (slot < home->layout.dock_count) home_launch_app(home->layout.dock[slot]);
        return true;
    }
    if (target <= HOME_ACT_MENU_DOCK_BASE && target > HOME_ACT_MENU_DOCK_BASE - (int)UI_HOME_DOCK_MAX)
    {
        int slot = HOME_ACT_MENU_DOCK_BASE - target;
        home_open_item_menu(home, -1, slot);
        return true;
    }

    /* Edit Mode & Toolbar Actions */
    if (target == HOME_ACT_EDIT_ENTER)
    {
        popup_close();
        home->edit_mode = true;
        home->moving_idx = -1;
        home_rebuild(home);
        return true;
    }
    if (target == HOME_ACT_EDIT_EXIT)
    {
        popup_close();
        home->edit_mode = false;
        home->moving_idx = -1;
        home_rebuild(home);
        return true;
    }
    if (target == HOME_ACT_WIDGET_PICKER)
    {
        home->widget_picker_page = 0;
        home_open_widget_picker(home);
        return true;
    }
    if (target == HOME_ACT_DESKTOP_CFG)
    {
        home_open_desktop_settings(home);
        return true;
    }
    if (target == HOME_ACT_DRAWER_OPEN)
    {
        home->drawer_page = 0;
        home_open_drawer(home);
        return true;
    }
    if (target == HOME_ACT_MODE_SINGLE || target == HOME_ACT_MODE_DRAWER)
    {
        home->layout.mode = (target == HOME_ACT_MODE_DRAWER) ? UI_HOME_MODE_DRAWER : UI_HOME_MODE_SINGLE;
        home_save_layout(home);
        popup_close();
        home_rebuild(home);
        return true;
    }
    if (target == HOME_ACT_RESET_PRESET)
    {
        const char *ids[UI_HOME_MAX_ITEMS];
        unsigned count = 0;
        home_collect_catalog_ids(ids, UI_HOME_MAX_ITEMS, &count);
        ui_home_layout_init_preset(&home->layout, ids, count, NULL);
        home->page = 0;
        home->edit_mode = false;
        home->moving_idx = -1;
        home_save_layout(home);
        popup_close();
        home_rebuild(home);
        return true;
    }

    /* Contextual Item Actions */
    if (target == HOME_ACT_MOVE_START)
    {
        popup_close();
        home->edit_mode = true;
        home->moving_idx = home->selected_item_idx;
        home_rebuild(home);
        epd_app_toast(epd_get_str(home_move_hint), 2000);
        return true;
    }
    if (target == HOME_ACT_WIDGET_REMOVE)
    {
        popup_close();
        if (home->selected_item_idx >= 0 &&
            ui_home_layout_remove_item(&home->layout, (unsigned)home->selected_item_idx))
        {
            home_save_layout(home);
            home_rebuild(home);
        }
        return true;
    }
    if (target == HOME_ACT_WIDGET_RESIZE)
    {
        popup_close();
        if (home->selected_item_idx >= 0 && home->selected_item_idx < (int)home->layout.item_count)
        {
            const ui_home_item_t *it = &home->layout.items[home->selected_item_idx];
            uint8_t mask = widget_size_mask_for(home, it->app_id, it->widget_id);
            unsigned cur = bit_from_span(it->span_x, it->span_y);
            bool resized = false;
            for (unsigned step = 1; step < 4u; ++step)
            {
                unsigned nb = (cur + step) & 3u;
                if (!(mask & (1u << nb))) continue;
                uint8_t sx = 2, sy = 1;
                span_from_bit(nb, &sx, &sy);
                if (ui_home_layout_resize_widget(&home->layout, (unsigned)home->selected_item_idx, sx, sy))
                {
                    resized = true;
                    break;
                }
            }
            if (resized) { home_save_layout(home); home_rebuild(home); }
            else epd_app_toast(epd_get_str(home_folder_no_space), 1800);
        }
        return true;
    }
    if (target == HOME_ACT_FOLDER_TOGGLE)
    {
        popup_close();
        if (home->selected_item_idx >= 0)
        {
            if (ui_home_layout_folder_toggle_size(&home->layout, (unsigned)home->selected_item_idx))
            {
                home_save_layout(home);
                home_rebuild(home);
            }
            else epd_app_toast(epd_get_str(home_folder_no_space), 1800);
        }
        return true;
    }
    if (target == HOME_ACT_FOLDER_MANAGE)
    {
        if (home->selected_item_idx >= 0 && home->selected_item_idx < (int)home->layout.item_count)
        {
            uint16_t fid = home->layout.items[home->selected_item_idx].folder_id;
            home->folder_manage_page = 0;
            home_open_folder_sheet(home, fid, true);
        }
        return true;
    }
    if (target == HOME_ACT_FOLDER_RENAME)
    {
        if (home->selected_item_idx >= 0 && home->selected_item_idx < (int)home->layout.item_count)
            home_open_rename_sheet(home, home->layout.items[home->selected_item_idx].folder_id);
        return true;
    }
    if (target == HOME_ACT_FOLDER_DISSOLVE)
    {
        popup_close();
        if (home->selected_item_idx >= 0 && home->selected_item_idx < (int)home->layout.item_count)
        {
            if (ui_home_layout_folder_dissolve(&home->layout, home->layout.items[home->selected_item_idx].folder_id))
            {
                home_save_layout(home);
                home_rebuild(home);
            }
        }
        return true;
    }
    if (target == HOME_ACT_FOLDER_ADD_MENU)
    {
        home_open_folder_target_menu(home);
        return true;
    }
    if (target == HOME_ACT_FOLDER_NEW)
    {
        popup_close();
        uint16_t fid = 0;
        if (home->selected_item_idx >= 0 &&
            ui_home_layout_create_folder_from_app(&home->layout, (unsigned)home->selected_item_idx,
                                                  epd_get_str(home_folder_default), &fid))
        {
            home_save_layout(home);
            home_rebuild(home);
            home->folder_manage_page = 0;
            home_open_folder_sheet(home, fid, true);
        }
        return true;
    }
    if (target <= HOME_ACT_FOLDER_PICK_BASE && target > HOME_ACT_FOLDER_PICK_BASE - (int)UI_HOME_MAX_FOLDERS)
    {
        unsigned fidx = (unsigned)(HOME_ACT_FOLDER_PICK_BASE - target);
        popup_close();
        if (fidx < home->layout.folder_count && home->selected_app.id[0])
        {
            if (ui_home_layout_folder_add_app(&home->layout, home->layout.folders[fidx].id,
                                              home->selected_app.id))
            {
                home_save_layout(home);
                home_rebuild(home);
            }
        }
        return true;
    }

    /* Folder inner-app actions */
    if (target == HOME_ACT_FAPP_FRONT)
    {
        ui_home_layout_folder_move_front(&home->layout, home->open_folder_id, home->selected_folder_app);
        home_save_layout(home);
        home_rebuild(home);
        home_open_folder_sheet(home, home->open_folder_id, false);
        return true;
    }
    if (target == HOME_ACT_FAPP_REMOVE)
    {
        ui_home_layout_folder_remove_app(&home->layout, home->open_folder_id, home->selected_folder_app);
        home_save_layout(home);
        home_rebuild(home);
        if (ui_home_layout_find_folder_const(&home->layout, home->open_folder_id))
            home_open_folder_sheet(home, home->open_folder_id, false);
        else
            popup_close();
        return true;
    }
    if (target == HOME_ACT_FAPP_SETTINGS)
    {
        char id[UI_HOME_ID_CAPACITY];
        snprintf(id, sizeof(id), "%s", home->selected_folder_app);
        popup_close();
        home_open_settings(id);
        return true;
    }

    /* Dock Pin / Settings / Uninstall */
    if (target == HOME_ACT_PIN)
    {
        if (!home_selection_valid(home)) { popup_close(); home_resume(); return true; }
        char id[UI_HOME_ID_CAPACITY];
        snprintf(id, sizeof(id), "%s", home->selected_app.id);
        bool ok = ui_home_layout_dock_contains(&home->layout, id)
                  ? ui_home_layout_dock_unpin(&home->layout, id)
                  : ui_home_layout_dock_pin(&home->layout, id);
        popup_close();
        if (ok)
        {
            if (!home_save_layout(home)) popup_open_i18n(LV_EXT_STR_ID(platform_home_save_failed), NULL);
            home_rebuild(home);
        }
        return true;
    }
    if (target == HOME_ACT_SETTINGS)
    {
        if (!home_selection_valid(home) || !home->selected_app.has_settings) return true;
        char id[UI_HOME_ID_CAPACITY];
        snprintf(id, sizeof(id), "%s", home->selected_app.id);
        popup_close();
        if (!home_open_settings(id) && current && current->foreground)
            popup_open_i18n(LV_EXT_STR_ID(platform_app_open_failed), NULL);
        return true;
    }
    if (target == HOME_ACT_UNINSTALL)
    {
        if (!home_selection_valid(home) || home_builtin(home->selected_app.id) || app_installer_busy()) return true;
        popup_close();
        popup_confirm_i18n(LV_EXT_STR_ID(platform_remove_app), home->selected_app.name, HOME_ACT_REMOVE_CONFIRM);
        lv_obj_add_event_cb(current->popup, home_popup_outside, LV_EVENT_CLICKED, NULL);
        return true;
    }
    if (target == HOME_ACT_REMOVE_CONFIRM)
    {
        if (!home_selection_valid(home) || home_builtin(home->selected_app.id)) return true;
        popup_close();
        if (!app_installer_start_uninstall(home->selected_app.id, home->selected_app.volume, &home->ticket))
            popup_open_i18n(LV_EXT_STR_ID(platform_operation_failed), NULL);
        else
        {
            popup_open_i18n(LV_EXT_STR_ID(platform_uninstalling), NULL);
            object_visible(current->popup_button, false);
        }
        return true;
    }
    return false;
}

void home_create(lv_obj_t *screen)
{
    epd_app_header(screen);
    home_state_t *home = lv_malloc_zeroed(sizeof(*home));
    current->feature = home;
    if (!home)
    {
        centered_label_i18n(screen, LV_EXT_STR_ID(platform_no_memory), MARGIN, 300, CONTENT_WIDTH, ui_font_body());
        return;
    }
    home->page = saved_home_page;
    home->layout_external_rev = home_layout_external_rev;
    home->moving_idx = -1;
    home->drag_idx = -1;
    home->drag_hover_idx = -1;
    home->selected_item_idx = -1;
    home->selected_dock_idx = -1;

    lv_obj_remove_flag(screen, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(screen, LV_OBJ_FLAG_PRESS_LOCK | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(screen, home_gesture, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(screen, home_screen_touch, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(screen, home_screen_touch, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(screen, home_screen_touch, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(screen, home_screen_touch, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(screen, home_screen_touch, LV_EVENT_LONG_PRESSED, NULL);

    home->grid_layer = home_create_box(screen, 0, epd_ui_px(60), WIDTH, epd_ui_px(978));
    lv_obj_set_style_bg_opa(home->grid_layer, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(home->grid_layer, LV_OBJ_FLAG_CLICKABLE);

    current->home_pager = lv_obj_create(screen);
    epd_obj_init(current->home_pager);
    lv_obj_remove_flag(current->home_pager, LV_OBJ_FLAG_CLICKABLE);

    home->dock_bar = home_create_box(screen, epd_ui_px(16), epd_ui_px(1076), WIDTH - epd_ui_px(32), epd_ui_px(112));
    lv_obj_remove_flag(home->dock_bar, LV_OBJ_FLAG_CLICKABLE);

    home->edit_bar = home_create_box(screen, epd_ui_px(16), epd_ui_px(1076), WIDTH - epd_ui_px(32), epd_ui_px(112));
    lv_obj_remove_flag(home->edit_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(home->edit_bar, LV_OBJ_FLAG_HIDDEN);

    home_resume();
}

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE) && EPD_DEBUG_CONSOLE
static volatile int home_qa_req;

static void home_qa_apply(home_state_t *home)
{
    int req = home_qa_req;
    if (!req) return;
    home_qa_req = 0;
    if (req == 1) /* edit */
    {
        pending_page = HOME_ACT_EDIT_ENTER;
    }
    else if (req == 2) /* folder_demo: 1x1 mini folder + 2x2 large folder (10 apps -> 8 direct + 9th mini-cluster!) */
    {
        popup_close();
        home->edit_mode = false;
        home->moving_idx = -1;
        const char *ids[UI_HOME_MAX_ITEMS];
        unsigned cnt = 0;
        home_collect_catalog_ids(ids, UI_HOME_MAX_ITEMS, &cnt);
        ui_home_layout_init_preset(&home->layout, ids, cnt, NULL);
        /* Build a 2x2 Large Folder at (0, 2) with 10 app slots to exercise the 9th-slot 2x2 mini-cluster */
        home->layout.item_count = 0;
        /* Keep Row 0: Clock + Weather */
        ui_home_layout_add_widget(&home->layout, 0, "system", "clock", 2, 1);
        ui_home_layout_add_widget(&home->layout, 0, "weather", "current", 2, 1);
        /* Create 2x2 Large Folder at (0, 1) with 10 entries (cycling installed catalog if <10) */
        home->layout.folder_count = 0;
        ui_home_folder_t *lf = &home->layout.folders[home->layout.folder_count++];
        memset(lf, 0, sizeof(*lf));
        lf->id = 1;
        snprintf(lf->name, sizeof(lf->name), "常用工具");
        for (unsigned i = 0; i < 12u && cnt > 0; ++i)
            snprintf(lf->apps[lf->count++], UI_HOME_ID_CAPACITY, "%s", ids[i % cnt]);
        ui_home_item_t lit = {
            .kind = UI_HOME_ITEM_FOLDER, .page = 0, .col = 0, .row = 1, .span_x = 2, .span_y = 2, .folder_id = 1
        };
        home->layout.items[home->layout.item_count++] = lit;
        /* Create 1x1 Mini Folder at (2, 1) with 4 entries */
        ui_home_folder_t *sf = &home->layout.folders[home->layout.folder_count++];
        memset(sf, 0, sizeof(*sf));
        sf->id = 2;
        snprintf(sf->name, sizeof(sf->name), "影音阅读");
        for (unsigned i = 0; i < 4u && cnt > 0; ++i)
            snprintf(sf->apps[sf->count++], UI_HOME_ID_CAPACITY, "%s", ids[(i + 2u) % cnt]);
        ui_home_item_t sit = {
            .kind = UI_HOME_ITEM_FOLDER, .page = 0, .col = 2, .row = 1, .span_x = 1, .span_y = 1, .folder_id = 2
        };
        home->layout.items[home->layout.item_count++] = sit;
        /* Add 4x1 Books widget at Row 3 */
        ui_home_layout_add_widget(&home->layout, 0, "books", "now_reading", 4, 1);
        home->page = 0;
        home_rebuild(home);
    }
    else if (req == 3) /* reset */
    {
        pending_page = HOME_ACT_RESET_PRESET;
    }
}

static int home_qa_cmd(int argc, char **argv)
{
    if (argc < 2) { rt_kprintf("usage: home_qa <edit|folder_demo|reset>\n"); return 0; }
    if (!strcmp(argv[1], "edit")) home_qa_req = 1;
    else if (!strcmp(argv[1], "folder_demo")) home_qa_req = 2;
    else if (!strcmp(argv[1], "reset")) home_qa_req = 3;
    return 0;
}
MSH_CMD_EXPORT_ALIAS(home_qa_cmd, home_qa, Home launcher QA helper);
#endif
