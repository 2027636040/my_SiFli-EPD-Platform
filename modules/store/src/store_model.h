/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_STORE_MODEL_H
#define EPD_STORE_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "storage.h"
#include "platform/epd_pkg_service.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORE_DEFAULT_URL       "https://47.100.214.25:8443"
#define STORE_ROOT_DIR          STORAGE_SD_ROOT "/.epd/store"
#define STORE_TMP_DIR           STORE_ROOT_DIR "/tmp"
#define STORE_ICON_DIR          STORE_ROOT_DIR "/icons"
#define STORE_CATALOG_PATH      STORE_ROOT_DIR "/catalog.json"
#define STORE_ETAG_PATH         STORE_ROOT_DIR "/catalog.etag"

#define STORE_MAX_APPS          64u
#define STORE_MAX_CATS          10u
#define STORE_QUEUE_MAX         16u

#define STORE_SUMMARY_MAX       96u
#define STORE_DESC_MAX          320u
#define STORE_CHANGELOG_MAX     224u
#define STORE_AUTHOR_MAX        40u
#define STORE_CAT_ID_MAX        20u
#define STORE_CAT_NAME_MAX      24u
#define STORE_VER_NAME_MAX      24u
#define STORE_REL_URL_MAX       160u
#define STORE_SHA256_HEX_MAX    65u

typedef enum
{
    STORE_TAB_ALL = 0,
    STORE_TAB_UPDATES = 1,
    STORE_TAB_INSTALLED = 2,
    STORE_TAB_COUNT = 3
} store_tab_t;

typedef struct
{
    char id[STORE_CAT_ID_MAX];
    char name[STORE_CAT_NAME_MAX];
} store_category_t;

typedef struct
{
    char id[EPD_PKG_ID_MAX];
    char name[EPD_PKG_NAME_MAX];
    char summary[STORE_SUMMARY_MAX];
    char description[STORE_DESC_MAX];
    char changelog[STORE_CHANGELOG_MAX];
    char category[STORE_CAT_ID_MAX];
    char author[STORE_AUTHOR_MAX];
    char version_name[STORE_VER_NAME_MAX];
    char icon_url[STORE_REL_URL_MAX];
    char icon_sha256[STORE_SHA256_HEX_MAX];
    char package_url[STORE_REL_URL_MAX];
    char archive_sha256[STORE_SHA256_HEX_MAX];
    uint32_t version;
    uint32_t data_version;
    uint64_t archive_bytes;
    uint64_t installed_bytes;
    uint32_t downloads;
    storage_volume_t preferred_volume;
    bool featured;
    bool cap_background;
    bool cap_settings;
    bool cap_lockscreen;
    bool cap_sleep_cover;
    uint8_t cap_widgets;

    /* Merged local installation state (updated on UI thread / refresh) */
    bool installed;
    bool has_update;
    bool builtin;
    uint32_t installed_version;
    uint32_t installed_data_version;
    storage_volume_t installed_volume;
} store_app_t;

typedef struct
{
    uint32_t revision;
    bool loaded;
    bool from_cache;
    char etag[48];
    unsigned cat_count;
    store_category_t cats[STORE_MAX_CATS];
    unsigned app_count;
    store_app_t apps[STORE_MAX_APPS];
} store_catalog_t;

typedef struct
{
    char host[96];
    uint16_t port;
    char path[224];
} store_url_t;

/* Local cJSON PSRAM allocator setup */
void store_json_init(void);
void *store_json_default_malloc(size_t size);
void *store_json_default_realloc(void *memory, size_t size);

/* URL parsing & resolution */
bool store_parse_url(const char *url, store_url_t *out);
bool store_resolve_url(const char *base_url, const char *ref, store_url_t *out);
void store_effective_repo_url(char *out, size_t capacity);

/* Catalog JSON parsing, disk cache load/save, and installed-state merge */
bool store_catalog_parse_json(const char *json_text, size_t len, store_catalog_t *out);
bool store_catalog_load_cache(store_catalog_t *out);
bool store_catalog_save_cache(const char *json_text, size_t len, const char *etag);
void store_catalog_merge_installed(store_catalog_t *cat,
                                   const epd_pkg_installed_t *installed,
                                   size_t installed_count);

/* Filtering helper: fills indices[] matching tab, category, and search query */
unsigned store_catalog_filter(const store_catalog_t *cat, store_tab_t tab,
                              const char *category_id, const char *query,
                              unsigned *indices, unsigned capacity);
unsigned store_catalog_update_count(const store_catalog_t *cat);
const store_app_t *store_catalog_find(const store_catalog_t *cat, const char *app_id);

/* Icon cache path helper */
bool store_icon_cache_path(const store_app_t *app, char *out, size_t capacity);

/* Human-readable byte formatter (e.g. "21.8 KB", "2.4 MB", "28.4 GB") */
void store_format_bytes(uint64_t bytes, char *out, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif
