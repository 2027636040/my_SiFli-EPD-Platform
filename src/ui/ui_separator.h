#ifndef UI_SEPARATOR_H
#define UI_SEPARATOR_H

#include "lvgl.h"

enum { UI_SEPARATOR_THICKNESS = 3, UI_SEPARATOR_DASH = 6, UI_SEPARATOR_GAP = 6 };

/* Start with a complete dash at left; right is exclusive. Clipping leaves the
 * pattern anchored to the original left edge. */
static inline void ui_separator_draw(lv_layer_t *layer, int32_t left, int32_t right, int32_t y)
{
    const lv_area_t *clip = &layer->_clip_area;
    if (right <= left ||
        y + UI_SEPARATOR_THICKNESS / 2 < clip->y1 ||
        y - UI_SEPARATOR_THICKNESS / 2 > clip->y2 ||
        right <= clip->x1 || left > clip->x2) return;
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = lv_color_black();
    line.opa = LV_OPA_COVER;
    line.width = UI_SEPARATOR_THICKNESS;
    line.dash_width = UI_SEPARATOR_DASH;
    line.dash_gap = UI_SEPARATOR_GAP;
    line.p1.x = left;
    line.p1.y = y;
    line.p2.x = right;
    line.p2.y = y;
    lv_draw_line(layer, &line);
}

#endif
