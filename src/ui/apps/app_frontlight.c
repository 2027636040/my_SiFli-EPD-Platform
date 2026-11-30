#include "ui_internal.h"
#include "ui_shell.h"
#include "bloom_style.h"
#include "platform/epd_app.h"
#include "frontlight.h"
#include "storage.h"
#include <stdio.h>

typedef enum {
    FL_ACT_NONE = 0,
    FL_ACT_TOGGLE,
    FL_ACT_MINUS,
    FL_ACT_PLUS,
    FL_ACT_MODE_COOL,
    FL_ACT_MODE_MIXED,
    FL_ACT_MODE_WARM,
    FL_ACT_PRESET_NIGHT,
    FL_ACT_PRESET_INDOOR,
    FL_ACT_PRESET_BRIGHT
} fl_action_t;

typedef struct
{
    lv_obj_t *title, *value, *toggle_btn;
    lv_obj_t *minus_btn, *slider, *plus_btn;
    lv_obj_t *tone_heading, *mode_btns[3];
    lv_obj_t *preset_heading, *preset_btns[3];
    int pending;
    int last_on_percent;
    fl_action_t action;
    bool commit, cancel, dragging;
    uint32_t locale_rev, scale_rev;
    int32_t last_bottom;
} frontlight_page_t;

static frontlight_page_t *frontlight_page(void)
{
    return current && current->id == UI_PAGE_FRONTLIGHT ? current->feature : NULL;
}

static void brightness_event(lv_event_t *event)
{
    frontlight_page_t *view = frontlight_page();
    if (!view || !current->foreground || current->popup || storage_changing() ||
        pending_page != NAV_IDLE) return;
    switch (lv_event_get_code(event))
    {
    case LV_EVENT_PRESSED: view->dragging = true; break;
    case LV_EVENT_VALUE_CHANGED:
        view->pending = lv_slider_get_value(view->slider);
        if (!view->dragging) view->commit = true;
        break;
    case LV_EVENT_RELEASED:
        view->dragging = false;
        view->pending = lv_slider_get_value(view->slider);
        view->commit = true;
        break;
    case LV_EVENT_PRESS_LOST:
        view->dragging = false;
        view->cancel = true;
        view->commit = false;
        view->pending = -1;
        break;
    default: break;
    }
}

static void btn_clicked(lv_event_t *event)
{
    frontlight_page_t *view = frontlight_page();
    if (!view || !current->foreground || current->popup || storage_changing() ||
        pending_page != NAV_IDLE) return;
    view->action = (fl_action_t)(uintptr_t)lv_event_get_user_data(event);
}

