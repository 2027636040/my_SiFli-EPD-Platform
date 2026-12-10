#include "app_service.h"
#include "epd_memory.h"
#include "epd_resource_runtime.h"
#include "ui_bookshelf_data.h"
#include "books_prefs.h"
#include "storage.h"
#include "storage_file.h"
#include "platform/epd_app.h"
#include "../common/reader/reader_i18n.h"
#include "document/document.h"
#include "document/document_cache.h"
#include "file_version.h"
#include "cover_cache.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include <rtdevice.h>
#include <rthw.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef BUILD_DLMODULE
#include <dirent.h>
#include "epd_pcm_output.h"
#endif
#include <sys/stat.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <errno.h>

#define HISTORY_MAGIC 0x45505233u

typedef struct
{
    uint32_t magic, sequence, size, modified;
    char path[BOOKSHELF_PATH_MAX];
    ui_reading_position_t position;
    uint32_t checksum;
} history_t;

static ui_bookshelf_book_t *books;
static uint32_t order;
static unsigned char saved_slots[BOOKSHELF_MAX_ITEMS + 1];
static uint16_t sorted_map[BOOKSHELF_MAX_ITEMS];
static uint8_t active_sort_mode;
static ui_bookshelf_book_t external_book;
static bool external_valid;
static unsigned count;
static uint32_t shelf_generation;
static epd_resource_cache_t shelf_resource;
static size_t shelf_cover_bytes;
static bool shelf_resource_changed;
static int shelf_resource_shrink(void *, uint32_t, size_t, size_t *);
static void shelf_resource_publish(void)
{
    if (shelf_cover_bytes) epd_resource_cache_open(&shelf_resource, EPD_RESOURCE_UI, shelf_resource_shrink, NULL);
    epd_resource_cache_update_region(&shelf_resource, EPD_MEMORY_REGION_HCPU_PSRAM, shelf_cover_bytes,
        epd_app_refresh_done() ? shelf_cover_bytes : 0, 3, 0);
}
void ui_bookshelf_resources_refresh(void)
{
    shelf_resource_publish();
}
static bool storage_ready;
static book_file_version_t metadata_versions[BOOKSHELF_MAX_ITEMS];
static bool cover_reload_tried[BOOKSHELF_MAX_ITEMS];
static struct {
    document_t *document;
    unsigned first, count, index;
    book_file_version_t version;
    bool lookup;
} metadata;

typedef struct {
    unsigned index;
    bookshelf_item_t file;
    book_file_version_t version;
    char title[BOOKSHELF_NAME_MAX];
    document_bitmap_t cover;
    bool hit;
} cover_reload_item_t;

typedef struct {
    cover_reload_item_t items[BOOKSHELF_COVER_LIMIT];
    unsigned count;
    uint32_t generation, revision, session, request;
} cover_reload_batch_t;

static struct {
    cover_reload_batch_t *pending;
    cover_reload_batch_t *ready;
    uint32_t request;
    bool active, stopping;
} cover_reload;

#ifdef BUILD_DLMODULE
static bool widget_publish_pending;
static unsigned widget_publish_index;
static char widget_published_cover_path[BOOKSHELF_PATH_MAX];
static bool widget_published_cover_is_image;
#endif

static bool cover_reload_busy(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool busy = cover_reload.pending != NULL || cover_reload.active;
    rt_hw_interrupt_enable(level);
    return busy;
}

static void cover_reload_free(cover_reload_batch_t *batch)
{
    if (!batch) return;
    for (unsigned i = 0; i < batch->count; ++i) {
        epd_app_free(batch->items[i].cover.memory);
        memset(&batch->items[i].cover, 0, sizeof(batch->items[i].cover));
    }
    epd_app_free(batch);
}

static void cover_reload_cancel(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    cover_reload_batch_t *pending = cover_reload.pending;
    cover_reload_batch_t *ready = cover_reload.ready;
    cover_reload.pending = cover_reload.ready = NULL;
    ++cover_reload.request;
    rt_hw_interrupt_enable(level);
    cover_reload_free(pending);
    cover_reload_free(ready);
}

void ui_bookshelf_metadata_cancel_reads(void)
{
    if (metadata.document) document_close(metadata.document);
    metadata.document = NULL;
    metadata.lookup = false;
    cover_reload_cancel();
    books_cover_cache_cancel_reads();
    metadata.count = 0;
}

void ui_bookshelf_metadata_cancel(void)
{
    if (metadata.document) document_close(metadata.document);
    metadata.document = NULL;
    metadata.lookup = false;
    cover_reload_cancel();
    books_cover_cache_cancel();
    metadata.count = 0;
}

void ui_bookshelf_metadata_request(unsigned first, unsigned visible_count)
{
    if (visible_count > BOOKSHELF_COVER_LIMIT) visible_count = BOOKSHELF_COVER_LIMIT;
    if (metadata.first != first || metadata.count != visible_count)
        ui_bookshelf_metadata_cancel_reads();
    metadata.first = first;
    metadata.count = visible_count;
}

static bool file_version_valid_for(const bookshelf_item_t *file, const book_file_version_t *version)
{
    return book_file_version_valid(file->path, version) &&
        (file->format != DOCUMENT_SPLIT_EPUB ||
         book_file_version(file->path).storage == version->storage);
}

static bool metadata_version_valid(const ui_bookshelf_book_t *book, const book_file_version_t *version)
{
    return file_version_valid_for(&book->file, version);
}

static bool book_is_epub(const ui_bookshelf_book_t *book)
{
    return book && (book->file.format == DOCUMENT_EPUB || book->file.format == DOCUMENT_SPLIT_EPUB);
}

