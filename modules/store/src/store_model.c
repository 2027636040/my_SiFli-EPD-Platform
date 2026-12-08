/* SPDX-License-Identifier: Apache-2.0 */
#include "store_model.h"
#include "epd_memory.h"
#include "storage_file.h"
#include <cJSON.h>
#include <dfs_posix.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *store_json_default_malloc(size_t size)
{
    return rt_malloc(size);
}

void *store_json_default_realloc(void *memory, size_t size)
{
    return rt_realloc(memory, size);
}

static void *store_json_psram_alloc(size_t size)
{
    return epd_app_alloc(size, EPD_APP_PSRAM);
}

void store_json_init(void)
{
    cJSON_Hooks hooks = {store_json_psram_alloc, epd_app_free};
    cJSON_InitHooks(&hooks);
}

void store_effective_repo_url(char *out, size_t capacity)
{
    if (!out || !capacity) return;
    out[0] = '\0';
    if (!epd_pkg_repo_url_get(out, capacity) || !out[0])
        snprintf(out, capacity, "%s", STORE_DEFAULT_URL);
    size_t len = strlen(out);
    while (len > 8 && out[len - 1] == '/') out[--len] = '\0';
}

bool store_parse_url(const char *url, store_url_t *out)
{
    if (!url || !out) return false;
    memset(out, 0, sizeof(*out));
    if (strncmp(url, "https://", 8) != 0) return false;
    const char *p = url + 8;
    const char *slash = strchr(p, '/');
    const char *host_end = slash ? slash : p + strlen(p);
    const char *colon = NULL;
    for (const char *c = p; c < host_end; ++c)
    {
        if (*c == ':') { colon = c; break; }
    }

    size_t host_len = (size_t)((colon ? colon : host_end) - p);
    if (host_len == 0 || host_len >= sizeof(out->host)) return false;
    memcpy(out->host, p, host_len);
    out->host[host_len] = '\0';

    if (colon)
    {
        unsigned long port = 0;
        const char *q = colon + 1;
        if (q >= host_end) return false;
        while (q < host_end)
        {
            if (*q < '0' || *q > '9') return false;
            port = port * 10ul + (unsigned long)(*q - '0');
            if (port > 65535ul) return false;
            ++q;
        }
        if (port == 0) return false;
        out->port = (uint16_t)port;
    }
    else
    {
        out->port = 443;
    }

    if (slash)
    {
        if (strlen(slash) >= sizeof(out->path)) return false;
        snprintf(out->path, sizeof(out->path), "%s", slash);
    }
    else
    {
        strcpy(out->path, "/");
    }
    return true;
}

bool store_resolve_url(const char *base_url, const char *ref, store_url_t *out)
{
    if (!ref || !*ref || !out) return false;
    if (strncmp(ref, "https://", 8) == 0)
        return store_parse_url(ref, out);
    if (strncmp(ref, "http://", 7) == 0)
        return false; /* Transport enforces HTTPS only */
    store_url_t base;
    if (!store_parse_url(base_url, &base)) return false;
    memset(out, 0, sizeof(*out));
    snprintf(out->host, sizeof(out->host), "%s", base.host);
    out->port = base.port;
    if (ref[0] == '/')
    {
        if (strlen(ref) >= sizeof(out->path)) return false;
        snprintf(out->path, sizeof(out->path), "%s", ref);
    }
    else
    {
        int n = snprintf(out->path, sizeof(out->path), "/%s", ref);
        if (n <= 0 || (size_t)n >= sizeof(out->path)) return false;
    }
    return true;
}

static void json_copy_str(const cJSON *obj, const char *key, char *dst, size_t cap)
{
    dst[0] = '\0';
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(v) && v->valuestring)
        snprintf(dst, cap, "%s", v->valuestring);
}

static uint64_t json_get_u64(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(v) || v->valuedouble < 0.0) return 0;
    double d = v->valuedouble;
    if (d < 4294967296.0) return (uint64_t)(uint32_t)d;
    uint32_t hi = (uint32_t)(d * (1.0 / 4294967296.0));
    uint32_t lo = (uint32_t)(d - (double)hi * 4294967296.0);
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static bool json_get_bool(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsTrue(v);
}

