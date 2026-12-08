#include "storage_internal.h"
#include "ui_internal.h"
#include "bloom_style.h"
#include "platform/epd_app.h"
#include "platform/epd_keyboard.h"
#include "platform/app_installer.h"
#include "app_service.h"
#include "app_files.h"
#include "file_page_index.h"
#include "epd_memory.h"
#include "ui_shell.h"
#include "storage.h"
#include "system_time.h"
#include "platform/app_content.h"
#include "platform/app_catalog.h"
#include "platform/epd_file_picker.h"
#include <rtm.h>
#include <dfs_posix.h>
#include <time.h>
#include <ctype.h>

#define FILE_ROWS FILE_PAGE_ROWS
#define FILE_ROW_BASE (-520)
#define FILE_PREVIOUS (-530)
#define FILE_NEXT (-531)
#define FILE_PICK_FOLDER (-532)
#define FILE_FILTER_COUNT 5u
#define FILE_FILTER_BASE (-540)   /* -540..-544: all, books, images, audio, apps */
#define FILE_MENU_ROW_BASE (-550) /* -550..-559: long-press row */
#define FILE_ACT_OPEN (-561)
#define FILE_ACT_INSTALL (-562)
#define FILE_ACT_WALLPAPER (-563)
#define FILE_ACT_RENAME (-564)
#define FILE_ACT_DELETE (-565)
#define FILE_SHEET_CLOSE (-566)
#define FILE_ACT_DETAILS (-567)

typedef enum {
    FTYPE_OTHER = 0,
    FTYPE_DIR,
    FTYPE_BOOK,
    FTYPE_IMAGE,
    FTYPE_AUDIO,
    FTYPE_SAP
} file_kind_t;

typedef struct files_view
{
    char path[STORAGE_PATH_MAX];
    char names[FILE_ROWS][256];
    bool directories[FILE_ROWS], readable[FILE_ROWS];
    file_kind_t kinds[FILE_ROWS];
    rt_err_t popup_error;
    uint32_t error_popup_serial;
    unsigned first, count, page_rows;
    uint8_t filter, indexed_filter;
    bool more;
    bool choosing;
    char selected[STORAGE_PATH_MAX];
    app_content_handler_t handlers[FILE_ROWS];
    unsigned handler_first;
    uint32_t card_session;
    lv_obj_t *rows[FILE_ROWS], *icons[FILE_ROWS], *labels[FILE_ROWS], *details[FILE_ROWS];
    lv_obj_t *vol_cards[STORAGE_COUNT], *vol_titles[STORAGE_COUNT], *vol_vals[STORAGE_COUNT];
    lv_obj_t *vol_pcts[STORAGE_COUNT], *vol_bars[STORAGE_COUNT], *vol_fills[STORAGE_COUNT];
    lv_obj_t *filter_bar, *filter_btns[FILE_FILTER_COUNT];
    lv_obj_t *title, *breadcrumb_btn, *breadcrumb, *empty, *previous, *next, *pager_lbl, *select_folder;
    lv_obj_t *action_sheet, *delete_btn, *rename_input, *rename_kb;
    char action_name[256], action_path[STORAGE_PATH_MAX];
    file_kind_t action_kind;
    unsigned action_row;
    bool action_is_dir;
    bool delete_armed;
    bool swipe_tracking;
    int32_t swipe_x, swipe_y;
    lv_obj_t *volumes_body;
    bool picker, pick_json, pick_folder;
    char pick_extensions[96];
    files_picker_callback_t pick;
    void *pick_context;
    lv_obj_t *pick_owner;
    uint32_t storage_revision;
    char indexed_path[STORAGE_PATH_MAX];
    uint32_t indexed_revision, indexed_session;
    char indexed_extensions[96];
    unsigned indexed_rows;
    bool indexed_picker, indexed_json, paused, page_failed;
    DIR *cursor;
    file_page_cache_t *cache;
    struct files_view *next_view;
} files_view_t;

static files_view_t *active_picker;
static files_view_t *file_views;

static bool files_name_eq_ci(const char *a, const char *b)
{
    while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { ++a; ++b; }
    return !*a && !*b;
}

static bool files_private_entry(const char *path, const char *name)
{
    if (!strcmp(path, STORAGE_SD_ROOT))
        return files_name_eq_ci(name, ".portal-sap") || files_name_eq_ci(name, ".epd");
    if (!strcmp(path, STORAGE_FLASH_ROOT))
        return files_name_eq_ci(name, ".portal-sap");
    return false;
}

static const lv_font_t *files_title_font(void)
{ return current->id == UI_PAGE_FILES ? ui_font_title() : ui_font_settings_title(); }
static const lv_font_t *files_body_font(void)
{ return current->id == UI_PAGE_FILES ? ui_font_body() : ui_font_settings_body(); }
static const lv_font_t *files_value_font(void)
{ return current->id == UI_PAGE_FILES ? ui_font_small() : ui_font_settings_value(); }
static int32_t files_title_x(void)
{ return current->id == UI_PAGE_FILES ? PAGE_TITLE_X : SETTINGS_TITLE_X; }
static int32_t files_title_y(void)
{ return current->id == UI_PAGE_FILES ? PAGE_TITLE_Y : SETTINGS_TITLE_Y; }

void files_restore_focus(void)
{
    if (!current || current->popup ||
        (current->id != UI_PAGE_FILES && current->id != UI_PAGE_STORAGE &&
         current->id != UI_PAGE_FILE_PICKER)) return;
}

static void picker_owner_deleted(lv_event_t *event)
{
    files_view_t *view = lv_event_get_user_data(event);
    view->pick_owner = NULL;
    view->pick = NULL;
    view->pick_context = NULL;
}

static void picker_detach(files_view_t *view)
{
    if (view->pick_owner)
        lv_obj_remove_event_cb_with_user_data(view->pick_owner, picker_owner_deleted, view);
    view->pick_owner = NULL;
    view->pick = NULL;
    view->pick_context = NULL;
}

void files_picker_cancel(lv_obj_t *owner)
{
    if (active_picker && active_picker->pick_owner == owner) picker_detach(active_picker);
}

static bool ext_eq(const char *ext, const char *want)
{
    while (*ext && *want)
    {
        if (tolower((unsigned char)*ext) != tolower((unsigned char)*want)) return false;
        ++ext; ++want;
    }
    return !*ext && !*want;
}

static file_kind_t classify_entry(const char *name, bool is_dir)
{
    if (is_dir) return FTYPE_DIR;
    const char *ext = strrchr(name, '.');
    if (!ext) return FTYPE_OTHER;
    if (ext_eq(ext, ".epub") || ext_eq(ext, ".txt") || ext_eq(ext, ".mobi") ||
        ext_eq(ext, ".md") || ext_eq(ext, ".markdown") || ext_eq(ext, ".pdf"))
        return FTYPE_BOOK;
    if (ext_eq(ext, ".png") || ext_eq(ext, ".jpg") || ext_eq(ext, ".jpeg") || ext_eq(ext, ".bmp"))
        return FTYPE_IMAGE;
    if (ext_eq(ext, ".mp3") || ext_eq(ext, ".wav") || ext_eq(ext, ".flac") ||
        ext_eq(ext, ".ogg") || ext_eq(ext, ".m4a") || ext_eq(ext, ".aac"))
        return FTYPE_AUDIO;
    if (ext_eq(ext, ".sap"))
        return FTYPE_SAP;
    return FTYPE_OTHER;
}

static bool filter_accepts(uint8_t filter, const char *name, bool is_dir)
{
    if (!filter || is_dir) return true;
    file_kind_t k = classify_entry(name, false);
    if (filter == 1u) return k == FTYPE_BOOK;
    if (filter == 2u) return k == FTYPE_IMAGE;
    if (filter == 3u) return k == FTYPE_AUDIO;
    if (filter == 4u) return k == FTYPE_SAP;
    return true;
}

/* Crisp geometric vector icons for volumes & 5 file types (ZERO EMOJI!) */
static void draw_volume_emblem(lv_event_t *event)
{
    unsigned vol = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &a);
    lv_layer_t *layer = lv_event_get_layer(event);
    int32_t cx = (a.x1 + a.x2) / 2, cy = (a.y1 + a.y2) / 2;
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_opa = LV_OPA_TRANSP;
    r.border_color = BLOOM_COLOR_INK;
    r.border_width = 2;
    r.radius = epd_ui_px(4);
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.color = BLOOM_COLOR_INK;
    l.width = 2;
    l.round_start = 1;
    l.round_end = 1;
    if (vol == STORAGE_FLASH)
    {
        /* Flash IC chip silhouette */
        int32_t hs = epd_ui_px(10);
        lv_area_t box = {cx - hs, cy - hs, cx + hs, cy + hs};
        lv_draw_rect(layer, &r, &box);
        for (int i = -1; i <= 1; ++i)
        {
            int32_t off = i * epd_ui_px(6);
            l.p1 = (lv_point_precise_t){cx + off, cy - hs - epd_ui_px(5)}; l.p2 = (lv_point_precise_t){cx + off, cy - hs}; lv_draw_line(layer, &l);
            l.p1 = (lv_point_precise_t){cx + off, cy + hs}; l.p2 = (lv_point_precise_t){cx + off, cy + hs + epd_ui_px(5)}; lv_draw_line(layer, &l);
            l.p1 = (lv_point_precise_t){cx - hs - epd_ui_px(5), cy + off}; l.p2 = (lv_point_precise_t){cx - hs, cy + off}; lv_draw_line(layer, &l);
            l.p1 = (lv_point_precise_t){cx + hs, cy + off}; l.p2 = (lv_point_precise_t){cx + hs + epd_ui_px(5), cy + off}; lv_draw_line(layer, &l);
        }
    }
    else
    {
        /* TF / SD Card outline with top-right notch & contact pins */
        int32_t hw = epd_ui_px(10), hh = epd_ui_px(13);
        lv_area_t box = {cx - hw, cy - hh, cx + hw, cy + hh};
        lv_draw_rect(layer, &r, &box);
        for (int i = 0; i < 3; ++i)
        {
            int32_t px = cx - epd_ui_px(5) + i * epd_ui_px(5);
            l.p1 = (lv_point_precise_t){px, cy - hh + epd_ui_px(4)};
            l.p2 = (lv_point_precise_t){px, cy - hh + epd_ui_px(10)};
            lv_draw_line(layer, &l);
        }
    }
}

