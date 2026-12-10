/*
 * SPDX-FileCopyrightText: 2019-2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef GUI_APP_CONTEXT_H
#define GUI_APP_CONTEXT_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional runtime context. A page identity remains valid until page_destroyed.
 * UINT32_MAX from enter rejects execution; every other result must be passed
 * to leave. */
uint32_t gui_app_context_enter(const char *app_id, const void *page);
void gui_app_context_leave(uint32_t previous);
void gui_app_context_start_failed(const char *app_id, int error);
void gui_app_context_page_destroyed(const char *app_id, const void *page);
void gui_app_context_page_active(const char *app_id, const void *page, bool active);

#ifdef __cplusplus
}
#endif
#endif
