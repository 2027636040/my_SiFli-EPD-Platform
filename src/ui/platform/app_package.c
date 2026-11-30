#include "epd_memory.h"
#include "epd_json.h"
#include "app_package.h"
#include "epd_app.h"
#include "storage.h"
#include "storage_internal.h"
#include "storage_file.h"
#include "app_module.h"
#include <rthw.h>
#include "icons/ui_icons.h"
#ifdef EPD_USE_LVGL
#include "epd_app_profile.h"
#endif
#if defined(RT_USING_MODULE) && !defined(EPD_HOST_TEST)
#include <dlmodule.h>
#endif
#include <cJSON.h>
#include <dfs_posix.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
#include "app_package_io.h"

static bool path_join(char *path, size_t size, const char *root, const char *name)
{
    int n = snprintf(path, size, "%s/%s", root, name);
    return n > 0 && (size_t)n < size;
}

static bool relative_path(const char *path)
{
    if (!path || !*path || strlen(path) >= EPD_PACKAGE_PATH_MAX) return false;
    const char *part = path;
    unsigned depth = 1;
    for (const char *p = path; ; ++p)
    {
        if (*p && ((unsigned char)*p < 32 || *p == '\\' || *p == ':')) return false;
        if (*p == '/' || !*p)
        {
            size_t length = p - part;
            if (!length || (length == 1 && part[0] == '.') ||
                (length == 2 && part[0] == '.' && part[1] == '.')) return false;
            if (!*p) return true;
            if (++depth > 8) return false;
            part = p + 1;
        }
    }
}

static app_package_status_t metadata_access_error(int error)
{
    if (error == ENOENT || error == -ENOENT || error == ENOTDIR || error == -ENOTDIR)
        return APP_PACKAGE_MISSING;
    if (error == ENOMEM || error == -ENOMEM) return APP_PACKAGE_NO_MEMORY;
    return APP_PACKAGE_IO_ERROR;
}

static app_package_status_t manifest_read(const char *root, cJSON **out)
{
    *out = NULL;
    char path[256];
    if (!root || !path_join(path, sizeof(path), root, "app.json")) return APP_PACKAGE_FORMAT_ERROR;
    errno = 0;
    int fd = package_io_open(path, O_RDONLY);
    if (fd < 0) return metadata_access_error(errno);
    app_package_status_t status = APP_PACKAGE_IO_ERROR;
    char *text = NULL;
    struct stat st;
    if (package_io_fstat(fd, &st) != 0) goto done;
    status = APP_PACKAGE_FORMAT_ERROR;
    if (!S_ISREG(st.st_mode) || st.st_size <= 0 || (uint64_t)st.st_size >= SIZE_MAX) goto done;
    size_t size = (size_t)st.st_size, length = 0;
    text = epd_app_alloc(size + 1, EPD_APP_PSRAM);
    status = APP_PACKAGE_NO_MEMORY;
    if (!text) goto done;
    status = APP_PACKAGE_IO_ERROR;
    while (length < size)
    {
        size_t amount = size - length;
        if (amount > 4096) amount = 4096;
        int n = package_io_read(fd, text + length, amount);
        if (n <= 0) goto done;
        length += n;
    }
    text[length] = 0;
    epd_json_status_t parsed = epd_json_parse(text, length, out);
    status = parsed == EPD_JSON_OK ? APP_PACKAGE_OK :
             parsed == EPD_JSON_NO_MEMORY ? APP_PACKAGE_NO_MEMORY : APP_PACKAGE_FORMAT_ERROR;
done:
    if (package_io_close(fd) != 0) {
        epd_json_delete(*out); *out = NULL;
        if (status != APP_PACKAGE_NO_MEMORY) status = APP_PACKAGE_IO_ERROR;
    }
    epd_app_free(text);
    return status;
}

static const char *string_value(const cJSON *json, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

static bool locale_code_valid(const char *code)
{
    if (!code) return false;
    size_t size = strlen(code);
    if (size != 5 && size != 6) return false;
    for (size_t i = 0; i < size; ++i)
        if (i == size - 3 ? code[i] != '_' : (code[i] < 'a' || code[i] > 'z')) return false;
    return true;
}

static bool localized_names_valid(const cJSON *json)
{
    const cJSON *locale = cJSON_GetObjectItemCaseSensitive(json, "default_locale");
    const cJSON *names = cJSON_GetObjectItemCaseSensitive(json, "localized_names");
    if (locale && (!cJSON_IsString(locale) || !locale_code_valid(locale->valuestring))) return false;
    if (!names) return true;
    if (!locale || !cJSON_IsObject(names)) return false;
    const cJSON *item;
    cJSON_ArrayForEach(item, names)
    {
        if (!locale_code_valid(item->string) || !cJSON_IsString(item) ||
            !*item->valuestring || strlen(item->valuestring) >= 48) return false;
        for (const cJSON *previous = names->child; previous != item; previous = previous->next)
            if (!strcmp(previous->string, item->string)) return false;
    }
    return true;
}

static const char *localized_name(const cJSON *json, const char *fallback, const char *locale)
{
    if (!locale) return fallback;
    const cJSON *names = cJSON_GetObjectItemCaseSensitive(json, "localized_names");
    const char *name = string_value(names, locale);
    const char *default_locale = string_value(json, "default_locale");
    if (!name && default_locale) name = string_value(names, default_locale);
    return name ? name : fallback;
}

static bool positive_integer(const cJSON *json, const char *key, uint32_t *value)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, key);
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= 1 && item->valuedouble <= UINT32_MAX)) return false;
    uint32_t number = (uint32_t)item->valuedouble;
    if (number != item->valuedouble) return false;
    if (value) *value = number;
    return true;
}

static bool content_fields_valid(const cJSON *json, bool resources_only)
{
    const cJSON *volume = cJSON_GetObjectItemCaseSensitive(json, "file_volume");
    if (volume && (resources_only || !cJSON_IsString(volume) ||
        (strcmp(volume->valuestring, "flash") && strcmp(volume->valuestring, "sdcard")))) return false;
    const cJSON *extensions = cJSON_GetObjectItemCaseSensitive(json, "file_extensions");
    if (!extensions) return true;
    if (!cJSON_IsArray(extensions) || (resources_only && extensions->child)) return false;
    const cJSON *item;
    cJSON_ArrayForEach(item, extensions)
    {
        if (!cJSON_IsString(item) || !item->valuestring[0]) return false;
        for (const char *p = item->valuestring; *p; ++p)
            if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))) return false;
        for (const cJSON *previous = extensions->child; previous != item; previous = previous->next)
            if (!strcmp(previous->valuestring, item->valuestring)) return false;
    }
    return true;
}

bool app_package_handles_path(const char *root, const char *path)
{
    if (!path) return false;
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    const char *extension = strrchr(name, '.');
    if (!extension || extension == name || !*++extension) return false;
    cJSON *json;
    if (manifest_read(root, &json) != APP_PACKAGE_OK) return false;
    const char *kind = string_value(json, "kind");
    const char *volume = string_value(json, "file_volume");
    const char *id = string_value(json, "id");
    /* Installed Gallery releases predating file_volume also require a TF card. */
    if (!volume && id && !strcmp(id, "gallery")) volume = "sdcard";
    const char *required_root = NULL;
    if (volume) required_root = !strcmp(volume, "flash") ? STORAGE_FLASH_ROOT : STORAGE_SD_ROOT;
    bool found = false;
    if ((!kind || !strcmp(kind, "module")) && content_fields_valid(json, false) &&
        (!required_root || !strcmp(storage_path_root(path), required_root)))
    {
        const cJSON *item;
        cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(json, "file_extensions"))
        {
            const char *a = extension, *b = item->valuestring;
            while (*a && *b)
            {
                char lower = *a >= 'A' && *a <= 'Z' ? *a + ('a' - 'A') : *a;
                if (lower != *b) break;
                ++a; ++b;
            }
            if (!*a && !*b) { found = true; break; }
        }
    }
    epd_json_delete(json);
    return found;
}

static uint8_t widget_template_code(const char *name)
{
    if (!name) return 0u;
    if (!strcmp(name, "progress")) return 1u;
    if (!strcmp(name, "list")) return 2u;
    if (!strcmp(name, "media")) return 3u;
    if (!strcmp(name, "actions")) return 4u;
    if (!strcmp(name, "canvas")) return 5u;
    return 0u; /* metric */
}

static uint8_t widget_size_mask(const cJSON *sizes)
{
    uint8_t mask = 0u;
    if (!cJSON_IsArray(sizes)) return 1u; /* default 2x1 */
    const cJSON *item;
    cJSON_ArrayForEach(item, sizes)
    {
        if (!cJSON_IsString(item)) continue;
        if (!strcmp(item->valuestring, "2x1")) mask |= (1u << 0);
        else if (!strcmp(item->valuestring, "2x2")) mask |= (1u << 1);
        else if (!strcmp(item->valuestring, "4x1")) mask |= (1u << 2);
        else if (!strcmp(item->valuestring, "4x2")) mask |= (1u << 3);
    }
    return mask ? mask : 1u;
}

static bool widgets_field_valid(const cJSON *json)
{
    const cJSON *widgets = cJSON_GetObjectItemCaseSensitive(json, "widgets");
    if (!widgets) return true;
    if (!cJSON_IsArray(widgets)) return false;
    const cJSON *w;
    cJSON_ArrayForEach(w, widgets)
    {
        if (!cJSON_IsObject(w)) return false;
        const char *wid = string_value(w, "id");
        if (!wid || !wid[0] || strlen(wid) >= 24u) return false;
    }
    return true;
}

app_package_status_t app_package_metadata_status(const char *root, const char *id,
                                                 epd_app_entry_t *entry, const char *locale)
{
    if (!id || !entry) return APP_PACKAGE_FORMAT_ERROR;
    cJSON *json;
    app_package_status_t status = manifest_read(root, &json);
    if (status != APP_PACKAGE_OK) return status;
    status = APP_PACKAGE_FORMAT_ERROR;
    const char *name = string_value(json, "name");
    const char *kind = string_value(json, "kind");
    bool resources_only = kind && !strcmp(kind, "resources");
    const cJSON *lockscreen = cJSON_GetObjectItemCaseSensitive(json, "lockscreen");
    const cJSON *sleep_cover = cJSON_GetObjectItemCaseSensitive(json, "sleep_cover");
    bool ok = name && *name && strlen(name) < sizeof(entry->name) &&
              (!lockscreen || (cJSON_IsBool(lockscreen) && (!resources_only || !cJSON_IsTrue(lockscreen)))) &&
              (!sleep_cover || cJSON_IsBool(sleep_cover)) &&
              widgets_field_valid(json) &&
              content_fields_valid(json, resources_only) && localized_names_valid(json);
    char path[256], program[RT_NAME_MAX + 4];
    snprintf(program, sizeof(program), "%s.so", id);
    struct stat st;
    ok = ok && (!kind || !strcmp(kind, "module") || resources_only);
    if (ok && !resources_only) {
        ok = path_join(path, sizeof(path), root, program);
        errno = 0;
        if (ok && package_io_stat(path, &st) != 0) {
            status = metadata_access_error(errno);
            ok = false;
        } else if (ok) ok = S_ISREG(st.st_mode) && st.st_size >= 52;
    }
    if (ok)
    {
        memset(entry, 0, sizeof(*entry));
        snprintf(entry->id, sizeof(entry->id), "%s", id);
        snprintf(entry->name, sizeof(entry->name), "%s", localized_name(json, name, locale));
        entry->icon = &ui_icon_album;
        const char *icon = string_value(json, "icon");
        if (icon && relative_path(icon))
            snprintf(entry->icon_file, sizeof(entry->icon_file), "%s", icon);
        entry->has_settings = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "settings"));
        entry->lockscreen = cJSON_IsTrue(lockscreen);
        entry->sleep_cover = cJSON_IsTrue(sleep_cover);
        entry->widget_count = 0;
        const cJSON *widgets = cJSON_GetObjectItemCaseSensitive(json, "widgets");
        if (cJSON_IsArray(widgets))
        {
            const cJSON *w;
            cJSON_ArrayForEach(w, widgets)
            {
                if (entry->widget_count >= EPD_APP_MAX_WIDGETS) break;
                const char *wid = string_value(w, "id");
                if (!wid || !wid[0]) continue;
                epd_app_widget_decl_t *dst = &entry->widgets[entry->widget_count++];
                snprintf(dst->id, sizeof(dst->id), "%s", wid);
                const char *wt = string_value(w, "title");
                const char *src_t = (wt && wt[0]) ? wt : entry->name;
                snprintf(dst->title, sizeof(dst->title), "%.*s", (int)(sizeof(dst->title) - 1u), src_t);
                dst->tpl = widget_template_code(string_value(w, "template"));
                dst->size_mask = widget_size_mask(cJSON_GetObjectItemCaseSensitive(w, "sizes"));
            }
        }
        entry->resources_only = resources_only;
        entry->background = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "background"));
        const cJSON *extensions = cJSON_GetObjectItemCaseSensitive(json, "file_extensions");
        entry->handles_content = extensions && extensions->child;
        positive_integer(json, "version", &entry->version);
        positive_integer(json, "data_version", &entry->data_version);
        const char *build = string_value(json, "build_id");
        if (build) snprintf(entry->build_id, sizeof(entry->build_id), "%s", build);
        status = APP_PACKAGE_OK;
    }
    epd_json_delete(json);
    return status;
}

