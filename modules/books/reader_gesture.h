/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BOOKS_READER_GESTURE_H
#define BOOKS_READER_GESTURE_H
#include "../common/reader/reader_view_touch.h"

/* tap_zone: 0=right-hand ergonomic, 1=left-hand mirror, 2=swipe-only */
static inline reader_touch_action_t books_gesture_update_ex(reader_view_touch_t *touch,
    reader_touch_phase_t phase, int32_t x, int32_t y,
    int32_t width, int32_t height, uint8_t tap_zone, bool touch_enabled)
{
    if (phase == READER_TOUCH_CANCEL) { reader_view_touch_reset(touch); return READER_TOUCH_NONE; }
    if (phase == READER_TOUCH_DOWN)
    {
        if (width < 120) width = 684;
        if (height < 120) height = 1216;
        bool safe = y >= 40 && y <= height - 36 && x >= 32 && x <= width - 32;
        *touch = (reader_view_touch_t){.x = x, .y = y, .active = safe, .moved = false};
        return READER_TOUCH_NONE;
    }
    if (!touch->active) return READER_TOUCH_NONE;
    int32_t dx = x - touch->x, dy = y - touch->y;
    int32_t ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if (ax > READER_TOUCH_SLOP || ay > READER_TOUCH_SLOP) touch->moved = true;

    /* Horizontal swipe page turn (suppressed when touch-lock is active) */
    if (touch_enabled && ax >= READER_TOUCH_SWIPE && ax > 2 * ay)
    {
        touch->active = false;
        return dx < 0 ? READER_TOUCH_NEXT : READER_TOUCH_PREVIOUS;
    }

    if (phase == READER_TOUCH_UP)
    {
        touch->active = false;
        /* Swipe UP always opens reader menu (even when touch-locked so user is never trapped!) */
        if (dy <= -64 && ay > 2 * ax) return READER_TOUCH_SETTINGS;
        /* Swipe DOWN in content opens Quick AI Companion */
        if (touch_enabled && dy >= 64 && ay > 2 * ax) return READER_TOUCH_AI;
        /* Tap recognition */
        if (!touch->moved && ax <= 20 && ay <= 20)
        {
            if (width < 120) width = 684;
            if (height < 120) height = 1216;
            int32_t left_edge = width * 28 / 100;
            int32_t right_edge = width * 72 / 100;
            int32_t top_edge = height * 24 / 100;
            int32_t bottom_edge = height * 74 / 100;
            bool in_center = x >= left_edge && x <= right_edge && y >= top_edge && y <= bottom_edge;
            if (in_center) return READER_TOUCH_SETTINGS;
            if (!touch_enabled || tap_zone == 2u) return READER_TOUCH_NONE;
            if (y >= bottom_edge) return READER_TOUCH_NEXT;
            if (tap_zone == 1u) /* Left-hand mirror */
                return x > right_edge ? READER_TOUCH_PREVIOUS : READER_TOUCH_NEXT;
            /* Default: Right-hand ergonomic */
            return x < left_edge ? READER_TOUCH_PREVIOUS : READER_TOUCH_NEXT;
        }
    }
    return READER_TOUCH_NONE;
}

static inline reader_touch_action_t books_gesture_update(reader_view_touch_t *touch,
    reader_touch_phase_t phase, int32_t x, int32_t y)
{
    return books_gesture_update_ex(touch, phase, x, y, 684, 1216, 0, true);
}
#endif