static void copy_utf8_bounded(char *dst, size_t dst_size, const char *src)
{
    if (!dst || !dst_size) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t len = strlen(src);
    if (len >= dst_size)
    {
        len = dst_size - 1u;
        while (len && ((unsigned char)src[len] & 0xc0u) == 0x80u) --len;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static bool metadata_needed(unsigned index)
{
    const ui_bookshelf_book_t *book = &books[index];
    return book_is_epub(book) && (!book->metadata_checked || book->cover_evicted);
}

unsigned ui_bookshelf_visual_index(unsigned visual_pos)
{
    if (visual_pos >= count) return visual_pos;
    unsigned idx = sorted_map[visual_pos];
    return idx < count ? idx : visual_pos;
}

static uint64_t preload_path_hash(const char *path)
{
    uint64_t h = 14695981039346656037ull;
    if (!path) return 0;
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p)
    {
        h ^= (uint64_t)(*p);
        h *= 1099511628211ull;
    }
    return h ? h : 1ull;
}

static int preload_pin_rank(const char *path, uint8_t pinned_count, const uint64_t *pinned_hashes)
{
    if (!path || !path[0] || !pinned_count) return -1;
    uint64_t h = preload_path_hash(path);
    for (unsigned i = 0; i < pinned_count && i < BOOKS_PIN_MAX; ++i)
        if (pinned_hashes[i] == h) return (int)i;
    return -1;
}

static bool book_comes_before_array(const ui_bookshelf_book_t *arr, unsigned a, unsigned b,
                                    uint8_t sort_mode, uint8_t pinned_count, const uint64_t *pinned_hashes)
{
    const ui_bookshelf_book_t *ba = &arr[a];
    const ui_bookshelf_book_t *bb = &arr[b];
    int pa = preload_pin_rank(ba->file.path, pinned_count, pinned_hashes);
    int pb = preload_pin_rank(bb->file.path, pinned_count, pinned_hashes);
    if ((pa >= 0) != (pb >= 0)) return pa >= 0;
    if (pa >= 0 && pb >= 0 && pa != pb) return pa < pb;
    if (sort_mode == BOOKS_SORT_RECENT)
    {
        bool ra = ba->order != 0 || ba->position.last_read != 0;
        bool rb = bb->order != 0 || bb->position.last_read != 0;
        if (ra != rb) return ra;
        if (ra && ba->order != bb->order) return (int32_t)(ba->order - bb->order) > 0;
        return strcmp(ba->file.name, bb->file.name) < 0;
    }
    if (sort_mode == BOOKS_SORT_SIZE)
    {
        if (ba->file.size != bb->file.size) return ba->file.size > bb->file.size;
        return strcmp(ba->file.name, bb->file.name) < 0;
    }
    if (sort_mode == BOOKS_SORT_UNREAD)
    {
        bool ua = ba->position.progress == 0 && ba->last_read_kind == BOOK_LAST_READ_NONE;
        bool ub = bb->position.progress == 0 && bb->last_read_kind == BOOK_LAST_READ_NONE;
        if (ua != ub) return ua;
        if (!ua && ba->position.progress != bb->position.progress)
            return ba->position.progress < bb->position.progress;
        return strcmp(ba->file.name, bb->file.name) < 0;
    }
    return strcmp(ba->file.name, bb->file.name) < 0;
}

static bool book_comes_before(unsigned a, unsigned b, uint8_t sort_mode)
{
    const books_prefs_t *prefs = books_prefs_get();
    return book_comes_before_array(books, a, b, sort_mode, prefs->pinned_count, prefs->pinned_hashes);
}

void ui_bookshelf_sort_rebuild(uint8_t sort_mode)
{
    active_sort_mode = sort_mode;
    for (unsigned i = 0; i < count; ++i) sorted_map[i] = (uint16_t)i;
    for (unsigned i = 1; i < count; ++i)
    {
        uint16_t key = sorted_map[i];
        int j = (int)i - 1;
        while (j >= 0 && book_comes_before(key, sorted_map[j], sort_mode))
        {
            sorted_map[j + 1] = sorted_map[j];
            --j;
        }
        sorted_map[j + 1] = key;
    }
}

bool ui_bookshelf_covers_ready(unsigned first, unsigned length)
{
    if (length > BOOKSHELF_COVER_LIMIT) length = BOOKSHELF_COVER_LIMIT;
    for (unsigned v = first; v < count && v - first < length; ++v)
        if (metadata_needed(ui_bookshelf_visual_index(v))) return false;
    return true;
}

static bool has_reading_position(const ui_bookshelf_book_t *book);

static int recent_book_index(void)
{
    int best = -1;
    for (unsigned i = 0; i < count; ++i)
    {
        if (has_reading_position(&books[i]) &&
            (best < 0 || (int32_t)(books[i].order - books[best].order) > 0))
            best = (int)i;
    }
    return best;
}

static bool metadata_process(void)
{
    bool ready = ui_bookshelf_covers_ready(metadata.first, metadata.count);
    if (metadata.document || metadata.lookup) {
        char title[BOOKSHELF_NAME_MAX] = {0};
        document_bitmap_t cover = {0};
        bool extracted = metadata.document != NULL;
        int result = extracted ? document_metadata_take(metadata.document, title, sizeof(title), &cover) :
            books_cover_cache_take(title, sizeof(title), &cover);
        if (!result) return false;
        ui_bookshelf_book_t *book = &books[metadata.index];
        if (metadata.lookup && result < 0) {
            metadata.lookup = false;
            if (metadata_version_valid(book, &metadata.version)) {
                metadata.document = document_metadata_open(&book->file);
                if (metadata.document) return false;
            }
        }
        metadata.lookup = false;
        bool updated_widget = false;
        if (metadata_version_valid(book, &metadata.version)) {
            book->metadata_checked = true;
            book->cover_evicted = false;
            metadata_versions[metadata.index] = metadata.version;
            if (result > 0) {
                if (extracted) books_cover_cache_save(&book->file, &metadata.version, title, &cover);
                if (title[0]) {
                    copy_utf8_bounded(book->file.name, sizeof(book->file.name), title);
                    book->title_resolved = true;
                }
                book->cover = cover;
                shelf_cover_bytes += cover.image.data_size;
                memset(&cover, 0, sizeof(cover));
                updated_widget = true;
            }
        }
        epd_app_free(cover.memory);
        if (metadata.document) document_close(metadata.document);
        metadata.document = NULL;
#ifdef BUILD_DLMODULE
        if (updated_widget) {
            epd_widget_snapshot_t prev;
            bool is_widget_book = epd_widget_read("books", "now_reading", &prev) &&
                                  !strcmp(prev.action_arg, book->file.path);
            bool is_recent_book = recent_book_index() == (int)metadata.index;
            if (is_widget_book || is_recent_book) {
                epd_app_set_recent_reading(book->file.name, book->position.progress);
                ui_bookshelf_publish_book(metadata.index, false);
            }
        }
#else
        (void)updated_widget;
#endif
    }
    /* One probe in flight. Foreground book conversion preempts this worker.
     * Wait if a fast worker-side visible cover batch reload is in flight so we
     * don't duplicate disk lookups via the slower per-book async path. */
    if (cover_reload_busy()) goto queued;
    /* Load the currently visible page FIRST, then the most recently read book
     * (for the desktop widget), then the next shelf page for instant flips. */
    unsigned step_len = metadata.count ? metadata.count : BOOKSHELF_COVER_LIMIT;
    for (unsigned priority = 0; metadata.count && priority < 3; ++priority) {
        if (priority == 1) {
            int recent_idx = recent_book_index();
            if (recent_idx >= 0 && metadata_needed((unsigned)recent_idx)) {
                unsigned i = (unsigned)recent_idx;
                metadata.version = book_file_version(books[i].file.path);
                bool stale = books[i].cover_evicted && !books[i].metadata_checked;
                metadata.lookup = !stale && books_cover_cache_request(&books[i].file, &metadata.version);
                metadata.document = metadata.lookup ? NULL : document_metadata_open(&books[i].file);
                metadata.index = i;
                if (metadata.document || metadata.lookup) goto queued;
                books[i].metadata_checked = true;
                books[i].cover_evicted = false;
                metadata_versions[i] = metadata.version;
            }
            continue;
        }
        unsigned first = priority == 0 ? metadata.first : metadata.first + step_len;
        for (unsigned v = first; v < count && v - first < step_len; ++v) {
            unsigned i = ui_bookshelf_visual_index(v);
            if (!metadata_needed(i)) continue;
            metadata.version = book_file_version(books[i].file.path);
            /* A runtime mutation invalidates old pixels before the catalog is rescanned. */
            bool stale = books[i].cover_evicted && !books[i].metadata_checked;
            metadata.lookup = !stale && books_cover_cache_request(&books[i].file, &metadata.version);
            metadata.document = metadata.lookup ? NULL : document_metadata_open(&books[i].file);
            metadata.index = i;
            if (!metadata.document && !metadata.lookup) {
                books[i].metadata_checked = true;
                books[i].cover_evicted = false;
                metadata_versions[i] = metadata.version;
                continue;
            }
            goto queued;
        }
    }
queued:
    return !ready && ui_bookshelf_covers_ready(metadata.first, metadata.count);
}

static void covers_release(ui_bookshelf_book_t *items, unsigned length)
{
    for (unsigned i = 0; i < length; ++i) {
        if (items[i].cover.memory && books && (uintptr_t)&items[i] >= (uintptr_t)books &&
            (uintptr_t)&items[i] < (uintptr_t)(books + count)) shelf_cover_bytes -= items[i].cover.image.data_size;
        if (items[i].cover.memory) lv_image_cache_drop(&items[i].cover.image);
        epd_app_free(items[i].cover.memory);
        memset(&items[i].cover, 0, sizeof(items[i].cover));
    }
}

static bool covers_prune(void)
{
    bool changed = false;
    unsigned step_len = metadata.count ? metadata.count : BOOKSHELF_COVER_LIMIT;
    if (step_len > BOOKSHELF_COVER_LIMIT) step_len = BOOKSHELF_COVER_LIMIT;
    bool keep_mask[BOOKSHELF_MAX_ITEMS] = {false};
    unsigned kept = 0;
    /* Keep visible page first, then next page, then previous page up to cache limit
     * so flipping back to Page 1 stays instant without reloading from disk. */
    unsigned ranges[3][2] = {
        { metadata.first, metadata.first + step_len },
        { metadata.first + step_len, metadata.first + 2u * step_len },
        { metadata.first >= step_len ? metadata.first - step_len : 0u, metadata.first }
    };
    for (unsigned r = 0; r < 3 && kept < BOOKSHELF_COVER_CACHE_LIMIT; ++r) {
        for (unsigned v = ranges[r][0]; v < count && v < ranges[r][1] && kept < BOOKSHELF_COVER_CACHE_LIMIT; ++v) {
            unsigned idx = ui_bookshelf_visual_index(v);
            if (idx >= count || keep_mask[idx]) continue;
            keep_mask[idx] = true;
            ++kept;
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        bool valid = !books[i].metadata_checked ||
            metadata_version_valid(&books[i], &metadata_versions[i]);
        if (!valid) {
            books[i].metadata_checked = false;
            books[i].cover_evicted = true;
            cover_reload_tried[i] = false;
            changed = true;
        }
        if (!books[i].cover.memory || (valid && keep_mask[i])) continue;
        covers_release(&books[i], 1);
        books[i].cover_evicted = true;
        cover_reload_tried[i] = false;
        changed = true;
    }
    return changed;
}

typedef struct
{
    ui_bookshelf_book_t books[BOOKSHELF_MAX_ITEMS];
    book_file_version_t versions[BOOKSHELF_MAX_ITEMS];
    unsigned char slots[BOOKSHELF_MAX_ITEMS];
    bool preload_attempted[BOOKSHELF_MAX_ITEMS];
    unsigned count;
    uint32_t revision, session, request;
} shelf_snapshot_t;

static shelf_snapshot_t *visible_snapshot;
static struct
{
    epd_service_t *service;
    shelf_snapshot_t *ready;
    uint32_t revision, session, request;
    unsigned preload_first, preload_count;
    uint8_t preload_sort, preload_pinned_count;
    uint64_t preload_pinned_hashes[BOOKS_PIN_MAX];
    bool requested, pending, stopping;
    int error;
} scan;
static bool scan_cancelled(void *user);

static void snapshot_free(shelf_snapshot_t *snapshot)
{
    if (!snapshot) return;
    for (unsigned i = 0; i < snapshot->count; ++i) {
        epd_app_free(snapshot->books[i].cover.memory);
        memset(&snapshot->books[i].cover, 0, sizeof(snapshot->books[i].cover));
    }
    epd_app_free(snapshot);
}

/* One latest record per path, with room for the shelf and two external books.
 * No save-time allocation and no UI-owned pointer crosses into the worker. */
#define HISTORY_PENDING_MAX 34u
#define HISTORY_COALESCE_MS 60000u
#define HISTORY_MAX_DEFER_MS 180000u
typedef struct {
    history_t record;
    char path[64];
    uint32_t generation, ticket, deadline, max_deadline, session;
    unsigned index, slot;
    bool used, failed, blocked, retried;
} history_pending_t;
static struct {
    history_pending_t pending[HISTORY_PENDING_MAX];
    uint32_t generations[BOOKSHELF_MAX_ITEMS + 1], ticket;
    unsigned count;
    bool active, stopping, flushing;
} writer;

static bool history_defer_for_audio(const char *path)
{
#ifdef BUILD_DLMODULE
    return path && !strcmp(storage_path_root(path), STORAGE_FLASH_ROOT) && epd_audio_is_active();
#else
    (void)path;
    return false;
#endif
}

static history_pending_t *history_find(const char *path)
{
    for (unsigned i = 0; i < HISTORY_PENDING_MAX; ++i)
        if (writer.pending[i].used && !strcmp(writer.pending[i].record.path, path))
            return &writer.pending[i];
    return NULL;
}

bool ui_bookshelf_save_failed(unsigned index)
{
    const ui_bookshelf_book_t *book = ui_bookshelf_book(index);
    rt_base_t level = rt_hw_interrupt_disable();
    history_pending_t *pending = book ? history_find(book->file.path) : NULL;
    bool failed = pending && pending->failed;
    rt_hw_interrupt_enable(level);
    return failed;
}

bool ui_bookshelf_history_failed(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool failed = false;
    for (unsigned i = 0; i < HISTORY_PENDING_MAX; ++i)
        failed |= writer.pending[i].used && writer.pending[i].failed;
    rt_hw_interrupt_enable(level);
    return failed;
}

void ui_bookshelf_history_retry(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (!writer.stopping) {
        for (unsigned i = 0; i < HISTORY_PENDING_MAX; ++i)
            if (writer.pending[i].used) {
                writer.pending[i].blocked = writer.pending[i].retried = false;
                writer.pending[i].deadline = (uint32_t)rt_tick_get();
            }
        if (writer.count) epd_service_wake(scan.service);
    }
    rt_hw_interrupt_enable(level);
}

rt_int32_t ui_bookshelf_worker_delay(void)
{
    uint32_t now = (uint32_t)rt_tick_get();
    rt_int32_t delay = RT_WAITING_FOREVER;
    rt_base_t level = rt_hw_interrupt_disable();
    bool can_defer = !writer.stopping && !writer.flushing && !scan.ready;
    for (unsigned i = 0; i < HISTORY_PENDING_MAX; ++i) {
        history_pending_t *p = &writer.pending[i];
        if (!p->used || p->blocked) continue;
        int32_t remaining = (int32_t)(p->deadline - now);
        if (remaining < 0) remaining = 0;
        if (can_defer && remaining == 0 && history_defer_for_audio(p->path))
            remaining = (int32_t)rt_tick_from_millisecond(HISTORY_COALESCE_MS);
        if (delay == RT_WAITING_FOREVER || remaining < delay) delay = remaining;
    }
    rt_hw_interrupt_enable(level);
    return delay;
}

/* Worker only. A local copy permits the UI to coalesce a newer position while
 * this write is in progress. Completion must not acknowledge that newer save. */
static bool history_write(epd_service_t *service, history_pending_t *selected)
{
    uint32_t now = (uint32_t)rt_tick_get();
    rt_base_t level = rt_hw_interrupt_disable();
    bool can_defer = !selected && !writer.stopping && !writer.flushing && !scan.ready;
    history_pending_t *pending = selected;
    for (unsigned i = 0; !selected && i < HISTORY_PENDING_MAX; ++i) {
        history_pending_t *p = &writer.pending[i];
        if (!p->used || p->blocked || (int32_t)(p->deadline - now) > 0) continue;
        if (can_defer && history_defer_for_audio(p->path)) continue;
        if (!pending || (int32_t)(p->ticket - pending->ticket) < 0) pending = p;
    }
    if (!pending) {
        if (!writer.count) writer.flushing = false;
        rt_hw_interrupt_enable(level);
        return false;
    }
    history_pending_t copy = *pending;
    writer.active = true;
    rt_hw_interrupt_enable(level);
    unsigned slot = copy.slot ^ 1u;
    copy.path[strlen(copy.path) - 1] = slot ? 'b' : 'a';
    storage_volume_t volume = !strcmp(storage_path_root(copy.path), STORAGE_SD_ROOT) ? STORAGE_SD : STORAGE_FLASH;
    bool available = storage_session_valid(volume, copy.session) && storage_app_available("books");
    errno = 0;
    bool ok = available && storage_file_replace(copy.path, &copy.record, sizeof(copy.record));
    int error = errno;
    level = rt_hw_interrupt_disable();
    /* DFS also reports ENOMEM when its file descriptors are temporarily busy. */
    bool retry = !ok && available && !selected && !writer.stopping && !copy.retried &&
        (error == -ENOMEM || error == ENOMEM || error == -EBUSY || error == EBUSY);
    bool report = !ok && !retry && !pending->failed;
    writer.active = false;
    if (ok) {
        pending->slot = slot;
        if (pending->generation == writer.generations[pending->index])
            saved_slots[pending->index] = slot;
        if (pending->record.sequence == copy.record.sequence) {
            memset(pending, 0, sizeof(*pending));
            --writer.count;
        } else {
            uint32_t done_at = (uint32_t)rt_tick_get();
            pending->ticket = ++writer.ticket;
            pending->deadline = done_at + rt_tick_from_millisecond(HISTORY_COALESCE_MS);
            pending->max_deadline = done_at + rt_tick_from_millisecond(HISTORY_MAX_DEFER_MS);
        }
    } else if (retry) {
        pending->retried = true;
        pending->deadline = (uint32_t)rt_tick_get() + rt_tick_from_millisecond(100);
    } else {
        pending->failed = true;
        pending->blocked = true;
    }
    rt_hw_interrupt_enable(level);
    if (report) rt_kprintf("books: history save failed: %s available=%u errno=%d\n",
                           copy.record.path, (unsigned)available, error);
    epd_service_ui_request(service, 0);
    return true;
}

bool ui_bookshelf_flush(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool done = !writer.active;
    bool wake = false;
    uint32_t now = (uint32_t)rt_tick_get();
    for (unsigned i = 0; i < HISTORY_PENDING_MAX; ++i)
        if (writer.pending[i].used && !writer.pending[i].blocked) {
            writer.pending[i].deadline = now;
            writer.flushing = true;
            done = false;
            wake = true;
        }
    if (done) writer.flushing = false;
    epd_service_t *svc = wake ? scan.service : NULL;
    rt_hw_interrupt_enable(level);
    if (svc) epd_service_wake(svc);
    return done;
}

static uint32_t hash(const void *data, size_t length)
{
    const unsigned char *p = data;
    uint32_t h = 2166136261u;
    while (length--) h = (h ^ *p++) * 16777619u;
    return h;
}

static void cache_path(const ui_bookshelf_book_t *book, char *out, size_t size, const char *suffix)
{
    if (!book) { if (size) out[0] = 0; return; }
    const char *path = book->file.path;
    const char *relative = storage_relative_path(path);
    char relative_name[32];
    snprintf(relative_name, sizeof(relative_name), "%s-%08lx.%s",
             !strcmp(storage_path_root(path), STORAGE_SD_ROOT) ? "sd" : "flash",
             (unsigned long)hash(relative, strlen(relative)), suffix);
    storage_app_path(out, size, "books", !strcmp(suffix, "idx") ? STORAGE_APP_CACHE : STORAGE_APP_DATA,
                     relative_name);
}

void ui_bookshelf_cache_path(unsigned index, char *out, size_t size, const char *suffix)
{
    cache_path(ui_bookshelf_book(index), out, size, suffix);
}

#ifdef BUILD_DLMODULE
static bool history_slot_present(const ui_bookshelf_book_t *book, const char *slot,
                                 const uint32_t *hashes, unsigned hash_count)
{
    if (!hash_count) return false;
    const char *path = book->file.path;
    const char *relative = storage_relative_path(path);
    char relative_name[32];
    snprintf(relative_name, sizeof(relative_name), "%s-%08lx.%s",
             !strcmp(storage_path_root(path), STORAGE_SD_ROOT) ? "sd" : "flash",
             (unsigned long)hash(relative, strlen(relative)), slot);
    uint32_t want = hash(relative_name, strlen(relative_name));
    for (unsigned i = 0; i < hash_count; ++i)
        if (hashes[i] == want) return true;
    return false;
}
#endif

static bool load_slot(const ui_bookshelf_book_t *book, const char *slot, history_t *record,
                      bool *failed, shelf_snapshot_t *snapshot)
{
    if (!book) return false;
    char path[64];
    cache_path(book, path, sizeof(path), slot);
    storage_lock();
    if (snapshot && scan_cancelled(snapshot))
    {
        if (failed) *failed = true;
        storage_unlock();
        return false;
    }
    bool recovered = storage_file_recover(path);
    int fd = recovered ? open(path, O_RDONLY) : -1;
    if (failed && (!recovered || (fd < 0 && errno != ENOENT && errno != -ENOENT))) *failed = true;
    if (fd < 0) { storage_unlock(); return false; }
    int n = read(fd, record, sizeof(*record));
    if (close(fd) != 0 || n < 0) { if (failed) *failed = true; }
    bool integrity = n == sizeof(*record) && record->magic == HISTORY_MAGIC &&
                     record->checksum == hash(record, offsetof(history_t, checksum));
    bool ok = integrity &&
           record->size == book->file.size && record->modified == book->file.modified &&
           memchr(record->path, 0, sizeof(record->path)) &&
           !strcmp(storage_relative_path(record->path), storage_relative_path(book->file.path)) &&
           record->position.progress <= 100 &&
           document_history_version(record->position.document_version) &&
           record->position.document_kind == book->file.format &&
           (!record->position.source.unit ||
            (book->file.format == BOOK_FORMAT_TXT && record->position.source.unit == 1 &&
             record->position.source.offset <= book->file.size) ||
            ((book->file.format == BOOK_FORMAT_EPUB || book->file.format == BOOK_FORMAT_SPLIT_EPUB) &&
             record->position.source.unit == 2) ||
            ((book->file.format == BOOK_FORMAT_MARKDOWN || book->file.format == BOOK_FORMAT_MOBI) &&
             record->position.source.unit == DOCUMENT_SOURCE_SPOOL && !record->position.source.chapter &&
             record->position.source.offset <= INT32_MAX &&
             record->position.source.skip_utf8 <= DOCUMENT_TEXT_LIMIT));
    storage_unlock();
    return ok;
}

static bool has_reading_position(const ui_bookshelf_book_t *book)
{
    return document_history_version(book->position.document_version) &&
           book->position.document_kind == book->file.format;
}

static void format_last_read(ui_bookshelf_book_t *book)
{
    book->last_read_kind = has_reading_position(book) ? BOOK_LAST_READ_READ : BOOK_LAST_READ_NONE;
    book->last_read[0] = 0;
    time_t stamp = book->position.last_read, now = time(NULL);
    struct tm then, today;
    if (stamp < 1704067200 || !localtime_r(&stamp, &then)) return;
    if (localtime_r(&now, &today) && then.tm_year == today.tm_year && then.tm_yday == today.tm_yday)
        book->last_read_kind = BOOK_LAST_READ_TODAY;
    else
    {
        book->last_read_kind = BOOK_LAST_READ_DATE;
        strftime(book->last_read, sizeof(book->last_read), "%Y-%m-%d", &then);
    }
}

int ui_bookshelf_refresh(void)
{
    if (storage_changing()) return -RT_EIO;
    uint32_t revision = storage_revision(), session = storage_card_session();
    const books_prefs_t *prefs = books_prefs_get();
    unsigned preload_first = metadata.first;
    unsigned preload_count = metadata.count ? metadata.count :
        (prefs->shelf_view == BOOKS_VIEW_GRID ? 9u : 4u);
    if (preload_count > BOOKSHELF_COVER_LIMIT) preload_count = BOOKSHELF_COVER_LIMIT;
    rt_base_t level = rt_hw_interrupt_disable();
    if (scan.stopping) { rt_hw_interrupt_enable(level); return -RT_EIO; }
    if (scan.requested && scan.revision == revision && scan.session == session)
    {
        rt_hw_interrupt_enable(level);
        return RT_EOK;
    }
    shelf_snapshot_t *discard = scan.ready;
    scan.ready = NULL;
    scan.revision = revision;
    scan.session = session;
    scan.preload_first = preload_first;
    scan.preload_count = preload_count;
    scan.preload_sort = prefs->shelf_sort;
    scan.preload_pinned_count = prefs->pinned_count;
    memcpy(scan.preload_pinned_hashes, prefs->pinned_hashes, sizeof(scan.preload_pinned_hashes));
    ++scan.request;
    scan.error = 0;
    scan.requested = scan.pending = true;
    epd_service_wake(scan.service);
    rt_hw_interrupt_enable(level);
    snapshot_free(discard);
    return RT_EOK;
}

void ui_bookshelf_reload_visible_covers(unsigned first, unsigned length)
{
    if (!storage_ready || !count || storage_changing()) return;
    if (length > BOOKSHELF_COVER_LIMIT) length = BOOKSHELF_COVER_LIMIT;
    unsigned indices[BOOKSHELF_COVER_LIMIT];
    unsigned found = 0;
    for (unsigned v = first; v < count && v - first < length; ++v) {
        unsigned idx = ui_bookshelf_visual_index(v);
        if (idx >= count || !metadata_needed(idx) || cover_reload_tried[idx]) continue;
        /* Runtime file mutation invalidates cached thumbnail; let extractor handle it. */
        if (books[idx].cover_evicted && !books[idx].metadata_checked) continue;
        if ((metadata.document || metadata.lookup) && metadata.index == idx) continue;
        indices[found++] = idx;
    }
    if (!found) return;
    cover_reload_batch_t *batch = epd_app_alloc(sizeof(*batch), EPD_APP_PSRAM);
    if (!batch) return;
    memset(batch, 0, sizeof(*batch));
    batch->generation = shelf_generation;
    batch->revision = storage_revision();
    batch->session = storage_card_session();
    batch->count = found;
    for (unsigned k = 0; k < found; ++k) {
        unsigned idx = indices[k];
        batch->items[k].index = idx;
        batch->items[k].file = books[idx].file;
        batch->items[k].version = book_file_version(books[idx].file.path);
        cover_reload_tried[idx] = true;
    }
    rt_base_t level = rt_hw_interrupt_disable();
    if (cover_reload.stopping) {
        rt_hw_interrupt_enable(level);
        cover_reload_free(batch);
        return;
    }
    cover_reload_batch_t *old_pending = cover_reload.pending;
    cover_reload_batch_t *old_ready = cover_reload.ready;
    cover_reload.pending = batch;
    cover_reload.ready = NULL;
    batch->request = ++cover_reload.request;
    epd_service_wake(scan.service);
    rt_hw_interrupt_enable(level);
    cover_reload_free(old_pending);
    cover_reload_free(old_ready);
}

static bool cover_reload_cancelled(const cover_reload_batch_t *batch, epd_service_t *service)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool stopped = cover_reload.stopping || batch->request != cover_reload.request;
    rt_hw_interrupt_enable(level);
    return stopped || (service && epd_service_cancelled(service)) || storage_changing() ||
           batch->revision != storage_revision() || batch->session != storage_card_session();
}

static bool cover_reload_worker_step(epd_service_t *service)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (cover_reload.stopping || !cover_reload.pending) {
        rt_hw_interrupt_enable(level);
        return false;
    }
    cover_reload_batch_t *batch = cover_reload.pending;
    cover_reload.pending = NULL;
    cover_reload.active = true;
    rt_hw_interrupt_enable(level);

    for (unsigned k = 0; k < batch->count; ++k) {
        if (cover_reload_cancelled(batch, service)) {
            level = rt_hw_interrupt_disable();
            cover_reload.active = false;
            rt_hw_interrupt_enable(level);
            cover_reload_free(batch);
            epd_service_ui_request(service, 0);
            return true;
        }
        cover_reload_item_t *item = &batch->items[k];
        if (books_cover_cache_load_sync(&item->file, item->title, sizeof(item->title), &item->cover)) {
            if (file_version_valid_for(&item->file, &item->version)) {
                item->hit = true;
            } else {
                epd_app_free(item->cover.memory);
                memset(&item->cover, 0, sizeof(item->cover));
            }
        }
    }

    cover_reload_batch_t *old_ready = NULL;
    bool keep = !cover_reload_cancelled(batch, service);
    level = rt_hw_interrupt_disable();
    cover_reload.active = false;
    if (keep && !cover_reload.stopping && batch->request == cover_reload.request) {
        old_ready = cover_reload.ready;
        cover_reload.ready = batch;
        batch = NULL;
    }
    rt_hw_interrupt_enable(level);
    cover_reload_free(old_ready);
    cover_reload_free(batch);
    epd_service_ui_request(service, 0);
    return true;
}