bool app_package_metadata_locale(const char *root, const char *id, epd_app_entry_t *entry, const char *locale)
{
    return app_package_metadata_status(root, id, entry, locale) == APP_PACKAGE_OK;
}

bool app_package_metadata(const char *root, const char *id, epd_app_entry_t *entry)
{
    return app_package_metadata_locale(root, id, entry, NULL);
}

static bool hash_text(const char *text)
{
    if (!text || strlen(text) != 64) return false;
    for (unsigned i = 0; i < 64; ++i)
        if (!((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'f'))) return false;
    return true;
}

typedef struct
{
    void *buffer;
    uint64_t completed, total;
    app_package_progress_t progress;
    void *user;
    const app_package_record_t *records;
    uint32_t count, next;
    const char *root;
} hash_io_t;

static app_package_status_t file_hash(const char *path, const char *expected, hash_io_t *io)
{
    unsigned char result[32];
    if (io->records)
    {
        if (io->next >= io->count) return APP_PACKAGE_INTEGRITY_ERROR;
        const app_package_record_t *record = &io->records[io->next++];
        size_t prefix = strlen(io->root);
        if (strncmp(path, io->root, prefix) || path[prefix] != '/' ||
            strcmp(path + prefix + 1, record->name)) return APP_PACKAGE_INTEGRITY_ERROR;
        static const char hex[] = "0123456789abcdef";
        for (unsigned i = 0; i < sizeof(record->digest); ++i)
            if (expected[i * 2] != hex[record->digest[i] >> 4] ||
                expected[i * 2 + 1] != hex[record->digest[i] & 15]) return APP_PACKAGE_INTEGRITY_ERROR;
        io->completed += record->size;
        return APP_PACKAGE_OK;
    }
    int fd = package_io_open(path, O_RDONLY);
    if (fd < 0) return APP_PACKAGE_IO_ERROR;
    struct stat st;
    bool ok = package_io_fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    ok = ok && mbedtls_sha256_starts_ret(&hash, 0) == 0;
    int n = 0;
    uint64_t bytes = 0;
    while (ok && storage_path_available(path) && (n = package_io_read(fd, io->buffer, EPD_PACKAGE_IO_SIZE)) > 0)
    {
        ok = mbedtls_sha256_update_ret(&hash, io->buffer, n) == 0;
        io->completed += n;
        bytes += n;
        if (io->progress) io->progress(io->completed, io->total, io->user);
    }
    ok = ok && n == 0 && bytes == (uint64_t)st.st_size && storage_path_available(path) &&
         mbedtls_sha256_finish_ret(&hash, result) == 0;
    mbedtls_sha256_free(&hash);
    if (package_io_close(fd) != 0) ok = false;
    if (!ok) return APP_PACKAGE_IO_ERROR;
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; ok && i < sizeof(result); ++i)
        ok = expected[i * 2] == hex[result[i] >> 4] && expected[i * 2 + 1] == hex[result[i] & 15];
    return ok ? APP_PACKAGE_OK : APP_PACKAGE_INTEGRITY_ERROR;
}

