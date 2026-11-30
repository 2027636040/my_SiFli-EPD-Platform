/* SPDX-License-Identifier: Apache-2.0 */
#include "books_prefs.h"
#include "storage.h"
#include "storage_file.h"
#include <fcntl.h>
#include <unistd.h>
#include <string.h>

#define BOOKS_PREFS_MAGIC   0x42505246u /* "BPRF" */
#define BOOKS_PREFS_VERSION 2u

static books_prefs_t g_prefs;
static bool g_prefs_loaded;

static uint64_t books_path_hash(const char *path)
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

static void books_prefs_defaults(books_prefs_t *p)
{
    memset(p, 0, sizeof(*p));
    p->magic = BOOKS_PREFS_MAGIC;
    p->version = BOOKS_PREFS_VERSION;
    p->shelf_view = BOOKS_VIEW_GRID;
    p->shelf_sort = BOOKS_SORT_RECENT;
    p->tap_zone = BOOKS_TAP_RIGHT;
    p->key_swap = 0;
    p->chrome_mode = BOOKS_CHROME_FULL;
}

static bool books_prefs_path(char *out, size_t cap)
{
    return storage_app_path(out, cap, "books", STORAGE_APP_DATA, "prefs.bin") && out[0] != '\0';
}

static void books_prefs_load(void)
{
    if (g_prefs_loaded) return;
    books_prefs_defaults(&g_prefs);
    g_prefs_loaded = true;
    char path[128] = {0};
    if (!books_prefs_path(path, sizeof(path))) return;
    storage_lock();
    bool ok = !storage_changing() && storage_app_available("books") && storage_file_recover(path);
    int fd = ok ? open(path, O_RDONLY) : -1;
    books_prefs_t tmp;
    if (fd >= 0)
    {
        if (read(fd, &tmp, sizeof(tmp)) == (int)sizeof(tmp) &&
            tmp.magic == BOOKS_PREFS_MAGIC && tmp.version == BOOKS_PREFS_VERSION)
        {
            if (tmp.shelf_view <= BOOKS_VIEW_LIST) g_prefs.shelf_view = tmp.shelf_view;
            if (tmp.shelf_sort < BOOKS_SORT_COUNT) g_prefs.shelf_sort = tmp.shelf_sort;
            if (tmp.tap_zone <= BOOKS_TAP_SWIPE) g_prefs.tap_zone = tmp.tap_zone;
            g_prefs.key_swap = tmp.key_swap ? 1u : 0u;
            if (tmp.chrome_mode <= BOOKS_CHROME_PURE) g_prefs.chrome_mode = tmp.chrome_mode;
            g_prefs.pinned_count = tmp.pinned_count <= BOOKS_PIN_MAX ? tmp.pinned_count : BOOKS_PIN_MAX;
            memcpy(g_prefs.pinned_hashes, tmp.pinned_hashes, sizeof(g_prefs.pinned_hashes));
        }
        close(fd);
    }
    storage_unlock();
}

static void books_prefs_save(void)
{
    char path[128] = {0};
    if (!books_prefs_path(path, sizeof(path))) return;
    if (storage_changing() || !storage_app_available("books")) return;
    (void)storage_file_replace(path, &g_prefs, sizeof(g_prefs));
}

const books_prefs_t *books_prefs_get(void)
{
    books_prefs_load();
    return &g_prefs;
}

void books_prefs_set_view(uint8_t view)
{
    books_prefs_load();
    if (view > BOOKS_VIEW_LIST || g_prefs.shelf_view == view) return;
    g_prefs.shelf_view = view;
    books_prefs_save();
}

void books_prefs_set_sort(uint8_t sort)
{
    books_prefs_load();
    if (sort >= BOOKS_SORT_COUNT || g_prefs.shelf_sort == sort) return;
    g_prefs.shelf_sort = sort;
    books_prefs_save();
}

void books_prefs_set_tap_zone(uint8_t zone)
{
    books_prefs_load();
    if (zone > BOOKS_TAP_SWIPE || g_prefs.tap_zone == zone) return;
    g_prefs.tap_zone = zone;
    books_prefs_save();
}

void books_prefs_set_key_swap(bool swap)
{
    books_prefs_load();
    uint8_t v = swap ? 1u : 0u;
    if (g_prefs.key_swap == v) return;
    g_prefs.key_swap = v;
    books_prefs_save();
}

void books_prefs_set_chrome(uint8_t mode)
{
    books_prefs_load();
    if (mode > BOOKS_CHROME_PURE || g_prefs.chrome_mode == mode) return;
    g_prefs.chrome_mode = mode;
    books_prefs_save();
}

int books_prefs_pin_rank(const char *path)
{
    books_prefs_load();
    if (!path || !path[0] || !g_prefs.pinned_count) return -1;
    uint64_t h = books_path_hash(path);
    for (unsigned i = 0; i < g_prefs.pinned_count && i < BOOKS_PIN_MAX; ++i)
        if (g_prefs.pinned_hashes[i] == h) return (int)i;
    return -1;
}

bool books_prefs_is_pinned(const char *path)
{
    return books_prefs_pin_rank(path) >= 0;
}

bool books_prefs_toggle_pin(const char *path)
{
    books_prefs_load();
    if (!path || !path[0]) return false;
    uint64_t h = books_path_hash(path);
    int rank = books_prefs_pin_rank(path);
    if (rank >= 0)
    {
        for (unsigned i = (unsigned)rank; i + 1u < g_prefs.pinned_count; ++i)
            g_prefs.pinned_hashes[i] = g_prefs.pinned_hashes[i + 1u];
        --g_prefs.pinned_count;
        g_prefs.pinned_hashes[g_prefs.pinned_count] = 0;
        books_prefs_save();
        return false;
    }
    unsigned keep = g_prefs.pinned_count < BOOKS_PIN_MAX ? g_prefs.pinned_count : BOOKS_PIN_MAX - 1u;
    for (unsigned i = keep; i > 0; --i)
        g_prefs.pinned_hashes[i] = g_prefs.pinned_hashes[i - 1u];
    g_prefs.pinned_hashes[0] = h;
    g_prefs.pinned_count = (uint8_t)(keep + 1u);
    books_prefs_save();
    return true;
}