static void draw_file_kind_icon(lv_event_t *event)
{
    files_view_t *view = current ? current->feature : NULL;
    unsigned idx = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (!view || idx >= FILE_ROWS) return;
    file_kind_t k = view->choosing ? FTYPE_SAP : view->kinds[idx];
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &a);
    lv_layer_t *layer = lv_event_get_layer(event);
    int32_t cx = (a.x1 + a.x2) / 2, cy = (a.y1 + a.y2) / 2;

    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_opa = LV_OPA_TRANSP;
    r.border_color = BLOOM_COLOR_INK;
    r.border_width = 2;
    r.radius = epd_ui_px(4);

    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.color = BLOOM_COLOR_INK;
    l.width = 2;
    l.round_start = 1;
    l.round_end = 1;

    if (k == FTYPE_DIR)
    {
        lv_area_t tab = {cx - epd_ui_px(13), cy - epd_ui_px(11), cx - epd_ui_px(2), cy - epd_ui_px(5)};
        lv_draw_rect(layer, &r, &tab);
        lv_area_t body = {cx - epd_ui_px(13), cy - epd_ui_px(6), cx + epd_ui_px(13), cy + epd_ui_px(11)};
        r.bg_color = BLOOM_COLOR_PAPER; r.bg_opa = LV_OPA_COVER;
        lv_draw_rect(layer, &r, &body);
    }
    else if (k == FTYPE_BOOK)
    {
        lv_area_t box = {cx - epd_ui_px(10), cy - epd_ui_px(12), cx + epd_ui_px(10), cy + epd_ui_px(12)};
        lv_draw_rect(layer, &r, &box);
        l.p1 = (lv_point_precise_t){cx - epd_ui_px(5), cy - epd_ui_px(11)};
        l.p2 = (lv_point_precise_t){cx - epd_ui_px(5), cy + epd_ui_px(11)};
        lv_draw_line(layer, &l);
        l.p1 = (lv_point_precise_t){cx - epd_ui_px(1), cy - epd_ui_px(4)};
        l.p2 = (lv_point_precise_t){cx + epd_ui_px(6), cy - epd_ui_px(4)};
        lv_draw_line(layer, &l);
        l.p1 = (lv_point_precise_t){cx - epd_ui_px(1), cy + epd_ui_px(2)};
        l.p2 = (lv_point_precise_t){cx + epd_ui_px(5), cy + epd_ui_px(2)};
        lv_draw_line(layer, &l);
    }
    else if (k == FTYPE_IMAGE)
    {
        lv_area_t box = {cx - epd_ui_px(12), cy - epd_ui_px(10), cx + epd_ui_px(12), cy + epd_ui_px(10)};
        lv_draw_rect(layer, &r, &box);
        l.p1 = (lv_point_precise_t){cx - epd_ui_px(9), cy + epd_ui_px(7)};
        l.p2 = (lv_point_precise_t){cx - epd_ui_px(2), cy - epd_ui_px(1)};
        lv_draw_line(layer, &l);
        l.p1 = l.p2; l.p2 = (lv_point_precise_t){cx + epd_ui_px(3), cy + epd_ui_px(4)}; lv_draw_line(layer, &l);
        l.p1 = l.p2; l.p2 = (lv_point_precise_t){cx + epd_ui_px(8), cy - epd_ui_px(2)}; lv_draw_line(layer, &l);
    }
    else if (k == FTYPE_AUDIO)
    {
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.color = BLOOM_COLOR_INK; arc.width = 2; arc.radius = (uint16_t)epd_ui_px(4);
        arc.start_angle = 0; arc.end_angle = 360;
        arc.center.x = cx - epd_ui_px(6); arc.center.y = cy + epd_ui_px(7); lv_draw_arc(layer, &arc);
        arc.center.x = cx + epd_ui_px(6); arc.center.y = cy + epd_ui_px(5); lv_draw_arc(layer, &arc);
        l.p1 = (lv_point_precise_t){cx - epd_ui_px(2), cy + epd_ui_px(7)};
        l.p2 = (lv_point_precise_t){cx - epd_ui_px(2), cy - epd_ui_px(8)}; lv_draw_line(layer, &l);
        l.p1 = (lv_point_precise_t){cx + epd_ui_px(10), cy + epd_ui_px(5)};
        l.p2 = (lv_point_precise_t){cx + epd_ui_px(10), cy - epd_ui_px(10)}; lv_draw_line(layer, &l);
        l.p1 = (lv_point_precise_t){cx - epd_ui_px(2), cy - epd_ui_px(8)};
        l.p2 = (lv_point_precise_t){cx + epd_ui_px(10), cy - epd_ui_px(10)}; lv_draw_line(layer, &l);
    }
    else if (k == FTYPE_SAP)
    {
        /* Crisp app package box + center cross */
        lv_area_t box = {cx - epd_ui_px(11), cy - epd_ui_px(11), cx + epd_ui_px(11), cy + epd_ui_px(11)};
        r.radius = epd_ui_px(6);
        lv_draw_rect(layer, &r, &box);
        l.p1 = (lv_point_precise_t){cx - epd_ui_px(5), cy}; l.p2 = (lv_point_precise_t){cx + epd_ui_px(5), cy}; lv_draw_line(layer, &l);
        l.p1 = (lv_point_precise_t){cx, cy - epd_ui_px(5)}; l.p2 = (lv_point_precise_t){cx, cy + epd_ui_px(5)}; lv_draw_line(layer, &l);
    }
    else
    {
        /* Generic document page */
        lv_area_t box = {cx - epd_ui_px(9), cy - epd_ui_px(12), cx + epd_ui_px(9), cy + epd_ui_px(12)};
        lv_draw_rect(layer, &r, &box);
        l.p1 = (lv_point_precise_t){cx - epd_ui_px(5), cy - epd_ui_px(3)}; l.p2 = (lv_point_precise_t){cx + epd_ui_px(5), cy - epd_ui_px(3)}; lv_draw_line(layer, &l);
        l.p1 = (lv_point_precise_t){cx - epd_ui_px(5), cy + epd_ui_px(3)}; l.p2 = (lv_point_precise_t){cx + epd_ui_px(3), cy + epd_ui_px(3)}; lv_draw_line(layer, &l);
    }
}

static bool picker_image(const char *name)
{
    const char *extension = strrchr(name, '.');
    if (!extension || strlen(extension) >= 6) return false;
    char lower[6];
    unsigned i = 0;
    do { lower[i] = (char)tolower((unsigned char)extension[i]); } while (extension[i++]);
    return !strcmp(lower, ".png") || !strcmp(lower, ".jpg") || !strcmp(lower, ".jpeg");
}

static bool picker_accepts(const files_view_t *view, const char *name)
{
    if(view->pick_extensions[0]){
        const char *ext=strrchr(name,'.');if(!ext)return false;
        for(const char *p=view->pick_extensions;*p;){const char *end=strchr(p,';');size_t n=end?(size_t)(end-p):strlen(p);
            if(strlen(ext)==n){size_t i=0;while(i<n&&tolower((unsigned char)ext[i])==tolower((unsigned char)p[i]))++i;if(i==n)return true;}
            if(!end)break;p=end+1;
        }return false;
    }
    if (!view->pick_json) return picker_image(name);
    const char *extension = strrchr(name, '.');
    if (!extension || strlen(extension) != 5) return false;
    return extension[0] == '.' && tolower((unsigned char)extension[1]) == 'j' &&
        tolower((unsigned char)extension[2]) == 's' && tolower((unsigned char)extension[3]) == 'o' &&
        tolower((unsigned char)extension[4]) == 'n';
}

