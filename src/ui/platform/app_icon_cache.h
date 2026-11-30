/* SPDX-License-Identifier: Apache-2.0 */
#ifndef APP_ICON_CACHE_H
#define APP_ICON_CACHE_H

#include "lvgl.h"
#include "platform/app_catalog.h"
#include <stdbool.h>
#include <stdint.h>

/* UI thread only. Look up an app entry by ID from app_catalog. */
const epd_app_entry_t *app_icon_find_entry(const char *app_id);

/* UI thread only. Resolve display name for app_id (falls back to app_id). */
const char *app_icon_display_name(const char *app_id);

/* UI thread only. Bind an app's real icon (file EZIP via shared_image_t pool
 * or builtin descriptor) to an lv_image widget, scaled to size x size. */
bool app_icon_bind(lv_obj_t *image, const epd_app_entry_t *entry, int32_t size, bool *is_file);
bool app_icon_bind_id(lv_obj_t *image, const char *app_id, int32_t size, const lv_image_dsc_t *fallback);

#endif
