#ifndef EPD_IMAGE_H
#define EPD_IMAGE_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef struct
{
    unsigned width, height, stride;
    size_t work_size, y_size, u_size, v_size, buffer_size;
} epd_jpeg_layout_t;

/* Query the current HAL's AHB working/output sizes before allocating RAM1.
 * Planes start at buffer + work_size, followed by y_size and u_size bytes.
 * Only width x height pixels are valid; each Y row has stride bytes. */
bool epd_image_jpeg_layout(unsigned width, unsigned height, epd_jpeg_layout_t *layout);

/* Worker-thread, synchronous baseline YCbCr 4:2:0 decode under the shared GPU
 * lock. Input must be 32-byte aligned and padded; buffer must be 64-byte aligned
 * with layout->buffer_size bytes. Use an unmodified layout from the query above.
 * Returns false immediately if the GPU lock is busy. All hardware access has
 * stopped on return, including failure/cancellation. */
bool epd_image_jpeg_decode(const uint8_t *input, size_t length,
                           const epd_jpeg_layout_t *layout, void *buffer,
                           bool (*cancel)(void *context), void *context);

/* Hardware EPIC grayscale crop + scale + optional Floyd-Steinberg 4bpp dither.
 * src points to the top-left of the L8 source buffer (row stride = src_stride).
 * dst must be 32-byte aligned with dst_capacity >= RT_ALIGN(dst_h * dst_stride_bytes, 32).
 * When out_gray4 is true, dst_w must be even and dst_stride_bytes * 2 >= dst_w;
 * outputs packed 4bpp gray (even pixel in high nibble [7:4], odd pixel in low nibble [3:0]).
 * When out_gray4 is false, outputs L8 (8bpp) grayscale. */
bool epd_image_epic_gray_transform(const uint8_t *src, unsigned src_stride,
                                   unsigned crop_x, unsigned crop_y,
                                   unsigned crop_w, unsigned crop_h,
                                   uint8_t *dst, unsigned dst_w, unsigned dst_h,
                                   unsigned dst_stride_bytes, size_t dst_capacity,
                                   bool out_gray4, bool fsd_dither,
                                   bool (*cancel)(void *context), void *context);

/* Hardware EZIP LZ4 decompression (SF32LB57X 2KB sliding window).
 * input must be 4-byte aligned, pointing to [uint32_t lz4_len][raw LZ4 block]
 * with input_size == 4 + lz4_len (> 8 bytes).
 * output must be 32-byte aligned with output_capacity >= RT_ALIGN(output_size, 32). */
bool epd_image_ezip_lz4_decompress(const uint8_t *input, size_t input_size,
                                   uint8_t *output, size_t output_size,
                                   size_t output_capacity);
#endif