/* All view/cursor ownership changes run on the UI thread. */
static void files_track(files_view_t *view)
{ view->next_view = file_views; file_views = view; }
static void files_cursor_close(files_view_t *view)
{
    if (view->cursor) {
        storage_lock(); closedir(view->cursor); storage_unlock(); view->cursor = NULL;
    }
    if (view->cache) {
        view->cache->next_row = 0; view->cache->pending = false; view->cache->eof = false;
    }
}
static void files_cache_reset(files_view_t *view)
{
    files_cursor_close(view);
    if (view->cache) memset(view->cache, 0, sizeof(*view->cache));
}
static void files_dispose(files_view_t *view)
{
    files_cursor_close(view);
    files_view_t **link = &file_views;
    while (*link && *link != view) link = &(*link)->next_view;
    if (*link) *link = view->next_view;
    epd_app_free(view->cache); view->cache = NULL;
}
static void files_sheet_close(files_view_t *view);
void files_pause(void)
{
    files_view_t *view = current->feature;
    if (view) { files_sheet_close(view); view->paused = true; files_cursor_close(view); }
}
void files_release_storage(void)
{
    for (files_view_t *view = file_views; view; view = view->next_view) files_cursor_close(view);
}
static storage_volume_t files_volume(const files_view_t *view)
{ return !strcmp(storage_path_root(view->path), STORAGE_SD_ROOT) ? STORAGE_SD : STORAGE_FLASH; }
/* Caller holds storage_lock, including on cache hits and before each I/O. */
static bool files_cursor_valid(const files_view_t *view)
{
    return !view->paused && !storage_changing() && !storage_release_requested() &&
        storage_session_valid(files_volume(view), view->indexed_session) &&
        view->indexed_revision == storage_directory_revision(view->path);
}
static bool files_cache_prepare(files_view_t *view)
{
    if (view->paused) return false;
    storage_lock();
    storage_volume_t volume = files_volume(view);
    uint32_t session = volume == STORAGE_SD ? storage_card_session() : 0;
    uint32_t revision = storage_directory_revision(view->path);
    bool available = !storage_changing() && !storage_release_requested() && storage_available(volume);
    storage_unlock();
    if (!available) { files_cursor_close(view); return false; }
    if (strcmp(view->indexed_path, view->path) || view->indexed_session != session ||
        view->indexed_revision != revision || view->indexed_rows != view->page_rows ||
        view->indexed_picker != view->picker || view->indexed_json != view->pick_json ||
        view->indexed_filter != view->filter ||
        strcmp(view->indexed_extensions, view->pick_extensions)) {
        files_cache_reset(view); view->first = 0;
        snprintf(view->indexed_path, sizeof(view->indexed_path), "%s", view->path);
        strcpy(view->indexed_extensions, view->pick_extensions);
        view->indexed_session = session; view->indexed_revision = revision;
        view->indexed_rows = view->page_rows; view->indexed_picker = view->picker;
        view->indexed_json = view->pick_json; view->indexed_filter = view->filter;
    }
    if (view->picker) view->card_session = session;
    if (!view->cache) {
        view->cache = epd_app_alloc(sizeof(*view->cache), EPD_APP_PSRAM);
        if (!view->cache) return false;
        memset(view->cache, 0, sizeof(*view->cache));
    }
    return view->page_rows && view->page_rows <= FILE_PAGE_ROWS;
}
static bool files_stat_entry(files_view_t *view, file_page_entry_t *entry)
{
    char path[STORAGE_PATH_MAX]; struct stat info;
    int length = snprintf(path, sizeof(path), "%s/%s", view->path, entry->name);
    if (length <= 0 || (size_t)length >= sizeof(path)) return false;
    storage_lock();
    bool valid = files_cursor_valid(view) && stat(path, &info) == 0;
    storage_unlock();
    if (!valid) return false;
    entry->directory = S_ISDIR(info.st_mode); entry->size = (uint64_t)info.st_size;
    return true;
}
/* 1: accepted entry, 0: EOF, -1: unavailable/read/stat failure. */
static int files_read_entry(files_view_t *view, file_page_entry_t *out)
{
    for (;;) {
        storage_lock();
        if (!files_cursor_valid(view)) { storage_unlock(); return -1; }
        rt_set_errno(0);
        struct dirent *entry = readdir(view->cursor);
        int error = rt_get_errno();
        if (entry) snprintf(out->name, sizeof(out->name), "%s", entry->d_name);
        storage_unlock();
        if (!entry) return error ? -1 : 0;
        if (!strcmp(out->name, ".") || !strcmp(out->name, "..") || files_private_entry(view->path, out->name)) continue;
        if (!files_stat_entry(view, out)) return -1;
        if (view->picker && !out->directory &&
            (view->pick_folder || !picker_accepts(view, out->name))) continue;
        if (!view->picker && !filter_accepts(view->filter, out->name, out->directory)) continue;
        return 1;
    }
}
static int files_take_entry(files_view_t *view, file_page_entry_t *out)
{
    file_page_cache_t *cache = view->cache;
    if (cache->pending) {
        *out = cache->lookahead; cache->pending = false;
        if (!files_stat_entry(view, out)) return -1;
        ++cache->next_row; return 1;
    }
    if (cache->eof) return 0;
    int result = files_read_entry(view, out);
    if (result > 0) ++cache->next_row;
    if (!result) cache->eof = true;
    return result;
}
static file_page_t *files_load_page(files_view_t *view)
{
    if (!files_cache_prepare(view)) return NULL;
    file_page_cache_t *cache = view->cache;
    storage_lock(); bool valid = files_cursor_valid(view); storage_unlock();
    if (!valid) { files_cache_reset(view); return NULL; }
    file_page_t *page = file_page_find(cache, view->first);
    if (page) {
        /* File writes do not change directory membership. Refresh only the
         * displayed entries, preserving the cursor and cached row positions. */
        for (unsigned i = 0; i < page->count; ++i)
            if (!files_stat_entry(view, &page->entries[i])) goto failed;
        storage_lock(); valid = files_cursor_valid(view); storage_unlock();
        if (!valid) goto failed;
        return page;
    }
    /* A cold/backward miss or a paused cursor needs at most one rescan from
     * the beginning. Retain the preceding 15 pages for subsequent back steps. */
    if (!view->cursor || cache->next_row > view->first) {
        files_cursor_close(view);
        storage_lock();
        if (files_cursor_valid(view)) view->cursor = opendir(view->path);
        storage_unlock();
        if (!view->cursor) return NULL;
    }
    for (;;) {
        unsigned first = cache->next_row, rows = view->page_rows;
        if (first < view->first && view->first - first < rows) rows = view->first - first;
        page = file_page_begin(cache, first);
        while (page->count < rows) {
            int result = files_take_entry(view, &page->entries[page->count]);
            if (result < 0) goto failed;
            if (!result) break;
            ++page->count;
        }
        if (!cache->pending && !cache->eof) {
            int result = files_read_entry(view, &cache->lookahead);
            if (result < 0) goto failed;
            cache->pending = result > 0; cache->eof = result == 0;
        }
        page->more = cache->pending;
        storage_lock(); valid = files_cursor_valid(view); storage_unlock();
        if (!valid) goto failed;
        page->valid = true;
        if (first == view->first || !page->more) {
            /* A request past EOF returns the final page, never an invented row. */
            view->first = first;
            if (!page->more) files_cursor_close(view);
            return page;
        }
    }
failed:
    files_cache_reset(view);
    return NULL;
}
static void files_format_breadcrumb(const char *path, char *out, size_t cap)
{
    if (!strncmp(path, STORAGE_SD_ROOT, strlen(STORAGE_SD_ROOT)))
    {
        const char *rest = path + strlen(STORAGE_SD_ROOT);
        snprintf(out, cap, "%s%s", epd_get_str(platform_card), rest[0] ? rest : "");
    }
    else if (!strncmp(path, STORAGE_FLASH_ROOT, strlen(STORAGE_FLASH_ROOT)))
    {
        const char *rest = path + strlen(STORAGE_FLASH_ROOT);
        snprintf(out, cap, "%s%s", epd_get_str(platform_internal_space), rest[0] ? rest : "");
    }
    else
    {
        snprintf(out, cap, "%s", path);
    }
}

static void files_render_directory(files_view_t *view)
{
    char bc[STORAGE_PATH_MAX + 32];
    files_format_breadcrumb(view->path, bc, sizeof(bc));
    text_update(view->breadcrumb, bc);
    view->count = 0; view->more = false;
    file_page_t *page = files_load_page(view);
    view->page_failed = page == NULL;
    if (!page) {
        text_update(view->empty, epd_get_str(platform_operation_failed));
        return;
    }
    view->count = page->count; view->more = page->more;
    for (unsigned i = 0; i < page->count; ++i) {
        const file_page_entry_t *entry = &page->entries[i]; char size[32];
        strcpy(view->names[i], entry->name); view->directories[i] = entry->directory; view->readable[i] = true;
        view->kinds[i] = classify_entry(entry->name, entry->directory);
        if (entry->directory) strcpy(size, epd_get_str(platform_folder));
        else storage_format_size(entry->size, size, sizeof(size));
        text_update(view->labels[i], entry->name); text_update(view->details[i], size);
        if (view->icons[i]) lv_obj_invalidate(view->icons[i]);
    }
}

