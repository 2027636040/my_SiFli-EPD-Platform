#include "app_service.h"
#include "epd_memory.h"
#include "platform/epd_locale.h"
#include "platform/epd_app.h"
#include "platform/epd_i18n.h"
#include "platform/epd_file_picker.h"
#include "board_model.h"
#include "board_store.h"
#include "board_load.h"
#include <stdio.h>
#include <string.h>

EPD_APP_DEFINE("board");
MODULE_INIT_DEF(NULL)
MODULE_CLEANUP_DEF(NULL)

typedef struct
{
    board_model_t *model;
    board_load_t *load;
    lv_obj_t *root, *back_button, *cover_button, *error_label, *title;
    lv_obj_t **bodies, **headings, **panels;
    lv_obj_t *screen;
    uint32_t revision, locale_revision, scale_revision;
    int content_bottom;
    board_message_t error;
    bool foreground, observed, relayout, loading;
} board_page_t;

static void show_result(board_page_t *page, board_model_t *model, board_message_t message);

static void push_board_cover(lv_event_t *event)
{
    board_page_t *page = lv_event_get_user_data(event);
    if (!page || !page->model) return;
    const char *title = (page->title && lv_label_get_text(page->title) && *lv_label_get_text(page->title))
                            ? lv_label_get_text(page->title)
                            : epd_get_str(board_settings_title);
    char body[256] = {0};
    size_t pos = 0;
    size_t idx = 0;
    for (const board_card_t *card = page->model->cards; card && idx < page->model->count; card = card->next, ++idx)
    {
        const char *h = (page->headings && page->headings[idx]) ? lv_label_get_text(page->headings[idx]) : NULL;
        const char *b = (page->bodies && page->bodies[idx]) ? lv_label_get_text(page->bodies[idx]) : NULL;
        if (h && *h && b && *b && pos + 8 < sizeof(body))
        {
            int n = snprintf(body + pos, sizeof(body) - pos, "%s%s: %s", pos ? "\n" : "", h, b);
            if (n > 0) pos += (size_t)n < (sizeof(body) - pos) ? (size_t)n : (sizeof(body) - pos - 1);
        }
        if (idx >= 2) break;
    }
    bool en = !strcmp(epd_locale_get(), "en_us");
    if (epd_app_publish_cover_poster("board", en ? "CONTENT BOARD" : "内容看板",
                                     title, body[0] ? body : (en ? "Live Information Board" : "实时信息看板"),
                                     en ? "Bloom E-Ink Edition" : "休眠看板封面"))
        epd_app_toast(en ? "Board set as sleep cover" : "已推送为休眠封面", 2000);
    else
        epd_app_toast(en ? "Cover update failed" : "休眠封面设置失败", 2000);
}

static const char *error_text(board_message_t error)
{
    switch (error)
    {
    case BOARD_MESSAGE_LOADING: return epd_get_str(board_loading);
    case BOARD_MESSAGE_CONFIG_UNAVAILABLE: return epd_get_str(board_config_unavailable);
    case BOARD_MESSAGE_LOAD_MEMORY: return epd_get_str(board_load_memory);
    case BOARD_MESSAGE_CONFIG_INVALID: return epd_get_str(board_config_invalid);
    case BOARD_MESSAGE_CONFIG_BOUNDS: return epd_get_str(board_config_bounds);
    case BOARD_MESSAGE_LAYOUT_BOUNDS: return epd_get_str(board_layout_bounds);
    case BOARD_MESSAGE_DISPLAY_MEMORY: return epd_get_str(board_display_memory);
    case BOARD_MESSAGE_TIMER_FAILED: return epd_get_str(board_timer_failed);
    default: return "";
    }
}

static void back(lv_event_t *event)
{
    (void)event;
    gui_app_goback();
}

