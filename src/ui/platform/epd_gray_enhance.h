/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_GRAY_ENHANCE_H
#define EPD_GRAY_ENHANCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Unified E-Ink L8 (0=black..255=white) image enhancement.
 * Pure integer C99 (no floating point, no dynamic allocation) so HCPU modules,
 * ACPU compute workers, and host tests share bit-identical output.
 *
 * Stage 1: Bounded adaptive black/white-point tone stretch + perceptual E-Ink
 *          gamma (~1.25) LUT to lift dingy off-white paper backgrounds cleanly to
 *          pure white (255) and deepen washed-out shadows without clipping high-
 *          contrast photos or crushing dark covers.
 * Stage 2: Soft-thresholded 3x3 unsharp mask (amount 7/16, noise deadband 6)
 *          that sharpens lineart, lettering, and fine textures without boosting
 *          subtle paper grain. Requires caller scratch >= 2 * width bytes; if
 *          scratch is NULL or too small, Stage 1 tone mapping still completes.
 */
static inline void epd_gray_enhance_l8_rect(uint8_t *gray, unsigned stride,
                                            unsigned rx, unsigned ry,
                                            unsigned width, unsigned height,
                                            uint8_t *scratch, size_t scratch_bytes)
{
    if (!gray || width < 2u || height < 2u || stride < rx + width) return;

    uint32_t hist[256];
    memset(hist, 0, sizeof(hist));
    for (unsigned y = 0; y < height; ++y)
    {
        const uint8_t *row = gray + (size_t)(ry + y) * stride + rx;
        for (unsigned x = 0; x < width; ++x)
            ++hist[row[x]];
    }

    uint64_t total = (uint64_t)width * (uint64_t)height;
    uint64_t b_target = (total * 12u) / 1000u; /* ~1.2% dark tail */
    if (b_target == 0u) b_target = 1u;
    uint64_t acc = 0u;
    unsigned bp = 0u;
    for (unsigned i = 0u; i < 256u; ++i)
    {
        acc += hist[i];
        if (acc >= b_target) { bp = i; break; }
    }
    if (bp > 46u) bp = 46u;

    uint64_t t98 = (total * 2u) / 100u; /* P98 */
    uint64_t t92 = (total * 8u) / 100u; /* P92 */
    if (t98 == 0u) t98 = 1u;
    if (t92 == 0u) t92 = 1u;
    acc = 0u;
    unsigned p98 = 255u, p92 = 255u;
    bool got98 = false;
    for (unsigned i = 256u; i-- > 0u;)
    {
        acc += hist[i];
        if (!got98 && acc >= t98) { p98 = i; got98 = true; }
        if (acc >= t92) { p92 = i; break; }
    }

    /* Distinguish clustered bright paper/canvas backgrounds (sketches, scans,
     * manga, light covers) from continuous-tone photos with smooth highlights.
     * Subtract a small paper-grain margin (4 levels) so subtle off-white paper
     * texture maps cleanly to spotless E-Ink white (255). */
    unsigned wp;
    if (p92 >= 224u && p98 >= p92 && (p98 - p92) <= 12u)
    {
        wp = p92 > 4u ? (p92 - 4u) : p92;
        if (wp < 230u) wp = 230u;
        if (wp > 246u) wp = 246u;
    }
    else
    {
        wp = p98 < 238u ? 238u : p98;
    }

    if (wp <= bp || (wp - bp) < 96u)
    {
        bp = 0u;
        wp = 255u;
    }

    uint8_t lut[256];
    unsigned span = wp - bp;
    for (unsigned i = 0u; i < 256u; ++i)
    {
        unsigned t;
        if (i <= bp) t = 0u;
        else if (i >= wp) t = 255u;
        else t = ((i - bp) * 255u + (span >> 1)) / span;
        /* Smooth monotonic perceptual E-Ink curve (~gamma 1.25):
         * v = (11 * t + 5 * (t^2 / 255)) / 16, exact 0->0 and 255->255. */
        unsigned t2 = (t * t + 127u) / 255u;
        unsigned v = (11u * t + 5u * t2 + 8u) >> 4;
        lut[i] = (uint8_t)(v > 255u ? 255u : v);
    }

    for (unsigned y = 0; y < height; ++y)
    {
        uint8_t *row = gray + (size_t)(ry + y) * stride + rx;
        for (unsigned x = 0; x < width; ++x)
            row[x] = lut[row[x]];
    }

    if (width < 16u || height < 16u || !scratch || scratch_bytes < (size_t)width * 2u)
        return;

    uint8_t *prev_row = scratch;
    uint8_t *curr_row = scratch + width;
    memcpy(prev_row, gray + (size_t)ry * stride + rx, width);

    for (unsigned y = 0; y < height; ++y)
    {
        uint8_t *dst = gray + (size_t)(ry + y) * stride + rx;
        memcpy(curr_row, dst, width);
        const uint8_t *next_row = (y + 1u < height)
            ? (gray + (size_t)(ry + y + 1u) * stride + rx)
            : curr_row;

        for (unsigned x = 0; x < width; ++x)
        {
            unsigned xm = x > 0u ? x - 1u : 0u;
            unsigned xp = x + 1u < width ? x + 1u : width - 1u;
            unsigned blur = (
                (unsigned)prev_row[xm] + 2u * (unsigned)prev_row[x] + (unsigned)prev_row[xp] +
                2u * (unsigned)curr_row[xm] + 4u * (unsigned)curr_row[x] + 2u * (unsigned)curr_row[xp] +
                (unsigned)next_row[xm] + 2u * (unsigned)next_row[x] + (unsigned)next_row[xp] + 8u
            ) >> 4;
            int orig = (int)curr_row[x];
            int diff = orig - (int)blur;
            int out = orig;
            if (diff > 6)
            {
                out = orig + (((diff - 6) * 7 + 8) >> 4);
                if (out > 255) out = 255;
            }
            else if (diff < -6)
            {
                out = orig - (((-diff - 6) * 7 + 8) >> 4);
                if (out < 0) out = 0;
            }
            dst[x] = (uint8_t)out;
        }

        uint8_t *tmp = prev_row;
        prev_row = curr_row;
        curr_row = tmp;
    }
}

static inline void epd_gray_enhance_l8(uint8_t *gray, unsigned width, unsigned height,
                                       unsigned stride, uint8_t *scratch, size_t scratch_bytes)
{
    epd_gray_enhance_l8_rect(gray, stride, 0u, 0u, width, height, scratch, scratch_bytes);
}

#endif
