/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_STORE_PNG_H
#define EPD_STORE_PNG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORE_ICON_CARD_PX   64u
#define STORE_ICON_DETAIL_PX 80u

/* Decode a non-interlaced PNG (color types 0/2/3/4/6, depth 1/2/4/8) directly
 * into a pre-allocated target_w * target_h L8 grayscale buffer (white paper). */
bool store_png_decode_to_l8(const uint8_t *png_data, size_t png_len,
                            uint8_t *out_l8, unsigned target_w, unsigned target_h);

/* Render a clean Bloom-style bordered geometric placeholder into L8 buffer. */
void store_png_placeholder_l8(const char *app_id, uint8_t *out_l8,
                              unsigned w, unsigned h);

/* UI-thread LRU cache of decoded L8 icons (in PSRAM). */
void store_icon_cache_init(void);
void store_icon_cache_clear(void);
const lv_image_dsc_t *store_icon_cache_get(const char *app_id, const char *png_path,
                                           const char *sha_prefix, unsigned size_px);

#ifdef __cplusplus
}
#endif

#endif
