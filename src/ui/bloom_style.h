/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BLOOM_STYLE_H
#define BLOOM_STYLE_H

#include "lvgl.h"
#include "platform/epd_ui_scale.h"

/* Bloom Mobile 16-gray zero-dither palette (exact multiples of 0x11). */
#define BLOOM_HEX_PAPER        0xFFFFFFu
#define BLOOM_HEX_SURFACE_LOW  0xEEEEEEu
#define BLOOM_HEX_SURFACE_MID  0xDDDDDDu
#define BLOOM_HEX_DIVIDER      0xCCCCCCu
#define BLOOM_HEX_BORDER_CRISP 0x666666u
#define BLOOM_HEX_INK_MUTED    0x555555u
#define BLOOM_HEX_INK_SUB      0x444444u
#define BLOOM_HEX_INK_PRESS    0x222222u
#define BLOOM_HEX_INK          0x000000u

#define BLOOM_COLOR_PAPER        lv_color_hex(BLOOM_HEX_PAPER)
#define BLOOM_COLOR_SURFACE_LOW  lv_color_hex(BLOOM_HEX_SURFACE_LOW)
#define BLOOM_COLOR_SURFACE_MID  lv_color_hex(BLOOM_HEX_SURFACE_MID)
#define BLOOM_COLOR_DIVIDER      lv_color_hex(BLOOM_HEX_DIVIDER)
#define BLOOM_COLOR_BORDER_CRISP lv_color_hex(BLOOM_HEX_BORDER_CRISP)
#define BLOOM_COLOR_INK_MUTED    lv_color_hex(BLOOM_HEX_INK_MUTED)
#define BLOOM_COLOR_INK_SUB      lv_color_hex(BLOOM_HEX_INK_SUB)
#define BLOOM_COLOR_INK_PRESS    lv_color_hex(BLOOM_HEX_INK_PRESS)
#define BLOOM_COLOR_INK          lv_color_hex(BLOOM_HEX_INK)

/* Concentric corner radius tokens (design px, scale via epd_ui_px). */
#define BLOOM_RADIUS_SHEET 28
#define BLOOM_RADIUS_CARD  24
#define BLOOM_RADIUS_CTRL  16
#define BLOOM_RADIUS_CHIP  12
#define BLOOM_RADIUS_PILL  LV_RADIUS_CIRCLE

static inline int32_t bloom_inner_radius(int32_t outer_px, int32_t pad_px)
{
    int32_t inner = outer_px - pad_px;
    int32_t min_r = epd_ui_px(8);
    return inner > min_r ? inner : min_r;
}

/* Paper-white card with crisp 1px #666666 rim: avoids full-black gray-rail flash
 * on partial EPD refreshes while staying crisp during 42 Hz Ring-LUT motion. */
static inline void bloom_style_card(lv_obj_t *obj, int32_t radius_dp)
{
    lv_obj_set_style_bg_color(obj, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(obj, BLOOM_COLOR_BORDER_CRISP, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_radius(obj, radius_dp == BLOOM_RADIUS_PILL ? LV_RADIUS_CIRCLE : epd_ui_px(radius_dp), 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_bg_color(obj, BLOOM_COLOR_SURFACE_LOW, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_STATE_PRESSED);
}

static inline void bloom_style_card_white(lv_obj_t *obj, int32_t radius_dp)
{
    lv_obj_set_style_bg_color(obj, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(obj, BLOOM_COLOR_BORDER_CRISP, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_radius(obj, radius_dp == BLOOM_RADIUS_PILL ? LV_RADIUS_CIRCLE : epd_ui_px(radius_dp), 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_bg_color(obj, BLOOM_COLOR_SURFACE_LOW, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_STATE_PRESSED);
}

static inline void bloom_style_button_primary(lv_obj_t *obj, int32_t radius_dp)
{
    lv_obj_set_style_bg_color(obj, BLOOM_COLOR_INK, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(obj, BLOOM_COLOR_INK, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_text_color(obj, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_radius(obj, radius_dp == BLOOM_RADIUS_PILL ? LV_RADIUS_CIRCLE : epd_ui_px(radius_dp), 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_bg_color(obj, BLOOM_COLOR_INK_PRESS, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_STATE_PRESSED);
    if (lv_obj_get_child_count(obj) > 0)
    {
        lv_obj_t *child = lv_obj_get_child(obj, 0);
        if (lv_obj_check_type(child, &lv_label_class))
            lv_obj_set_style_text_color(child, BLOOM_COLOR_PAPER, 0);
    }
}

static inline void bloom_style_button_secondary(lv_obj_t *obj, int32_t radius_dp)
{
    bloom_style_card(obj, radius_dp);
    lv_obj_set_style_text_color(obj, BLOOM_COLOR_INK, 0);
    if (lv_obj_get_child_count(obj) > 0)
    {
        lv_obj_t *child = lv_obj_get_child(obj, 0);
        if (lv_obj_check_type(child, &lv_label_class))
            lv_obj_set_style_text_color(child, BLOOM_COLOR_INK, 0);
    }
}

/* Option A Floating / Bottom Sheet: clear untouched background behind it,
 * relying on a crisp 2px #000000 rim and 28px concentric radius. */
static inline void bloom_style_sheet(lv_obj_t *obj)
{
    lv_obj_set_style_bg_color(obj, BLOOM_COLOR_PAPER, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(obj, BLOOM_COLOR_INK, 0);
    lv_obj_set_style_border_width(obj, 2, 0);
    lv_obj_set_style_radius(obj, epd_ui_px(BLOOM_RADIUS_SHEET), 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
}

static inline lv_obj_t *bloom_create_grabber(lv_obj_t *parent, int32_t top_y)
{
    lv_obj_t *pill = lv_obj_create(parent);
    lv_obj_remove_style_all(pill);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(pill, epd_ui_px(48), epd_ui_px(5));
    lv_obj_align(pill, LV_ALIGN_TOP_MID, 0, top_y);
    lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(pill, BLOOM_COLOR_BORDER_CRISP, 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    return pill;
}

/* Modern thick pill slider (68px high) with crisp white track + #666666 rim + #000000 fill. */
static inline void bloom_style_pill_slider(lv_obj_t *slider)
{
    lv_obj_remove_style_all(slider);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, BLOOM_COLOR_PAPER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(slider, BLOOM_COLOR_BORDER_CRISP, LV_PART_MAIN);
    lv_obj_set_style_border_width(slider, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, BLOOM_COLOR_INK, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_width(slider, 0, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 0, LV_PART_KNOB);
    lv_obj_set_style_bg_color(slider, BLOOM_COLOR_PAPER, LV_PART_MAIN | LV_STATE_DISABLED);
    lv_obj_set_style_bg_color(slider, BLOOM_COLOR_BORDER_CRISP, LV_PART_INDICATOR | LV_STATE_DISABLED);
}

#endif
