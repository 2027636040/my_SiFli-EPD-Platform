/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_STORE_UI_H
#define EPD_STORE_UI_H

#include "platform/epd_app.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    STORE_PAGE_HOME = 0,
    STORE_PAGE_DETAIL = 1,
    STORE_PAGE_SETTINGS = 2,
} store_page_kind_t;

void store_ui_home_message(gui_app_msg_type_t message, void *parameter);
void store_ui_detail_message(gui_app_msg_type_t message, void *parameter);
void store_ui_settings_message(gui_app_msg_type_t message, void *parameter);
void store_ui_open_detail(const char *app_id);
void store_ui_open_settings(void);
void store_ui_notify_from_service(void);
size_t store_ui_page_memory_size(void);

#ifdef __cplusplus
}
#endif

#endif