static lv_obj_t *make_card_btn(lv_obj_t *parent, fl_action_t act, bool two_lines)
{
    lv_obj_t *btn = panel_create(parent, 0, 0, 1, 1);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    bloom_style_card(btn, BLOOM_RADIUS_CARD);
    lv_obj_set_style_outline_color(btn, BLOOM_COLOR_INK, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(btn, 3, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_pad(btn, -4, LV_STATE_FOCUS_KEY);
    lv_obj_add_event_cb(btn, btn_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)act);
    lv_group_add_obj(current->group, btn);
    if (current->focus_count < FOCUS_CAPACITY)
        current->focus_items[current->focus_count++] = btn;

    lv_obj_t *l1 = label_create(btn, "", 0, 0, 1, epd_app_font_role(EPD_FONT_BODY));
    lv_obj_set_style_text_align(l1, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_remove_flag(l1, LV_OBJ_FLAG_CLICKABLE);
    if (two_lines)
    {
        lv_obj_t *l2 = label_create(btn, "", 0, 0, 1, epd_app_font_role(EPD_FONT_CAPTION));
        lv_obj_set_style_text_align(l2, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(l2, BLOOM_COLOR_INK_MUTED, 0);
        lv_obj_remove_flag(l2, LV_OBJ_FLAG_CLICKABLE);
    }
    return btn;
}

static void style_selectable_card(lv_obj_t *btn, bool selected, bool enabled, int32_t radius_dp)
{
    if (!btn) return;
    if (enabled) lv_obj_remove_state(btn, LV_STATE_DISABLED);
    else lv_obj_add_state(btn, LV_STATE_DISABLED);

    if (selected && enabled)
    {
        bloom_style_button_primary(btn, radius_dp);
        if (lv_obj_get_child_count(btn) > 1)
            lv_obj_set_style_text_color(lv_obj_get_child(btn, 1), BLOOM_COLOR_SURFACE_MID, 0);
    }
    else
    {
        bloom_style_card(btn, radius_dp);
        lv_color_t fg = enabled ? BLOOM_COLOR_INK : BLOOM_COLOR_BORDER_CRISP;
        if (lv_obj_get_child_count(btn) > 0)
            lv_obj_set_style_text_color(lv_obj_get_child(btn, 0), fg, 0);
        if (lv_obj_get_child_count(btn) > 1)
            lv_obj_set_style_text_color(lv_obj_get_child(btn, 1),
                enabled ? BLOOM_COLOR_INK_MUTED : BLOOM_COLOR_BORDER_CRISP, 0);
    }
}

static void frontlight_layout(frontlight_page_t *view)
{
    lv_obj_update_layout(current->screen);
    int32_t width = lv_obj_get_width(current->screen);
    int32_t margin = epd_ui_px(24);
    int32_t content_w = width - 2 * margin;
    int32_t bottom = LV_MIN(ui_shell_content_bottom(), lv_obj_get_height(current->screen));
    const lv_font_t *title_f = ui_font_settings_title();
    const lv_font_t *disp_f = epd_app_font_role(EPD_FONT_DISPLAY);
    const lv_font_t *body_f = epd_app_font_role(EPD_FONT_BODY);
    const lv_font_t *small_f = epd_app_font_role(EPD_FONT_SMALL);
    const lv_font_t *cap_f = epd_app_font_role(EPD_FONT_CAPTION);

    lv_obj_set_style_text_font(view->title, title_f, 0);
    lv_obj_set_pos(view->title, SETTINGS_TITLE_X, SETTINGS_TITLE_Y);
    lv_obj_set_size(view->title, LV_MAX(1, width - SETTINGS_TITLE_X - margin), title_f->line_height);

    int32_t y = SETTINGS_TITLE_Y + title_f->line_height + epd_ui_px(36);

    /* Hero Value + Toggle Pill */
    int32_t hero_h = LV_MAX(epd_ui_px(84), disp_f->line_height);
    int32_t tog_w = epd_ui_px(156), tog_h = epd_ui_touch(60);
    lv_obj_set_style_text_font(view->value, disp_f, 0);
    lv_obj_set_style_text_align(view->value, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_pos(view->value, margin + epd_ui_px(4), y + (hero_h - disp_f->line_height) / 2);
    lv_obj_set_size(view->value, LV_MAX(1, content_w - tog_w - epd_ui_px(16)), disp_f->line_height);

    lv_obj_set_pos(view->toggle_btn, width - margin - tog_w, y + (hero_h - tog_h) / 2);
    lv_obj_set_size(view->toggle_btn, tog_w, tog_h);
    lv_obj_t *tog_lbl = lv_obj_get_child(view->toggle_btn, 0);
    lv_obj_set_style_text_font(tog_lbl, body_f, 0);
    lv_obj_set_size(tog_lbl, tog_w - epd_ui_px(16), body_f->line_height);
    lv_obj_center(tog_lbl);

    y += hero_h + epd_ui_px(32);

    /* Thick 68px 42 Hz Pill Slider + Minus / Plus steppers */
    int32_t slider_h = epd_ui_touch(68);
    int32_t step_w = epd_ui_touch(68);
    int32_t sgap = epd_ui_px(12);
    int32_t track_w = LV_MAX(epd_ui_px(120), content_w - 2 * step_w - 2 * sgap);

    lv_obj_set_pos(view->minus_btn, margin, y);
    lv_obj_set_size(view->minus_btn, step_w, slider_h);
    lv_obj_t *ml = lv_obj_get_child(view->minus_btn, 0);
    lv_obj_set_style_text_font(ml, epd_app_font_role(EPD_FONT_TITLE), 0);
    lv_obj_set_size(ml, step_w, epd_app_font_role(EPD_FONT_TITLE)->line_height);
    lv_obj_center(ml);

    lv_obj_set_pos(view->slider, margin + step_w + sgap, y);
    lv_obj_set_size(view->slider, track_w, slider_h);
    lv_obj_set_ext_click_area(view->slider, epd_ui_px(16));

    lv_obj_set_pos(view->plus_btn, margin + step_w + sgap + track_w + sgap, y);
    lv_obj_set_size(view->plus_btn, step_w, slider_h);
    lv_obj_t *pl = lv_obj_get_child(view->plus_btn, 0);
    lv_obj_set_style_text_font(pl, epd_app_font_role(EPD_FONT_TITLE), 0);
    lv_obj_set_size(pl, step_w, epd_app_font_role(EPD_FONT_TITLE)->line_height);
    lv_obj_center(pl);

    y += slider_h + epd_ui_px(44);

    /* Color Tone 3-segment selector */
    lv_obj_set_style_text_font(view->tone_heading, small_f, 0);
    lv_obj_set_pos(view->tone_heading, margin + epd_ui_px(4), y);
    lv_obj_set_size(view->tone_heading, content_w, small_f->line_height);
    y += small_f->line_height + epd_ui_px(16);

    int32_t gap = epd_ui_px(12);
    int32_t seg_w = (content_w - 2 * gap) / 3;
    int32_t seg_h = LV_MAX(epd_ui_touch(84), body_f->line_height + epd_ui_px(36));
    for (unsigned i = 0; i < 3; ++i)
    {
        lv_obj_set_pos(view->mode_btns[i], margin + (int32_t)i * (seg_w + gap), y);
        lv_obj_set_size(view->mode_btns[i], seg_w, seg_h);
        lv_obj_t *lbl = lv_obj_get_child(view->mode_btns[i], 0);
        lv_obj_set_style_text_font(lbl, body_f, 0);
        lv_obj_set_size(lbl, seg_w - epd_ui_px(12), body_f->line_height);
        lv_obj_center(lbl);
    }

    y += seg_h + epd_ui_px(44);

    /* Scene Presets */
    lv_obj_set_style_text_font(view->preset_heading, small_f, 0);
    lv_obj_set_pos(view->preset_heading, margin + epd_ui_px(4), y);
    lv_obj_set_size(view->preset_heading, content_w, small_f->line_height);
    y += small_f->line_height + epd_ui_px(16);

    int32_t pre_h = LV_MIN(LV_MAX(epd_ui_touch(112), body_f->line_height + cap_f->line_height + epd_ui_px(42)),
                           LV_MAX(epd_ui_touch(88), bottom - y - epd_ui_px(16)));
    for (unsigned i = 0; i < 3; ++i)
    {
        lv_obj_set_pos(view->preset_btns[i], margin + (int32_t)i * (seg_w + gap), y);
        lv_obj_set_size(view->preset_btns[i], seg_w, pre_h);
        int32_t th = body_f->line_height + epd_ui_px(8) + cap_f->line_height;
        int32_t ty = LV_MAX(epd_ui_px(10), (pre_h - th) / 2);
        lv_obj_t *l1 = lv_obj_get_child(view->preset_btns[i], 0);
        lv_obj_t *l2 = lv_obj_get_child(view->preset_btns[i], 1);
        lv_obj_set_style_text_font(l1, body_f, 0);
        lv_obj_set_pos(l1, epd_ui_px(6), ty);
        lv_obj_set_size(l1, seg_w - epd_ui_px(12), body_f->line_height);
        lv_obj_set_style_text_font(l2, cap_f, 0);
        lv_obj_set_pos(l2, epd_ui_px(6), ty + body_f->line_height + epd_ui_px(8));
        lv_obj_set_size(l2, seg_w - epd_ui_px(12), cap_f->line_height);
    }

    view->scale_rev = epd_ui_scale_revision();
    view->locale_rev = epd_locale_revision();
    view->last_bottom = bottom;
}

void frontlight_page_process(void)
{
    frontlight_page_t *view = frontlight_page();
    if (!view || !current->foreground) return;
    bool ok = true;

    if (view->cancel)
    {
        frontlight_cancel_preview();
        view->cancel = false;
    }

    frontlight_snapshot_t before;
    frontlight_get(&before);
    int cur = before.output_valid ? (int)before.output_percent : 0;
    if (cur > 0) view->last_on_percent = cur;

    if (view->action != FL_ACT_NONE && !current->popup)
    {
        fl_action_t act = view->action;
        view->action = FL_ACT_NONE;
        if (act == FL_ACT_TOGGLE)
        {
            int target = cur > 0 ? 0 : (view->last_on_percent > 0 ? view->last_on_percent : 45);
            ok = frontlight_commit((uint8_t)target);
        }
        else if (act == FL_ACT_MINUS)
        {
            int step = cur <= 10 ? 1 : 5;
            int target = LV_MAX(0, cur - step);
            ok = frontlight_commit((uint8_t)target);
        }
        else if (act == FL_ACT_PLUS)
        {
            int step = cur < 10 ? 1 : 5;
            int target = LV_MIN(100, cur + step);
            ok = frontlight_commit((uint8_t)target);
        }
        else if (act == FL_ACT_MODE_COOL) ok = frontlight_set_mode(FRONTLIGHT_COOL);
        else if (act == FL_ACT_MODE_MIXED) ok = frontlight_set_mode(FRONTLIGHT_MIXED);
        else if (act == FL_ACT_MODE_WARM) ok = frontlight_set_mode(FRONTLIGHT_WARM);
        else if (act == FL_ACT_PRESET_NIGHT)
        {
            ok = frontlight_set_mode(FRONTLIGHT_WARM);
            ok = frontlight_commit(10) && ok;
        }
        else if (act == FL_ACT_PRESET_INDOOR)
        {
            ok = frontlight_set_mode(FRONTLIGHT_MIXED);
            ok = frontlight_commit(45) && ok;
        }
        else if (act == FL_ACT_PRESET_BRIGHT)
        {
            ok = frontlight_set_mode(FRONTLIGHT_COOL);
            ok = frontlight_commit(85) && ok;
        }
    }

    if (view->pending >= 0 && !current->popup)
    {
        frontlight_get(&before);
        if (view->commit)
        {
            if (!before.preference_valid || before.committed_percent != view->pending)
                ok = frontlight_commit((uint8_t)view->pending);
            else if (before.previewing) frontlight_cancel_preview();
        }
        else if (before.preference_valid &&
                 (before.previewing ? before.preview_percent : before.committed_percent) != view->pending)
            ok = frontlight_preview((uint8_t)view->pending);
        view->pending = -1;
        view->commit = false;
    }

    frontlight_snapshot_t light;
    frontlight_get(&light);
    bool enabled = light.available && !light.locked;
    bool mode_en = enabled && light.mode_available && light.preference_valid && !light.suspended;
    int pct = light.previewing ? light.preview_percent : (light.output_valid ? light.output_percent : 0);
    if (pct > 0) view->last_on_percent = pct;

    char text[24];
    if (!light.output_valid) strcpy(text, "--");
    else if (pct == 0) snprintf(text, sizeof(text), "%s", epd_get_str(settings_frontlight_off));
    else snprintf(text, sizeof(text), "%d%%", pct);
    text_update(view->value, text);
    lv_obj_set_style_text_color(view->value, pct > 0 ? BLOOM_COLOR_INK : BLOOM_COLOR_BORDER_CRISP, 0);

    text_update(lv_obj_get_child(view->toggle_btn, 0),
                pct > 0 ? epd_get_str(settings_frontlight_turn_off) : epd_get_str(settings_frontlight_turn_on));
    style_selectable_card(view->toggle_btn, pct == 0, enabled, BLOOM_RADIUS_PILL);

    if (!view->dragging && lv_slider_get_value(view->slider) != pct)
        lv_slider_set_value(view->slider, pct, LV_ANIM_OFF);
    if (enabled) lv_obj_remove_state(view->slider, LV_STATE_DISABLED);
    else lv_obj_add_state(view->slider, LV_STATE_DISABLED);

    style_selectable_card(view->minus_btn, false, enabled && pct > 0, BLOOM_RADIUS_CTRL);
    style_selectable_card(view->plus_btn, false, enabled && pct < 100, BLOOM_RADIUS_CTRL);

    text_update(view->tone_heading, epd_get_str(settings_frontlight_tone));
    const frontlight_mode_t modes[3] = {FRONTLIGHT_COOL, FRONTLIGHT_MIXED, FRONTLIGHT_WARM};
    const char *mode_names[3] = {
        epd_get_str(settings_frontlight_cool),
        epd_get_str(settings_frontlight_mixed),
        epd_get_str(settings_frontlight_warm)
    };
    for (unsigned i = 0; i < 3; ++i)
    {
        text_update(lv_obj_get_child(view->mode_btns[i], 0), mode_names[i]);
        style_selectable_card(view->mode_btns[i], light.mode == modes[i], mode_en, BLOOM_RADIUS_CARD);
    }

    text_update(view->preset_heading, epd_get_str(settings_frontlight_presets));
    const char *preset_titles[3] = {
        epd_get_str(settings_frontlight_night),
        epd_get_str(settings_frontlight_indoor),
        epd_get_str(settings_frontlight_bright)
    };
    char sub[3][32];
    snprintf(sub[0], sizeof(sub[0]), "10%% · %s", epd_get_str(settings_frontlight_warm));
    snprintf(sub[1], sizeof(sub[1]), "45%% · %s", epd_get_str(settings_frontlight_mixed));
    snprintf(sub[2], sizeof(sub[2]), "85%% · %s", epd_get_str(settings_frontlight_cool));
    const int p_pct[3] = {10, 45, 85};
    const frontlight_mode_t p_mode[3] = {FRONTLIGHT_WARM, FRONTLIGHT_MIXED, FRONTLIGHT_COOL};
    for (unsigned i = 0; i < 3; ++i)
    {
        text_update(lv_obj_get_child(view->preset_btns[i], 0), preset_titles[i]);
        text_update(lv_obj_get_child(view->preset_btns[i], 1), sub[i]);
        bool match = enabled && LV_ABS(pct - p_pct[i]) <= 2 && light.mode == p_mode[i];
        style_selectable_card(view->preset_btns[i], match, enabled, BLOOM_RADIUS_CARD);
    }

    int32_t bottom = LV_MIN(ui_shell_content_bottom(), lv_obj_get_height(current->screen));
    if (view->scale_rev != epd_ui_scale_revision() || view->locale_rev != epd_locale_revision() ||
        view->last_bottom != bottom)
        frontlight_layout(view);
    if (!ok) popup_open_i18n(LV_EXT_STR_ID(platform_setting_failed), NULL);
}

void frontlight_page_create(lv_obj_t *screen)
{
    lv_obj_t *title = page_title_create(screen, LV_EXT_STR_ID(settings_frontlight), ui_font_settings_title());
    frontlight_page_t *view = lv_malloc_zeroed(sizeof(*view));
    current->feature = view;
    if (!view) return;
    view->title = title;
    view->pending = -1;
    view->last_on_percent = 45;

    view->value = label_create(screen, "--", 0, 0, 1, epd_app_font_role(EPD_FONT_DISPLAY));
    view->toggle_btn = make_card_btn(screen, FL_ACT_TOGGLE, false);

    view->minus_btn = make_card_btn(screen, FL_ACT_MINUS, false);
    text_update(lv_obj_get_child(view->minus_btn, 0), "−");

    view->slider = lv_slider_create(screen);
    bloom_style_pill_slider(view->slider);
    lv_slider_set_range(view->slider, 0, 100);
    lv_obj_add_event_cb(view->slider, brightness_event, LV_EVENT_ALL, NULL);
    lv_group_add_obj(current->group, view->slider);
    if (current->focus_count < FOCUS_CAPACITY)
        current->focus_items[current->focus_count++] = view->slider;

    view->plus_btn = make_card_btn(screen, FL_ACT_PLUS, false);
    text_update(lv_obj_get_child(view->plus_btn, 0), "+");

    view->tone_heading = label_create(screen, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
    lv_obj_set_style_text_color(view->tone_heading, BLOOM_COLOR_INK_MUTED, 0);
    const fl_action_t mode_acts[3] = {FL_ACT_MODE_COOL, FL_ACT_MODE_MIXED, FL_ACT_MODE_WARM};
    for (unsigned i = 0; i < 3; ++i)
        view->mode_btns[i] = make_card_btn(screen, mode_acts[i], false);

    view->preset_heading = label_create(screen, "", 0, 0, 1, epd_app_font_role(EPD_FONT_SMALL));
    lv_obj_set_style_text_color(view->preset_heading, BLOOM_COLOR_INK_MUTED, 0);
    const fl_action_t pre_acts[3] = {FL_ACT_PRESET_NIGHT, FL_ACT_PRESET_INDOOR, FL_ACT_PRESET_BRIGHT};
    for (unsigned i = 0; i < 3; ++i)
        view->preset_btns[i] = make_card_btn(screen, pre_acts[i], true);

    frontlight_layout(view);
    frontlight_page_process();
}

void frontlight_page_pause(void)
{
    frontlight_page_t *view = frontlight_page();
    if (!view) return;
    frontlight_cancel_preview();
    view->pending = -1;
    view->action = FL_ACT_NONE;
    view->commit = view->cancel = view->dragging = false;
}

void frontlight_page_stop(void)
{
    frontlight_page_t *view = frontlight_page();
    if (!view) return;
    frontlight_page_pause();
    lv_obj_remove_event_cb(view->slider, brightness_event);
    lv_free(view);
    current->feature = NULL;
}