static bool draw(const board_command_t *c, void *context)
{
    board_page_t *page = context;
    lv_obj_t *object = NULL;
    int x = c->x, y = c->y, width = c->width, height = c->height;
    int header_height = epd_ui_touch(64), header_delta = header_height - 64;
    int back_width = epd_ui_touch(60);
    if (page->model && page->root)
    {
        int limit = lv_obj_get_width(lv_screen_active()) - 2 * (int)page->model->margin - (int)page->model->gap - 1;
        if (back_width > limit) back_width = limit;
    }
    const lv_font_t *font = epd_app_font_role(c->kind == BOARD_TITLE ? EPD_FONT_TITLE : EPD_FONT_BODY);
    if (c->kind == BOARD_BACK)
    {
        width = back_width;
        height = header_height;
    }
    else if (c->kind == BOARD_TITLE)
    {
        int delta = back_width - 96;
        int cover_w = epd_ui_touch(124);
        x += delta;
        width -= delta + cover_w + epd_ui_px(12);
        if (width < 1) width = 1;
        y = (int)page->model->margin + (header_height - font->line_height) / 2;
        height = font->line_height;
    }
    else
    {
        y += header_delta;
        int heading_height = font->line_height + epd_ui_px(12);
        int text_height = c->kind == BOARD_BODY ? c->height + 44 : 0;
        if (c->kind == BOARD_HEADING && page->model)
        {
            const board_card_t *card = page->model->cards;
            for (size_t i = 0; i < c->card && card; ++i) card = card->next;
            if (card) text_height = (int)card->height - 2 * (int)page->model->padding;
        }
        if (text_height && heading_height > text_height - font->line_height)
            heading_height = text_height - font->line_height;
        if (c->kind == BOARD_HEADING) height = heading_height;
        else if (c->kind == BOARD_BODY)
        {
            y += heading_height - 44;
            height -= heading_height - 44;
            if (height < 1) height = 1;
        }
    }
    if (page->relayout)
    {
        switch (c->kind)
        {
        case BOARD_BACK: object = page->back_button; break;
        case BOARD_TITLE: object = page->title; break;
        case BOARD_PANEL: object = page->panels[c->card]; break;
        case BOARD_HEADING: object = page->headings[c->card]; break;
        case BOARD_BODY: object = page->bodies[c->card]; break;
        }
    }
    else if (c->kind == BOARD_BACK)
    {
        object = epd_app_back_button_cb(page->root, back, NULL);
        page->back_button = object;
    }
    else if (c->kind == BOARD_PANEL)
    {
        object = epd_app_panel(page->root, c->x, c->y, c->width, c->height);
        page->panels[c->card] = object;
    }
    else
    {
        const char *text = c->kind == BOARD_BODY && c->summary && c->default_empty ?
                           epd_get_str(board_empty_summary) : c->text;
        object = epd_app_label(page->root, text, c->x, c->y, c->width,
                              epd_app_font_role(c->kind == BOARD_TITLE ? EPD_FONT_TITLE : EPD_FONT_BODY));
        lv_obj_set_size(object, c->width, c->height);
        lv_label_set_long_mode(object, c->kind == BOARD_BODY ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_CLIP);
        if (c->kind == BOARD_BODY) page->bodies[c->card] = object;
        else if (c->kind == BOARD_HEADING) page->headings[c->card] = object;
        else if (c->kind == BOARD_TITLE) page->title = object;
    }
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    if (c->kind == BOARD_BACK)
    {
        epd_app_back_button_layout(object, x, y + height / 2);
    }
    else if (c->kind != BOARD_PANEL) lv_obj_set_style_text_font(object, font, 0);
    if (c->kind == BOARD_PANEL)
    {
        lv_obj_set_style_radius(object, epd_ui_px(20), 0);
        lv_obj_set_style_bg_color(object, lv_color_hex(0xEEEEEE), 0);
        lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(object, lv_color_hex(0x666666), 0);
        lv_obj_set_style_border_width(object, 1, 0);
    }
    return true;
}