bool store_catalog_parse_json(const char *json_text, size_t len, store_catalog_t *out)
{
    if (!json_text || !len || !out) return false;
    cJSON *root = cJSON_ParseWithLength(json_text, len);
    if (!root || !cJSON_IsObject(root))
    {
        cJSON_Delete(root);
        return false;
    }

    const cJSON *apps_arr = cJSON_GetObjectItemCaseSensitive(root, "apps");
    if (!cJSON_IsArray(apps_arr))
    {
        cJSON_Delete(root);
        return false;
    }

    uint32_t prev_rev = out->revision;
    char prev_etag[sizeof(out->etag)];
    snprintf(prev_etag, sizeof(prev_etag), "%s", out->etag);

    memset(out, 0, sizeof(*out));
    out->revision = prev_rev + 1u;
    snprintf(out->etag, sizeof(out->etag), "%s", prev_etag);

    const cJSON *cats_arr = cJSON_GetObjectItemCaseSensitive(root, "categories");
    if (cJSON_IsArray(cats_arr))
    {
        int n = cJSON_GetArraySize(cats_arr);
        for (int i = 0; i < n && out->cat_count < STORE_MAX_CATS; ++i)
        {
            const cJSON *c = cJSON_GetArrayItem(cats_arr, i);
            if (!cJSON_IsObject(c)) continue;
            store_category_t *dst = &out->cats[out->cat_count];
            json_copy_str(c, "id", dst->id, sizeof(dst->id));
            json_copy_str(c, "name", dst->name, sizeof(dst->name));
            if (dst->id[0] && dst->name[0]) ++out->cat_count;
        }
    }

    int count = cJSON_GetArraySize(apps_arr);
    for (int i = 0; i < count && out->app_count < STORE_MAX_APPS; ++i)
    {
        const cJSON *a = cJSON_GetArrayItem(apps_arr, i);
        if (!cJSON_IsObject(a)) continue;
        store_app_t *dst = &out->apps[out->app_count];
        memset(dst, 0, sizeof(*dst));
        json_copy_str(a, "id", dst->id, sizeof(dst->id));
        json_copy_str(a, "name", dst->name, sizeof(dst->name));
        if (!dst->id[0] || !dst->name[0]) continue;

        json_copy_str(a, "summary", dst->summary, sizeof(dst->summary));
        json_copy_str(a, "description", dst->description, sizeof(dst->description));
        json_copy_str(a, "changelog", dst->changelog, sizeof(dst->changelog));
        json_copy_str(a, "category", dst->category, sizeof(dst->category));
        json_copy_str(a, "author", dst->author, sizeof(dst->author));
        json_copy_str(a, "version_name", dst->version_name, sizeof(dst->version_name));
        json_copy_str(a, "icon", dst->icon_url, sizeof(dst->icon_url));
        json_copy_str(a, "icon_sha256", dst->icon_sha256, sizeof(dst->icon_sha256));
        json_copy_str(a, "package", dst->package_url, sizeof(dst->package_url));
        json_copy_str(a, "archive_sha256", dst->archive_sha256, sizeof(dst->archive_sha256));

        dst->version = (uint32_t)json_get_u64(a, "version");
        dst->data_version = (uint32_t)json_get_u64(a, "data_version");
        dst->archive_bytes = json_get_u64(a, "archive_bytes");
        dst->installed_bytes = json_get_u64(a, "installed_bytes");
        dst->downloads = (uint32_t)json_get_u64(a, "downloads");
        dst->featured = json_get_bool(a, "featured");

        char pref[16] = {0};
        json_copy_str(a, "preferred_volume", pref, sizeof(pref));
        dst->preferred_volume = strcmp(pref, "flash") == 0 ? STORAGE_FLASH : STORAGE_SD;

        const cJSON *caps = cJSON_GetObjectItemCaseSensitive(a, "capabilities");
        if (cJSON_IsObject(caps))
        {
            dst->cap_background = json_get_bool(caps, "background");
            dst->cap_settings = json_get_bool(caps, "settings");
            dst->cap_lockscreen = json_get_bool(caps, "lockscreen");
            dst->cap_sleep_cover = json_get_bool(caps, "sleep_cover");
            dst->cap_widgets = (uint8_t)json_get_u64(caps, "widgets");
        }
        ++out->app_count;
    }

    out->loaded = true;
    cJSON_Delete(root);
    return true;
}

bool store_catalog_load_cache(store_catalog_t *out)
{
    if (!out || !storage_card_io_available()) return false;
    struct stat st;
    char *buf = NULL;
    size_t len = 0;
    char etag[sizeof(out->etag)] = {0};

    storage_lock();
    if (storage_file_recover(STORE_CATALOG_PATH) &&
        stat(STORE_CATALOG_PATH, &st) == 0 && S_ISREG(st.st_mode) &&
        st.st_size > 2 && st.st_size <= 256 * 1024)
    {
        buf = epd_app_alloc((size_t)st.st_size + 1u, EPD_APP_PSRAM);
        if (buf)
        {
            int fd = open(STORE_CATALOG_PATH, O_RDONLY, 0);
            if (fd >= 0)
            {
                int got = read(fd, buf, (size_t)st.st_size);
                close(fd);
                if (got == (int)st.st_size)
                {
                    buf[got] = '\0';
                    len = (size_t)got;
                }
            }
        }
    }
    if (len > 0 && storage_file_recover(STORE_ETAG_PATH))
    {
        int efd = open(STORE_ETAG_PATH, O_RDONLY, 0);
        if (efd >= 0)
        {
            int n = read(efd, etag, sizeof(etag) - 1u);
            close(efd);
            if (n > 0)
            {
                etag[n] = '\0';
                while (n > 0 && (etag[n - 1] == '\r' || etag[n - 1] == '\n' || etag[n - 1] == ' '))
                    etag[--n] = '\0';
            }
        }
    }
    storage_unlock();

    if (!buf || !len)
    {
        epd_app_free(buf);
        return false;
    }
    bool ok = store_catalog_parse_json(buf, len, out);
    epd_app_free(buf);
    if (ok)
    {
        out->from_cache = true;
        snprintf(out->etag, sizeof(out->etag), "%s", etag);
    }
    return ok;
}

