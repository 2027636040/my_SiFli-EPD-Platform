/* SPDX-License-Identifier: Apache-2.0 */
#ifndef UI_FIRMWARE_UPDATE_H
#define UI_FIRMWARE_UPDATE_H

#include "lvgl.h"
#include <stdbool.h>

void ui_firmware_update_create(lv_obj_t *screen);
void ui_firmware_update_resume(void);
void ui_firmware_update_pause(void);
void ui_firmware_update_stop(void);
void ui_firmware_update_process(void);
void ui_firmware_update_restore_focus(void);
bool ui_firmware_update_action(int *target);

#endif /* UI_FIRMWARE_UPDATE_H */