static void scale_update(board_page_t *page)
{
    if (!page->root) return;
    lv_obj_t *screen = lv_screen_active();
    lv_area_t area;
    epd_ui_content_area(screen, &area);
    if (page->scale_revision == epd_ui_scale_revision() && page->content_bottom == area.y2 + 1) return;
    lv_obj_set_size(page->root, lv_obj_get_width(screen), area.y2 + 1);
    if (page->model && (!page->model->count || page->bodies))
    {
        page->relayout = true;
        board_layout(page->model, lv_obj_get_width(screen), lv_obj_get_height(screen), draw, page);
        page->relayout = false;
    }
    else
    {
        int margin = epd_ui_px(24), button = epd_ui_touch(64);
        epd_app_back_button_layout(page->back_button, margin, margin + button / 2);
        if (page->error_label)
        {
            lv_obj_set_style_text_font(page->error_label, epd_app_font(), 0);
            lv_obj_set_pos(page->error_label, margin, margin * 2 + button);
            lv_obj_set_size(page->error_label, lv_obj_get_width(screen) - 2 * margin, LV_SIZE_CONTENT);
            lv_label_set_long_mode(page->error_label, LV_LABEL_LONG_WRAP);
        }
    }
    page->scale_revision = epd_ui_scale_revision();
    page->content_bottom = area.y2 + 1;
}

static void refresh(board_page_t *page)
{
    if (!page->foreground) return;
    board_model_t *model;
    board_message_t message;
    if (page->load && board_load_take(page->load, &model, &message)) {
        board_load_close(page->load); page->load = NULL;
        show_result(page, model, message);
    }
    scale_update(page);
    uint32_t locale_revision = epd_locale_revision();
    bool language_changed = page->locale_revision != locale_revision;
    bool updated = true;
    if (language_changed)
    {
        if (page->error_label) updated &= epd_app_text(page->error_label, error_text(page->error));
    }
    if (!page->model || !page->bodies)
    {
        if (updated) page->locale_revision = locale_revision;
        return;
    }
    uint32_t revision = epd_app_summary_revision();
    if (page->observed && page->revision == revision && !language_changed) return;
    size_t i = 0;
    for (const board_card_t *card = page->model->cards; card; card = card->next, ++i)
    {
        if (!card->summary) continue;
        char text[96] = {0};
        bool found = epd_app_summary_read(card->summary, text, sizeof(text));
        text[sizeof(text) - 1] = 0;
        updated &= epd_app_text(page->bodies[i], found && text[0] ? text :
                     (card->default_empty ? epd_get_str(board_empty_summary) : card->empty));
    }
    if (!updated) return;
    page->locale_revision = locale_revision;
    /* A publication during this pass causes a new read on the next UI tick. */
    page->revision = revision;
    page->observed = true;
}

static void changed(uint32_t events, void *context)
{
    (void)events;
    refresh(context);
}

static void release(board_page_t *page)
{
    page->foreground = false;
    board_load_close(page->load); page->load = NULL;
    page->loading = false;
    if (page->root) { lv_obj_delete(page->root); page->root = NULL; }
    epd_app_free(page->bodies);
    page->bodies = NULL;
    page->headings = page->panels = NULL;
    page->back_button = page->cover_button = page->error_label = NULL;
    board_model_free(page->model);
    page->model = NULL;
}

static lv_obj_t *root_create(lv_obj_t *screen, int32_t width, int32_t height)
{
    lv_obj_t *root = epd_app_panel(screen, 0, 0, width, height);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_add_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    epd_app_input_group(root);
    return root;
}