static uint32_t get_u32(const unsigned char *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static unsigned get_u16(const unsigned char *p) { return p[0] | ((unsigned)p[1] << 8); }

static app_package_status_t elf_valid(const char *path, uint32_t expected_span, size_t *load_peak)
{
    int fd = package_io_open(path, O_RDONLY);
    if (fd < 0) return APP_PACKAGE_IO_ERROR;
    unsigned char header[52], segment[32];
    struct stat st;
    app_package_status_t status = APP_PACKAGE_IO_ERROR;
    if (package_io_fstat(fd, &st) != 0) goto done;
    status = APP_PACKAGE_INTEGRITY_ERROR;
    if (st.st_size < 52) goto done;
    status = APP_PACKAGE_IO_ERROR;
    if (package_io_read(fd, header, sizeof(header)) != sizeof(header)) goto done;
    status = APP_PACKAGE_INTEGRITY_ERROR;
    bool ok = true;
    ok = ok && !memcmp(header, "\177ELF\1\1\1", 7) && get_u16(header + 16) == 3 &&
         get_u16(header + 18) == 40 && get_u16(header + 42) == sizeof(segment);
    uint32_t start = 0, end = 0;
    bool found = false;
    if (ok)
    {
        uint32_t phoff = get_u32(header + 28);
        unsigned count = get_u16(header + 44);
        ok = (uint64_t)phoff + (uint64_t)count * sizeof(segment) <= (uint64_t)st.st_size;
        if (ok && package_io_lseek(fd, phoff, SEEK_SET) != phoff) { status = APP_PACKAGE_IO_ERROR; goto done; }
        for (unsigned i = 0; ok && i < count; ++i)
        {
            if (package_io_read(fd, segment, sizeof(segment)) != sizeof(segment))
            { status = APP_PACKAGE_IO_ERROR; goto done; }
            if (get_u32(segment) != 1) continue;
            uint32_t offset = get_u32(segment + 4), address = get_u32(segment + 8);
            uint32_t file_size = get_u32(segment + 16), memory_size = get_u32(segment + 20);
            ok = file_size <= memory_size && (uint64_t)offset + file_size <= (uint64_t)st.st_size &&
                 (uint64_t)address + memory_size <= UINT32_MAX && (!found || address >= end);
            if (!found) start = address;
            end = address + memory_size;
            found = true;
        }
    }
    if (!ok || !found || end <= start || end - start != expected_span) goto done;
    if (load_peak)
    {
        /* Cache reclamation hint, not an allocation admission check. */
        uint64_t bytes = (uint64_t)st.st_size + expected_span;
        *load_peak = bytes > SIZE_MAX ? SIZE_MAX : (size_t)bytes;
    }
    status = APP_PACKAGE_OK;
done:
    if (package_io_close(fd) != 0 && status == APP_PACKAGE_OK) status = APP_PACKAGE_IO_ERROR;
    return status;
}

static app_package_status_t file_count(const char *root, unsigned depth, uint64_t *count, uint64_t *bytes)
{
    if (depth > 8) return APP_PACKAGE_INTEGRITY_ERROR;
    DIR *dir = package_io_opendir(root);
    if (!dir) return APP_PACKAGE_IO_ERROR;
    app_package_status_t status = APP_PACKAGE_OK;
    struct dirent *entry;
    while (status == APP_PACKAGE_OK)
    {
        errno = 0;
        entry = package_io_readdir(dir);
        if (!entry) { if (errno) status = APP_PACKAGE_IO_ERROR; break; }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char path[256];
        struct stat st;
        if (!path_join(path, sizeof(path), root, entry->d_name)) { status = APP_PACKAGE_INTEGRITY_ERROR; break; }
        if (package_io_stat(path, &st) != 0) { status = APP_PACKAGE_IO_ERROR; break; }
        if (S_ISDIR(st.st_mode)) status = file_count(path, depth + 1, count, bytes);
        else if (S_ISREG(st.st_mode))
        {
            bool ok = *count != UINT64_MAX && st.st_size >= 0 &&
                 (uint64_t)st.st_size <= UINT64_MAX - *bytes;
            if (ok) { ++*count; *bytes += st.st_size; }
            else status = APP_PACKAGE_INTEGRITY_ERROR;
        }
        else status = APP_PACKAGE_INTEGRITY_ERROR;
    }
    if (package_io_closedir(dir) != 0 && status == APP_PACKAGE_OK) status = APP_PACKAGE_IO_ERROR;
    return status;
}

static bool library_name(const char *name)
{
    if (!name || !*name || strlen(name) >= RT_NAME_MAX) return false;
    for (const char *p = name; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) return false;
    return true;
}

bool app_package_revision(const char *root, const char *id, const char *library,
                          app_package_revision_t *revision)
{
    if (!root || !library_name(id) || (library && !library_name(library))) return false;
    storage_volume_t volume = !strcmp(storage_path_root(root), STORAGE_SD_ROOT) ? STORAGE_SD : STORAGE_FLASH;
    memset(revision, 0, sizeof(*revision));
    revision->session = volume == STORAGE_SD ? storage_card_session() : 0;
    revision->state = volume == STORAGE_SD ? storage_revision() : storage_available(volume);
    if (storage_release_requested() || storage_changing() || !storage_apps_enabled(volume) ||
        !storage_session_valid(volume, revision->session)) return false;
    char code[EPD_PACKAGE_PATH_MAX], path[256];
    snprintf(code, sizeof(code), library ? "codecs/%s.so" : "%s.so", library ? library : id);
    const char *names[] = {"", "app.json", "files.sha256", code, "codecs"};
    for (unsigned i = 0; i < 5; ++i)
    {
        if (*names[i] ? !path_join(path, sizeof(path), root, names[i]) : strlen(root) >= sizeof(path)) return false;
        if (!*names[i]) strcpy(path, root);
        if (storage_file_writers(path)) return false;
        revision->paths[i] = storage_path_revision(path);
    }
    strcpy(path, root);
    char *slash = strrchr(path, '/');
    if (!slash) return false;
    *slash = 0;
    if (storage_file_writers(path)) return false;
    revision->paths[5] = storage_path_revision(path);
    return revision->state == (volume == STORAGE_SD ? storage_revision() : storage_available(volume)) &&
           (volume != STORAGE_SD || revision->session == storage_card_session()) &&
           storage_session_valid(volume, revision->session) && !storage_release_requested() && !storage_changing();
}

typedef struct
{
    bool valid;
    char root[256], id[RT_NAME_MAX], library[RT_NAME_MAX];
    app_package_revision_t revision;
    size_t peak;
} verification_cache_t;
static verification_cache_t verification_cache[8];
static unsigned verification_next;

static app_package_status_t package_verify(const char *root, const char *id, bool all_files,
                                           const char *requested, size_t *load_peak,
                                           app_package_progress_t progress, void *user,
                                           const app_package_record_t *records, uint32_t record_count)
{
    hash_io_t io = {0};
    io.records = records; io.count = record_count; io.next = 1; io.root = root;
    cJSON *json;
    app_package_status_t status = manifest_read(root, &json);
    if (status != APP_PACKAGE_OK) return status;
    status = APP_PACKAGE_FORMAT_ERROR;
    uint32_t format, abi, load_bytes = 0;
    const char *kind = string_value(json, "kind");
    bool resources_only = kind && !strcmp(kind, "resources");
    const char *declared_id = string_value(json, "id");
    const char *build = string_value(json, "build_id");
    const char *digest = string_value(json, "files_sha256");
    const char *icon = string_value(json, "icon");
    const char *name = string_value(json, "name");
    const cJSON *icon_item = cJSON_GetObjectItemCaseSensitive(json, "icon");
    const cJSON *libraries = cJSON_GetObjectItemCaseSensitive(json, "libraries");
    const cJSON *lockscreen = cJSON_GetObjectItemCaseSensitive(json, "lockscreen");
    const cJSON *sleep_cover = cJSON_GetObjectItemCaseSensitive(json, "sleep_cover");
    unsigned library_count = 0, library_seen = 0;
    if (requested && !library_name(requested)) goto finish;
    if (libraries)
    {
        if (!cJSON_IsObject(libraries) || resources_only) goto finish;
        const cJSON *item;
        cJSON_ArrayForEach(item, libraries)
        {
            if (library_count == UINT_MAX || !library_name(item->string) ||
                !strcmp(item->string, id) || !positive_integer(libraries, item->string, NULL)) goto finish;
            ++library_count;
            for (const cJSON *previous = libraries->child; previous != item; previous = previous->next)
                if (!strcmp(previous->string, item->string)) goto finish;
        }
    }
    if (requested && !positive_integer(libraries, requested, NULL)) goto finish;
    if (!positive_integer(json, "package_format", &format) || format != EPD_PACKAGE_FORMAT ||
        !positive_integer(json, "abi", &abi) || !positive_integer(json, "version", NULL) ||
        !positive_integer(json, "data_version", NULL) ||
        (!resources_only && !positive_integer(json, "load_bytes", &load_bytes)) ||
        (kind && strcmp(kind, "module") && !resources_only) ||
        !name || !*name || strlen(name) >= 48 || !declared_id || strcmp(declared_id, id) ||
        !hash_text(build) || !hash_text(digest) || (icon_item && !cJSON_IsString(icon_item)) ||
        !cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(json, "settings")) ||
        !cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(json, "background")) ||
        (lockscreen && (!cJSON_IsBool(lockscreen) || (resources_only && cJSON_IsTrue(lockscreen)))) ||
        (sleep_cover && !cJSON_IsBool(sleep_cover)) || !widgets_field_valid(json) ||
        (icon && !relative_path(icon)) || !content_fields_valid(json, resources_only) ||
        !localized_names_valid(json) ||
        (resources_only && (!icon || !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(json, "settings")) ||
                             !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(json, "background"))))) goto finish;
    status = APP_PACKAGE_INCOMPATIBLE;
    if (abi != EPD_APP_ABI) goto finish;
    {
        const cJSON *target_item = cJSON_GetObjectItemCaseSensitive(json, "target");
        if (target_item)
        {
            if (!cJSON_IsString(target_item) || !target_item->valuestring[0] ||
                strlen(target_item->valuestring) >= 48)
            { status = APP_PACKAGE_FORMAT_ERROR; goto finish; }
#ifdef EPD_APP_TARGET
            if (strcmp(target_item->valuestring, EPD_APP_TARGET) != 0)
            { status = APP_PACKAGE_WRONG_TARGET; goto finish; }
#endif
        }
    }
    status = APP_PACKAGE_INTEGRITY_ERROR;
    char path[256], program[RT_NAME_MAX + 4];
    uint64_t actual = 0;
    if (records)
    {
        if (record_count < 2 || strcmp(records[0].name, "app.json") ||
            strcmp(records[1].name, "files.sha256")) goto finish;
        actual = record_count;
        for (uint32_t i = 1; i < record_count; ++i)
        {
            if (!memchr(records[i].name, 0, sizeof(records[i].name)) ||
                !relative_path(records[i].name) || records[i].size > UINT64_MAX - io.total) goto finish;
            io.total += records[i].size;
        }
    }
    else if (all_files)
    {
        struct stat manifest;
        status = file_count(root, 0, &actual, &io.total);
        if (status != APP_PACKAGE_OK) goto finish;
        status = APP_PACKAGE_INTEGRITY_ERROR;
        if (!path_join(path, sizeof(path), root, "app.json")) goto finish;
        if (package_io_stat(path, &manifest) != 0) { status = APP_PACKAGE_IO_ERROR; goto finish; }
        if (manifest.st_size < 0 || (uint64_t)manifest.st_size > io.total) goto finish;
        io.total -= manifest.st_size;
    }
    if (!records)
    {
        io.buffer = epd_app_alloc(EPD_PACKAGE_IO_SIZE, EPD_APP_PSRAM);
        if (!io.buffer) { status = APP_PACKAGE_NO_MEMORY; goto finish; }
    }
    io.progress = progress;
    io.user = user;
    if (progress) progress(0, io.total, user);
    if (!path_join(path, sizeof(path), root, "files.sha256")) goto finish;
    status = file_hash(path, digest, &io);
    if (status != APP_PACKAGE_OK) goto finish;
    status = APP_PACKAGE_INTEGRITY_ERROR;
    FILE *index = package_io_fopen(path, "rb");
    if (!index) { status = APP_PACKAGE_IO_ERROR; goto finish; }
    char line[64 + 2 + EPD_PACKAGE_PATH_MAX + 2], previous[EPD_PACKAGE_PATH_MAX] = {0};
    uint64_t count = 0;
    bool ok = true, has_program = resources_only, has_icon = !icon;
    snprintf(program, sizeof(program), "%s.so", id);
    while (ok && package_io_fgets(line, sizeof(line), index))
    {
        size_t length = strlen(line);
        if (length < 68 || line[length - 1] != '\n' || line[64] != ' ' || line[65] != ' ')
        { ok = false; break; }
        line[length - 1] = 0;
        line[64] = 0;
        const char *name = line + 66;
        ok = count < UINT64_MAX - 2 && hash_text(line) && relative_path(name) &&
             strcmp(previous, name) < 0 && strcmp(name, "app.json") && strcmp(name, "files.sha256") &&
             path_join(path, sizeof(path), root, name);
        if (!ok) break;
        ++count;
        size_t name_length = strlen(name);
        if (name_length >= sizeof(previous)) { ok = false; break; }
        memcpy(previous, name, name_length + 1);
        bool is_program = !strcmp(name, program);
        const char *selected_library = NULL;
        uint32_t library_bytes = 0;
        const cJSON *item;
        cJSON_ArrayForEach(item, libraries)
        {
            char filename[32];
            snprintf(filename, sizeof(filename), "codecs/%s.so", item->string);
            if (!strcmp(name, filename))
            {
                selected_library = item->string;
                library_bytes = (uint32_t)item->valuedouble;
                /* Unique manifest names and sorted unique file paths ensure
                 * that each declared library contributes exactly once. */
                ++library_seen;
                break;
            }
        }
        if (resources_only && strcmp(name, icon) && strncmp(name, "res/", 4))
        { ok = false; break; }
        bool check_library = selected_library && (all_files ||
                             (requested && !strcmp(requested, selected_library)));
        if (all_files || (is_program && !requested) || check_library) {
            app_package_status_t checked = file_hash(path, line, &io);
            ok = checked == APP_PACKAGE_OK;
            if (!ok) { status = checked; break; }
        }
        if (is_program)
        {
            has_program = true;
            ok = !resources_only && ok;
            if (ok && !requested) {
                app_package_status_t checked = elf_valid(path, load_bytes, load_peak);
                ok = checked == APP_PACKAGE_OK;
                if (!ok) { status = checked; break; }
            }
        }
        if (ok && check_library) {
            app_package_status_t checked = elf_valid(path, library_bytes,
                requested && !strcmp(requested, selected_library) ? load_peak : NULL);
            ok = checked == APP_PACKAGE_OK;
            if (!ok) { status = checked; break; }
        }
        if (icon && !strcmp(name, icon)) has_icon = true;
    }
    if (ferror(index)) { status = APP_PACKAGE_IO_ERROR; ok = false; }
    ok = ok && has_program && has_icon &&
         library_seen == library_count;
    if (package_io_fclose(index) != 0 && ok) { status = APP_PACKAGE_IO_ERROR; ok = false; }
    if (ok && all_files) ok = actual == count + 2 && io.completed == io.total &&
                             (!records || io.next == record_count);
    if (ok) status = APP_PACKAGE_OK;
