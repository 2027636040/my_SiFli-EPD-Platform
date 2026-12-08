/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_HW_CRC_H
#define EPD_HW_CRC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint32_t epd_hw_crc32_raw(uint32_t raw_crc, const void *data, size_t size);
uint32_t epd_hw_crc32(uint32_t crc, const void *data, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* EPD_HW_CRC_H */
