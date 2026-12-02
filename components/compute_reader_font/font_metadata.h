#ifndef EPD_READER_FONT_METADATA_H
#define EPD_READER_FONT_METADATA_H
#include "compute_reader_font.h"

/* Internal read hint from the already validated SFNT directory. This is safe
 * during the engine's provider callback and does not perform I/O. */
int crf_read_is_metadata(const crf_context *context, uint32_t offset, size_t length);

/* Optional fast path for pre-indexed glyf bounding boxes (<= 8 bytes).
 * Returns nonzero if [offset, offset + length) was satisfied without block I/O. */
typedef int (*crf_read_box_fn)(void *user, uint32_t offset, void *dst, size_t length);
void crf_set_box_reader(crf_context *context, crf_read_box_fn fn, void *user);
#endif