finish:
    epd_app_free(io.buffer);
    epd_json_delete(json);
    return status;
}

static app_package_status_t verify_cached(const char *root, const char *id, const char *library,
                                          size_t *load_peak)
{
    if (load_peak) *load_peak = 0;
    app_package_revision_t before, after;
    if (!app_package_revision(root, id, library, &before)) return APP_PACKAGE_IO_ERROR;
    int resident = app_module_verified(root, id, library, load_peak);
    if (resident) return resident > 0 ? APP_PACKAGE_OK : APP_PACKAGE_IO_ERROR;
    bool hit = false;
    size_t cached_peak = 0;
    rt_base_t level = rt_hw_interrupt_disable();
    for (unsigned i = 0; i < sizeof(verification_cache) / sizeof(verification_cache[0]); ++i)
    {
        verification_cache_t *cached = &verification_cache[i];
        if (cached->valid && !strcmp(cached->root, root) && !strcmp(cached->id, id) &&
            !strcmp(cached->library, library ? library : "") &&
            !memcmp(&cached->revision, &before, sizeof(before)))
        {
            cached_peak = cached->peak;
            hit = true;
            break;
        }
    }
    rt_hw_interrupt_enable(level);
    if (hit)
    {
        if (!app_package_revision(root, id, library, &after) || memcmp(&before, &after, sizeof(before)))
            return APP_PACKAGE_IO_ERROR;
        if (load_peak) *load_peak = cached_peak;
        return APP_PACKAGE_OK;
    }
    size_t peak = 0;
    app_package_status_t status = package_verify(root, id, false, library, &peak, NULL, NULL, NULL, 0);
    if (status != APP_PACKAGE_OK) return status;
    if (!app_package_revision(root, id, library, &after) || memcmp(&before, &after, sizeof(before)))
        return APP_PACKAGE_IO_ERROR;
    if (status == APP_PACKAGE_OK)
    {
        verification_cache_t cached = {0};
        strcpy(cached.root, root); strcpy(cached.id, id);
        strcpy(cached.library, library ? library : "");
        cached.revision = after; cached.peak = peak; cached.valid = true;
        level = rt_hw_interrupt_disable();
        verification_cache[verification_next++ % 8] = cached;
        rt_hw_interrupt_enable(level);
        if (load_peak) *load_peak = peak;
    }
    return status;
}

