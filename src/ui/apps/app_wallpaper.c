#include "ui_internal.h"
#include "platform/epd_app.h"
#include "platform/app_catalog.h"
#include "app_wallpaper.h"
#include "app_files.h"
#include "ui_settings_list.h"
#include "ui_shell.h"
#include "wallpaper.h"
#include "app_service.h"
#include "storage.h"

#define WALLPAPER_DEFAULT (-14000)
#define WALLPAPER_CHOOSE (-14001)
#define WALLPAPER_CURRENT (-14002)
#define WALLPAPER_STATUS (-14003)
#define WALLPAPER_FOLDER (-14004)
#define WALLPAPER_COVER_SECTION (-14005)
#define WALLPAPER_COVER_SYSTEM (-14006)
#define WALLPAPER_SYSTEM_SECTION (-14007)
#define WALLPAPER_COVER_APP_BASE (-14100)
#define WALLPAPER_COVER_MAX_APPS 16

typedef struct
{
    lv_obj_t *title, *body;
    ui_settings_list_t *list;
    uint32_t revision, catalog_revision, locale, scale;
    int32_t bottom;
    bool valid, busy;
    rt_err_t error;
    char cover_ids[WALLPAPER_COVER_MAX_APPS][GUI_APP_ID_MAX_LEN];
    unsigned cover_count;
} wallpaper_page_t;

static wallpaper_page_t *page(void)
{
    return current && current->id == UI_PAGE_WALLPAPER ? current->feature : NULL;
}

void wallpaper_page_restore_focus(void)
{
    wallpaper_page_t *view = page();
    if (view && !current->popup) ui_settings_list_set_group(view->list, current->group);
}

static void render(void)
{
    wallpaper_page_t *view = page();
    if (!view || !view->list || current->popup || !lv_refreshing_done()) return;
    app_catalog_refresh();
    wallpaper_status_t status;
    wallpaper_get_status(&status);
    uint32_t locale = epd_locale_revision(), scale = epd_ui_scale_revision();
    uint32_t cat_rev = app_catalog_revision();
    int32_t bottom = LV_MIN(ui_shell_content_bottom(), lv_obj_get_height(current->screen));
    if (view->valid && view->revision == status.revision && view->busy == status.busy &&
        view->catalog_revision == cat_rev &&
        view->locale == locale && view->scale == scale && view->bottom == bottom) return;

    int32_t width = lv_obj_get_width(current->screen);
    int32_t top = SETTINGS_TITLE_Y + ui_font_settings_title()->line_height + epd_ui_px(32);
    lv_obj_set_style_text_font(view->title, ui_font_settings_title(), 0);
    lv_obj_set_pos(view->title, SETTINGS_TITLE_X, SETTINGS_TITLE_Y);
    lv_obj_set_size(view->title, LV_MAX(1, width - SETTINGS_TITLE_X - MARGIN), ui_font_settings_title()->line_height);
    text_update(view->title, epd_get_str(wallpaper_title));
    lv_obj_set_pos(view->body, 0, top);
    lv_obj_set_size(view->body, width, LV_MAX(1, bottom - top));
    if (!ui_settings_list_refresh_fonts(view->list, ui_font_settings_body(), ui_font_settings_value())) return;

    char active_source[32] = "";
    wallpaper_get_cover_source(active_source, sizeof(active_source));

    bool enabled = status.ready && !status.busy;
    ui_settings_list_row_t rows[10 + WALLPAPER_COVER_MAX_APPS];
    memset(rows, 0, sizeof(rows));
    size_t count = 0;

    /* Sleep Cover Source Section (System Wallpaper or any "sleep_cover": true .sap) */
    rows[count++] = (ui_settings_list_row_t){
        .key = WALLPAPER_COVER_SECTION, .kind = UI_SETTINGS_ROW_SECTION,
        .title = epd_get_str(wallpaper_cover_source), .enabled = true
    };
    rows[count++] = (ui_settings_list_row_t){
        .key = WALLPAPER_COVER_SYSTEM, .kind = UI_SETTINGS_ROW_CHOICE,
        .title = epd_get_str(wallpaper_cover_system),
        .value = status.rotation ? epd_get_str(wallpaper_rotation) :
                 status.custom ? epd_get_str(wallpaper_custom) : epd_get_str(wallpaper_default),
        .enabled = enabled, .checked = active_source[0] == '\0'
    };

    view->cover_count = 0;
    for (unsigned i = 0; i < app_catalog_count() && view->cover_count < WALLPAPER_COVER_MAX_APPS; ++i)
    {
        const epd_app_entry_t *entry = app_catalog_get(i);
        if (!entry || !entry->sleep_cover) continue;
        unsigned idx = view->cover_count++;
        snprintf(view->cover_ids[idx], sizeof(view->cover_ids[idx]), "%s", entry->id);
        rows[count++] = (ui_settings_list_row_t){
            .key = WALLPAPER_COVER_APP_BASE - (int)idx,
            .kind = UI_SETTINGS_ROW_CHOICE,
            .title = entry->name[0] ? entry->name : entry->id,
            .value = epd_get_str(wallpaper_cover_app_hint),
            .enabled = enabled,
            .checked = !strcmp(active_source, entry->id)
        };
    }

    rows[count++] = (ui_settings_list_row_t){
        .key = WALLPAPER_SYSTEM_SECTION, .kind = UI_SETTINGS_ROW_SECTION,
        .title = epd_get_str(wallpaper_system_section), .enabled = true
    };
    rows[count++] = (ui_settings_list_row_t){
        .key = WALLPAPER_DEFAULT, .kind = UI_SETTINGS_ROW_CHOICE,
        .title = epd_get_str(wallpaper_default),
        .enabled = enabled, .checked = !status.custom && !status.rotation
    };
    rows[count++] = (ui_settings_list_row_t){
        .key = WALLPAPER_CHOOSE, .kind = UI_SETTINGS_ROW_LINK,
        .title = epd_get_str(wallpaper_choose), .enabled = enabled
    };
    rows[count++] = (ui_settings_list_row_t){
        .key = WALLPAPER_FOLDER, .kind = UI_SETTINGS_ROW_LINK,
        .title = epd_get_str(wallpaper_choose_folder), .enabled = enabled
    };
    if (status.busy || !status.ready)
    {
        rows[count++] = (ui_settings_list_row_t){
            .key = WALLPAPER_STATUS, .kind = UI_SETTINGS_ROW_INFO,
            .title = epd_get_str(wallpaper_status), .value = epd_get_str(wallpaper_processing),
            .enabled = true
        };
    }
    else if (status.error || view->error)
    {
        rows[count++] = (ui_settings_list_row_t){
            .key = WALLPAPER_STATUS, .kind = UI_SETTINGS_ROW_INFO,
            .title = epd_get_str(wallpaper_status), .value = epd_get_str(wallpaper_failed),
            .enabled = true
        };
    }

    if (!ui_settings_list_set_rows(view->list, rows, count)) return;
    ui_settings_list_set_group(view->list, current->group);
    view->revision = status.revision;
    view->catalog_revision = cat_rev;
    view->busy = status.busy;
    view->locale = locale;
    view->scale = scale;
    view->bottom = bottom;
    view->valid = true;
}