static void show_result(board_page_t *page, board_model_t *model, board_message_t message)
{
    bool foreground = page->foreground;
    if (page->root) lv_obj_delete(page->root);
    page->root = page->back_button = page->cover_button = page->error_label = page->title = NULL;
    page->loading = false;
    page->model = model;
    lv_obj_t *screen = lv_screen_active();
    int32_t width = lv_obj_get_width(screen), height = lv_obj_get_height(screen);
    board_result_t result = model ? BOARD_OK : BOARD_SCHEMA;
    if (result == BOARD_OK)
    {
        result = board_layout(page->model, width, height, NULL, NULL);
        if (result != BOARD_OK) message = BOARD_MESSAGE_LAYOUT_BOUNDS;
    }
    if (result == BOARD_OK && page->model->count)
    {
        if (page->model->count <= SIZE_MAX / (3 * sizeof(*page->bodies)))
            page->bodies = epd_app_alloc(page->model->count * 3 * sizeof(*page->bodies), EPD_APP_PSRAM);
        if (!page->bodies) { result = BOARD_MEMORY; message = BOARD_MESSAGE_DISPLAY_MEMORY; }
        else
        {
            page->headings = page->bodies + page->model->count;
            page->panels = page->headings + page->model->count;
        }
    }
    if (result == BOARD_OK)
    {
        page->root = root_create(screen, width, height);
        board_layout(page->model, width, height, draw, page);
        int cw = epd_ui_touch(124), ch = epd_ui_touch(46);
        int cx = width - (int)page->model->margin - cw;
        int cy = (int)page->model->margin + (epd_ui_touch(64) - ch) / 2;
        bool en = !strcmp(epd_locale_get(), "en_us");
        page->cover_button = epd_app_button(page->root, cx, cy, cw, ch,
            en ? "Cover" : "设封面", push_board_cover, page);
        if (page->cover_button)
        {
            lv_obj_set_style_radius(page->cover_button, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(page->cover_button, lv_color_hex(0xEEEEEE), 0);
            lv_obj_set_style_border_color(page->cover_button, lv_color_hex(0x666666), 0);
            lv_obj_set_style_border_width(page->cover_button, 1, 0);
            lv_obj_t *lbl = lv_obj_get_child(page->cover_button, 0);
            if (lbl)
            {
                lv_obj_set_style_text_font(lbl, epd_app_font_role(EPD_FONT_CAPTION), 0);
                lv_obj_center(lbl);
            }
        }
    }
    else
    {
        release(page);
        page->root = root_create(screen, width, height);
        page->error = message;
        page->back_button = epd_app_back_button_cb(page->root, back, NULL);
        page->error_label = epd_app_label(page->root, error_text(message), 24, 120, width - 48, epd_app_font());
    }
    page->locale_revision = epd_locale_revision();
    page->scale_revision = ~epd_ui_scale_revision();
    scale_update(page);
    page->foreground = foreground;
}

static void start(board_page_t *page)
{
    gui_app_close_anim();
    lv_obj_t *screen = lv_screen_active();
    epd_app_object_init(screen);
    int32_t width = lv_obj_get_width(screen), height = lv_obj_get_height(screen);
    page->loading = true;
    page->error = BOARD_MESSAGE_LOADING;
    page->root = root_create(screen, width, height);
    page->back_button = epd_app_back_button_cb(page->root, back, NULL);
    page->error_label = epd_app_label(page->root, error_text(page->error), 24, 120, width - 48, epd_app_font());
    page->locale_revision = epd_locale_revision();
    page->scale_revision = ~epd_ui_scale_revision();
    scale_update(page);
    page->screen = screen;
    if (!epd_app_ui_listen(screen, EPD_SERVICE_UI_OPERATION | EPD_SERVICE_UI_SUMMARY |
                            EPD_SERVICE_UI_DISPLAY | EPD_SERVICE_UI_SETTINGS, changed, page))
        show_result(page, NULL, BOARD_MESSAGE_DISPLAY_MEMORY);
}

static void message(gui_app_msg_type_t type, void *parameter)
{
    (void)parameter;
    board_page_t *page = gui_app_this_page_memory();
    switch (type)
    {
    case GUI_APP_MSG_ONSTART:
        memset(page, 0, sizeof(*page));
        start(page);
        break;
    case GUI_APP_MSG_ONRESUME:
        page->foreground = true;
        page->observed = false;
        if (page->loading && !page->load) {
            page->load = board_load_start();
            if (!page->load) show_result(page, NULL, BOARD_MESSAGE_LOAD_MEMORY);
        }
        refresh(page);
        break;
    case GUI_APP_MSG_ONPAUSE:
        page->foreground = false;
        break;
    case GUI_APP_MSG_ONSTOP:
        epd_app_ui_listen(page->screen, 0, NULL, NULL);
        release(page);
        break;
    default: break;
    }
}

typedef struct
{
    lv_obj_t *screen, *root, *status_label;
} board_settings_t;

static void settings_set_status(board_settings_t *s, const char *text)
{
    if (s && s->status_label) epd_app_text(s->status_label, text);
}

static bool settings_file_picked(const char *path, void *context)
{
    board_settings_t *s = context;
    lv_obj_t *screen = s && s->screen ? s->screen : lv_screen_active();
    int32_t width = screen ? lv_obj_get_width(screen) : 684;
    int32_t height = screen ? lv_obj_get_height(screen) : 1216;
    board_message_t msg = BOARD_MESSAGE_NONE;
    board_result_t rc = board_store_import(path, width, height, &msg);
    settings_set_status(s, rc == BOARD_OK ? epd_get_str(board_import_ok) : error_text(msg));
    return true;
}

static void settings_import_cb(lv_event_t *event)
{
    board_settings_t *s = lv_event_get_user_data(event);
    if (!s || !s->screen) return;
    if (!epd_file_picker_open(s->screen, ".json", settings_file_picked, s))
        settings_set_status(s, epd_get_str(board_config_unavailable));
}

static void settings_export_cb(lv_event_t *event)
{
    board_settings_t *s = lv_event_get_user_data(event);
    bool ok = board_store_export("/sdcard/board-export.json");
    settings_set_status(s, ok ? epd_get_str(board_export_ok) : epd_get_str(board_export_fail));
}

static void settings_reset_cb(lv_event_t *event)
{
    board_settings_t *s = lv_event_get_user_data(event);
    bool ok = board_store_reset_default();
    settings_set_status(s, ok ? epd_get_str(board_reset_ok) : epd_get_str(board_reset_fail));
}

static void settings_message(gui_app_msg_type_t type, void *parameter)
{
    (void)parameter;
    board_settings_t *s = gui_app_this_page_memory();
    switch (type)
    {
    case GUI_APP_MSG_ONSTART:
    {
        memset(s, 0, sizeof(*s));
        gui_app_close_anim();
        lv_obj_t *screen = lv_screen_active();
        s->screen = screen;
        epd_app_object_init(screen);
        int32_t width = lv_obj_get_width(screen), height = lv_obj_get_height(screen);
        s->root = root_create(screen, width, height);
        int margin = epd_ui_px(24), header = epd_ui_touch(64);
        lv_obj_t *btn_back = epd_app_back_button_cb(s->root, back, NULL);
        epd_app_back_button_layout(btn_back, margin, margin + header / 2);
        epd_app_input_back(s->root, btn_back);
        const lv_font_t *title_font = epd_app_font_role(EPD_FONT_TITLE);
        epd_app_label(s->root, epd_get_str(board_settings_title),
                      margin + epd_ui_touch(60) + epd_ui_px(16),
                      margin + (header - title_font->line_height) / 2,
                      width - 2 * margin - epd_ui_touch(60) - epd_ui_px(16), title_font);
        int bw = width - 2 * margin, bh = epd_ui_touch(84), gap = epd_ui_px(20);
        int y = margin + header + epd_ui_px(32);
        epd_app_button(s->root, margin, y, bw, bh, epd_get_str(board_import_tf), settings_import_cb, s);
        y += bh + gap;
        epd_app_button(s->root, margin, y, bw, bh, epd_get_str(board_export_tf), settings_export_cb, s);
        y += bh + gap;
        epd_app_button(s->root, margin, y, bw, bh, epd_get_str(board_reset_default), settings_reset_cb, s);
        y += bh + epd_ui_px(32);
        s->status_label = epd_app_label(s->root, "", margin, y, bw, epd_app_font());
        lv_label_set_long_mode(s->status_label, LV_LABEL_LONG_WRAP);
        break;
    }
    case GUI_APP_MSG_ONSTOP:
        if (s->screen)
            epd_file_picker_cancel(s->screen);
        if (s->root)
        {
            lv_obj_delete(s->root);
            s->root = s->status_label = NULL;
        }
        s->screen = NULL;
        break;
    default: break;
    }
}

int app_main(intent_t intent)
{
    const char *page = intent ? intent_get_string(intent, "page") : NULL;
    if (page && !strcmp(page, "settings"))
        return gui_app_regist_msg_handler_ext("board", settings_message, NULL, sizeof(board_settings_t));
    return gui_app_regist_msg_handler_ext("board", message, NULL, sizeof(board_page_t));
}