app_package_status_t app_package_verify(const char *root, const char *id, bool all_files,
                                        size_t *load_peak)
{
    if (load_peak) *load_peak = 0;
    return all_files ? package_verify(root, id, true, NULL, load_peak, NULL, NULL, NULL, 0) :
                      verify_cached(root, id, NULL, load_peak);
}

app_package_status_t app_package_verify_progress(const char *root, const char *id,
                                                app_package_progress_t progress, void *user)
{
    return package_verify(root, id, true, NULL, NULL, progress, user, NULL, 0);
}

app_package_status_t app_package_verify_extracted(const char *root, const char *id,
                                                  const app_package_record_t *records, uint32_t count)
{
    if (!records || count < 2 || !memchr(records[0].name, 0, sizeof(records[0].name)) ||
        !memchr(records[1].name, 0, sizeof(records[1].name))) return APP_PACKAGE_FORMAT_ERROR;
    return package_verify(root, id, true, NULL, NULL, NULL, NULL, records, count);
}

app_package_status_t app_package_verify_library(const char *root, const char *id,
                                               const char *name, size_t *load_peak)
{
    if (load_peak) *load_peak = 0;
    return name ? verify_cached(root, id, name, load_peak) : APP_PACKAGE_FORMAT_ERROR;
}

static bool read_at_exact(int fd, uint32_t offset, void *buffer, size_t size)
{
    if (package_io_lseek(fd, (off_t)offset, SEEK_SET) != (off_t)offset) return false;
    unsigned char *p = buffer;
    size_t done = 0;
    while (done < size)
    {
        int n = package_io_read(fd, p + done, size - done);
        if (n <= 0) return false;
        done += (size_t)n;
    }
    return true;
}

static bool read_cstr_at(int fd, uint32_t table_off, uint32_t table_size,
                         uint32_t name_off, char *out, size_t cap)
{
    if (!cap || name_off >= table_size) return false;
    uint32_t avail = table_size - name_off;
    size_t want = avail < cap ? (size_t)avail : cap;
    if (package_io_lseek(fd, (off_t)(table_off + name_off), SEEK_SET) != (off_t)(table_off + name_off))
        return false;
    size_t done = 0;
    while (done < want)
    {
        int n = package_io_read(fd, out + done, want - done);
        if (n <= 0) break;
        for (int i = 0; i < n; ++i)
            if (out[done + (size_t)i] == '\0') return true;
        done += (size_t)n;
    }
    out[cap - 1] = '\0';
    return done > 0 && memchr(out, '\0', done) != NULL;
}