static bool process_cover_reload(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    cover_reload_batch_t *batch = cover_reload.ready;
    cover_reload.ready = NULL;
    rt_hw_interrupt_enable(level);
    if (!batch) return false;
    if (batch->generation != shelf_generation || storage_changing() ||
        batch->revision != storage_revision() || batch->session != storage_card_session()) {
        cover_reload_free(batch);
        return false;
    }
    bool changed = false;
    for (unsigned k = 0; k < batch->count; ++k) {
        cover_reload_item_t *item = &batch->items[k];
        if (!item->hit || item->index >= count) continue;
        ui_bookshelf_book_t *book = &books[item->index];
        if (book->cover.memory || !metadata_needed(item->index)) continue;
        if (!metadata_version_valid(book, &item->version)) continue;
        book->metadata_checked = true;
        book->cover_evicted = false;
        metadata_versions[item->index] = item->version;
        if (item->title[0]) {
            copy_utf8_bounded(book->file.name, sizeof(book->file.name), item->title);
            book->title_resolved = true;
        }
        book->cover = item->cover;
        shelf_cover_bytes += book->cover.image.data_size;
        memset(&item->cover, 0, sizeof(item->cover));
        changed = true;
    }
    cover_reload_free(batch);
    return changed;
}

static bool scan_cancelled(void *user)
{
    shelf_snapshot_t *snapshot = user;
    rt_base_t level = rt_hw_interrupt_disable();
    bool stopped = scan.stopping || snapshot->request != scan.request;
    epd_service_t *service = scan.service;
    rt_hw_interrupt_enable(level);
    return stopped || (service && epd_service_cancelled(service)) || storage_changing() ||
           snapshot->revision != storage_revision() || snapshot->session != storage_card_session();
}