static void files_layout(files_view_t *view)
{
    int32_t width = lv_obj_get_width(current->screen) - 2 * MARGIN;
    int32_t bottom = LV_MIN(ui_shell_content_bottom(), lv_obj_get_height(current->screen));
    int32_t gap = epd_ui_px(10), padding = epd_ui_px(12);
    int32_t top = LV_MAX(PAGE_CONTENT_Y, files_title_y() + files_title_font()->line_height + epd_ui_px(14));
    bool show_filters = !view->picker && !view->choosing && view->path[0] != '\0';
    int32_t bc_h = epd_ui_touch(46);
    int32_t filter_h = show_filters ? epd_ui_touch(46) + epd_ui_px(10) : 0;
    int32_t row_top = top + bc_h + epd_ui_px(10) + filter_h;
    int32_t row_height = LV_MAX(epd_ui_touch(88),
        files_body_font()->line_height + ui_font_caption()->line_height + 2 * padding + epd_ui_px(6));
    int32_t footer_height = epd_ui_touch(56);
    int32_t footer_y = bottom - footer_height - epd_ui_px(10);
    int32_t list_bottom = footer_y - epd_ui_px(8);
    if (view->select_folder && view->path[0]) list_bottom -= footer_height + gap;
    unsigned capacity = (unsigned)LV_MAX(1, (list_bottom - row_top) / (row_height + gap));
    capacity = LV_MIN(capacity, FILE_ROWS);
    lv_obj_t *focused = lv_group_get_focused(current->group);
    for (unsigned i = capacity; i < view->count; ++i)
        if (focused == view->rows[i] && (view->choosing || view->path[0]))
        {
            unsigned shift = i - capacity + 1;
            if (view->choosing) view->handler_first += shift;
            else view->first += shift;
            lv_group_focus_obj(view->rows[capacity - 1]);
            break;
        }
    view->page_rows = capacity;
    lv_obj_set_style_text_font(view->title, files_title_font(), 0);
    lv_obj_set_pos(view->title, files_title_x(), files_title_y());
    lv_obj_set_size(view->title, LV_MAX(1, width + MARGIN - files_title_x()), files_title_font()->line_height);

    /* Dual-Volume Capacity Hero Cards on Root View */
    int32_t volumes_top = files_title_y() + files_title_font()->line_height + epd_ui_px(24);
    lv_obj_set_pos(view->volumes_body, 0, volumes_top);
    lv_obj_set_size(view->volumes_body, lv_obj_get_width(current->screen), LV_MAX(1, bottom - volumes_top));
    int32_t card_h = epd_ui_px(164), card_gap = epd_ui_px(18);
    int32_t badge_s = epd_ui_px(56);
    for (unsigned i = 0; i < STORAGE_COUNT; ++i)
    {
        if (!view->vol_cards[i]) continue;
        int32_t cy = (int32_t)i * (card_h + card_gap);
        lv_obj_set_pos(view->vol_cards[i], MARGIN, cy);
        lv_obj_set_size(view->vol_cards[i], width, card_h);
        lv_obj_set_pos(view->vol_titles[i], epd_ui_px(24) + badge_s + epd_ui_px(16), epd_ui_px(26));
        lv_obj_set_size(view->vol_titles[i], width - badge_s - epd_ui_px(140), ui_font_title()->line_height);
        lv_obj_set_pos(view->vol_pcts[i], width - epd_ui_px(96), epd_ui_px(28));
        lv_obj_set_size(view->vol_pcts[i], epd_ui_px(72), epd_ui_px(34));
        lv_obj_set_pos(view->vol_vals[i], epd_ui_px(24) + badge_s + epd_ui_px(16), epd_ui_px(26) + ui_font_title()->line_height + epd_ui_px(6));
        lv_obj_set_size(view->vol_vals[i], width - badge_s - epd_ui_px(64), ui_font_caption()->line_height);
        lv_obj_set_pos(view->vol_bars[i], epd_ui_px(24), card_h - epd_ui_px(32));
        lv_obj_set_size(view->vol_bars[i], width - epd_ui_px(48), epd_ui_px(10));
        lv_obj_set_height(view->vol_fills[i], epd_ui_px(10));
    }

    /* Clickable Breadcrumb Pill Bar */
    lv_obj_set_pos(view->breadcrumb_btn, MARGIN, top);
    lv_obj_set_size(view->breadcrumb_btn, width, bc_h);
    lv_obj_set_style_text_font(view->breadcrumb, ui_font_caption(), 0);
    lv_obj_set_pos(view->breadcrumb, epd_ui_px(16), (bc_h - ui_font_caption()->line_height) / 2);
    lv_obj_set_size(view->breadcrumb, width - epd_ui_px(32), ui_font_caption()->line_height);

    /* 5 Filter Chips (All / Books / Images / Audio / Apps) */
    if (view->filter_bar)
    {
        object_visible(view->filter_bar, show_filters);
        lv_obj_set_pos(view->filter_bar, MARGIN, top + bc_h + epd_ui_px(10));
        lv_obj_set_size(view->filter_bar, width, epd_ui_touch(46));
        int32_t fgap = epd_ui_px(8);
        int32_t fw = (width - (int32_t)(FILE_FILTER_COUNT - 1u) * fgap) / (int32_t)FILE_FILTER_COUNT;
        for (unsigned f = 0; f < FILE_FILTER_COUNT; ++f)
        {
            lv_obj_set_pos(view->filter_btns[f], (int32_t)f * (fw + fgap), 0);
            lv_obj_set_size(view->filter_btns[f], fw, epd_ui_touch(46));
            lv_obj_t *fl = lv_obj_get_child(view->filter_btns[f], 0);
            lv_obj_set_style_text_font(fl, ui_font_caption(), 0);
            lv_obj_set_size(fl, fw - epd_ui_px(8), LV_SIZE_CONTENT);
            lv_obj_center(fl);
        }
    }

    int32_t icon_s = epd_ui_px(48);
    int32_t text_x = epd_ui_px(16) + icon_s + epd_ui_px(14);
    for (unsigned i = 0; i < FILE_ROWS; ++i)
    {
        lv_obj_set_pos(view->rows[i], MARGIN, row_top + (int32_t)i * (row_height + gap));
        lv_obj_set_size(view->rows[i], width, row_height);
        lv_obj_set_style_radius(view->rows[i], epd_ui_px(BLOOM_RADIUS_CTRL), 0);
        if (view->icons[i])
        {
            lv_obj_set_pos(view->icons[i], epd_ui_px(16), (row_height - icon_s) / 2);
            lv_obj_set_size(view->icons[i], icon_s, icon_s);
        }
        lv_obj_set_style_text_font(view->labels[i], files_body_font(), 0);
        lv_obj_set_pos(view->labels[i], text_x, padding);
        lv_obj_set_size(view->labels[i], width - text_x - epd_ui_px(18), files_body_font()->line_height);
        lv_obj_set_style_text_font(view->details[i], ui_font_caption(), 0);
        lv_obj_set_pos(view->details[i], text_x, padding + files_body_font()->line_height + epd_ui_px(6));
        lv_obj_set_size(view->details[i], width - text_x - epd_ui_px(18), ui_font_caption()->line_height);
    }
    lv_obj_set_style_text_font(view->empty, files_body_font(), 0);
    lv_obj_set_pos(view->empty, MARGIN, row_top + LV_MAX(0, (footer_y - row_top - files_body_font()->line_height) / 2));
    lv_obj_set_size(view->empty, width, files_body_font()->line_height);

    /* Centered Bloom Capsule Pager (<  1  >) */
    int32_t pbtn_w = epd_ui_touch(96), plbl_w = epd_ui_px(120), pgap = epd_ui_px(12);
    int32_t ptot = 2 * pbtn_w + plbl_w + 2 * pgap;
    int32_t px0 = MARGIN + (width - ptot) / 2;
    lv_obj_set_pos(view->previous, px0, footer_y);
    lv_obj_set_size(view->previous, pbtn_w, footer_height);
    lv_obj_set_style_radius(view->previous, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_pos(view->pager_lbl, px0 + pbtn_w + pgap, footer_y + (footer_height - ui_font_small()->line_height) / 2);
    lv_obj_set_size(view->pager_lbl, plbl_w, ui_font_small()->line_height);
    lv_obj_set_pos(view->next, px0 + pbtn_w + pgap + plbl_w + pgap, footer_y);
    lv_obj_set_size(view->next, pbtn_w, footer_height);
    lv_obj_set_style_radius(view->next, LV_RADIUS_CIRCLE, 0);

    if (view->select_folder)
    {
        lv_obj_set_pos(view->select_folder, MARGIN, list_bottom);
        lv_obj_set_size(view->select_folder, width, footer_height);
        lv_obj_t *label = lv_obj_get_child(view->select_folder, 0);
        lv_obj_set_style_text_font(label, files_body_font(), 0);
        lv_obj_center(label);
    }
}

static void content_error_popup(rt_err_t error)
{
    files_view_t *view = current->feature;
    if (current->popup) return;
    popup_open(app_content_error(error), NULL);
    view->popup_error = error;
    view->error_popup_serial = current->popup_serial;
}

static void files_render(void)
{
    files_view_t *view = current->feature;
    if (!view || !view->volumes_body) return;
    if (current->popup) { current->locale_retry = true; return; }
    bool root = !view->path[0] && !view->choosing;
    object_visible(view->volumes_body, root);
    object_visible(view->breadcrumb_btn, !root);
    files_layout(view);
    view->count = 0;
    view->more = false;
    view->page_failed = false;
    if (root || view->choosing) files_cursor_close(view);
    text_update(view->empty, epd_get_str(platform_empty));

    /* Update Filter Chip active states & text */
    static const lv_ext_str_id_t fids[FILE_FILTER_COUNT] = {
        LV_EXT_STR_ID(files_filter_all), LV_EXT_STR_ID(files_filter_books),
        LV_EXT_STR_ID(files_filter_images), LV_EXT_STR_ID(files_filter_audio),
        LV_EXT_STR_ID(files_filter_apps)
    };
    for (unsigned f = 0; f < FILE_FILTER_COUNT; ++f)
    {
        if (!view->filter_btns[f]) continue;
        bool active = view->filter == f;
        if (active) bloom_style_button_primary(view->filter_btns[f], BLOOM_RADIUS_PILL);
        else
        {
            bloom_style_button_secondary(view->filter_btns[f], BLOOM_RADIUS_PILL);
            lv_obj_set_style_border_color(view->filter_btns[f], BLOOM_COLOR_BORDER_CRISP, 0);
        }
        lv_obj_t *fl = lv_obj_get_child(view->filter_btns[f], 0);
        text_update(fl, LV_EXT_STR_GET(fids[f]));
        lv_obj_set_style_text_color(fl, active ? BLOOM_COLOR_PAPER : BLOOM_COLOR_INK, 0);
    }

    if (view->choosing)
    {
        unsigned total = 0;
        rt_err_t result = app_content_query(view->selected, view->handler_first,
                                            view->handlers, view->page_rows, &total);
        if (!strcmp(storage_path_root(view->selected), STORAGE_SD_ROOT) &&
            !storage_session_valid(STORAGE_SD, view->card_session)) result = -RT_EIO;
        if (result == RT_EOK && view->handler_first && view->handler_first >= total)
        {
            view->handler_first = 0;
            result = app_content_query(view->selected, 0, view->handlers, view->page_rows, &total);
        }
        text_update(view->breadcrumb, epd_get_str(platform_choose_app));
        text_update(view->empty, result != RT_EOK ? app_content_error(result) : epd_get_str(platform_no_handler));
        if (result == RT_EOK)
        {
            view->count = total - view->handler_first;
            if (view->count > view->page_rows) view->count = view->page_rows;
            view->more = total - view->handler_first > view->count;
            for (unsigned i = 0; i < view->count; ++i)
            {
                text_update(view->labels[i], view->handlers[i].name);
                text_update(view->details[i], view->handlers[i].id);
                if (view->icons[i]) lv_obj_invalidate(view->icons[i]);
            }
        }
    }
    else if (!view->path[0])
    {
        for (unsigned i = 0; i < STORAGE_COUNT; ++i)
        {
            if (!view->vol_cards[i]) continue;
            storage_info_t info;
            char total[24], used[24], val[96], pct_txt[16];
            unsigned pct = 0;
            bool mounted = storage_info(i, &info);
            if (mounted && info.total > 0)
            {
                storage_format_size(info.total, total, sizeof(total));
                storage_format_size(info.used, used, sizeof(used));
                EPD_FMT_platform_used_total(val, sizeof(val), used, total);
                pct = (unsigned)((info.used * 100ull) / info.total);
                if (pct > 100u) pct = 100u;
                snprintf(pct_txt, sizeof(pct_txt), "%u%%", pct);
            }
            else
            {
                snprintf(val, sizeof(val), "%s", i == STORAGE_SD ? epd_get_str(platform_card_unmounted) : epd_get_str(platform_unmounted));
                snprintf(pct_txt, sizeof(pct_txt), "--");
            }
            bool enabled = !view->pick_json || i == STORAGE_SD;
            if (enabled) lv_obj_remove_state(view->vol_cards[i], LV_STATE_DISABLED);
            else lv_obj_add_state(view->vol_cards[i], LV_STATE_DISABLED);
            text_update(view->vol_titles[i], i == STORAGE_SD ? epd_get_str(platform_card) : epd_get_str(platform_internal_space));
            text_update(view->vol_vals[i], val);
            text_update(lv_obj_get_child(view->vol_pcts[i], 0), pct_txt);
            int32_t bar_w = lv_obj_get_width(view->vol_bars[i]);
            int32_t fw = mounted ? (bar_w * (int32_t)pct / 100) : 0;
            object_visible(view->vol_fills[i], fw > 0);
            lv_obj_set_width(view->vol_fills[i], LV_MAX(epd_ui_px(8), fw));
        }
        view->count = STORAGE_COUNT;
    }
    else
    {
        files_render_directory(view);
    }
    for (unsigned i = 0; i < FILE_ROWS; ++i) object_visible(view->rows[i], !root && i < view->count);
    object_visible(view->empty, !root && !view->count);
    bool has_prev = view->choosing ? view->handler_first != 0 : (view->path[0] && view->first != 0);
    bool has_next = view->more || view->page_failed;
    bool show_pager = !root && (has_prev || has_next || view->count > 0);
    object_visible(view->previous, show_pager);
    object_visible(view->next, show_pager);
    object_visible(view->pager_lbl, show_pager);
    if (has_prev) { lv_obj_remove_state(view->previous, LV_STATE_DISABLED); lv_obj_add_flag(view->previous, LV_OBJ_FLAG_CLICKABLE); }
    else { lv_obj_add_state(view->previous, LV_STATE_DISABLED); lv_obj_remove_flag(view->previous, LV_OBJ_FLAG_CLICKABLE); }
    if (has_next) { lv_obj_remove_state(view->next, LV_STATE_DISABLED); lv_obj_add_flag(view->next, LV_OBJ_FLAG_CLICKABLE); }
    else { lv_obj_add_state(view->next, LV_STATE_DISABLED); lv_obj_remove_flag(view->next, LV_OBJ_FLAG_CLICKABLE); }
    text_update(lv_obj_get_child(view->previous, 0), "<");
    text_update(lv_obj_get_child(view->next, 0), view->page_failed ? epd_get_str(platform_refresh) : ">");
    if (view->pager_lbl && view->page_rows)
    {
        unsigned pnum = (view->choosing ? view->handler_first : view->first) / view->page_rows + 1u;
        char ptxt[24];
        snprintf(ptxt, sizeof(ptxt), "%u%s", pnum, view->more ? " +" : "");
        text_update(view->pager_lbl, ptxt);
    }
    if (view->select_folder) object_visible(view->select_folder, !root && !view->page_failed);
    files_restore_focus();
}

static void files_sheet_close(files_view_t *view)
{
    if (!view || !view->action_sheet) return;
    if (current) current->popup_previous_focus = NULL;
    lv_obj_delete(view->action_sheet);
    view->action_sheet = NULL;
    view->delete_btn = NULL;
    view->rename_input = NULL;
    view->rename_kb = NULL;
    view->delete_armed = false;
}

static void sheet_backdrop_clicked(lv_event_t *event)
{
    if (lv_event_get_target_obj(event) != lv_event_get_current_target_obj(event)) return;
    if (current && current->foreground && pending_page == NAV_IDLE)
        pending_page = FILE_SHEET_CLOSE;
}

static void row_long_press_cb(lv_event_t *event)
{
    unsigned idx = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (!current || !current->foreground || current->popup || pending_page != NAV_IDLE) return;
    files_view_t *view = current->feature;
    if (!view || view->picker || view->choosing || !view->path[0] || view->action_sheet || idx >= view->count) return;
    lv_indev_t *indev = lv_indev_active();
    if (indev) lv_indev_wait_release(indev);
    pending_page = FILE_MENU_ROW_BASE - (int)idx;
}

static void files_swipe_cb(lv_event_t *event)
{
    if (!current || !current->foreground || current->popup || pending_page != NAV_IDLE) return;
    files_view_t *view = current->feature;
    if (!view || view->action_sheet || (!view->path[0] && !view->choosing)) return;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED)
    {
        view->swipe_tracking = true;
        view->swipe_x = pt.x;
        view->swipe_y = pt.y;
    }
    else if (code == LV_EVENT_RELEASED && view->swipe_tracking)
    {
        view->swipe_tracking = false;
        int32_t dx = pt.x - view->swipe_x;
        int32_t dy = pt.y - view->swipe_y;
        int32_t adx = dx < 0 ? -dx : dx;
        int32_t ady = dy < 0 ? -dy : dy;
        if (adx >= epd_ui_px(76) && adx > ady)
        {
            if (dx < 0 && (view->more || view->page_failed)) pending_page = FILE_NEXT;
            else if (dx > 0 && (view->choosing ? view->handler_first : view->first)) pending_page = FILE_PREVIOUS;
        }
        else if (ady >= epd_ui_px(96) && ady > adx)
        {
            if (dy < 0 && (view->more || view->page_failed)) pending_page = FILE_NEXT;
            else if (dy > 0 && (view->choosing ? view->handler_first : view->first)) pending_page = FILE_PREVIOUS;
        }
    }
}