static bool private_memory_import(const char *name)
{
    static const char *const blocked[] = {
        "epd_memory_init", "epd_memory_owner_create",
        "epd_memory_credit_request", "epd_memory_credit_get",
        "epd_memory_credit_end", "epd_memory_credit_cancel",
        "epd_memory_credit_current", "epd_memory_credit_trim",
        "epd_memory_credit_expand", "epd_memory_credit_suspend",
        "epd_memory_credit_resume_commit", "epd_memory_credit_replace_prepare",
        "epd_memory_credit_share_prepare", "epd_memory_credit_commit",
        "epd_memory_association_change", "epd_memory_association_batch",
        "epd_memory_credit_associate", "epd_memory_credit_share_commit",
        "epd_memory_credit_abort",
        "epd_memory_scope_create_trusted", "epd_memory_owner_retain_trusted",
        "epd_memory_owner_release_trusted", "epd_memory_owner_enter_trusted",
        "epd_memory_owner_leave_trusted", "epd_memory_owner_close_trusted",
        "epd_memory_owner_is_current_account",
        "epd_activity_work_enter_trusted", "epd_activity_work_leave_trusted",
        "rt_thread_mem_context_set", "rt_memheap_owner_transfer",
        "rt_memheap_owner_transfer_try", "epd_memory_block_transfer_try_trusted",
    };
    for (unsigned i = 0; i < sizeof(blocked) / sizeof(blocked[0]); ++i)
        if (!strcmp(name, blocked[i])) return true;
    return false;
}

static bool firmware_symbol_exported(const char *name)
{
#if defined(EPD_HOST_SYMBOL_RESOLVER)
    return EPD_HOST_SYMBOL_RESOLVER(name);
#elif defined(RT_USING_MODULE) && !defined(EPD_HOST_TEST) && defined(__GNUC__) && !defined(__CC_ARM)
    extern int __rtmsymtab_start;
    extern int __rtmsymtab_end;
    const struct rt_module_symtab *begin = (const struct rt_module_symtab *)&__rtmsymtab_start;
    const struct rt_module_symtab *end = (const struct rt_module_symtab *)&__rtmsymtab_end;
    for (const struct rt_module_symtab *it = begin; it != end; ++it)
        if (it->name && strcmp(it->name, name) == 0) return true;
    return false;
#else
    (void)name;
    return true;
#endif
}

static void record_missing(char *missing, size_t cap, const char *name)
{
    if (missing && cap) snprintf(missing, cap, "%s", name ? name : "");
}

/* Streaming low-memory ELF32 import & entry check matching RT-Thread dlelf.c.
 * In dlelf.c, every SHT_REL entry referencing st_shndx==0 && bind!=STB_LOCAL
 * (including STB_WEAK) must resolve in the firmware RTM symbol table. */
static app_package_status_t elf_check_imports(const char *path, bool is_main, bool require_bg,
                                              char *missing, size_t missing_cap)
{
    int fd = package_io_open(path, O_RDONLY);
    if (fd < 0) return APP_PACKAGE_IO_ERROR;
    struct stat st;
    app_package_status_t status = APP_PACKAGE_IO_ERROR;
    unsigned char header[52];
    if (package_io_fstat(fd, &st) != 0) goto done;
    status = APP_PACKAGE_INTEGRITY_ERROR;
    if (st.st_size < 52) goto done;
    if (!read_at_exact(fd, 0, header, sizeof(header))) { status = APP_PACKAGE_IO_ERROR; goto done; }
    if (memcmp(header, "\177ELF\1\1\1", 7) || get_u16(header + 16) != 3 || get_u16(header + 18) != 40)
        goto done;
    uint32_t shoff = get_u32(header + 32);
    unsigned shentsize = get_u16(header + 46);
    unsigned shnum = get_u16(header + 48);
#if !defined(RT_USING_MODULE) && !defined(EPD_HOST_SYMBOL_RESOLVER)
    /* Minimal host fixtures omit section headers when testing installer transactions. */
    if (!shoff && !shnum) { status = APP_PACKAGE_OK; goto done; }
#endif
    if (shentsize != 40 || !shnum || shnum > 128 ||
        (uint64_t)shoff + (uint64_t)shnum * shentsize > (uint64_t)st.st_size)
        goto done;

    bool has_app_main = !is_main, has_app_info = !is_main, has_bg = !is_main || !require_bg;
    for (unsigned idx = 0; idx < shnum; ++idx)
    {
        unsigned char sh[40];
        if (!read_at_exact(fd, shoff + idx * 40u, sh, sizeof(sh)))
        { status = APP_PACKAGE_IO_ERROR; goto done; }
        uint32_t sh_type = get_u32(sh + 4);
        uint32_t sh_offset = get_u32(sh + 16);
        uint32_t sh_size = get_u32(sh + 20);
        uint32_t sh_link = get_u32(sh + 24);
        if (sh_type != 8u /* SHT_NOBITS */ && (uint64_t)sh_offset + sh_size > (uint64_t)st.st_size) goto done;

        if (sh_type == 9u /* SHT_REL */)
        {
            if (sh_link >= shnum) goto done;
            unsigned char sym_sh[40], str_sh[40];
            if (!read_at_exact(fd, shoff + sh_link * 40u, sym_sh, sizeof(sym_sh)))
            { status = APP_PACKAGE_IO_ERROR; goto done; }
            uint32_t sym_off = get_u32(sym_sh + 16), sym_size = get_u32(sym_sh + 20);
            uint32_t str_idx = get_u32(sym_sh + 24);
            if (str_idx >= shnum || (uint64_t)sym_off + sym_size > (uint64_t)st.st_size) goto done;
            if (!read_at_exact(fd, shoff + str_idx * 40u, str_sh, sizeof(str_sh)))
            { status = APP_PACKAGE_IO_ERROR; goto done; }
            uint32_t str_off = get_u32(str_sh + 16), str_size = get_u32(str_sh + 20);
            if ((uint64_t)str_off + str_size > (uint64_t)st.st_size) goto done;

            unsigned char rel_buf[512]; /* 64 x 8-byte Elf32_Rel */
            uint32_t rel_pos = 0;
            while (rel_pos + 8u <= sh_size)
            {
                uint32_t avail = sh_size - rel_pos;
                uint32_t chunk = avail > sizeof(rel_buf) ? (uint32_t)sizeof(rel_buf) : avail;
                chunk -= chunk % 8u;
                if (!read_at_exact(fd, sh_offset + rel_pos, rel_buf, chunk))
                { status = APP_PACKAGE_IO_ERROR; goto done; }
                for (uint32_t off = 0; off < chunk; off += 8u)
                {
                    uint32_t r_info = get_u32(rel_buf + off + 4u);
                    uint32_t sym_idx = r_info >> 8;
                    if ((uint64_t)sym_idx * 16u + 16u > sym_size) goto done;
                    unsigned char sym[16];
                    if (!read_at_exact(fd, sym_off + sym_idx * 16u, sym, sizeof(sym)))
                    { status = APP_PACKAGE_IO_ERROR; goto done; }
                    uint16_t st_shndx = (uint16_t)get_u16(sym + 14u);
                    unsigned char bind = (unsigned char)(sym[12] >> 4);
                    if (st_shndx == 0 && bind != 0 /* !STB_LOCAL; includes STB_WEAK */)
                    {
                        uint32_t st_name = get_u32(sym);
                        char sym_name[64];
                        if (!read_cstr_at(fd, str_off, str_size, st_name, sym_name, sizeof(sym_name)))
                            goto done;
                        if (private_memory_import(sym_name) || !firmware_symbol_exported(sym_name))
                        {
                            record_missing(missing, missing_cap, sym_name);
                            status = APP_PACKAGE_MISSING_IMPORT;
                            goto done;
                        }
                    }
                }
                rel_pos += chunk;
            }
        }
        else if (is_main && sh_type == 11u /* SHT_DYNSYM */)
        {
            if (sh_link >= shnum) goto done;
            unsigned char str_sh[40];
            if (!read_at_exact(fd, shoff + sh_link * 40u, str_sh, sizeof(str_sh)))
            { status = APP_PACKAGE_IO_ERROR; goto done; }
            uint32_t str_off = get_u32(str_sh + 16), str_size = get_u32(str_sh + 20);
            if ((uint64_t)str_off + str_size > (uint64_t)st.st_size) goto done;

            unsigned char sym_buf[512]; /* 32 x 16-byte Elf32_Sym */
            uint32_t pos = 0;
            while (pos + 16u <= sh_size)
            {
                uint32_t avail = sh_size - pos;
                uint32_t chunk = avail > sizeof(sym_buf) ? (uint32_t)sizeof(sym_buf) : avail;
                chunk -= chunk % 16u;
                if (!read_at_exact(fd, sh_offset + pos, sym_buf, chunk))
                { status = APP_PACKAGE_IO_ERROR; goto done; }
                for (uint32_t off = 0; off < chunk; off += 16u)
                {
                    const unsigned char *sym = sym_buf + off;
                    uint16_t st_shndx = (uint16_t)get_u16(sym + 14u);
                    unsigned char bind = (unsigned char)(sym[12] >> 4);
                    unsigned char stype = (unsigned char)(sym[12] & 0x0fu);
                    if (st_shndx != 0 && bind == 1u /* STB_GLOBAL */ && (stype == 1u || stype == 2u))
                    {
                        char sym_name[64];
                        if (read_cstr_at(fd, str_off, str_size, get_u32(sym), sym_name, sizeof(sym_name)))
                        {
                            if (!strcmp(sym_name, "app_main")) has_app_main = true;
                            else if (!strcmp(sym_name, "epd_app_info")) has_app_info = true;
                            else if (!strcmp(sym_name, "epd_app_background")) has_bg = true;
                        }
                    }
                }
                pos += chunk;
            }
        }
    }
    if (!has_app_main) { record_missing(missing, missing_cap, "app_main"); status = APP_PACKAGE_MISSING_IMPORT; goto done; }
    if (!has_app_info) { record_missing(missing, missing_cap, "epd_app_info"); status = APP_PACKAGE_MISSING_IMPORT; goto done; }
    if (!has_bg) { record_missing(missing, missing_cap, "epd_app_background"); status = APP_PACKAGE_MISSING_IMPORT; goto done; }
    status = APP_PACKAGE_OK;
done:
    if (package_io_close(fd) != 0 && status == APP_PACKAGE_OK) status = APP_PACKAGE_IO_ERROR;
    return status;
}