bool ui_bookshelf_worker_step(epd_service_t *service)
{
    rt_base_t level = rt_hw_interrupt_disable();
    scan.service = service;
    rt_hw_interrupt_enable(level);
    if (history_write(service, NULL)) return true;
    level = rt_hw_interrupt_disable();
    if (scan.stopping || !scan.pending) {
        rt_hw_interrupt_enable(level);
        return cover_reload_worker_step(service);
    }
    uint32_t revision = scan.revision, session = scan.session, request = scan.request;
    unsigned preload_first = scan.preload_first, preload_count = scan.preload_count;
    uint8_t preload_sort = scan.preload_sort, preload_pinned_count = scan.preload_pinned_count;
    uint64_t preload_pinned_hashes[BOOKS_PIN_MAX];
    memcpy(preload_pinned_hashes, scan.preload_pinned_hashes, sizeof(preload_pinned_hashes));
    scan.pending = false;
    rt_hw_interrupt_enable(level);

    shelf_snapshot_t *snapshot = epd_app_alloc(sizeof(*snapshot), EPD_APP_PSRAM);
    bookshelf_item_t *files = epd_app_alloc(sizeof(*files) * BOOKSHELF_MAX_ITEMS, EPD_APP_PSRAM);
    int result = -RT_ENOMEM;
    if (!snapshot || !files) goto done;
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->revision = revision;
    snapshot->session = session;
    snapshot->request = request;
    rt_tick_t t_scan_begin = rt_tick_get();
    for (unsigned attempt = 0; attempt < 3u; ++attempt) {
        result = bookshelf_scan(files, scan_cancelled, snapshot);
        if (result != -RT_EBUSY || scan_cancelled(snapshot)) break;
    }
    if (result == -RT_EBUSY) result = -RT_EIO;
    if (result < 0) goto done;
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
    rt_tick_t t_scan_done = rt_tick_get();
#endif
    snapshot->count = (unsigned)result;
#ifdef BUILD_DLMODULE
    uint32_t hist_hashes[64];
    unsigned hist_count = 0;
    bool hist_indexed = false;
    {
        char hdir[64];
        storage_app_path(hdir, sizeof(hdir), "books", STORAGE_APP_DATA, "");
        size_t hlen = strlen(hdir);
        while (hlen > 1 && hdir[hlen - 1] == '/') hdir[--hlen] = 0;
        storage_lock();
        errno = 0;
        DIR *d = !scan_cancelled(snapshot) ? opendir(hdir) : NULL;
        if (d) {
            hist_indexed = true;
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (de->d_name[0] == '.') continue;
                size_t nlen = strlen(de->d_name);
                if (nlen > 4 && !strcmp(de->d_name + nlen - 4, ".old"))
                    nlen -= 4;
                if (hist_count < 64u)
                    hist_hashes[hist_count++] = hash(de->d_name, nlen);
                else { hist_indexed = false; break; }
            }
            closedir(d);
        } else if (errno == ENOENT || errno == -ENOENT) {
            hist_indexed = true;
        }
        storage_unlock();
    }
