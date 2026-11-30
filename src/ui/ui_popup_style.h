#ifndef UI_POPUP_STYLE_H
#define UI_POPUP_STYLE_H

#include "bloom_style.h"

static inline void ui_popup_style_dialog(lv_obj_t *dialog)
{
    bloom_style_sheet(dialog);
}

static inline void ui_popup_style_button(lv_obj_t *button)
{
    bloom_style_button_secondary(button, BLOOM_RADIUS_CTRL);
}

static inline void ui_popup_style_button_primary(lv_obj_t *button)
{
    bloom_style_button_primary(button, BLOOM_RADIUS_CTRL);
}

#endif