static void sheet_btn_click_cb(lv_event_t *event)
{
    int target = (int)(intptr_t)lv_event_get_user_data(event);
    if (current && current->foreground && pending_page == NAV_IDLE)
        pending_page = target;
}

static lv_obj_t *sheet_add_action_btn(lv_obj_t *sheet, int32_t x, int32_t y, int32_t w, int32_t h,
                                      const char *text, bool primary, int target)
{
    lv_obj_t *btn = lv_obj_create(sheet);
    epd_obj_init(btn);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    if (primary) bloom_style_button_primary(btn, BLOOM_RADIUS_CTRL);
    else bloom_style_button_secondary(btn, BLOOM_RADIUS_CTRL);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, files_body_font(), 0);
    lv_obj_set_style_text_color(lbl, primary ? BLOOM_COLOR_PAPER : BLOOM_COLOR_INK, 0);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(btn, sheet_btn_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)target);
    return btn;
}

static void rename_kb_event_cb(lv_event_t *event)
{
    files_view_t *view = lv_event_get_user_data(event);
    if (!view || !current || current->feature != view) return;
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_CANCEL)
    {
        files_sheet_close(view);
        return;
    }
    if (code != LV_EVENT_READY || !view->rename_input) return;
    const char *raw = lv_textarea_get_text(view->rename_input);
    if (!raw || !*raw || strchr(raw, '/') || !strcmp(raw, ".") || !strcmp(raw, ".."))
    {
        epd_app_toast(epd_get_str(platform_operation_failed), 1800);
        return;
    }
    if (!strcmp(raw, view->action_name))
    {
        files_sheet_close(view);
        return;
    }
    char dst[STORAGE_PATH_MAX];
    int n = snprintf(dst, sizeof(dst), "%s/%s", view->path, raw);
    if (n <= 0 || (size_t)n >= sizeof(dst))
    {
        epd_app_toast(epd_get_str(platform_path_long), 1800);
        return;
    }
    storage_lock();
    int rc = rename(view->action_path, dst);
    storage_unlock();
    files_sheet_close(view);
    if (rc == 0)
    {
        view->indexed_path[0] = '\0';
        files_cache_reset(view);
        files_render();
        epd_app_toast(epd_get_str(files_renamed), 1800);
    }
    else
    {
        popup_open_i18n(LV_EXT_STR_ID(platform_operation_failed), NULL);
    }
}

static void files_open_rename_sheet(files_view_t *view)
{
    if (!view || !current) return;
    files_sheet_close(view);
    int32_t sw = lv_obj_get_width(current->screen);
    int32_t sh = lv_obj_get_height(current->screen);
    lv_obj_t *bg = lv_obj_create(current->screen);
    epd_obj_init(bg);
    lv_obj_set_pos(bg, 0, 0);
    lv_obj_set_size(bg, sw, sh);
    lv_obj_set_style_bg_opa(bg, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bg, sheet_backdrop_clicked, LV_EVENT_CLICKED, NULL);
    view->action_sheet = bg;

    int32_t pad = epd_ui_px(24);
    int32_t card_w = sw - epd_ui_px(24);
    int32_t ta_h = epd_ui_touch(68);
    int32_t top_h = epd_ui_px(28) + ui_font_title()->line_height + epd_ui_px(16) + ta_h + epd_ui_px(20);
    lv_obj_t *card = lv_obj_create(bg);
    epd_obj_init(card);
    bloom_style_sheet(card);
    lv_obj_set_pos(card, epd_ui_px(12), epd_ui_px(150));
    lv_obj_set_size(card, card_w, top_h);
    bloom_create_grabber(card, epd_ui_px(10));

    lv_obj_t *hdr = label_create(card, epd_get_str(files_act_rename), pad, epd_ui_px(24), card_w - 2 * pad, ui_font_title());
    lv_obj_set_style_text_color(hdr, BLOOM_COLOR_INK, 0);

    lv_obj_t *ta = lv_textarea_create(card);
    epd_obj_init(ta);
    lv_obj_set_pos(ta, pad, epd_ui_px(24) + ui_font_title()->line_height + epd_ui_px(14));
    lv_obj_set_size(ta, card_w - 2 * pad, ta_h);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, 120);
    lv_textarea_set_text(ta, view->action_name);
    lv_textarea_set_cursor_pos(ta, LV_TEXTAREA_CURSOR_LAST);
    lv_obj_set_style_text_font(ta, files_body_font(), 0);
    lv_obj_set_style_radius(ta, epd_ui_px(BLOOM_RADIUS_CTRL), 0);
    lv_obj_set_style_border_color(ta, BLOOM_COLOR_INK, 0);
    lv_obj_set_style_border_width(ta, 2, 0);
    lv_obj_set_style_bg_color(ta, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(ta, epd_ui_px(14), 0);
    lv_obj_set_style_pad_ver(ta, LV_MAX(epd_ui_px(8), (ta_h - files_body_font()->line_height) / 2), 0);
    lv_obj_set_style_anim_duration(ta, 0, 0);
    lv_obj_set_style_anim_duration(ta, 0, LV_PART_CURSOR);
    lv_obj_set_style_shadow_width(ta, 0, LV_STATE_FOCUSED);
    view->rename_input = ta;

    epd_keyboard_config_t cfg = {.mode = EPD_KEYBOARD_TEXT, .chinese = true, .voice = true};
    lv_obj_t *kb = epd_keyboard_create(bg, ta, &cfg);
    if (kb)
    {
        epd_keyboard_refresh(kb);
        int32_t bottom = ui_shell_content_bottom();
        int32_t kb_h = epd_keyboard_preferred_height(kb);
        int32_t max_kb_h = LV_MAX(1, bottom - (epd_ui_px(150) + top_h + epd_ui_px(16)));
        if (kb_h > max_kb_h) kb_h = max_kb_h;
        lv_obj_set_pos(kb, 0, bottom - kb_h);
        lv_obj_set_size(kb, sw, kb_h);
        lv_obj_add_event_cb(kb, rename_kb_event_cb, LV_EVENT_READY, view);
        lv_obj_add_event_cb(kb, rename_kb_event_cb, LV_EVENT_CANCEL, view);
        view->rename_kb = kb;
    }
}

static const char *file_kind_label(file_kind_t kind)
{
    switch (kind)
    {
    case FTYPE_DIR: return epd_get_str(platform_folder);
    case FTYPE_BOOK: return epd_get_str(files_filter_books);
    case FTYPE_IMAGE: return epd_get_str(files_filter_images);
    case FTYPE_AUDIO: return epd_get_str(files_filter_audio);
    case FTYPE_SAP: return epd_get_str(files_filter_apps);
    default: return epd_get_str(files_filter_all);
    }
}

