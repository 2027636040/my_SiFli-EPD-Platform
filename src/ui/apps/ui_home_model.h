#ifndef UI_HOME_MODEL_H
#define UI_HOME_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#define UI_HOME_DOCK_CAPACITY 5u
/* The persisted identity uses the app_fwk ID capacity, not a catalog index. */
#define UI_HOME_ID_CAPACITY 16u
#define UI_HOME_GRID_CAPACITY 16u

/* Bloom Launcher 2.0 Free-Grid & Dual-Form Folder Constants */
#define UI_HOME_COLS 4u
#define UI_HOME_ROWS 5u
#define UI_HOME_MAX_PAGES 6u
#define UI_HOME_MAX_ITEMS 64u
#define UI_HOME_MAX_FOLDERS 12u
#define UI_HOME_FOLDER_MAX_APPS 24u
#define UI_HOME_FOLDER_NAME_MAX 32u
#define UI_HOME_DOCK_MAX 4u
#define UI_HOME_WIDGET_ID_MAX 24u

typedef struct
{
    uint32_t count;
    char ids[UI_HOME_DOCK_CAPACITY][UI_HOME_ID_CAPACITY];
} ui_home_model_t;

typedef enum
{
    UI_HOME_MODE_SINGLE = 0,
    UI_HOME_MODE_DRAWER = 1
} ui_home_mode_t;

typedef enum
{
    UI_HOME_ITEM_APP = 0,
    UI_HOME_ITEM_WIDGET = 1,
    UI_HOME_ITEM_FOLDER = 2
} ui_home_item_kind_t;

typedef struct
{
    uint8_t kind;
    uint8_t page;
    uint8_t col;
    uint8_t row;
    uint8_t span_x;
    uint8_t span_y;
    uint16_t folder_id;
    char app_id[UI_HOME_ID_CAPACITY];
    char widget_id[UI_HOME_WIDGET_ID_MAX];
} ui_home_item_t;

typedef struct
{
    uint16_t id;
    uint8_t count;
    uint8_t reserved;
    char name[UI_HOME_FOLDER_NAME_MAX];
    char apps[UI_HOME_FOLDER_MAX_APPS][UI_HOME_ID_CAPACITY];
} ui_home_folder_t;

typedef struct
{
    uint8_t mode;
    uint8_t page_count;
    uint8_t dock_count;
    uint8_t item_count;
    uint8_t folder_count;
    uint8_t reserved[3];
    uint16_t next_folder_id;
    uint16_t reserved2;
    char dock[UI_HOME_DOCK_MAX][UI_HOME_ID_CAPACITY];
    ui_home_item_t items[UI_HOME_MAX_ITEMS];
    ui_home_folder_t folders[UI_HOME_MAX_FOLDERS];
} ui_home_layout_t;

/* Legacy dock model APIs (retained for migration and compatibility tests). */
bool ui_home_model_valid(const ui_home_model_t *model);
bool ui_home_model_contains(const ui_home_model_t *model, const char *id);
bool ui_home_model_pin(ui_home_model_t *model, const char *id);
bool ui_home_model_unpin(ui_home_model_t *model, const char *id);
unsigned ui_home_page_count(unsigned count);
unsigned ui_home_page_clamp(unsigned page, unsigned count);
int ui_home_dock_x(unsigned index, unsigned count);

/* Bloom Home Layout v2 APIs (pure C, host-testable). */
bool ui_home_layout_valid(const ui_home_layout_t *layout);
void ui_home_layout_init_preset(ui_home_layout_t *layout,
                                const char *const *catalog_ids, unsigned catalog_count,
                                const ui_home_model_t *legacy_dock);
bool ui_home_layout_reconcile(ui_home_layout_t *layout,
                              const char *const *catalog_ids, unsigned catalog_count);

bool ui_home_layout_contains_app(const ui_home_layout_t *layout, const char *app_id);
bool ui_home_layout_dock_contains(const ui_home_layout_t *layout, const char *app_id);
bool ui_home_layout_dock_pin(ui_home_layout_t *layout, const char *app_id);
bool ui_home_layout_dock_unpin(ui_home_layout_t *layout, const char *app_id);
bool ui_home_layout_remove_app(ui_home_layout_t *layout, const char *app_id);

bool ui_home_layout_can_place(const ui_home_layout_t *layout, uint8_t page,
                              uint8_t col, uint8_t row, uint8_t sx, uint8_t sy,
                              int ignore_item_idx);
bool ui_home_layout_find_space(const ui_home_layout_t *layout, uint8_t pref_page,
                               uint8_t sx, uint8_t sy,
                               uint8_t *out_page, uint8_t *out_col, uint8_t *out_row);
bool ui_home_layout_move_item(ui_home_layout_t *layout, unsigned item_idx,
                              uint8_t page, uint8_t col, uint8_t row);
bool ui_home_layout_add_widget(ui_home_layout_t *layout, uint8_t pref_page,
                               const char *app_id, const char *widget_id,
                               uint8_t sx, uint8_t sy);
bool ui_home_layout_resize_widget(ui_home_layout_t *layout, unsigned item_idx,
                                  uint8_t sx, uint8_t sy);
bool ui_home_layout_remove_item(ui_home_layout_t *layout, unsigned item_idx);

/* HyperOS Dual-Form Folder APIs (1x1 Mini <-> 2x2 Direct-Launch Large). */
ui_home_folder_t *ui_home_layout_find_folder(ui_home_layout_t *layout, uint16_t folder_id);
const ui_home_folder_t *ui_home_layout_find_folder_const(const ui_home_layout_t *layout, uint16_t folder_id);
bool ui_home_layout_merge_to_folder(ui_home_layout_t *layout, unsigned dst_idx, unsigned src_idx,
                                    const char *default_name);
bool ui_home_layout_create_folder_from_app(ui_home_layout_t *layout, unsigned item_idx,
                                           const char *default_name, uint16_t *out_folder_id);
bool ui_home_layout_folder_toggle_size(ui_home_layout_t *layout, unsigned item_idx);
bool ui_home_layout_folder_add_app(ui_home_layout_t *layout, uint16_t folder_id, const char *app_id);
bool ui_home_layout_folder_remove_app(ui_home_layout_t *layout, uint16_t folder_id, const char *app_id);
bool ui_home_layout_folder_move_front(ui_home_layout_t *layout, uint16_t folder_id, const char *app_id);
bool ui_home_layout_folder_rename(ui_home_layout_t *layout, uint16_t folder_id, const char *name);
bool ui_home_layout_folder_dissolve(ui_home_layout_t *layout, uint16_t folder_id);
void ui_home_layout_trim_pages(ui_home_layout_t *layout);

#endif