#endif
    for (unsigned i = 0; i < snapshot->count; ++i)
    {
        if (scan_cancelled(snapshot)) { result = -RT_EIO; goto done; }
        ui_bookshelf_book_t *book = &snapshot->books[i];
        book->file = files[i];
        history_t a, b;
        bool failed = false;
#ifdef BUILD_DLMODULE
        bool a_ok = (!hist_indexed || history_slot_present(book, "a", hist_hashes, hist_count)) &&
                    load_slot(book, "a", &a, &failed, snapshot);
        if (scan_cancelled(snapshot)) { result = -RT_EIO; goto done; }
        bool b_ok = (!hist_indexed || history_slot_present(book, "b", hist_hashes, hist_count)) &&
                    load_slot(book, "b", &b, &failed, snapshot);
#else
        bool a_ok = load_slot(book, "a", &a, &failed, snapshot);
        if (scan_cancelled(snapshot)) { result = -RT_EIO; goto done; }
        bool b_ok = load_slot(book, "b", &b, &failed, snapshot);
#endif
        if (failed) { result = -RT_EIO; goto done; }
        history_t *latest = a_ok ? &a : NULL;
        if (b_ok && (!latest || (int32_t)(b.sequence - latest->sequence) > 0)) latest = &b;
        snapshot->slots[i] = latest == &b ? 1 : 0;
        if (latest) { book->order = latest->sequence; book->position = latest->position; }
        format_last_read(book);
    }
    /* Preload disk-cached covers & resolved titles for the visible shelf page
     * directly on the worker so Frame 1 renders real covers immediately. */
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
    rt_tick_t t_hist_done = rt_tick_get();
    unsigned preloaded_covers = 0;
#endif
    if (snapshot->count && preload_count) {
        unsigned psize = preload_count > BOOKSHELF_COVER_LIMIT ? BOOKSHELF_COVER_LIMIT : preload_count;
        rt_tick_t budget_ticks = rt_tick_from_millisecond(90);
        /* On multi-page shelves, resolve cached titles first (header-only) so
         * sorting matches process_scan()'s post-title sort order exactly. */
        if (snapshot->count > psize) {
            rt_tick_t title_budget = rt_tick_from_millisecond(30);
            for (unsigned i = 0; i < snapshot->count; ++i) {
                if (scan_cancelled(snapshot)) { result = -RT_EIO; goto done; }
                if ((rt_tick_t)(rt_tick_get() - t_scan_begin) >= title_budget) break;
                ui_bookshelf_book_t *book = &snapshot->books[i];
                if (!book_is_epub(book)) continue;
                char cached_title[BOOKSHELF_NAME_MAX] = {0};
                if (books_cover_cache_load_sync(&book->file, cached_title, sizeof(cached_title), NULL) &&
                    cached_title[0]) {
                    copy_utf8_bounded(book->file.name, sizeof(book->file.name), cached_title);
                    book->title_resolved = true;
                }
            }
        }
        uint16_t order_map[BOOKSHELF_MAX_ITEMS];
        for (unsigned i = 0; i < snapshot->count; ++i) order_map[i] = (uint16_t)i;
        for (unsigned i = 1; i < snapshot->count; ++i) {
            uint16_t key = order_map[i];
            int j = (int)i - 1;
            while (j >= 0 && book_comes_before_array(snapshot->books, key, order_map[j],
                                                     preload_sort, preload_pinned_count,
                                                     preload_pinned_hashes)) {
                order_map[j + 1] = order_map[j];
                --j;
            }
            order_map[j + 1] = key;
        }
        unsigned first = preload_first;
        if (first >= snapshot->count)
            first = ((snapshot->count - 1u) / psize) * psize;
        else
            first = (first / psize) * psize;
        for (unsigned v = first; v < snapshot->count && v - first < psize; ++v) {
            if (scan_cancelled(snapshot)) { result = -RT_EIO; goto done; }
            if ((rt_tick_t)(rt_tick_get() - t_scan_begin) >= budget_ticks) break;
            unsigned idx = order_map[v];
            ui_bookshelf_book_t *book = &snapshot->books[idx];
            if (!book_is_epub(book)) continue;
            snapshot->preload_attempted[idx] = true;
            book_file_version_t ver = book_file_version(book->file.path);
            char cached_title[BOOKSHELF_NAME_MAX] = {0};
            document_bitmap_t cover;
            memset(&cover, 0, sizeof(cover));
            if (books_cover_cache_load_sync(&book->file, cached_title, sizeof(cached_title), &cover)) {
                if (metadata_version_valid(book, &ver)) {
                    book->metadata_checked = true;
                    book->cover_evicted = false;
                    snapshot->versions[idx] = ver;
                    if (cached_title[0]) {
                        copy_utf8_bounded(book->file.name, sizeof(book->file.name), cached_title);
                        book->title_resolved = true;
                    }
                    book->cover = cover;
                    memset(&cover, 0, sizeof(cover));
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
                    ++preloaded_covers;
#endif
                }
                epd_app_free(cover.memory);
            }
        }
    }
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
    rt_kprintf("[shelf_scan] count=%u scan_ms=%u hist_ms=%u cover_ms=%u preloaded=%u\n",
               snapshot->count,
               (unsigned)((t_scan_done - t_scan_begin) * 1000u / RT_TICK_PER_SECOND),
               (unsigned)((t_hist_done - t_scan_done) * 1000u / RT_TICK_PER_SECOND),
               (unsigned)((rt_tick_get() - t_hist_done) * 1000u / RT_TICK_PER_SECOND),
               preloaded_covers);
#endif
    if (scan_cancelled(snapshot)) { result = -RT_EIO; goto done; }
    level = rt_hw_interrupt_disable();
    if (!scan.stopping && request == scan.request)
    {
        scan.ready = snapshot;
        snapshot = NULL;
    }
    rt_hw_interrupt_enable(level);
