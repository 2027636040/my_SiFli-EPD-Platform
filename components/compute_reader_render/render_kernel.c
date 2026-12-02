#include "reader_render.h"
#include <string.h>
#include <stdbool.h>

static int frame_valid(rr_frame f, size_t capacity)
{
    uint64_t bytes = (uint64_t)f.stride * f.height;
    return f.width && f.height && f.width <= RR_MAX_DIM && f.height <= RR_MAX_DIM &&
        f.format == RR_FORMAT_L8 && !(f.stride & 3u) && f.stride >= f.width &&
        bytes <= RR_MAX_BUFFER_BYTES && bytes <= capacity;
}

int rr_kernel_bind(rr_kernel *k, rr_frame f, void *pixels, size_t capacity)
{
    if (!k || !pixels || ((uintptr_t)pixels & 3u) || !frame_valid(f, capacity) ||
        capacity > UINTPTR_MAX - (uintptr_t)pixels) return RR_INVALID;
    memset(k, 0, sizeof(*k));
    k->frame = f; k->pixels = (uint8_t *)pixels; k->capacity = capacity;
    return RR_OK;
}

static int disjoint(const void *a, size_t an, const void *b, size_t bn)
{
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return an <= UINTPTR_MAX - x && bn <= UINTPTR_MAX - y && (x + an <= y || y + bn <= x);
}
static void bounds(rr_kernel *k, const rr_command *c)
{
    rr_bounds b = rr_command_bounds(k->frame, c);
    k->row = 0; k->rows = b.rows; k->left = b.left; k->top = b.top; k->right = b.right;
}

#if defined(__GNUC__) && !defined(__clang__)
#define RR_HOT __attribute__((optimize("O2")))
#else
#define RR_HOT
#endif

static RR_HOT void render_mono_row(const rr_kernel *k, uint8_t *row, uint32_t y)
{
    const rr_command *c = &k->command;
    size_t sx = (size_t)((int64_t)k->left - c->x);
    size_t sy = (size_t)((int64_t)y - c->y);
    const uint8_t *coverage = k->source + sy * c->src_stride + sx;
    const uint32_t width = k->right - k->left;
    uint8_t *dst = row + k->left;
    const uint8_t ink = c->flags & RR_A8_WHITE_INK ? UINT8_MAX : 0;

    if (c->flags & RR_A8_WHITE_BG) memset(dst, UINT8_MAX, width);
    for (uint32_t x = 0; x < width; ++x)
        if (coverage[x] >= 128u) dst[x] = ink;
}

static RR_HOT void render_l8_a8_row(const rr_kernel *k, uint8_t *row, uint32_t y)
{
    const rr_command *c = &k->command;
    const uint8_t *src = k->source + (size_t)((int64_t)y - c->y) * c->src_stride +
                         (size_t)((int64_t)k->left - c->x);
    uint8_t *dst = row + k->left;
    const uint32_t w = k->right - k->left;
    const bool white_bg = (c->flags & RR_A8_WHITE_BG) != 0;
    const bool white_ink = (c->flags & RR_A8_WHITE_INK) != 0;
    if (!white_bg && !white_ink) {
        uint32_t x = 0;
        while (x + 4u <= w) {
            uint32_t a4;
            memcpy(&a4, src + x, 4u);
            if (a4 == 0u) { x += 4u; continue; }
            if (a4 == 0xffffffffu) {
                uint32_t zero = 0u;
                memcpy(dst + x, &zero, 4u);
                x += 4u;
                continue;
            }
            for (uint32_t i = 0; i < 4u; ++i) {
                unsigned a = (a4 >> (i * 8u)) & 0xffu;
                if (!a) continue;
                if (a == 255u) { dst[x + i] = 0; continue; }
                unsigned d = dst[x + i];
                if (d == 255u) { dst[x + i] = (uint8_t)(255u - a); continue; }
                unsigned t = d * (255u - a) + 128u;
                dst[x + i] = (uint8_t)((t + (t >> 8)) >> 8);
            }
            x += 4u;
        }
        for (; x < w; ++x) {
            unsigned a = src[x];
            if (!a) continue;
            if (a == 255u) { dst[x] = 0; continue; }
            unsigned d = dst[x];
            if (d == 255u) { dst[x] = (uint8_t)(255u - a); continue; }
            unsigned t = d * (255u - a) + 128u;
            dst[x] = (uint8_t)((t + (t >> 8)) >> 8);
        }
    } else {
        for (uint32_t x = 0; x < w; ++x) {
            unsigned a = src[x];
            unsigned old = white_bg ? 255u : dst[x];
            unsigned t = old * (255u - a) + (white_ink ? 255u * a : 0u) + 128u;
            dst[x] = (uint8_t)((t + (t >> 8)) >> 8);
        }
    }
}