static void files_open_details_sheet(files_view_t *view)
{
    if (!view || !current) return;
    char name[256], path[STORAGE_PATH_MAX];
    file_kind_t kind = view->action_kind;
    bool is_dir = view->action_is_dir;
    snprintf(name, sizeof(name), "%s", view->action_name);
    snprintf(path, sizeof(path), "%s", view->action_path);
    files_sheet_close(view);

    struct stat st;
    storage_lock();
    bool has_stat = stat(path, &st) == 0;
    storage_unlock();

    char size_str[64] = "--";
    if (is_dir) snprintf(size_str, sizeof(size_str), "%s", epd_get_str(platform_folder));
    else if (has_stat)
    {
        char human[32];
        storage_format_size((uint64_t)st.st_size, human, sizeof(human));
        snprintf(size_str, sizeof(size_str), "%s (%lu B)", human, (unsigned long)st.st_size);
    }

    char mtime_str[48] = "--";
    if (has_stat && st.st_mtime > 0)
    {
        struct tm tm_val;
        if (system_time_local_from_utc((int64_t)st.st_mtime, &tm_val))
            snprintf(mtime_str, sizeof(mtime_str), "%04d-%02d-%02d %02d:%02d",
                     tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday,
                     tm_val.tm_hour, tm_val.tm_min);
    }

    int32_t sw = lv_obj_get_width(current->screen);
    int32_t sh = lv_obj_get_height(current->screen);
    int32_t bottom = LV_MIN(ui_shell_content_bottom(), sh);
    lv_obj_t *bg = lv_obj_create(current->screen);
    epd_obj_init(bg);
    lv_obj_set_pos(bg, 0, 0);
    lv_obj_set_size(bg, sw, sh);
    lv_obj_set_style_bg_opa(bg, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bg, sheet_backdrop_clicked, LV_EVENT_CLICKED, NULL);
    view->action_sheet = bg;

    int32_t pad = epd_ui_px(24), sheet_w = sw - epd_ui_px(24), iw = sheet_w - 2 * pad;
    int32_t btn_h = epd_ui_touch(64);
    int32_t row_h = ui_font_caption()->line_height + files_body_font()->line_height + epd_ui_px(16);
    int32_t path_h = ui_font_caption()->line_height + ui_font_small()->line_height * 2 + epd_ui_px(18);
    int32_t sheet_h = epd_ui_px(30) + ui_font_title()->line_height + epd_ui_px(16) +
                      row_h * 3 + path_h + epd_ui_px(16) + btn_h + epd_ui_px(24);
    int32_t sheet_y = LV_MAX(epd_ui_px(80), bottom - sheet_h - epd_ui_px(12));

    lv_obj_t *sheet = lv_obj_create(bg);
    epd_obj_init(sheet);
    bloom_style_sheet(sheet);
    lv_obj_set_pos(sheet, epd_ui_px(12), sheet_y);
    lv_obj_set_size(sheet, sheet_w, sheet_h);
    bloom_create_grabber(sheet, epd_ui_px(10));

    int32_t y = epd_ui_px(26);
    lv_obj_t *hdr = label_create(sheet, name, pad, y, iw, ui_font_title());
    lv_label_set_long_mode(hdr, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(hdr, BLOOM_COLOR_INK, 0);
    y += ui_font_title()->line_height + epd_ui_px(16);

    const char *keys[3] = {
        epd_get_str(files_detail_type),
        epd_get_str(files_detail_size),
        epd_get_str(files_detail_mtime)
    };
    const char *vals[3] = { file_kind_label(kind), size_str, mtime_str };
    for (unsigned r = 0; r < 3u; ++r)
    {
        lv_obj_t *k = label_create(sheet, keys[r], pad, y, iw, ui_font_caption());
        lv_obj_set_style_text_color(k, BLOOM_COLOR_INK_MUTED, 0);
        lv_obj_t *v = label_create(sheet, vals[r], pad, y + ui_font_caption()->line_height + epd_ui_px(2), iw, files_body_font());
        lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(v, BLOOM_COLOR_INK, 0);
        y += row_h;
    }

    lv_obj_t *pk = label_create(sheet, epd_get_str(files_detail_path), pad, y, iw, ui_font_caption());
    lv_obj_set_style_text_color(pk, BLOOM_COLOR_INK_MUTED, 0);
    lv_obj_t *pv = label_create(sheet, path, pad, y + ui_font_caption()->line_height + epd_ui_px(2), iw, ui_font_small());
    lv_label_set_long_mode(pv, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(pv, ui_font_small()->line_height * 2 + epd_ui_px(6));
    lv_obj_set_style_text_color(pv, BLOOM_COLOR_INK, 0);
    y += path_h + epd_ui_px(12);

    sheet_add_action_btn(sheet, pad, y, iw, btn_h, epd_get_str(platform_ok), true, FILE_SHEET_CLOSE);
}

static void files_open_action_sheet(files_view_t *view, unsigned row)
{
    if (!view || !current || view->picker || view->choosing || !view->path[0] || row >= view->count) return;
    files_sheet_close(view);
    view->action_row = row;
    view->action_kind = view->kinds[row];
    view->action_is_dir = view->directories[row];
    snprintf(view->action_name, sizeof(view->action_name), "%s", view->names[row]);
    int pn = snprintf(view->action_path, sizeof(view->action_path), "%s/%s", view->path, view->names[row]);
    if (pn <= 0 || (size_t)pn >= sizeof(view->action_path))
    {
        popup_open_i18n(LV_EXT_STR_ID(platform_path_long), NULL);
        return;
    }
    view->delete_armed = false;

    int32_t sw = lv_obj_get_width(current->screen);
    int32_t sh = lv_obj_get_height(current->screen);
    int32_t bottom = LV_MIN(ui_shell_content_bottom(), sh);
    lv_obj_t *bg = lv_obj_create(current->screen);
    epd_obj_init(bg);
    lv_obj_set_pos(bg, 0, 0);
    lv_obj_set_size(bg, sw, sh);
    lv_obj_set_style_bg_opa(bg, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bg, sheet_backdrop_clicked, LV_EVENT_CLICKED, NULL);
    view->action_sheet = bg;

    bool has_primary = (!view->action_is_dir && (view->action_kind == FTYPE_SAP || view->action_kind == FTYPE_IMAGE));
    int btn_count = 4 + (has_primary ? 1 : 0);
    int32_t pad = epd_ui_px(24), btn_h = epd_ui_touch(62), btn_gap = epd_ui_px(10);
    int32_t hdr_h = ui_font_title()->line_height + ui_font_caption()->line_height + epd_ui_px(20);
    int32_t sheet_h = epd_ui_px(30) + hdr_h + btn_count * btn_h + (btn_count - 1) * btn_gap + epd_ui_px(28);
    int32_t sheet_w = sw - epd_ui_px(24);
    int32_t sheet_y = bottom - sheet_h - epd_ui_px(12);

    lv_obj_t *sheet = lv_obj_create(bg);
    epd_obj_init(sheet);
    bloom_style_sheet(sheet);
    lv_obj_set_pos(sheet, epd_ui_px(12), sheet_y);
    lv_obj_set_size(sheet, sheet_w, sheet_h);
    bloom_create_grabber(sheet, epd_ui_px(10));

    lv_obj_t *name_lbl = label_create(sheet, view->action_name, pad, epd_ui_px(26), sheet_w - 2 * pad, ui_font_title());
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(name_lbl, BLOOM_COLOR_INK, 0);

    const char *sub_txt = lv_label_get_text(view->details[row]);
    lv_obj_t *sub_lbl = label_create(sheet, sub_txt ? sub_txt : "", pad,
        epd_ui_px(26) + ui_font_title()->line_height + epd_ui_px(4), sheet_w - 2 * pad, ui_font_caption());
    lv_obj_set_style_text_color(sub_lbl, BLOOM_COLOR_INK_MUTED, 0);

    int32_t by = epd_ui_px(30) + hdr_h;
    int32_t bw = sheet_w - 2 * pad;
    if (!view->action_is_dir && view->action_kind == FTYPE_SAP)
    {
        sheet_add_action_btn(sheet, pad, by, bw, btn_h, epd_get_str(files_act_install), true, FILE_ACT_INSTALL);
        by += btn_h + btn_gap;
    }
    else if (!view->action_is_dir && view->action_kind == FTYPE_IMAGE)
    {
        sheet_add_action_btn(sheet, pad, by, bw, btn_h, epd_get_str(files_act_wallpaper), true, FILE_ACT_WALLPAPER);
        by += btn_h + btn_gap;
    }
    sheet_add_action_btn(sheet, pad, by, bw, btn_h, epd_get_str(files_act_open), false, FILE_ACT_OPEN);
    by += btn_h + btn_gap;
    sheet_add_action_btn(sheet, pad, by, bw, btn_h, epd_get_str(files_act_details), false, FILE_ACT_DETAILS);
    by += btn_h + btn_gap;
    sheet_add_action_btn(sheet, pad, by, bw, btn_h, epd_get_str(files_act_rename), false, FILE_ACT_RENAME);
    by += btn_h + btn_gap;
    view->delete_btn = sheet_add_action_btn(sheet, pad, by, bw, btn_h, epd_get_str(files_act_delete), false, FILE_ACT_DELETE);
}

void files_retranslate(void)
{
    files_view_t *view = current->feature;
    if (!view) return;
    if (view->choosing && !app_catalog_refresh()) current->locale_retry = true;
    files_render();
    if (current->popup && view->error_popup_serial == current->popup_serial)
        text_update(current->popup_text, app_content_error(view->popup_error));
}

void files_resume(void) { files_view_t *view = current->feature; if (view) view->paused = false; files_retranslate(); }
void files_storage_changed(void)
{
    files_view_t *view = current->feature;
    if (view) { files_sheet_close(view); view->choosing = false; }
    if (view && view->path[0] && !strcmp(storage_path_root(view->path), STORAGE_SD_ROOT))
    {
        snprintf(view->path, sizeof(view->path), "%s", STORAGE_SD_ROOT);
        view->first = 0;
        if (current->popup) popup_close();
    }
    files_render();
}
void storage_page_resume(void) { files_view_t *view = current->feature; if (view) view->paused = false; files_render(); }
void files_stop(void)
{
    files_view_t *view = current->feature;
    if (!view) return;
    files_sheet_close(view);
    files_dispose(view);
    picker_detach(view);
    if (view->picker) epd_app_ui_listen(current->screen, 0, NULL, NULL);
    if (active_picker == view) active_picker = NULL;
    lv_free(view);
    current->feature = NULL;
}

static void picker_changed(uint32_t events, void *context)
{
    (void)events;
    files_view_t *view = context;
    if (!current || !current->foreground || current->feature != view || !lv_refreshing_done()) return;
    if (view->storage_revision != storage_revision())
    {
        view->storage_revision = storage_revision();
        files_storage_changed();
    }
}

static bool picker_open_for(lv_obj_t *owner, files_picker_callback_t callback, void *context)
{
    if (!callback || !owner || owner!=lv_screen_active() || active_picker || storage_changing()) return false;
    if (!ui_navigation_open(UI_PAGE_FILE_PICKER)) return false;
    files_view_t *view = current->feature;
    if (!view) { ui_navigation_back(); return false; }
    if (!lv_obj_add_event_cb(owner, picker_owner_deleted, LV_EVENT_DELETE, view))
    { ui_navigation_back(); return false; }
    view->pick_owner = owner;
    view->pick = callback;
    view->pick_context = context;
    view->storage_revision = storage_revision();
    active_picker = view;
    return true;
}
bool files_picker_open(files_picker_callback_t callback, void *context)
{
    if(!current||!current->foreground||current->popup||current->id==UI_PAGE_FILE_PICKER)return false;
    return picker_open_for(current->screen,callback,context);
}
bool files_picker_open_folder(files_picker_callback_t callback, void *context)
{
    if (!files_picker_open(callback, context)) return false;
    files_view_t *view = active_picker;
    view->pick_folder = true;
    view->select_folder = button_create_i18n(current->screen, MARGIN, 0, 1, 1,
        LV_EXT_STR_ID(wallpaper_use_folder), FILE_PICK_FOLDER);
    files_cache_reset(view);
    for (unsigned i = 0; i < current->text_binding_count; ++i)
        if (current->text_bindings[i].label == view->title)
            current->text_bindings[i].id = LV_EXT_STR_ID(wallpaper_choose_folder);
    text_update(view->title, epd_get_str(wallpaper_choose_folder));
    files_render();
    return true;
}
bool epd_file_picker_open(lv_obj_t *owner,const char *extensions,epd_file_selected_t callback,void *context)
{
    if(rt_interrupt_get_nest()||!extensions||!*extensions||strlen(extensions)>=96)return false;
    bool start=true;
    for(const char *p=extensions;*p;++p){
        if(start){if(*p!='.')return false;start=false;}
        else if(*p==';'){if(p[-1]=='.')return false;start=true;}
        else if(!isalnum((unsigned char)*p))return false;
    }
    if(start||extensions[strlen(extensions)-1]=='.'||!picker_open_for(owner,callback,context))return false;
    strcpy(active_picker->pick_extensions,extensions);
    for(unsigned i=0;i<current->text_binding_count;++i)
        if(current->text_bindings[i].label==active_picker->title)current->text_bindings[i].id=LV_EXT_STR_ID(platform_choose_file);
    text_update(active_picker->title,epd_get_str(platform_choose_file));files_render();return true;
}
RTM_EXPORT(epd_file_picker_open);
void epd_file_picker_cancel(lv_obj_t *owner){files_picker_cancel(owner);}
RTM_EXPORT(epd_file_picker_cancel);

bool files_picker_open_json(files_picker_callback_t callback, void *context)
{
    if (!files_picker_open(callback, context)) return false;
    files_view_t *view = current->feature;
    view->pick_json = true;
    /* The title's binding must survive locale changes while the picker is open. */
    for (unsigned i = 0; i < current->text_binding_count; ++i)
        if (current->text_bindings[i].label == view->title)
            current->text_bindings[i].id = LV_EXT_STR_ID(ai_import);
    text_update(view->title, epd_get_str(ai_import));
    files_render();
    return true;
}

void files_create(lv_obj_t *screen)
{
    lv_obj_t *title = page_title_create(screen, page_title_id(current->id), files_title_font());
    files_view_t *view = lv_malloc_zeroed(sizeof(*view));
    current->feature = view;
    if (!view) { centered_label_i18n(screen, LV_EXT_STR_ID(platform_no_memory), MARGIN, 300, CONTENT_WIDTH, files_body_font()); return; }
    files_track(view);
    view->picker = current->id == UI_PAGE_FILE_PICKER;
    if (view->picker) epd_app_ui_listen(screen, EPD_SERVICE_UI_STORAGE |
                                       EPD_SERVICE_UI_DISPLAY, picker_changed, view);
    view->title = title;
    lv_obj_add_event_cb(screen, files_swipe_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(screen, files_swipe_cb, LV_EVENT_RELEASED, NULL);

    /* Dual-Volume Capacity Hero Cards */
    view->volumes_body = lv_obj_create(screen);
    if (!view->volumes_body) return;
    epd_obj_init(view->volumes_body);
    int32_t badge_s = epd_ui_px(56);
    for (unsigned i = 0; i < STORAGE_COUNT; ++i)
    {
        lv_obj_t *card = button_create(view->volumes_body, MARGIN, 0, CONTENT_WIDTH, epd_ui_px(164), NULL, FILE_ROW_BASE + (int)i);
        bloom_style_card(card, BLOOM_RADIUS_CARD);
        view->vol_cards[i] = card;

        lv_obj_t *emblem = lv_obj_create(card);
        epd_obj_init(emblem);
        lv_obj_remove_flag(emblem, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(emblem, epd_ui_px(24), epd_ui_px(26));
        lv_obj_set_size(emblem, badge_s, badge_s);
        lv_obj_set_style_radius(emblem, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(emblem, BLOOM_COLOR_PAPER, 0);
        lv_obj_set_style_bg_opa(emblem, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(emblem, BLOOM_COLOR_BORDER_CRISP, 0);
        lv_obj_set_style_border_width(emblem, 1, 0);
        lv_obj_add_event_cb(emblem, draw_volume_emblem, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)i);

        view->vol_titles[i] = label_create(card, "", 0, 0, 1, ui_font_title());
        lv_obj_set_style_text_color(view->vol_titles[i], BLOOM_COLOR_INK, 0);
        lv_obj_remove_flag(view->vol_titles[i], LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *pct_pill = lv_obj_create(card);
        epd_obj_init(pct_pill);
        lv_obj_remove_flag(pct_pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(pct_pill, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(pct_pill, BLOOM_COLOR_INK, 0);
        lv_obj_set_style_bg_opa(pct_pill, LV_OPA_COVER, 0);
        lv_obj_t *pct_lbl = lv_label_create(pct_pill);
        lv_label_set_text(pct_lbl, "--");
        lv_obj_set_style_text_font(pct_lbl, ui_font_caption(), 0);
        lv_obj_set_style_text_color(pct_lbl, BLOOM_COLOR_PAPER, 0);
        lv_obj_center(pct_lbl);
        view->vol_pcts[i] = pct_pill;

        view->vol_vals[i] = label_create(card, "", 0, 0, 1, ui_font_caption());
        lv_obj_set_style_text_color(view->vol_vals[i], BLOOM_COLOR_INK_MUTED, 0);
        lv_obj_remove_flag(view->vol_vals[i], LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *bar = lv_obj_create(card);
        epd_obj_init(bar);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(bar, BLOOM_COLOR_PAPER, 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(bar, BLOOM_COLOR_BORDER_CRISP, 0);
        lv_obj_set_style_border_width(bar, 1, 0);
        view->vol_bars[i] = bar;

        lv_obj_t *fill = lv_obj_create(bar);
        epd_obj_init(fill);
        lv_obj_remove_flag(fill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(fill, 0, 0);
        lv_obj_set_style_radius(fill, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(fill, BLOOM_COLOR_INK, 0);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
        view->vol_fills[i] = fill;
    }

    /* Clickable Breadcrumb Pill (tap navigates up one directory) */
    view->breadcrumb_btn = button_create(screen, MARGIN, 174, CONTENT_WIDTH, epd_ui_touch(46), NULL, NAV_BACK);
    bloom_style_card(view->breadcrumb_btn, BLOOM_RADIUS_PILL);
    view->breadcrumb = label_create(view->breadcrumb_btn, "", epd_ui_px(16), 0, CONTENT_WIDTH - epd_ui_px(32), ui_font_caption());
    lv_label_set_long_mode(view->breadcrumb, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(view->breadcrumb, BLOOM_COLOR_INK_SUB, 0);
    lv_obj_remove_flag(view->breadcrumb, LV_OBJ_FLAG_CLICKABLE);

    /* 5 Quick Filter Chips (All / Books / Images / Audio / Apps) */
    view->filter_bar = lv_obj_create(screen);
    epd_obj_init(view->filter_bar);
    for (unsigned f = 0; f < FILE_FILTER_COUNT; ++f)
    {
        view->filter_btns[f] = button_create(view->filter_bar, 0, 0, 1, 1, "", FILE_FILTER_BASE - (int)f);
        lv_obj_t *fl = lv_obj_get_child(view->filter_btns[f], 0);
        lv_obj_set_style_text_align(fl, LV_TEXT_ALIGN_CENTER, 0);
    }

    for (unsigned i = 0; i < FILE_ROWS; ++i)
    {
        view->rows[i] = button_create(screen, MARGIN, 228 + (int32_t)i * 104, CONTENT_WIDTH, 94, NULL, FILE_ROW_BASE + (int)i);
        bloom_style_card_white(view->rows[i], BLOOM_RADIUS_CTRL);
        lv_obj_add_event_cb(view->rows[i], row_long_press_cb, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)i);

        view->icons[i] = lv_obj_create(view->rows[i]);
        epd_obj_init(view->icons[i]);
        lv_obj_remove_flag(view->icons[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(view->icons[i], epd_ui_px(BLOOM_RADIUS_CHIP), 0);
        lv_obj_set_style_bg_color(view->icons[i], BLOOM_COLOR_PAPER, 0);
        lv_obj_set_style_bg_opa(view->icons[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(view->icons[i], BLOOM_COLOR_BORDER_CRISP, 0);
        lv_obj_set_style_border_width(view->icons[i], 1, 0);
        lv_obj_add_event_cb(view->icons[i], draw_file_kind_icon, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)i);

        view->labels[i] = label_create(view->rows[i], "", 20, 10, CONTENT_WIDTH - 40, files_body_font());
        lv_label_set_long_mode(view->labels[i], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(view->labels[i], BLOOM_COLOR_INK, 0);
        lv_obj_remove_flag(view->labels[i], LV_OBJ_FLAG_CLICKABLE);

        view->details[i] = label_create(view->rows[i], "", 20, 51, CONTENT_WIDTH - 40, ui_font_caption());
        lv_obj_set_style_text_color(view->details[i], BLOOM_COLOR_INK_MUTED, 0);
        lv_obj_remove_flag(view->details[i], LV_OBJ_FLAG_CLICKABLE);
    }
    view->empty = centered_label(screen, "", MARGIN, 514, CONTENT_WIDTH, files_body_font());
    lv_obj_set_style_text_color(view->empty, BLOOM_COLOR_INK_MUTED, 0);

    view->previous = button_create(screen, MARGIN, 1100, epd_ui_touch(96), epd_ui_touch(56), "<", FILE_PREVIOUS);
    bloom_style_button_secondary(view->previous, BLOOM_RADIUS_PILL);
    view->pager_lbl = centered_label(screen, "1", MARGIN, 1100, epd_ui_px(120), ui_font_small());
    lv_obj_set_style_text_color(view->pager_lbl, BLOOM_COLOR_INK, 0);
    view->next = button_create(screen, 360, 1100, epd_ui_touch(96), epd_ui_touch(56), ">", FILE_NEXT);
    bloom_style_button_secondary(view->next, BLOOM_RADIUS_PILL);
}
void storage_page_create(lv_obj_t *screen) { files_create(screen); }

static bool files_open_row(files_view_t *view, unsigned i, bool from_sheet)
{
    if (!view->path[0])
    {
        if (view->pick_json && i != STORAGE_SD) return true;
        if (!storage_available(i)) { popup_open_i18n(LV_EXT_STR_ID(platform_storage_unavailable), NULL); return true; }
        snprintf(view->path, sizeof(view->path), "%s", storage_root(i));
        view->first = 0;
        view->filter = 0;
        return false;
    }
    if (view->directories[i])
    {
        size_t n = strlen(view->path);
        if (n + strlen(view->names[i]) + 2 > sizeof(view->path))
        { popup_open_i18n(LV_EXT_STR_ID(platform_path_long), NULL); return true; }
        snprintf(view->path + n, sizeof(view->path) - n, "/%s", view->names[i]);
        view->first = 0;
        return false;
    }
    int n = snprintf(view->selected, sizeof(view->selected), "%s/%s", view->path, view->names[i]);
    if (n <= 0 || (size_t)n >= sizeof(view->selected))
    { popup_open_i18n(LV_EXT_STR_ID(platform_path_long), NULL); return true; }
    if (view->picker)
    {
        if (!view->readable[i] || !picker_accepts(view, view->names[i])) return true;
        if (view->pick(view->selected, view->pick_context))
        {
            picker_detach(view);
            if (!ui_navigation_back())
                popup_open_i18n(LV_EXT_STR_ID(platform_back_failed), NULL);
        }
        return true;
    }
    /* Direct .sap tap opens action sheet with prominent Install CTA */
    if (!from_sheet && view->kinds[i] == FTYPE_SAP && !view->action_sheet)
    {
        files_open_action_sheet(view, i);
        return true;
    }
    unsigned total;
    view->card_session = storage_card_session();
    rt_err_t result = app_content_query(view->selected, 0, view->handlers, FILE_ROWS, &total);
    if (result != RT_EOK) content_error_popup(result);
    else if (!total)
    {
        char detail[32];
        if (view->readable[i])
        {
            struct stat st;
            storage_lock();
            bool valid = stat(view->selected, &st) == 0;
            storage_unlock();
            if (valid) storage_format_size(st.st_size, detail, sizeof(detail));
            else rt_snprintf(detail, sizeof(detail), "%s", epd_get_str(platform_unreadable));
            popup_open(view->names[i], detail);
            if (!valid) text_bind(current->popup_detail, LV_EXT_STR_ID(platform_unreadable));
        }
        else
        {
            popup_open(view->names[i], "");
            text_bind(current->popup_detail, LV_EXT_STR_ID(platform_unreadable));
        }
    }
    else if (total == 1)
    {
        result = app_content_open(view->handlers[0].id, view->selected);
        if (result != RT_EOK) content_error_popup(result);
    }
    else
    {
        view->choosing = true;
        view->handler_first = 0;
        files_render();
        focus_restore(0);
    }
    return true;
}

bool files_action(int *target)
{
    files_view_t *view = current->feature;
    if (!view) return false;
    if (*target == NAV_BACK && current->popup) { popup_close(); return true; }
    if (*target == FILE_SHEET_CLOSE || (*target == NAV_BACK && view->action_sheet))
    {
        files_sheet_close(view);
        return true;
    }
    if (view->action_sheet)
    {
        if (*target == FILE_ACT_OPEN)
        {
            unsigned row = view->action_row;
            files_sheet_close(view);
            if (row < view->count && !files_open_row(view, row, true))
            {
                files_render();
                focus_restore(0);
            }
            return true;
        }
        if (*target == FILE_ACT_INSTALL)
        {
            char path[STORAGE_PATH_MAX];
            snprintf(path, sizeof(path), "%s", view->action_path);
            files_sheet_close(view);
            storage_volume_t vol = storage_available(STORAGE_SD) ? STORAGE_SD : STORAGE_FLASH;
            uint32_t ticket = 0;
            if (app_installer_start_package(path, vol, &ticket))
                epd_app_toast(epd_get_str(files_install_started), 2200);
            else
                popup_open_i18n(LV_EXT_STR_ID(platform_operation_failed), NULL);
            return true;
        }
        if (*target == FILE_ACT_WALLPAPER)
        {
            char path[STORAGE_PATH_MAX];
            snprintf(path, sizeof(path), "%s", view->action_path);
            files_sheet_close(view);
            if (epd_app_set_lock_wallpaper(path))
                epd_app_toast(epd_get_str(files_wallpaper_set), 2200);
            else
                popup_open_i18n(LV_EXT_STR_ID(platform_operation_failed), NULL);
            return true;
        }
        if (*target == FILE_ACT_DETAILS)
        {
            files_open_details_sheet(view);
            return true;
        }
        if (*target == FILE_ACT_RENAME)
        {
            files_open_rename_sheet(view);
            return true;
        }
        if (*target == FILE_ACT_DELETE)
        {
            if (!view->delete_armed)
            {
                view->delete_armed = true;
                if (view->delete_btn)
                {
                    bloom_style_button_primary(view->delete_btn, BLOOM_RADIUS_CTRL);
                    lv_obj_t *lbl = lv_obj_get_child(view->delete_btn, 0);
                    if (lbl) text_update(lbl, epd_get_str(files_act_delete_confirm));
                }
                return true;
            }
            char path[STORAGE_PATH_MAX];
            bool is_dir = view->action_is_dir;
            snprintf(path, sizeof(path), "%s", view->action_path);
            files_sheet_close(view);
            storage_lock();
            int rc = is_dir ? rmdir(path) : unlink(path);
            storage_unlock();
            if (rc == 0)
            {
                view->indexed_path[0] = '\0';
                files_cache_reset(view);
                files_render();
                epd_app_toast(epd_get_str(files_deleted), 1800);
            }
            else
            {
                popup_open_i18n(LV_EXT_STR_ID(platform_operation_failed), NULL);
            }
            return true;
        }
        return true;
    }
    if (view->picker)
    {
        if (*target == NAV_BACK && !view->path[0]) picker_detach(view);
        if (*target != NAV_BACK && !view->pick) return true;
        if (*target != NAV_BACK && (storage_changing() || storage_release_requested())) return true;
        if (*target != NAV_BACK && view->path[0] && !strcmp(storage_path_root(view->path), STORAGE_SD_ROOT) &&
            !storage_session_valid(STORAGE_SD, view->card_session))
        { files_storage_changed(); return true; }
    }
    if (*target == FILE_PICK_FOLDER && view->pick_folder && view->path[0])
    {
        if (view->pick(view->path, view->pick_context))
        {
            picker_detach(view);
            if (!ui_navigation_back()) popup_open_i18n(LV_EXT_STR_ID(platform_back_failed), NULL);
        }
        return true;
    }
    if (*target <= FILE_FILTER_BASE && *target > FILE_FILTER_BASE - (int)FILE_FILTER_COUNT)
    {
        uint8_t nf = (uint8_t)(FILE_FILTER_BASE - *target);
        if (view->filter != nf)
        {
            view->filter = nf;
            view->first = 0;
            files_render();
        }
        return true;
    }
    if (*target <= FILE_MENU_ROW_BASE && *target > FILE_MENU_ROW_BASE - (int)view->count)
    {
        unsigned row = (unsigned)(FILE_MENU_ROW_BASE - *target);
        files_open_action_sheet(view, row);
        return true;
    }
    if (view->choosing)
    {
        if (*target == NAV_BACK) view->choosing = false;
        else if (*target == FILE_PREVIOUS && view->handler_first)
            view->handler_first -= LV_MIN(view->handler_first, view->page_rows);
        else if (*target == FILE_NEXT && view->more) view->handler_first += view->count;
        else if (*target >= FILE_ROW_BASE && *target < FILE_ROW_BASE + (int)view->count)
        {
            unsigned row = *target - FILE_ROW_BASE;
            rt_err_t result = !strcmp(storage_path_root(view->selected), STORAGE_SD_ROOT) &&
                              !storage_session_valid(STORAGE_SD, view->card_session) ? -RT_EIO :
                              app_content_open(view->handlers[row].id, view->selected);
            if (result != RT_EOK) { content_error_popup(result); return true; }
            view->choosing = false;
        }
        else return false;
        files_render();
        focus_restore(0);
        return true;
    }
    if (*target == NAV_BACK && view->path[0])
    {
        char *slash = strrchr(view->path, '/');
        if (slash) *slash = 0;
        view->first = 0;
    }
    else if (*target == FILE_PREVIOUS && view->first) view->first -= LV_MIN(view->first, view->page_rows);
    else if (*target == FILE_NEXT && view->page_failed) { /* Retry the same page. */ }
    else if (*target == FILE_NEXT && view->more) view->first += view->count;
    else if (*target >= FILE_ROW_BASE && *target < FILE_ROW_BASE + (int)view->count)
    {
        if (files_open_row(view, (unsigned)(*target - FILE_ROW_BASE), false)) return true;
    }
    else return false;
    files_render();
    focus_restore(0);
    return true;
}

static int app_main(intent_t intent)
{
    (void)intent;
    return ui_navigation_start("files", UI_PAGE_FILES);
}
BUILTIN_APP_EXPORT(LV_EXT_STR_ID(platform_app_files), NULL, "files", app_main, 1);