bool store_catalog_save_cache(const char *json_text, size_t len, const char *etag)
{
    if (!json_text || !len || !storage_card_io_available()) return false;
    uint32_t session = storage_card_session();
    storage_lock();
    bool dir_ok = storage_mkdirs(STORE_ROOT_DIR);
    storage_unlock();
    if (!dir_ok) return false;
    if (!storage_file_replace_session(STORE_CATALOG_PATH, json_text, len, session))
        return false;
    if (etag && *etag)
        (void)storage_file_replace_session(STORE_ETAG_PATH, etag, strlen(etag), session);
    return true;
}

void store_catalog_merge_installed(store_catalog_t *cat,
                                   const epd_pkg_installed_t *installed,
                                   size_t installed_count)
{
    if (!cat) return;
    for (unsigned i = 0; i < cat->app_count; ++i)
    {
        store_app_t *a = &cat->apps[i];
        a->installed = false;
        a->has_update = false;
        a->builtin = false;
        a->installed_version = 0;
        a->installed_data_version = 0;
        a->installed_volume = a->preferred_volume;

        for (size_t j = 0; j < installed_count; ++j)
        {
            if (strcmp(a->id, installed[j].id) == 0)
            {
                a->installed = true;
                a->builtin = installed[j].builtin;
                a->installed_version = installed[j].version;
                a->installed_data_version = installed[j].data_version;
                a->installed_volume = installed[j].volume;
                a->has_update = !installed[j].builtin &&
                                a->version > installed[j].version &&
                                (installed[j].data_version == 0 ||
                                 a->data_version == installed[j].data_version);
                break;
            }
        }
    }
}

static bool contains_ci(const char *hay, const char *needle)
{
    if (!needle || !*needle) return true;
    if (!hay || !*hay) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p)
    {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            ++i;
        if (i == nlen) return true;
    }
    return false;
}

unsigned store_catalog_filter(const store_catalog_t *cat, store_tab_t tab,
                              const char *category_id, const char *query,
                              unsigned *indices, unsigned capacity)
{
    if (!cat || !indices || !capacity) return 0;
    unsigned out = 0;
    for (unsigned i = 0; i < cat->app_count && out < capacity; ++i)
    {
        const store_app_t *a = &cat->apps[i];
        if (tab == STORE_TAB_UPDATES && !a->has_update) continue;
        if (tab == STORE_TAB_INSTALLED && !a->installed) continue;
        if (category_id && *category_id && strcmp(a->category, category_id) != 0) continue;
        if (query && *query)
        {
            if (!contains_ci(a->id, query) &&
                !contains_ci(a->name, query) &&
                !contains_ci(a->summary, query) &&
                !contains_ci(a->description, query))
                continue;
        }
        indices[out++] = i;
    }
    return out;
}

unsigned store_catalog_update_count(const store_catalog_t *cat)
{
    if (!cat) return 0;
    unsigned count = 0;
    for (unsigned i = 0; i < cat->app_count; ++i)
        if (cat->apps[i].has_update) ++count;
    return count;
}

const store_app_t *store_catalog_find(const store_catalog_t *cat, const char *app_id)
{
    if (!cat || !app_id || !*app_id) return NULL;
    for (unsigned i = 0; i < cat->app_count; ++i)
        if (strcmp(cat->apps[i].id, app_id) == 0) return &cat->apps[i];
    return NULL;
}

bool store_icon_cache_path(const store_app_t *app, char *out, size_t capacity)
{
    if (!app || !app->id[0] || strlen(app->icon_sha256) < 16 || !out || !capacity)
        return false;
    int n = snprintf(out, capacity, "%s/%s_%.16s.png", STORE_ICON_DIR, app->id, app->icon_sha256);
    return n > 0 && (size_t)n < capacity;
}

void store_format_bytes(uint64_t bytes, char *out, size_t capacity)
{
    if (!out || !capacity) return;
    if (bytes < 1024ull)
    {
        snprintf(out, capacity, "%lu B", (unsigned long)bytes);
    }
    else if (bytes < 1024ull * 1024ull)
    {
        unsigned tenths = (unsigned)((bytes * 10ull) / 1024ull);
        snprintf(out, capacity, "%u.%u KB", tenths / 10u, tenths % 10u);
    }
    else if (bytes < 1024ull * 1024ull * 1024ull)
    {
        unsigned tenths = (unsigned)((bytes * 10ull) / (1024ull * 1024ull));
        snprintf(out, capacity, "%u.%u MB", tenths / 10u, tenths % 10u);
    }
    else
    {
        unsigned tenths = (unsigned)((bytes * 10ull) / (1024ull * 1024ull * 1024ull));
        snprintf(out, capacity, "%u.%u GB", tenths / 10u, tenths % 10u);
    }
}