static void selected(int key, void *context)
{
    if (current == context && current->foreground && !current->popup && !ui_shell_modal_visible() &&
        !storage_changing() && pending_page == NAV_IDLE) pending_page = key;
}

static bool image_selected(const char *path, void *context)
{
    (void)context;
    rt_err_t error = wallpaper_import(path);
    if (error != RT_EOK)
    {
        popup_open_i18n(LV_EXT_STR_ID(wallpaper_failed), NULL);
        return false;
    }
    return true;
}

static bool folder_selected(const char *path, void *context)
{
    (void)context;
    if (wallpaper_import_folder(path) == RT_EOK) return true;
    popup_open_i18n(LV_EXT_STR_ID(wallpaper_failed), NULL);
    return false;
}

static void changed(uint32_t events, void *context)
{
    (void)events;
    if (current == context && current->foreground) render();
}

void wallpaper_page_create(lv_obj_t *screen)
{
    wallpaper_page_t *view = lv_malloc_zeroed(sizeof(*view));
    if (!view) return;
    current->feature = view;
    view->title = page_title_create(screen, LV_EXT_STR_ID(wallpaper_title), ui_font_settings_title());
    view->body = lv_obj_create(screen);
    epd_obj_init(view->body);
    view->list = ui_settings_list_create(view->body, ui_font_settings_body(), ui_font_settings_value(), selected, current);
    epd_app_ui_listen(screen, EPD_SERVICE_UI_WALLPAPER | EPD_SERVICE_UI_SETTINGS |
                      EPD_SERVICE_UI_DISPLAY, changed, current);
    if (!wallpaper_init()) view->error = -RT_EIO;
    render();
}

void wallpaper_page_resume(void)
{
    wallpaper_page_t *view = page();
    if (!view) return;
    view->valid = false;
    render();
}

void wallpaper_page_pause(void)
{
}

void wallpaper_page_stop(void)
{
    if (current) files_picker_cancel(current->screen);
    wallpaper_page_t *view = page();
    if (!view) return;
    epd_app_ui_listen(current->screen, 0, NULL, NULL);
    if (view->list) ui_settings_list_destroy(view->list);
    lv_free(view);
    current->feature = NULL;
}

bool wallpaper_page_action(int *target)
{
    wallpaper_page_t *view = page();
    if (!view || current->popup) return false;
    int t = *target;
    if (t == WALLPAPER_COVER_SYSTEM)
    {
        view->error = wallpaper_set_cover_source("");
        view->valid = false;
        if (view->error) popup_open_i18n(LV_EXT_STR_ID(wallpaper_failed), NULL);
        render();
        return true;
    }
    if (t <= WALLPAPER_COVER_APP_BASE && t > WALLPAPER_COVER_APP_BASE - (int)view->cover_count)
    {
        unsigned idx = (unsigned)(WALLPAPER_COVER_APP_BASE - t);
        view->error = wallpaper_set_cover_source(view->cover_ids[idx]);
        view->valid = false;
        if (view->error) popup_open_i18n(LV_EXT_STR_ID(wallpaper_failed), NULL);
        render();
        return true;
    }
    if (t != WALLPAPER_DEFAULT && t != WALLPAPER_CHOOSE && t != WALLPAPER_FOLDER) return false;
    if (t == WALLPAPER_DEFAULT) view->error = wallpaper_use_default();
    else if (t == WALLPAPER_FOLDER) view->error = files_picker_open_folder(folder_selected, NULL) ? RT_EOK : -RT_EIO;
    else view->error = files_picker_open(image_selected, NULL) ? RT_EOK : -RT_EIO;
    view->valid = false;
    if (view->error) popup_open_i18n(LV_EXT_STR_ID(wallpaper_failed), NULL);
    render();
    return true;
}