done:
    epd_app_free(files);
    snapshot_free(snapshot);
    if (result < 0)
    {
        bool service_stopped = epd_service_cancelled(service);
        bool changing = storage_changing();
        uint32_t cur_revision = storage_revision(), cur_session = storage_card_session();
        bool storage_moved = cur_revision != revision || cur_session != session;
        bool cancelled = service_stopped || changing || storage_moved;
        level = rt_hw_interrupt_disable();
        bool retry_storage = false;
        if (request == scan.request)
        {
            if (storage_moved && !service_stopped && !changing && !scan.stopping)
            {
                scan.revision = cur_revision;
                scan.session = cur_session;
                scan.pending = true;
                scan.requested = true;
                retry_storage = true;
            }
            else
            {
                scan.requested = false;
                if (!cancelled && !scan.stopping) scan.error = result;
            }
        }
        rt_hw_interrupt_enable(level);
        if (retry_storage) epd_service_wake(service);
        if (!cancelled && !scan.stopping)
            rt_kprintf("books: shelf scan failed (%d)\n", result);
    }
    epd_service_ui_request(service, 0);
    return true;
}

int ui_bookshelf_take_error(void)
{
    uint32_t revision = storage_revision(), session = storage_card_session();
    bool changing = storage_changing();
    rt_base_t level = rt_hw_interrupt_disable();
    int error = !scan.stopping && !changing && scan.revision == revision && scan.session == session ? scan.error : 0;
    scan.error = 0;
    rt_hw_interrupt_enable(level);
    return error;
}

static bool process_scan(void)
{
    static book_file_version_t versions[BOOKSHELF_MAX_ITEMS];
    memset(versions, 0, sizeof(versions));
    rt_base_t level = rt_hw_interrupt_disable();
    /* Keep history indices stable until every accepted record is committed. */
    if (scan.stopping || !scan.ready || writer.count || writer.active)
    { rt_hw_interrupt_enable(level); return false; }
    shelf_snapshot_t *snapshot = scan.ready;
    scan.ready = NULL;
    scan.requested = false;
    rt_hw_interrupt_enable(level);
    if (scan_cancelled(snapshot)) { snapshot_free(snapshot); return false; }
    unsigned first = metadata.first, visible_count = metadata.count;
    ui_bookshelf_metadata_cancel_reads();
    metadata.first = first; metadata.count = visible_count;
    for (unsigned i = 0; i < snapshot->count; ++i)
    {
        ui_bookshelf_book_t *book = &snapshot->books[i];
        bool reused_prev_meta = false;
        for (unsigned j = 0; j <= count; ++j)
        {
            ui_bookshelf_book_t *previous = j < count ? &books[j] :
                                                 external_valid ? &external_book : NULL;
            if (previous && !strcmp(previous->file.path, book->file.path) &&
                previous->file.size == book->file.size && previous->file.modified == book->file.modified)
            {
                if (has_reading_position(previous)) {
                    book->position = previous->position;
                    book->order = previous->order;
                    snapshot->slots[i] = saved_slots[j < count ? j : BOOKSHELF_MAX_ITEMS];
                }
                if (j < count && previous->metadata_checked &&
                    metadata_version_valid(book, &metadata_versions[j])) {
                    if (book->cover.memory && previous->cover.memory) {
                        epd_app_free(book->cover.memory);
                        memset(&book->cover, 0, sizeof(book->cover));
                    }
                    if (!book->title_resolved && previous->title_resolved && previous->file.name[0]) {
                        copy_utf8_bounded(book->file.name, sizeof(book->file.name), previous->file.name);
                        book->title_resolved = true;
                    } else if (!book->metadata_checked) {
                        copy_utf8_bounded(book->file.name, sizeof(book->file.name), previous->file.name);
                        book->title_resolved = previous->title_resolved;
                    }
                    book->metadata_checked = true;
                    book->cover_evicted = book->cover.memory ? false : previous->cover_evicted;
                    versions[i] = metadata_versions[j];
                    reused_prev_meta = true;
                } else if (j == count && previous->title_resolved && previous->file.name[0]) {
                    if (!book->title_resolved) {
                        copy_utf8_bounded(book->file.name, sizeof(book->file.name), previous->file.name);
                        book->title_resolved = true;
                    }
                }
                break;
            }
        }
        if (!reused_prev_meta && book->metadata_checked) {
            if (metadata_version_valid(book, &snapshot->versions[i])) {
                versions[i] = snapshot->versions[i];
            } else {
                epd_app_free(book->cover.memory);
                memset(&book->cover, 0, sizeof(book->cover));
                book->metadata_checked = false;
                book->cover_evicted = false;
                book->title_resolved = false;
            }
        }
        format_last_read(book);
    }
    if (scan_cancelled(snapshot)) { snapshot_free(snapshot); return false; }
    for (unsigned i = 0; i < snapshot->count; ++i) {
        if (snapshot->books[i].cover.memory) {
            shelf_cover_bytes += snapshot->books[i].cover.image.data_size;
            continue;
        }
        for (unsigned j = 0; j < count; ++j)
            if (snapshot->books[i].metadata_checked && !strcmp(snapshot->books[i].file.path, books[j].file.path)) {
                if (books[j].cover.memory) lv_image_cache_drop(&books[j].cover.image);
                snapshot->books[i].cover = books[j].cover;
                memset(&books[j].cover, 0, sizeof(books[j].cover));
                break;
            }
    }
    covers_release(books, count);
    epd_app_free(visible_snapshot);
    visible_snapshot = snapshot;
    books = snapshot->books;
    count = snapshot->count;
    memcpy(metadata_versions, versions, sizeof(versions));
    memcpy(cover_reload_tried, snapshot->preload_attempted, sizeof(cover_reload_tried));
    memcpy(saved_slots, snapshot->slots, sizeof(snapshot->slots));
    storage_ready = true;
    ui_bookshelf_sort_rebuild(books_prefs_get()->shelf_sort);
    const ui_bookshelf_book_t *recent = NULL;
    unsigned recent_idx = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        if (books[i].order && (!order || (int32_t)(books[i].order - order) > 0)) order = books[i].order;
        if (has_reading_position(&books[i]) && (!recent || (int32_t)(books[i].order - recent->order) > 0))
        {
            recent = &books[i];
            recent_idx = i;
        }
    }
    if (recent)
    {
        epd_app_set_recent_reading(recent->file.name, recent->position.progress);
        ui_bookshelf_publish_book(recent_idx, false);
    }
    ++shelf_generation;
    return true;
}

static int shelf_resource_shrink(void *context, uint32_t backend, size_t requested, size_t *released)
{
    (void)context; (void)backend; *released = 0;
    if (!epd_app_refresh_done()) { shelf_resource_publish(); return EPD_RESOURCE_BUSY; }
    for (unsigned i = 0; i < count && *released < requested; ++i) {
        if (!books[i].cover.memory) continue;
        *released += books[i].cover.image.data_size;
        covers_release(&books[i], 1);
        books[i].cover_evicted = true;
        cover_reload_tried[i] = false;
        shelf_resource_changed = true;
    }
    shelf_resource_publish();
    if (*released) epd_service_ui_request(scan.service, 0);
    return EPD_RESOURCE_OK;
}

bool ui_bookshelf_process(void)
{
    shelf_resource_publish();
    if (!epd_app_refresh_done()) return false;
    bool changed = shelf_resource_changed; shelf_resource_changed = false;
    changed |= process_scan();
    changed |= process_cover_reload();
    changed |= covers_prune();
    if (!storage_changing()) changed |= metadata_process();
    shelf_resource_publish();
    return changed;
}

void ui_bookshelf_worker_shutdown(void)
{
    rt_base_t guard = rt_hw_interrupt_disable();
    bool final = !writer.stopping;
    writer.stopping = true;
    cover_reload.stopping = true;
    rt_hw_interrupt_enable(guard);
    if (final) {
        /* Cancellation drains unattempted work, never retries a terminal error. */
        for (unsigned i = 0; i < HISTORY_PENDING_MAX; ++i)
            if (writer.pending[i].used && !writer.pending[i].blocked)
                history_write(scan.service, &writer.pending[i]);
    }
    ui_bookshelf_metadata_cancel();
    books_cover_cache_shutdown();
    rt_base_t level = rt_hw_interrupt_disable();
    scan.stopping = true;
    scan.pending = false;
    scan.service = NULL;
    shelf_snapshot_t *discard = scan.ready;
    scan.ready = NULL;
    rt_hw_interrupt_enable(level);
    snapshot_free(discard);
}

unsigned ui_bookshelf_count(void) { return count; }
uint32_t ui_bookshelf_generation(void) { return shelf_generation; }
bool ui_bookshelf_storage_ready(void) { return storage_ready; }
const ui_bookshelf_book_t *ui_bookshelf_book(unsigned index)
{
    if (index == BOOKSHELF_MAX_ITEMS) return external_valid ? &external_book : NULL;
    return index < count ? &books[index] : NULL;
}

