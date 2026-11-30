/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_WIDGET_H
#define EPD_WIDGET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EPD_WIDGET_ID_MAX       24u
#define EPD_WIDGET_TITLE_MAX    64u
#define EPD_WIDGET_PRIMARY_MAX  48u
#define EPD_WIDGET_SECOND_MAX   80u
#define EPD_WIDGET_BADGE_MAX    32u
#define EPD_WIDGET_ITEM_COUNT   4u
#define EPD_WIDGET_ITEM_MAX     64u
#define EPD_WIDGET_TAG_MAX      20u
#define EPD_WIDGET_PAGE_MAX     32u
#define EPD_WIDGET_ARG_MAX      160u
#define EPD_WIDGET_CANVAS_MAX   (32u * 1024u)

/* Bitmask of supported widget grid spans (col x row). */
#define EPD_WIDGET_SIZE_2X1 (1u << 0)
#define EPD_WIDGET_SIZE_2X2 (1u << 1)
#define EPD_WIDGET_SIZE_4X1 (1u << 2)
#define EPD_WIDGET_SIZE_4X2 (1u << 3)

typedef enum
{
    EPD_WIDGET_TPL_METRIC = 0,   /* Big value + subtitle + badge */
    EPD_WIDGET_TPL_PROGRESS,     /* Title + subtitle + progress bar (0..100) + optional L8 thumb */
    EPD_WIDGET_TPL_LIST,         /* Header + up to 4 item rows with right tag */
    EPD_WIDGET_TPL_MEDIA,        /* Track title + artist + transport controls */
    EPD_WIDGET_TPL_ACTIONS,      /* Header + 2..3 quick action pills */
    EPD_WIDGET_TPL_CANVAS        /* Custom L8 bitmap escape hatch (<= 32 KiB) */
} epd_widget_template_t;

#define EPD_WIDGET_FLAG_PLAYING   (1u << 0)
#define EPD_WIDGET_FLAG_HAS_THUMB (1u << 1)

typedef struct
{
    uint8_t tpl;                              /* epd_widget_template_t */
    uint8_t progress;                         /* 0..100 for TPL_PROGRESS */
    uint8_t flags;                            /* EPD_WIDGET_FLAG_* */
    uint8_t item_count;                       /* 0..EPD_WIDGET_ITEM_COUNT */
    uint32_t updated_utc;                     /* Optional UTC timestamp */
    char title[EPD_WIDGET_TITLE_MAX];         /* Eyebrow / header / book title */
    char primary[EPD_WIDGET_PRIMARY_MAX];     /* Big metric or headline */
    char secondary[EPD_WIDGET_SECOND_MAX];    /* Subtitle / author / condition */
    char badge[EPD_WIDGET_BADGE_MAX];         /* Small corner badge text */
    char items[EPD_WIDGET_ITEM_COUNT][EPD_WIDGET_ITEM_MAX];
    char item_tags[EPD_WIDGET_ITEM_COUNT][EPD_WIDGET_TAG_MAX];
    char action_page[EPD_WIDGET_PAGE_MAX];    /* Optional intent "page" */
    char action_arg[EPD_WIDGET_ARG_MAX];      /* Optional content file path or action arg */
} epd_widget_snapshot_t;

/* Public ABI v2 APIs exported to .sap applications (zero resident .so needed). */
bool epd_widget_publish(const char *app_id, const char *widget_id,
                        const epd_widget_snapshot_t *snapshot);
bool epd_widget_publish_canvas(const char *app_id, const char *widget_id,
                               const uint8_t *pixels, uint16_t width, uint16_t height);
bool epd_widget_clear(const char *app_id, const char *widget_id);

/* Platform / Launcher read APIs. */
uint32_t epd_widget_revision(void);
bool epd_widget_read(const char *app_id, const char *widget_id,
                     epd_widget_snapshot_t *out);
bool epd_widget_read_canvas(const char *app_id, const char *widget_id,
                            uint8_t **out_pixels, uint16_t *out_w, uint16_t *out_h);

#ifdef __cplusplus
}
#endif

#endif
