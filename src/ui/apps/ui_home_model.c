#include "ui_home_model.h"
#include <stdio.h>
#include <string.h>

static bool id_valid(const char *id)
{
    if (!id || !id[0]) return false;
    for (unsigned i = 0; i < UI_HOME_ID_CAPACITY; ++i)
    {
        unsigned char c = (unsigned char)id[i];
        if (!c) return true;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return false;
}

static bool widget_id_valid(const char *id)
{
    if (!id || !id[0]) return false;
    for (unsigned i = 0; i < UI_HOME_WIDGET_ID_MAX; ++i)
    {
        unsigned char c = (unsigned char)id[i];
        if (!c) return true;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return false;
}

bool ui_home_model_valid(const ui_home_model_t *model)
{
    if (!model || model->count > UI_HOME_DOCK_CAPACITY) return false;
    for (unsigned i = 0; i < model->count; ++i)
    {
        if (!id_valid(model->ids[i])) return false;
        for (unsigned j = 0; j < i; ++j)
            if (!strcmp(model->ids[i], model->ids[j])) return false;
    }
    return true;
}

bool ui_home_model_contains(const ui_home_model_t *model, const char *id)
{
    if (!id || !ui_home_model_valid(model)) return false;
    for (unsigned i = 0; i < model->count; ++i)
        if (!strcmp(model->ids[i], id)) return true;
    return false;
}

bool ui_home_model_pin(ui_home_model_t *model, const char *id)
{
    if (!ui_home_model_valid(model) || !id_valid(id)) return false;
    if (ui_home_model_contains(model, id)) return true;
    if (model->count == UI_HOME_DOCK_CAPACITY) return false;
    memset(model->ids[model->count], 0, UI_HOME_ID_CAPACITY);
    strcpy(model->ids[model->count++], id);
    return true;
}

bool ui_home_model_unpin(ui_home_model_t *model, const char *id)
{
    if (!id || !ui_home_model_valid(model)) return false;
    for (unsigned i = 0; i < model->count; ++i)
        if (!strcmp(model->ids[i], id))
        {
            --model->count;
            memmove(model->ids[i], model->ids[i + 1],
                    (model->count - i) * UI_HOME_ID_CAPACITY);
            memset(model->ids[model->count], 0, UI_HOME_ID_CAPACITY);
            return true;
        }
    return false;
}

unsigned ui_home_page_count(unsigned count)
{
    return count / UI_HOME_GRID_CAPACITY + (count % UI_HOME_GRID_CAPACITY != 0);
}

unsigned ui_home_page_clamp(unsigned page, unsigned count)
{
    unsigned pages = ui_home_page_count(count);
    return !pages ? 0 : page < pages ? page : pages - 1;
}

int ui_home_dock_x(unsigned index, unsigned count)
{
    if (!count || count > UI_HOME_DOCK_CAPACITY || index >= count) return 0;
    int gap = (660 - (int)count * 100) / (int)(count + 1);
    return gap + (int)index * (100 + gap);
}

/* ==================== Bloom Home Layout v2 ==================== */

static bool span_valid(uint8_t kind, uint8_t sx, uint8_t sy)
{
    if (kind == UI_HOME_ITEM_APP) return sx == 1u && sy == 1u;
    if (kind == UI_HOME_ITEM_FOLDER) return (sx == 1u && sy == 1u) || (sx == 2u && sy == 2u);
    if (kind == UI_HOME_ITEM_WIDGET)
        return (sx == 2u && sy == 1u) || (sx == 2u && sy == 2u) ||
               (sx == 4u && sy == 1u) || (sx == 4u && sy == 2u);
    return false;
}

ui_home_folder_t *ui_home_layout_find_folder(ui_home_layout_t *layout, uint16_t folder_id)
{
    if (!layout || !folder_id) return NULL;
    for (unsigned i = 0; i < layout->folder_count && i < UI_HOME_MAX_FOLDERS; ++i)
        if (layout->folders[i].id == folder_id) return &layout->folders[i];
    return NULL;
}

const ui_home_folder_t *ui_home_layout_find_folder_const(const ui_home_layout_t *layout, uint16_t folder_id)
{
    if (!layout || !folder_id) return NULL;
    for (unsigned i = 0; i < layout->folder_count && i < UI_HOME_MAX_FOLDERS; ++i)
        if (layout->folders[i].id == folder_id) return &layout->folders[i];
    return NULL;
}

bool ui_home_layout_valid(const ui_home_layout_t *layout)
{
    if (!layout) return false;
    if (layout->mode > UI_HOME_MODE_DRAWER) return false;
    if (layout->page_count == 0 || layout->page_count > UI_HOME_MAX_PAGES) return false;
    if (layout->dock_count > UI_HOME_DOCK_MAX) return false;
    if (layout->item_count > UI_HOME_MAX_ITEMS) return false;
    if (layout->folder_count > UI_HOME_MAX_FOLDERS) return false;

    for (unsigned i = 0; i < layout->dock_count; ++i)
        if (!id_valid(layout->dock[i])) return false;

    for (unsigned i = 0; i < layout->folder_count; ++i)
    {
        const ui_home_folder_t *f = &layout->folders[i];
        if (!f->id || f->count > UI_HOME_FOLDER_MAX_APPS) return false;
        for (unsigned j = 0; j < f->count; ++j)
            if (!id_valid(f->apps[j])) return false;
    }

    uint8_t occ[UI_HOME_MAX_PAGES][UI_HOME_ROWS][UI_HOME_COLS];
    memset(occ, 0, sizeof(occ));
    for (unsigned i = 0; i < layout->item_count; ++i)
    {
        const ui_home_item_t *it = &layout->items[i];
        if (it->page >= layout->page_count) return false;
        if (!span_valid(it->kind, it->span_x, it->span_y)) return false;
        if ((unsigned)it->col + it->span_x > UI_HOME_COLS ||
            (unsigned)it->row + it->span_y > UI_HOME_ROWS) return false;
        if (it->kind == UI_HOME_ITEM_APP && !id_valid(it->app_id)) return false;
        if (it->kind == UI_HOME_ITEM_WIDGET &&
            (!id_valid(it->app_id) || !widget_id_valid(it->widget_id))) return false;
        if (it->kind == UI_HOME_ITEM_FOLDER &&
            !ui_home_layout_find_folder_const(layout, it->folder_id)) return false;
        for (unsigned r = it->row; r < (unsigned)it->row + it->span_y; ++r)
            for (unsigned c = it->col; c < (unsigned)it->col + it->span_x; ++c)
            {
                if (occ[it->page][r][c]) return false;
                occ[it->page][r][c] = 1u;
            }
    }
    return true;
}

bool ui_home_layout_can_place(const ui_home_layout_t *layout, uint8_t page,
                              uint8_t col, uint8_t row, uint8_t sx, uint8_t sy,
                              int ignore_item_idx)
{
    if (!layout || page >= UI_HOME_MAX_PAGES || !sx || !sy) return false;
    if ((unsigned)col + sx > UI_HOME_COLS || (unsigned)row + sy > UI_HOME_ROWS) return false;

    for (unsigned i = 0; i < layout->item_count; ++i)
    {
        if ((int)i == ignore_item_idx) continue;
        const ui_home_item_t *it = &layout->items[i];
        if (it->page != page) continue;
        if (col < it->col + it->span_x && col + sx > it->col &&
            row < it->row + it->span_y && row + sy > it->row)
            return false;
    }
    return true;
}

bool ui_home_layout_find_space(const ui_home_layout_t *layout, uint8_t pref_page,
                               uint8_t sx, uint8_t sy,
                               uint8_t *out_page, uint8_t *out_col, uint8_t *out_row)
{
    if (!layout || !sx || !sy || sx > UI_HOME_COLS || sy > UI_HOME_ROWS) return false;
    uint8_t start = pref_page < UI_HOME_MAX_PAGES ? pref_page : 0u;
    for (unsigned off = 0; off < UI_HOME_MAX_PAGES; ++off)
    {
        uint8_t p = (uint8_t)((start + off) % UI_HOME_MAX_PAGES);
        for (uint8_t r = 0; r + sy <= UI_HOME_ROWS; ++r)
        {
            for (uint8_t c = 0; c + sx <= UI_HOME_COLS; ++c)
            {
                if (ui_home_layout_can_place(layout, p, c, r, sx, sy, -1))
                {
                    if (out_page) *out_page = p;
                    if (out_col) *out_col = c;
                    if (out_row) *out_row = r;
                    return true;
                }
            }
        }
    }
    return false;
}

void ui_home_layout_trim_pages(ui_home_layout_t *layout)
{
    if (!layout) return;
    uint8_t max_page = 0u;
    for (unsigned i = 0; i < layout->item_count; ++i)
        if (layout->items[i].page > max_page) max_page = layout->items[i].page;
    layout->page_count = (uint8_t)(max_page + 1u);
    if (layout->page_count > UI_HOME_MAX_PAGES) layout->page_count = UI_HOME_MAX_PAGES;
}

bool ui_home_layout_dock_contains(const ui_home_layout_t *layout, const char *app_id)
{
    if (!layout || !app_id || !app_id[0]) return false;
    for (unsigned i = 0; i < layout->dock_count && i < UI_HOME_DOCK_MAX; ++i)
        if (!strcmp(layout->dock[i], app_id)) return true;
    return false;
}

bool ui_home_layout_contains_app(const ui_home_layout_t *layout, const char *app_id)
{
    if (!layout || !app_id || !app_id[0]) return false;
    if (ui_home_layout_dock_contains(layout, app_id)) return true;
    for (unsigned i = 0; i < layout->item_count; ++i)
        if (layout->items[i].kind == UI_HOME_ITEM_APP && !strcmp(layout->items[i].app_id, app_id))
            return true;
    for (unsigned i = 0; i < layout->folder_count; ++i)
        for (unsigned j = 0; j < layout->folders[i].count; ++j)
            if (!strcmp(layout->folders[i].apps[j], app_id)) return true;
    return false;
}

static bool catalog_has(const char *const *ids, unsigned count, const char *target)
{
    for (unsigned i = 0; i < count; ++i)
        if (ids[i] && !strcmp(ids[i], target)) return true;
    return false;
}

static bool append_item(ui_home_layout_t *layout, const ui_home_item_t *item)
{
    if (!layout || !item || layout->item_count >= UI_HOME_MAX_ITEMS) return false;
    if (!ui_home_layout_can_place(layout, item->page, item->col, item->row, item->span_x, item->span_y, -1))
        return false;
    layout->items[layout->item_count++] = *item;
    if (item->page + 1u > layout->page_count) layout->page_count = (uint8_t)(item->page + 1u);
    return true;
}

void ui_home_layout_init_preset(ui_home_layout_t *layout,
                                const char *const *catalog_ids, unsigned catalog_count,
                                const ui_home_model_t *legacy_dock)
{
    memset(layout, 0, sizeof(*layout));
    layout->mode = UI_HOME_MODE_SINGLE;
    layout->page_count = 1u;
    layout->next_folder_id = 1u;

    /* 1. Floating Tonal Dock (up to 4 apps): migrate legacy dock or apply Bloom signature defaults */
    if (legacy_dock && ui_home_model_valid(legacy_dock) && legacy_dock->count > 0)
    {
        for (unsigned i = 0; i < legacy_dock->count && layout->dock_count < UI_HOME_DOCK_MAX; ++i)
            snprintf(layout->dock[layout->dock_count++], UI_HOME_ID_CAPACITY, "%s", legacy_dock->ids[i]);
    }
    else
    {
        static const char *const preferred_dock[] = {
            "books", "notes", "ai_demo", "settings", "files", "music", "weather", "calendr"
        };
        for (unsigned i = 0; i < sizeof(preferred_dock) / sizeof(preferred_dock[0]) &&
                             layout->dock_count < UI_HOME_DOCK_MAX; ++i)
        {
            if (catalog_has(catalog_ids, catalog_count, preferred_dock[i]))
                snprintf(layout->dock[layout->dock_count++], UI_HOME_ID_CAPACITY, "%s", preferred_dock[i]);
        }
        for (unsigned i = 0; i < catalog_count && layout->dock_count < UI_HOME_DOCK_MAX; ++i)
        {
            if (catalog_ids[i] && id_valid(catalog_ids[i]) &&
                !ui_home_layout_dock_contains(layout, catalog_ids[i]))
                snprintf(layout->dock[layout->dock_count++], UI_HOME_ID_CAPACITY, "%s", catalog_ids[i]);
        }
    }

    /* 2. Row 0: Bloom Signature 2x1 Clock + 2x1 Weather (or Calendar fallback) */
    ui_home_item_t clock_w = {
        .kind = UI_HOME_ITEM_WIDGET, .page = 0, .col = 0, .row = 0, .span_x = 2, .span_y = 1
    };
    strcpy(clock_w.app_id, "system");
    strcpy(clock_w.widget_id, "clock");
    append_item(layout, &clock_w);

    if (catalog_has(catalog_ids, catalog_count, "weather"))
    {
        ui_home_item_t wx = {
            .kind = UI_HOME_ITEM_WIDGET, .page = 0, .col = 2, .row = 0, .span_x = 2, .span_y = 1
        };
        strcpy(wx.app_id, "weather");
        strcpy(wx.widget_id, "current");
        append_item(layout, &wx);
    }
    else if (catalog_has(catalog_ids, catalog_count, "calendr"))
    {
        ui_home_item_t cal = {
            .kind = UI_HOME_ITEM_WIDGET, .page = 0, .col = 2, .row = 0, .span_x = 2, .span_y = 1
        };
        strcpy(cal.app_id, "calendr");
        strcpy(cal.widget_id, "today");
        append_item(layout, &cal);
    }

    /* 3. Row 1: Bloom Signature 4x1 Books Now-Reading Progress Widget */
    if (catalog_has(catalog_ids, catalog_count, "books"))
    {
        ui_home_item_t bk = {
            .kind = UI_HOME_ITEM_WIDGET, .page = 0, .col = 0, .row = 1, .span_x = 4, .span_y = 1
        };
        strcpy(bk.app_id, "books");
        strcpy(bk.widget_id, "now_reading");
        append_item(layout, &bk);
    }

    /* 4. Rows 2..4 & overflow pages: Remaining installed apps in clean priority order */
    ui_home_layout_reconcile(layout, catalog_ids, catalog_count);
}

bool ui_home_layout_reconcile(ui_home_layout_t *layout,
                              const char *const *catalog_ids, unsigned catalog_count)
{
    if (!layout || !catalog_ids) return false;
    bool changed = false;
    for (unsigned i = 0; i < catalog_count; ++i)
    {
        const char *id = catalog_ids[i];
        if (!id || !id_valid(id) || ui_home_layout_contains_app(layout, id)) continue;
        if (layout->item_count >= UI_HOME_MAX_ITEMS) break;
        uint8_t p = 0, c = 0, r = 0;
        if (!ui_home_layout_find_space(layout, 0, 1, 1, &p, &c, &r)) break;
        ui_home_item_t it = {
            .kind = UI_HOME_ITEM_APP, .page = p, .col = c, .row = r, .span_x = 1, .span_y = 1
        };
        snprintf(it.app_id, sizeof(it.app_id), "%s", id);
        if (append_item(layout, &it)) changed = true;
    }
    ui_home_layout_trim_pages(layout);
    return changed;
}

static void remove_item_at(ui_home_layout_t *layout, unsigned idx)
{
    if (!layout || idx >= layout->item_count) return;
    --layout->item_count;
    if (idx < layout->item_count)
        memmove(&layout->items[idx], &layout->items[idx + 1],
                (layout->item_count - idx) * sizeof(ui_home_item_t));
    memset(&layout->items[layout->item_count], 0, sizeof(ui_home_item_t));
}

static void remove_folder_at(ui_home_layout_t *layout, unsigned idx)
{
    if (!layout || idx >= layout->folder_count) return;
    --layout->folder_count;
    if (idx < layout->folder_count)
        memmove(&layout->folders[idx], &layout->folders[idx + 1],
                (layout->folder_count - idx) * sizeof(ui_home_folder_t));
    memset(&layout->folders[layout->folder_count], 0, sizeof(ui_home_folder_t));
}

static int find_folder_item_idx(const ui_home_layout_t *layout, uint16_t folder_id)
{
    for (unsigned i = 0; i < layout->item_count; ++i)
        if (layout->items[i].kind == UI_HOME_ITEM_FOLDER && layout->items[i].folder_id == folder_id)
            return (int)i;
    return -1;
}

bool ui_home_layout_dock_pin(ui_home_layout_t *layout, const char *app_id)
{
    if (!layout || !id_valid(app_id)) return false;
    if (ui_home_layout_dock_contains(layout, app_id)) return true;
    if (layout->dock_count >= UI_HOME_DOCK_MAX) return false;
    /* Remove standalone app item from grid or folder before moving to Dock */
    for (unsigned i = 0; i < layout->item_count; ++i)
    {
        if (layout->items[i].kind == UI_HOME_ITEM_APP && !strcmp(layout->items[i].app_id, app_id))
        {
            remove_item_at(layout, i);
            break;
        }
    }
    for (unsigned i = 0; i < layout->folder_count; ++i)
    {
        ui_home_folder_t *f = &layout->folders[i];
        for (unsigned j = 0; j < f->count; ++j)
        {
            if (!strcmp(f->apps[j], app_id))
            {
                --f->count;
                memmove(f->apps[j], f->apps[j + 1], (f->count - j) * UI_HOME_ID_CAPACITY);
                memset(f->apps[f->count], 0, UI_HOME_ID_CAPACITY);
                if (f->count <= 1u) ui_home_layout_folder_dissolve(layout, f->id);
                goto pinned;
            }
        }
    }
pinned:
    snprintf(layout->dock[layout->dock_count++], UI_HOME_ID_CAPACITY, "%s", app_id);
    ui_home_layout_trim_pages(layout);
    return true;
}

bool ui_home_layout_dock_unpin(ui_home_layout_t *layout, const char *app_id)
{
    if (!layout || !app_id) return false;
    for (unsigned i = 0; i < layout->dock_count; ++i)
    {
        if (!strcmp(layout->dock[i], app_id))
        {
            --layout->dock_count;
            memmove(layout->dock[i], layout->dock[i + 1],
                    (layout->dock_count - i) * UI_HOME_ID_CAPACITY);
            memset(layout->dock[layout->dock_count], 0, UI_HOME_ID_CAPACITY);
            /* Place back onto grid if space permits */
            uint8_t p = 0, c = 0, r = 0;
            if (ui_home_layout_find_space(layout, 0, 1, 1, &p, &c, &r))
            {
                ui_home_item_t it = {
                    .kind = UI_HOME_ITEM_APP, .page = p, .col = c, .row = r, .span_x = 1, .span_y = 1
                };
                snprintf(it.app_id, sizeof(it.app_id), "%s", app_id);
                append_item(layout, &it);
            }
            ui_home_layout_trim_pages(layout);
            return true;
        }
    }
    return false;
}

bool ui_home_layout_remove_app(ui_home_layout_t *layout, const char *app_id)
{
    if (!layout || !app_id || !app_id[0]) return false;
    bool changed = false;
    for (unsigned i = 0; i < layout->dock_count; ++i)
    {
        if (!strcmp(layout->dock[i], app_id))
        {
            --layout->dock_count;
            memmove(layout->dock[i], layout->dock[i + 1],
                    (layout->dock_count - i) * UI_HOME_ID_CAPACITY);
            memset(layout->dock[layout->dock_count], 0, UI_HOME_ID_CAPACITY);
            changed = true;
            break;
        }
    }
    for (unsigned i = 0; i < layout->item_count; )
    {
        if ((layout->items[i].kind == UI_HOME_ITEM_APP || layout->items[i].kind == UI_HOME_ITEM_WIDGET) &&
            !strcmp(layout->items[i].app_id, app_id))
        {
            remove_item_at(layout, i);
            changed = true;
        }
        else ++i;
    }
    for (unsigned i = 0; i < layout->folder_count; )
    {
        ui_home_folder_t *f = &layout->folders[i];
        bool removed = false;
        for (unsigned j = 0; j < f->count; ++j)
        {
            if (!strcmp(f->apps[j], app_id))
            {
                --f->count;
                memmove(f->apps[j], f->apps[j + 1], (f->count - j) * UI_HOME_ID_CAPACITY);
                memset(f->apps[f->count], 0, UI_HOME_ID_CAPACITY);
                changed = removed = true;
                break;
            }
        }
        if (removed && f->count <= 1u)
            ui_home_layout_folder_dissolve(layout, f->id);
        else
            ++i;
    }
    ui_home_layout_trim_pages(layout);
    return changed;
}

bool ui_home_layout_move_item(ui_home_layout_t *layout, unsigned item_idx,
                              uint8_t page, uint8_t col, uint8_t row)
{
    if (!layout || item_idx >= layout->item_count) return false;
    ui_home_item_t *it = &layout->items[item_idx];
    if (!ui_home_layout_can_place(layout, page, col, row, it->span_x, it->span_y, (int)item_idx))
        return false;
    it->page = page;
    it->col = col;
    it->row = row;
    ui_home_layout_trim_pages(layout);
    return true;
}

bool ui_home_layout_add_widget(ui_home_layout_t *layout, uint8_t pref_page,
                               const char *app_id, const char *widget_id,
                               uint8_t sx, uint8_t sy)
{
    if (!layout || !id_valid(app_id) || !widget_id_valid(widget_id)) return false;
    if (!span_valid(UI_HOME_ITEM_WIDGET, sx, sy) || layout->item_count >= UI_HOME_MAX_ITEMS) return false;
    uint8_t p = 0, c = 0, r = 0;
    if (!ui_home_layout_find_space(layout, pref_page, sx, sy, &p, &c, &r)) return false;
    ui_home_item_t it = {
        .kind = UI_HOME_ITEM_WIDGET, .page = p, .col = c, .row = r, .span_x = sx, .span_y = sy
    };
    snprintf(it.app_id, sizeof(it.app_id), "%s", app_id);
    snprintf(it.widget_id, sizeof(it.widget_id), "%s", widget_id);
    return append_item(layout, &it);
}

bool ui_home_layout_resize_widget(ui_home_layout_t *layout, unsigned item_idx,
                                  uint8_t sx, uint8_t sy)
{
    if (!layout || item_idx >= layout->item_count) return false;
    ui_home_item_t *it = &layout->items[item_idx];
    if (it->kind != UI_HOME_ITEM_WIDGET || !span_valid(UI_HOME_ITEM_WIDGET, sx, sy)) return false;
    int8_t dc_list[] = {0, -1, -2, -3};
    int8_t dr_list[] = {0, -1};
    for (unsigned di = 0; di < sizeof(dr_list); ++di)
    {
        for (unsigned ci = 0; ci < sizeof(dc_list); ++ci)
        {
            int nc = (int)it->col + dc_list[ci];
            int nr = (int)it->row + dr_list[di];
            if (nc < 0 || nr < 0) continue;
            if (ui_home_layout_can_place(layout, it->page, (uint8_t)nc, (uint8_t)nr, sx, sy, (int)item_idx))
            {
                it->col = (uint8_t)nc;
                it->row = (uint8_t)nr;
                it->span_x = sx;
                it->span_y = sy;
                return true;
            }
        }
    }
    return false;
}

bool ui_home_layout_remove_item(ui_home_layout_t *layout, unsigned item_idx)
{
    if (!layout || item_idx >= layout->item_count) return false;
    if (layout->items[item_idx].kind == UI_HOME_ITEM_FOLDER)
        return ui_home_layout_folder_dissolve(layout, layout->items[item_idx].folder_id);
    remove_item_at(layout, item_idx);
    ui_home_layout_trim_pages(layout);
    return true;
}

/* ==================== HyperOS Dual-Form Folders ==================== */

static uint16_t allocate_folder_id(ui_home_layout_t *layout)
{
    uint16_t id = layout->next_folder_id ? layout->next_folder_id : 1u;
    for (unsigned tries = 0; tries < 64u; ++tries)
    {
        if (id && !ui_home_layout_find_folder(layout, id))
        {
            layout->next_folder_id = (uint16_t)(id + 1u);
            if (!layout->next_folder_id) layout->next_folder_id = 1u;
            return id;
        }
        ++id;
        if (!id) id = 1u;
    }
    return 0u;
}

bool ui_home_layout_create_folder_from_app(ui_home_layout_t *layout, unsigned item_idx,
                                           const char *default_name, uint16_t *out_folder_id)
{
    if (!layout || item_idx >= layout->item_count) return false;
    if (layout->items[item_idx].kind != UI_HOME_ITEM_APP) return false;
    if (layout->folder_count >= UI_HOME_MAX_FOLDERS) return false;
    uint16_t fid = allocate_folder_id(layout);
    if (!fid) return false;

    ui_home_folder_t *f = &layout->folders[layout->folder_count++];
    memset(f, 0, sizeof(*f));
    f->id = fid;
    snprintf(f->name, sizeof(f->name), "%s", (default_name && default_name[0]) ? default_name : "Folder");
    snprintf(f->apps[0], UI_HOME_ID_CAPACITY, "%s", layout->items[item_idx].app_id);
    f->count = 1u;

    layout->items[item_idx].kind = UI_HOME_ITEM_FOLDER;
    layout->items[item_idx].folder_id = fid;
    layout->items[item_idx].app_id[0] = '\0';
    layout->items[item_idx].span_x = 1u;
    layout->items[item_idx].span_y = 1u;
    if (out_folder_id) *out_folder_id = fid;
    return true;
}

bool ui_home_layout_merge_to_folder(ui_home_layout_t *layout, unsigned dst_idx, unsigned src_idx,
                                    const char *default_name)
{
    if (!layout || dst_idx >= layout->item_count || src_idx >= layout->item_count || dst_idx == src_idx)
        return false;
    if (layout->items[src_idx].kind != UI_HOME_ITEM_APP) return false;

    char src_app[UI_HOME_ID_CAPACITY];
    snprintf(src_app, sizeof(src_app), "%s", layout->items[src_idx].app_id);

    if (layout->items[dst_idx].kind == UI_HOME_ITEM_APP)
    {
        uint16_t fid = 0;
        if (!ui_home_layout_create_folder_from_app(layout, dst_idx, default_name, &fid)) return false;
        ui_home_folder_t *f = ui_home_layout_find_folder(layout, fid);
        snprintf(f->apps[f->count++], UI_HOME_ID_CAPACITY, "%s", src_app);
        remove_item_at(layout, src_idx);
        ui_home_layout_trim_pages(layout);
        return true;
    }
    if (layout->items[dst_idx].kind == UI_HOME_ITEM_FOLDER)
    {
        ui_home_folder_t *f = ui_home_layout_find_folder(layout, layout->items[dst_idx].folder_id);
        if (!f || f->count >= UI_HOME_FOLDER_MAX_APPS) return false;
        for (unsigned i = 0; i < f->count; ++i)
            if (!strcmp(f->apps[i], src_app)) return false;
        snprintf(f->apps[f->count++], UI_HOME_ID_CAPACITY, "%s", src_app);
        remove_item_at(layout, src_idx);
        ui_home_layout_trim_pages(layout);
        return true;
    }
    return false;
}

bool ui_home_layout_folder_toggle_size(ui_home_layout_t *layout, unsigned item_idx)
{
    if (!layout || item_idx >= layout->item_count) return false;
    ui_home_item_t *it = &layout->items[item_idx];
    if (it->kind != UI_HOME_ITEM_FOLDER) return false;
    if (it->span_x == 2u && it->span_y == 2u)
    {
        it->span_x = 1u;
        it->span_y = 1u;
        return true;
    }
    /* Expand 1x1 -> 2x2: try anchor and adjacent offsets on same page first */
    static const int8_t offsets[4][2] = {{0, 0}, {-1, 0}, {0, -1}, {-1, -1}};
    for (unsigned i = 0; i < 4u; ++i)
    {
        int nc = (int)it->col + offsets[i][0];
        int nr = (int)it->row + offsets[i][1];
        if (nc < 0 || nr < 0) continue;
        if (ui_home_layout_can_place(layout, it->page, (uint8_t)nc, (uint8_t)nr, 2u, 2u, (int)item_idx))
        {
            it->col = (uint8_t)nc;
            it->row = (uint8_t)nr;
            it->span_x = 2u;
            it->span_y = 2u;
            return true;
        }
    }
    /* Otherwise check any 2x2 open region on the same page */
    for (uint8_t r = 0; r + 2u <= UI_HOME_ROWS; ++r)
        for (uint8_t c = 0; c + 2u <= UI_HOME_COLS; ++c)
            if (ui_home_layout_can_place(layout, it->page, c, r, 2u, 2u, (int)item_idx))
            {
                it->col = c;
                it->row = r;
                it->span_x = 2u;
                it->span_y = 2u;
                return true;
            }
    return false;
}

bool ui_home_layout_folder_add_app(ui_home_layout_t *layout, uint16_t folder_id, const char *app_id)
{
    if (!layout || !id_valid(app_id)) return false;
    ui_home_folder_t *f = ui_home_layout_find_folder(layout, folder_id);
    if (!f || f->count >= UI_HOME_FOLDER_MAX_APPS) return false;
    for (unsigned i = 0; i < f->count; ++i)
        if (!strcmp(f->apps[i], app_id)) return true;

    /* Remove app from grid, dock, or any other folder so each app lives in one place */
    for (unsigned i = 0; i < layout->item_count; ++i)
    {
        if (layout->items[i].kind == UI_HOME_ITEM_APP && !strcmp(layout->items[i].app_id, app_id))
        {
            remove_item_at(layout, i);
            break;
        }
    }
    for (unsigned i = 0; i < layout->dock_count; ++i)
    {
        if (!strcmp(layout->dock[i], app_id))
        {
            --layout->dock_count;
            memmove(layout->dock[i], layout->dock[i + 1],
                    (layout->dock_count - i) * UI_HOME_ID_CAPACITY);
            memset(layout->dock[layout->dock_count], 0, UI_HOME_ID_CAPACITY);
            break;
        }
    }
    for (unsigned i = 0; i < layout->folder_count; )
    {
        ui_home_folder_t *other = &layout->folders[i];
        if (other->id == folder_id) { ++i; continue; }
        bool removed = false;
        for (unsigned j = 0; j < other->count; ++j)
        {
            if (!strcmp(other->apps[j], app_id))
            {
                --other->count;
                memmove(other->apps[j], other->apps[j + 1], (other->count - j) * UI_HOME_ID_CAPACITY);
                memset(other->apps[other->count], 0, UI_HOME_ID_CAPACITY);
                removed = true;
                break;
            }
        }
        if (removed && other->count <= 1u)
            ui_home_layout_folder_dissolve(layout, other->id);
        else
            ++i;
    }

    /* Re-lookup f in case dissolving another folder shifted folders[] */
    f = ui_home_layout_find_folder(layout, folder_id);
    if (!f || f->count >= UI_HOME_FOLDER_MAX_APPS) return false;
    snprintf(f->apps[f->count++], UI_HOME_ID_CAPACITY, "%s", app_id);
    ui_home_layout_trim_pages(layout);
    return true;
}

bool ui_home_layout_folder_remove_app(ui_home_layout_t *layout, uint16_t folder_id, const char *app_id)
{
    if (!layout || !app_id) return false;
    ui_home_folder_t *f = ui_home_layout_find_folder(layout, folder_id);
    if (!f) return false;
    int f_item = find_folder_item_idx(layout, folder_id);
    uint8_t pref_page = f_item >= 0 ? layout->items[f_item].page : 0u;

    bool found = false;
    for (unsigned i = 0; i < f->count; ++i)
    {
        if (!strcmp(f->apps[i], app_id))
        {
            --f->count;
            memmove(f->apps[i], f->apps[i + 1], (f->count - i) * UI_HOME_ID_CAPACITY);
            memset(f->apps[f->count], 0, UI_HOME_ID_CAPACITY);
            found = true;
            break;
        }
    }
    if (!found) return false;

    /* Return removed app to home grid */
    uint8_t p = 0, c = 0, r = 0;
    if (ui_home_layout_find_space(layout, pref_page, 1u, 1u, &p, &c, &r))
    {
        ui_home_item_t it = {
            .kind = UI_HOME_ITEM_APP, .page = p, .col = c, .row = r, .span_x = 1, .span_y = 1
        };
        snprintf(it.app_id, sizeof(it.app_id), "%s", app_id);
        append_item(layout, &it);
    }

    /* Auto-dissolve folder when <= 1 app remains */
    f = ui_home_layout_find_folder(layout, folder_id);
    if (f && f->count <= 1u)
        ui_home_layout_folder_dissolve(layout, folder_id);
    ui_home_layout_trim_pages(layout);
    return true;
}

bool ui_home_layout_folder_move_front(ui_home_layout_t *layout, uint16_t folder_id, const char *app_id)
{
    if (!layout || !app_id) return false;
    ui_home_folder_t *f = ui_home_layout_find_folder(layout, folder_id);
    if (!f) return false;
    for (unsigned i = 1; i < f->count; ++i)
    {
        if (!strcmp(f->apps[i], app_id))
        {
            char tmp[UI_HOME_ID_CAPACITY];
            memcpy(tmp, f->apps[i], sizeof(tmp));
            memmove(f->apps[1], f->apps[0], i * UI_HOME_ID_CAPACITY);
            memcpy(f->apps[0], tmp, sizeof(tmp));
            return true;
        }
    }
    return false;
}

bool ui_home_layout_folder_rename(ui_home_layout_t *layout, uint16_t folder_id, const char *name)
{
    if (!layout || !name || !name[0]) return false;
    ui_home_folder_t *f = ui_home_layout_find_folder(layout, folder_id);
    if (!f) return false;
    snprintf(f->name, sizeof(f->name), "%s", name);
    return true;
}

bool ui_home_layout_folder_dissolve(ui_home_layout_t *layout, uint16_t folder_id)
{
    if (!layout || !folder_id) return false;
    int f_idx = -1;
    for (unsigned i = 0; i < layout->folder_count; ++i)
        if (layout->folders[i].id == folder_id) { f_idx = (int)i; break; }
    if (f_idx < 0) return false;

    ui_home_folder_t copy = layout->folders[f_idx];
    int item_idx = find_folder_item_idx(layout, folder_id);
    uint8_t pref_page = 0, anchor_col = 0, anchor_row = 0;
    if (item_idx >= 0)
    {
        pref_page = layout->items[item_idx].page;
        anchor_col = layout->items[item_idx].col;
        anchor_row = layout->items[item_idx].row;
        remove_item_at(layout, (unsigned)item_idx);
    }
    remove_folder_at(layout, (unsigned)f_idx);

    for (unsigned i = 0; i < copy.count; ++i)
    {
        if (layout->item_count >= UI_HOME_MAX_ITEMS) break;
        uint8_t p = pref_page, c = anchor_col, r = anchor_row;
        if (i > 0 || !ui_home_layout_can_place(layout, p, c, r, 1u, 1u, -1))
        {
            if (!ui_home_layout_find_space(layout, pref_page, 1u, 1u, &p, &c, &r)) break;
        }
        ui_home_item_t it = {
            .kind = UI_HOME_ITEM_APP, .page = p, .col = c, .row = r, .span_x = 1, .span_y = 1
        };
        snprintf(it.app_id, sizeof(it.app_id), "%s", copy.apps[i]);
        append_item(layout, &it);
    }
    ui_home_layout_trim_pages(layout);
    return true;
}