bool ui_bookshelf_include_path(const char *path, unsigned *index)
{
    if (!path || !index || strlen(path) >= sizeof(external_book.file.path)) return false;
    bookshelf_item_t file = {0};
    storage_lock();
    book_file_version_t version = book_file_version(path);
    struct stat st = {0};
    bool ok = !storage_changing() && storage_path_available(path) &&
              stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
              (uint64_t)st.st_size <= UINT32_MAX;
    if (ok)
    {
        file.format = document_format(path, false);
        file.size = (uint32_t)st.st_size;
        file.modified = (uint32_t)st.st_mtime;
        ok = file.format != (uint32_t)DOCUMENT_UNKNOWN;
    }
    storage_unlock();
    if (ok && !strcmp(storage_path_root(path), STORAGE_FLASH_ROOT))
        ok = document_cache_file_signature(path, &file.modified);
    ok = ok && book_file_version_valid(path, &version);
    if (!ok) return false;
    for (unsigned i = 0; i < count; ++i)
        if (!strcmp(books[i].file.path, path) && books[i].file.size == file.size &&
            books[i].file.modified == file.modified)
        { *index = i; return true; }
    if (external_valid && !strcmp(external_book.file.path, path) &&
        external_book.file.size == file.size && external_book.file.modified == file.modified)
    { *index = BOOKSHELF_MAX_ITEMS; return true; }
    /* Reserve shelf capacity even when external files are opened rapidly.
     * Refuse a third unsaved external identity without replacing the old slot. */
    rt_base_t level = rt_hw_interrupt_disable();
    unsigned external_pending = 0;
    for (unsigned i = 0; i < HISTORY_PENDING_MAX; ++i) {
        history_pending_t *p = &writer.pending[i];
        if (p->used && p->index == BOOKSHELF_MAX_ITEMS) ++external_pending;
    }
    bool room = !writer.stopping && (history_find(path) || external_pending < 2);
    rt_hw_interrupt_enable(level);
    if (!room) { rt_kprintf("books: history queue full; external open deferred\n"); return false; }
    memcpy(file.path, path, strlen(path) + 1);
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    const char *dot = strrchr(name, '.');
    size_t length = dot ? (size_t)(dot - name) : strlen(name);
    if (length >= sizeof(file.name))
    {
        length = sizeof(file.name) - 1;
        while (length && ((unsigned char)name[length] & 0xc0) == 0x80) --length;
    }
    memcpy(file.name, name, length);
    level = rt_hw_interrupt_disable();
    ++writer.generations[BOOKSHELF_MAX_ITEMS];
    rt_hw_interrupt_enable(level);
    memset(&external_book, 0, sizeof(external_book));
    external_book.file = file;
#ifdef BUILD_DLMODULE
    if (book_is_epub(&external_book)) {
        char cached_title[BOOKSHELF_NAME_MAX] = {0};
        if (books_cover_cache_load_sync(&external_book.file, cached_title, sizeof(cached_title), NULL) &&
            cached_title[0]) {
            copy_utf8_bounded(external_book.file.name, sizeof(external_book.file.name), cached_title);
            external_book.title_resolved = true;
        }
    }
#endif
    external_valid = true;
    *index = BOOKSHELF_MAX_ITEMS;
    level = rt_hw_interrupt_disable();
    history_pending_t *pending = history_find(path);
    if (pending) {
        pending->index = *index;
        pending->generation = writer.generations[*index];
        saved_slots[*index] = pending->slot;
        if (pending->record.size == file.size && pending->record.modified == file.modified &&
            pending->record.position.document_kind == file.format) {
            external_book.position = pending->record.position;
            external_book.order = pending->record.sequence;
        }
    }
    rt_hw_interrupt_enable(level);
    if (!pending) {
        history_t a, b;
        bool a_ok = load_slot(&external_book, "a", &a, NULL, NULL);
        bool b_ok = load_slot(&external_book, "b", &b, NULL, NULL);
        history_t *latest = a_ok ? &a : NULL;
        if (b_ok && (!latest || (int32_t)(b.sequence - latest->sequence) > 0)) latest = &b;
        saved_slots[*index] = latest == &b ? 1 : 0;
        if (latest) {
            external_book.position = latest->position;
            external_book.order = latest->sequence;
            if (!order || (int32_t)(latest->sequence - order) > 0) order = latest->sequence;
        }
    }
    format_last_read(&external_book);
    return true;
}

bool ui_bookshelf_save(unsigned index, const ui_reading_position_t *position)
{
    ui_bookshelf_book_t *book = index == BOOKSHELF_MAX_ITEMS && external_valid ? &external_book :
                              index < count ? &books[index] : NULL;
    if (!book) return false;
    history_t record = {0};
    record.magic = HISTORY_MAGIC;
    record.sequence = ++order;
    record.size = book->file.size;
    record.modified = book->file.modified;
    memcpy(record.path, book->file.path, sizeof(record.path));
    record.position = *position;
    record.checksum = hash(&record, offsetof(history_t, checksum));
    char path[64];
    ui_bookshelf_cache_path(index, path, sizeof(path), "a");
    if (!path[0]) return false;
    rt_base_t level = rt_hw_interrupt_disable();
    history_pending_t *pending = history_find(record.path);
    if (!pending)
        for (unsigned i = 0; i < HISTORY_PENDING_MAX; ++i)
            if (!writer.pending[i].used) { pending = &writer.pending[i]; break; }
    if (!pending || writer.stopping) { rt_hw_interrupt_enable(level); return false; }
    uint32_t now = (uint32_t)rt_tick_get();
    uint32_t next_deadline = now + rt_tick_from_millisecond(HISTORY_COALESCE_MS);
    if (!pending->used) {
        memset(pending, 0, sizeof(*pending));
        pending->used = true;
        pending->ticket = ++writer.ticket;
        pending->slot = saved_slots[index];
        pending->session = storage_card_session();
        pending->deadline = next_deadline;
        pending->max_deadline = now + rt_tick_from_millisecond(HISTORY_MAX_DEFER_MS);
        ++writer.count;
    } else if (pending->blocked) {
        if (memcmp(&pending->record.position.source, &position->source, sizeof(position->source))) {
            /* A newly committed reading position can retry a previously failed
             * write. Keep the bounded policy for repeated attempts at one anchor. */
            pending->blocked = pending->retried = false;
            pending->deadline = next_deadline;
            pending->max_deadline = now + rt_tick_from_millisecond(HISTORY_MAX_DEFER_MS);
        }
    } else {
        /* Debounce rapid page turns so SD/Flash history writes wait until
         * turning pauses (bounded by HISTORY_MAX_DEFER_MS) instead of
         * holding storage_lock() every 2s mid-burst. */
        if ((int32_t)(next_deadline - pending->max_deadline) > 0)
            next_deadline = pending->max_deadline;
        pending->deadline = next_deadline;
    }
    pending->record = record;
    memcpy(pending->path, path, sizeof(path));
    pending->index = index;
    pending->generation = writer.generations[index];
    epd_service_wake(scan.service);
    rt_hw_interrupt_enable(level);
    book->position = *position;
    book->order = record.sequence;
    format_last_read(book);
#ifdef BUILD_DLMODULE
    ui_bookshelf_sort_rebuild(active_sort_mode);
    /* Defer Home-widget and sleep-cover LittleFS publication until reader pause/exit
     * so page turns never block the UI thread or hold the FLASH2 XIP lock. */
    widget_publish_pending = true;
    widget_publish_index = index;
#endif
    return true;
}

void ui_bookshelf_update_title(unsigned index, const char *title)
{
    if (!title || !title[0]) return;
    ui_bookshelf_book_t *book = index == BOOKSHELF_MAX_ITEMS && external_valid ? &external_book :
                                index < count ? &books[index] : NULL;
    if (!book) return;
    copy_utf8_bounded(book->file.name, sizeof(book->file.name), title);
    book->title_resolved = true;
}

