#ifndef UI_BOOKSHELF_DATA_H
#define UI_BOOKSHELF_DATA_H

#include "bookshelf.h"
#include "document/document.h"
#include <stddef.h>

/* Visible 3x3 page first, then adjacent page: up to 18 L8 covers resident. */
#define BOOKSHELF_COVER_LIMIT 9u
#define BOOKSHELF_COVER_CACHE_LIMIT (2u * BOOKSHELF_COVER_LIMIT)

typedef struct
{
    uint32_t offset, current_page, total_pages, layout, progress, last_read;
    uint32_t document_version, document_kind, document_byte;
    document_anchor_t source;
} ui_reading_position_t;

typedef struct
{
    bookshelf_item_t file;
    ui_reading_position_t position;
    uint32_t order;
    enum { BOOK_LAST_READ_NONE, BOOK_LAST_READ_READ, BOOK_LAST_READ_TODAY, BOOK_LAST_READ_DATE } last_read_kind;
    char last_read[48];
    document_bitmap_t cover;
    bool metadata_checked, cover_evicted, title_resolved;
} ui_bookshelf_book_t;

/* UI: queue without filesystem I/O; coalesce matching pending/ready scans. */
int ui_bookshelf_refresh(void);
/* UI: publish only with an idle display and after the reader releases its
 * indices. Busy displays return false without publishing or releasing covers.
 * Rebind all image widgets immediately when true, including clearing sources
 * for fallback/hidden cards. Old snapshot descriptors may no longer exist. */
bool ui_bookshelf_process(void);
/* UI: refresh reclaimability even while a reader session holds shelf indices. */
void ui_bookshelf_resources_refresh(void);
/* UI, memory-only: advances only after a successful scan publication or close,
 * never for metadata/cover updates. Compare for inequality; uint32_t wraps. */
uint32_t ui_bookshelf_generation(void);
/* UI, memory-only: prioritize the visible page, then preload adjacent pages.
 * Cancel stops probes but keeps resident pixels. Only an idle process call
 * retires pixels; rebind widgets immediately when process returns true. */
void ui_bookshelf_metadata_request(unsigned first, unsigned count);
void ui_bookshelf_metadata_cancel(void);
void ui_bookshelf_metadata_cancel_reads(void);
void ui_bookshelf_reload_visible_covers(unsigned first, unsigned count);
/* Publish a page's covers together, including fallback for missing covers. */
bool ui_bookshelf_covers_ready(unsigned first, unsigned count);
/* Consume a scan failure from the current storage generation once. */
int ui_bookshelf_take_error(void);
/* Run and stop on the application's existing reader worker. */
struct epd_service;
bool ui_bookshelf_worker_step(struct epd_service *service);
/* Worker wait deadline for pending history retries, or RT_WAITING_FOREVER. */
rt_int32_t ui_bookshelf_worker_delay(void);
void ui_bookshelf_worker_shutdown(void);
/* UI teardown: all shelf image widgets must already be detached/deleted. */
void ui_bookshelf_close(void);
unsigned ui_bookshelf_count(void);
const ui_bookshelf_book_t *ui_bookshelf_book(unsigned index);
/* UI thread, after closing the previous reader. Import a full file path into
 * the active external-book slot without changing the shelf's root listing. */
bool ui_bookshelf_include_path(const char *path, unsigned *index);
bool ui_bookshelf_save(unsigned index, const ui_reading_position_t *position);
/* Nonblocking UI completion barrier: false while I/O is queued or active.
 * A terminal error is settled, not persisted: report history_failed before
 * retiring. Its snapshot survives until explicit retry or module teardown. */
bool ui_bookshelf_flush(void);
void ui_bookshelf_save_soon(void);
/* A queued write is pending until attempted; only a failed write reports true. */
bool ui_bookshelf_save_failed(unsigned index);
/* Terminal errors retain snapshots but schedule no timer or I/O. Retry only
 * after an explicit save/reopen or a storage recovery notification. */
bool ui_bookshelf_history_failed(void);
void ui_bookshelf_history_retry(void);
void ui_bookshelf_cache_path(unsigned index, char *out, size_t size, const char *suffix);
bool ui_bookshelf_storage_ready(void);
void ui_bookshelf_sort_rebuild(uint8_t sort_mode);
unsigned ui_bookshelf_visual_index(unsigned visual_pos);
bool ui_bookshelf_publish_book(unsigned index, bool publish_cover);
bool ui_bookshelf_publish_book_forced(unsigned index, bool publish_cover);
void ui_bookshelf_update_title(unsigned index, const char *title);
bool ui_bookshelf_reset_progress(unsigned index);
bool ui_bookshelf_delete_book(unsigned index);

#endif
