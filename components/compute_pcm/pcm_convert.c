/* SPDX-License-Identifier: Apache-2.0 */
#include "pcm_internal.h"
#include <limits.h>
bool epd_pcm_format_valid(epd_pcm_format_t f)
{
    return (f.bits == 8 || f.bits == 16 || f.bits == 24) && (f.channels == 1 || f.channels == 2);
}
int epd_pcm_convert_local(epd_pcm_format_t f, const void *input, uint32_t samples,
                          int16_t *output, bool (*cancelled)(void *), void *context)
{
    if (!epd_pcm_format_valid(f) || !input || !output || !samples || samples > EPD_PCM_MAX_SAMPLES)
        return EPD_COMPUTE_INVALID;
    const uint8_t *p = input;
    const uint32_t shift = (f.bits == 24u ? 8u : 0u) + (f.channels == 2u ? 1u : 0u);
    const int32_t half = shift ? (int32_t)(1u << (shift - 1u)) : 0;
    const uint32_t step = f.bits >> 3;
    for (uint32_t i = 0; i < samples; ++i) {
        if (!(i & 255u) && cancelled && cancelled(context)) return EPD_COMPUTE_CANCELLED;
        int32_t value = 0;
        for (uint32_t c = 0; c < f.channels; ++c) {
            if (f.bits == 8u) value += ((int32_t)*p++ - 128) << 8;
            else if (f.bits == 16u) {
                int16_t s16 = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
                value += s16;
                p += 2;
            } else {
                uint32_t raw = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
                if (raw & 0x800000u) raw |= 0xff000000u;
                value += (int32_t)raw;
                p += step;
            }
        }
        if (shift) {
            value = value < 0 ? -(int32_t)((uint32_t)(-value + half) >> shift)
                              : (int32_t)((uint32_t)(value + half) >> shift);
        }
        if (value > INT16_MAX) value = INT16_MAX;
        else if (value < INT16_MIN) value = INT16_MIN;
        output[i] = (int16_t)value;
    }
    return EPD_COMPUTE_OK;
}