static bool publish_book_impl(unsigned index, bool publish_cover, bool force)
{
    const ui_bookshelf_book_t *book = ui_bookshelf_book(index);
    if (!book || !book->file.name[0]) return false;
#ifdef BUILD_DLMODULE
    if (!force && epd_audio_is_active())
    {
        /* Defer /flash widget canvas and sleep-cover writes while audio plays
         * so SPI NOR XIP erases never stall audio DMA. */
        widget_publish_pending = true;
        widget_publish_index = index;
        return false;
    }
#else
    (void)force;
#endif

    bool epub = book_is_epub(book);
    epd_widget_snapshot_t prev;
    memset(&prev, 0, sizeof(prev));
    bool has_prev = false;
#ifdef BUILD_DLMODULE
    has_prev = epd_widget_read("books", "now_reading", &prev);
#endif
    bool same_book = has_prev && !strcmp(prev.action_arg, book->file.path);

    char cached_title[BOOKSHELF_NAME_MAX] = {0};
    document_bitmap_t cached_cover;
    memset(&cached_cover, 0, sizeof(cached_cover));
#ifdef BUILD_DLMODULE
    if (epub && (!book->cover.image.data || !book->title_resolved))
        books_cover_cache_load_sync(&book->file, cached_title, sizeof(cached_title),
                                    book->cover.image.data ? NULL : &cached_cover);
#endif

    const char *display_title = book->file.name;
    if (book->title_resolved)
        display_title = book->file.name;
    else if (cached_title[0])
        display_title = cached_title;
    else if (epub && same_book && prev.title[0])
        display_title = prev.title;

    const lv_image_dsc_t *cover_img = NULL;
    if (book->cover.image.data && book->cover.image.header.cf == LV_COLOR_FORMAT_L8 &&
        book->cover.image.header.w > 0 && book->cover.image.header.h > 0)
        cover_img = &book->cover.image;
    else if (cached_cover.image.data && cached_cover.image.header.cf == LV_COLOR_FORMAT_L8 &&
             cached_cover.image.header.w > 0 && cached_cover.image.header.h > 0)
        cover_img = &cached_cover.image;

    epd_widget_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.tpl = EPD_WIDGET_TPL_PROGRESS;
    snap.progress = (uint8_t)(book->position.progress > 100u ? 100u : book->position.progress);
    copy_utf8_bounded(snap.badge, sizeof(snap.badge), epd_get_str(books_eyebrow_reading));
    copy_utf8_bounded(snap.title, sizeof(snap.title), display_title);
    if (book->position.current_page && book->position.total_pages)
        snprintf(snap.secondary, sizeof(snap.secondary), "%s · %u / %u",
                 document_format_name(book->file.format),
                 (unsigned)book->position.current_page, (unsigned)book->position.total_pages);
    else
        snprintf(snap.secondary, sizeof(snap.secondary), "%s · %lu KB",
                 document_format_name(book->file.format),
                 (unsigned long)((book->file.size + 1023u) / 1024u));
    snprintf(snap.action_arg, sizeof(snap.action_arg), "%.*s",
             (int)(sizeof(snap.action_arg) - 1u), book->file.path);

    bool has_thumb = false;
#ifdef BUILD_DLMODULE
    bool thumb_unchanged = same_book && (prev.flags & EPD_WIDGET_FLAG_HAS_THUMB) &&
        widget_published_cover_is_image && !strcmp(widget_published_cover_path, book->file.path);
#else
    bool thumb_unchanged = false;
#endif
    if (cover_img && thumb_unchanged)
    {
        has_thumb = true;
    }
    else if (cover_img)
    {
        uint16_t sw = cover_img->header.w;
        uint16_t sh = cover_img->header.h;
        uint16_t stride = cover_img->header.stride ? cover_img->header.stride : sw;
        uint16_t dw = sw, dh = sh;
        while ((uint32_t)dw * (uint32_t)dh > EPD_WIDGET_CANVAS_MAX && dw > 16u && dh > 16u)
        {
            dw = (uint16_t)((dw + 1u) / 2u);
            dh = (uint16_t)((dh + 1u) / 2u);
        }
        uint8_t *thumb = epd_app_alloc((size_t)dw * (size_t)dh, EPD_APP_PSRAM);
        if (thumb)
        {
            for (uint16_t y = 0; y < dh; ++y)
            {
                uint16_t sy = (uint16_t)((uint32_t)y * sh / dh);
                const uint8_t *srow = cover_img->data + (size_t)sy * stride;
                uint8_t *drow = thumb + (size_t)y * dw;
                for (uint16_t x = 0; x < dw; ++x)
                    drow[x] = srow[(uint32_t)x * sw / dw];
            }
            has_thumb = epd_widget_publish_canvas("books", "now_reading", thumb, dw, dh);
            epd_app_free(thumb);
#ifdef BUILD_DLMODULE
            if (has_thumb)
            {
                snprintf(widget_published_cover_path, sizeof(widget_published_cover_path), "%s", book->file.path);
                widget_published_cover_is_image = true;
            }
#endif
        }
    }
    else if (same_book && (prev.flags & EPD_WIDGET_FLAG_HAS_THUMB))
    {
        /* Keep the previously published thumbnail for the same book when its
         * in-memory shelf cover was evicted or not yet loaded. */
        has_thumb = true;
    }
#ifdef BUILD_DLMODULE
    else
    {
        widget_published_cover_path[0] = '\0';
        widget_published_cover_is_image = false;
    }
#endif
    if (has_thumb) snap.flags |= EPD_WIDGET_FLAG_HAS_THUMB;
    if (!(same_book && prev.tpl == snap.tpl && prev.progress == snap.progress &&
          prev.flags == snap.flags && !strcmp(prev.title, snap.title) &&
          !strcmp(prev.secondary, snap.secondary) && !strcmp(prev.badge, snap.badge)))
        (void)epd_widget_publish("books", "now_reading", &snap);

    if (publish_cover)
    {
        if (cover_img)
        {
            uint16_t cw = cover_img->header.w;
            uint16_t ch = cover_img->header.h;
            uint16_t cstride = cover_img->header.stride ? cover_img->header.stride : cw;
            if (cstride == cw)
                epd_app_publish_cover_l8("books", cover_img->data, cw, ch);
            else
            {
                uint8_t *packed = epd_app_alloc((size_t)cw * (size_t)ch, EPD_APP_PSRAM);
                if (packed)
                {
                    for (uint16_t y = 0; y < ch; ++y)
                        memcpy(packed + (size_t)y * cw, cover_img->data + (size_t)y * cstride, cw);
                    epd_app_publish_cover_l8("books", packed, cw, ch);
                    epd_app_free(packed);
                }
            }
        }
        else if (!(epub && same_book && has_thumb))
        {
            /* Plain TXT or coverless book: synthesize Bloom Editorial Typography Sleep Cover Poster */
            char body_line[96];
            char footer_line[96];
            snprintf(body_line, sizeof(body_line), "%s · %lu KB",
                     document_format_name(book->file.format),
                     (unsigned long)((book->file.size + 1023u) / 1024u));
            if (book->position.current_page && book->position.total_pages)
                snprintf(footer_line, sizeof(footer_line), "%u%% · %u / %u",
                         (unsigned)snap.progress, (unsigned)book->position.current_page,
                         (unsigned)book->position.total_pages);
            else if (snap.progress > 0)
                snprintf(footer_line, sizeof(footer_line), "%u%%", (unsigned)snap.progress);
            else
                snprintf(footer_line, sizeof(footer_line), "%s", epd_get_str(books_unread));
            epd_app_publish_cover_poster("books", epd_get_str(books_eyebrow_reading),
                                         display_title, body_line, footer_line);
        }
    }
    if (cached_cover.memory) epd_app_free(cached_cover.memory);
    return true;
}

bool ui_bookshelf_publish_book(unsigned index, bool publish_cover)
{
    return publish_book_impl(index, publish_cover, false);
}

bool ui_bookshelf_publish_book_forced(unsigned index, bool publish_cover)
{
    return publish_book_impl(index, publish_cover, true);
}

bool ui_bookshelf_reset_progress(unsigned index)
{
    ui_bookshelf_book_t *book = index < count ? &books[index] : NULL;
    if (!book) return false;
    char pa[64], pb[64];
    cache_path(book, pa, sizeof(pa), "a");
    cache_path(book, pb, sizeof(pb), "b");
    rt_base_t level = rt_hw_interrupt_disable();
    history_pending_t *p = history_find(book->file.path);
    if (p) { memset(p, 0, sizeof(*p)); if (writer.count) --writer.count; }
    rt_hw_interrupt_enable(level);
    storage_lock();
    if (!storage_changing() && storage_app_available("books"))
    {
        if (pa[0]) unlink(pa);
        if (pb[0]) unlink(pb);
    }
    storage_unlock();
    memset(&book->position, 0, sizeof(book->position));
    book->order = 0;
    book->last_read_kind = BOOK_LAST_READ_NONE;
    book->last_read[0] = '\0';
    ui_bookshelf_sort_rebuild(active_sort_mode);
    return true;
}

bool ui_bookshelf_delete_book(unsigned index)
{
    ui_bookshelf_book_t *book = index < count ? &books[index] : NULL;
    if (!book || !book->file.path[0]) return false;
    ui_bookshelf_reset_progress(index);
    char target[BOOKSHELF_PATH_MAX];
    snprintf(target, sizeof(target), "%s", book->file.path);
    storage_lock();
    bool ok = !storage_changing() && storage_path_available(target) && unlink(target) == 0;
    storage_unlock();
    if (ok) ui_bookshelf_refresh();
    return ok;
}

void ui_bookshelf_save_soon(void)
{
#ifdef BUILD_DLMODULE
    if (epd_audio_is_active()) return;
#endif
    rt_base_t level = rt_hw_interrupt_disable();
    uint32_t now = (uint32_t)rt_tick_get();
    for (unsigned i = 0; i < HISTORY_PENDING_MAX; ++i)
        if (writer.pending[i].used && !writer.pending[i].blocked) writer.pending[i].deadline = now;
    epd_service_wake(scan.service);
    rt_hw_interrupt_enable(level);
#ifdef BUILD_DLMODULE
    if (widget_publish_pending)
    {
        unsigned idx = widget_publish_index;
        widget_publish_pending = false;
        ui_bookshelf_publish_book(idx, false);
    }
#endif
}

void ui_bookshelf_close(void)
{
    ui_bookshelf_metadata_cancel();
#ifdef BUILD_DLMODULE
    widget_publish_pending = false;
    widget_published_cover_path[0] = '\0';
    widget_published_cover_is_image = false;
#endif
    /* The application service has joined its worker before UI teardown. */
    if (writer.count) rt_kprintf("books: history not persisted on close: %u records\n", writer.count);
    memset(&writer, 0, sizeof(writer));
    covers_release(books, count);
    epd_app_free(visible_snapshot);
    visible_snapshot = NULL;
    books = NULL;
    memset(&external_book, 0, sizeof(external_book));
    external_valid = false;
    count = order = 0;
    shelf_resource_publish(); epd_resource_cache_close(&shelf_resource);
    storage_ready = false;
    snapshot_free(scan.ready);
    memset(&scan, 0, sizeof(scan));
    memset(&cover_reload, 0, sizeof(cover_reload));
    memset(&metadata, 0, sizeof(metadata));
    memset(metadata_versions, 0, sizeof(metadata_versions));
    memset(cover_reload_tried, 0, sizeof(cover_reload_tried));
    ++shelf_generation;
}