static RR_HOT void render_gray4_row(const rr_kernel *k, uint8_t *row, uint32_t y)
{
    const rr_command *c = &k->command;
    const uint32_t dy = (uint32_t)((int64_t)y - c->y);
    const uint32_t dx0 = (uint32_t)((int64_t)k->left - c->x);
    const uint32_t count = k->right - k->left;
    const bool scaled = (c->operation == RR_SCALE_GRAY4);
    const uint32_t sy = scaled ? (uint32_t)((uint64_t)dy * c->src_height / c->height) : dy;
    const uint64_t row_pixel_base = (c->flags & RR_GRAY4_CONTIGUOUS)
                                        ? (uint64_t)sy * c->src_width
                                        : (uint64_t)sy * c->src_stride * 2u;

    if (!scaled) {
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t pixel = row_pixel_base + (dx0 + i);
            unsigned nibble = (k->source[(size_t)(pixel >> 1)] >> ((pixel & 1u) ? 0u : 4u)) & 15u;
            row[k->left + i] = (uint8_t)(nibble * 17u);
        }
        return;
    }

    /* Exact rational DDA: bit-identical to floor((dx0 + i) * src_width / width), zero inner-loop div. */
    uint64_t num = (uint64_t)dx0 * c->src_width;
    uint32_t sx = (uint32_t)(num / c->width);
    uint32_t rem = (uint32_t)(num % c->width);
    const uint32_t step_q = c->src_width / c->width;
    const uint32_t step_r = c->src_width % c->width;
    const uint32_t denom = c->width;
    uint8_t *dst = row + k->left;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t pixel = row_pixel_base + sx;
        unsigned nibble = (k->source[(size_t)(pixel >> 1)] >> ((pixel & 1u) ? 0u : 4u)) & 15u;
        dst[i] = (uint8_t)(nibble * 17u);
        sx += step_q;
        rem += step_r;
        if (rem >= denom) { rem -= denom; ++sx; }
    }
}

static RR_HOT void render_row(rr_kernel *k)
{
    const rr_command *c = &k->command;
    uint32_t y = k->top + k->row;
    uint8_t *row = k->pixels + (size_t)y * k->frame.stride;
    if (c->operation == RR_INIT) { memset(row, c->flags & RR_INIT_BLACK ? 0 : 255, k->frame.stride); return; }
    if (c->operation == RR_BLIT_A8) {
        if (c->flags & RR_A8_MONO) render_mono_row(k, row, y);
        else render_l8_a8_row(k, row, y);
        return;
    }
    if (c->operation == RR_BLIT_GRAY4 || c->operation == RR_SCALE_GRAY4) {
        render_gray4_row(k, row, y);
        return;
    }
    if (c->operation == RR_FILLRECT) {
        uint8_t color = (uint8_t)c->fill_l8;
        if (!(c->flags & RR_FILL_DOTTED)) {
            memset(row + k->left, color, k->right - k->left);
            return;
        }
        for (uint32_t x = k->left; x < k->right; ++x)
            if (((uint32_t)(x - c->x) & 7u) < 3u) row[x] = color;
    }
}

static int result_status(rr_kernel *k, rr_result *r, int status)
{
    r->status = status;
    if (k) { r->rows_done = k->row; r->rows_total = k->rows; }
    return status;
}

RR_HOT int rr_kernel_step(rr_kernel *k, const rr_command *c, const void *source, size_t bytes,
                   rr_cancel_fn cancelled, void *user, rr_result *r)
{
    size_t expected;
    if (!r) return RR_INVALID;
    memset(r, 0, sizeof(*r)); r->version = RR_VERSION; r->bytes = sizeof(*r);
    if (c) r->id = c->id;
    if (!k || !k->pixels || rr_validate_command(c, &expected) != RR_OK ||
        bytes != expected || (bytes && (!source || !disjoint(source, bytes, k->pixels, k->capacity))))
        return result_status(NULL, r, RR_INVALID);
    if (k->active) {
        if (memcmp(c, &k->command, sizeof(*c)) || k->source != source || k->source_bytes != bytes)
            return result_status(k, r, RR_INVALID);
    } else {
        uint32_t next = k->last_id + 1u;
        if (!next) next = 1;
        if (k->last_id && c->id != next) return result_status(k, r, RR_INVALID);
        if (c->operation != RR_INIT && (!k->initialized || k->finished || k->poisoned))
            return result_status(k, r, RR_BAD_STATE);
        k->command = *c; k->source = (const uint8_t *)source; k->source_bytes = bytes;
        bounds(k, c); k->active = 1;
        if (c->operation == RR_INIT) { k->initialized = k->finished = k->poisoned = 0; }
    }
    do {
        if (cancelled && cancelled(user)) {
            k->active = 0; k->poisoned = 1; k->last_id = c->id;
            return result_status(k, r, RR_CANCELLED);
        }
        if (k->row == k->rows) break;
        render_row(k); ++k->row; ++r->rows_this_step;
    } while (r->rows_this_step < RR_ROWS_PER_STEP);
    if (k->row != k->rows) return result_status(k, r, RR_MORE);
    k->active = 0; k->last_id = c->id;
    if (c->operation == RR_INIT) k->initialized = 1;
    if (c->operation == RR_FINISH) k->finished = 1;
    k->source = NULL; k->source_bytes = 0;
    return result_status(k, r, RR_OK);
}