app_package_status_t app_package_check_imports(const char *root, const char *id,
                                               char *missing, size_t missing_capacity)
{
    if (missing && missing_capacity) missing[0] = '\0';
    if (!root || !id || !*id) return APP_PACKAGE_FORMAT_ERROR;
    cJSON *json = NULL;
    app_package_status_t status = manifest_read(root, &json);
    if (status != APP_PACKAGE_OK) return status;
    const char *kind = string_value(json, "kind");
    if (kind && !strcmp(kind, "resources"))
    {
        epd_json_delete(json);
        return APP_PACKAGE_OK;
    }
    bool require_bg = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "background"));
    char path[256], name[RT_NAME_MAX + 12];
    snprintf(name, sizeof(name), "%s.so", id);
    if (!path_join(path, sizeof(path), root, name))
    {
        epd_json_delete(json);
        return APP_PACKAGE_FORMAT_ERROR;
    }
    status = elf_check_imports(path, true, require_bg, missing, missing_capacity);
    if (status == APP_PACKAGE_OK)
    {
        const cJSON *libraries = cJSON_GetObjectItemCaseSensitive(json, "libraries");
        const cJSON *item;
        cJSON_ArrayForEach(item, libraries)
        {
            if (!item->string || !library_name(item->string)) { status = APP_PACKAGE_FORMAT_ERROR; break; }
            snprintf(name, sizeof(name), "codecs/%s.so", item->string);
            if (!path_join(path, sizeof(path), root, name)) { status = APP_PACKAGE_FORMAT_ERROR; break; }
            status = elf_check_imports(path, false, false, missing, missing_capacity);
            if (status != APP_PACKAGE_OK) break;
        }
    }
    epd_json_delete(json);
    return status;
}

const char *app_package_error(app_package_status_t status)
{
    switch (status)
    {
    case APP_PACKAGE_OK: return "ok";
    case APP_PACKAGE_FORMAT_ERROR: return "manifest format";
    case APP_PACKAGE_INCOMPATIBLE: return "firmware profile";
    case APP_PACKAGE_WRONG_TARGET: return "wrong device target";
    case APP_PACKAGE_MISSING_IMPORT: return "missing firmware symbol";
    case APP_PACKAGE_MISSING:
    case APP_PACKAGE_IO_ERROR: return "file access";
    case APP_PACKAGE_NO_MEMORY: return "out of memory";
    default: return "file integrity or ELF layout";
    }
}
