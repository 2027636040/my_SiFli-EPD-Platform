/*
 * SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef EPD_LV_MEM_H
#define EPD_LV_MEM_H

#include <stddef.h>
#include <stdint.h>

size_t epd_lv_mem_used_bytes(void);
size_t epd_lv_mem_available_bytes(void);
size_t epd_lv_mem_total_bytes(void);
uint32_t epd_lv_mem_watermark_rejects(void);

#endif
