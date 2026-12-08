#include "storage_internal.h"
#include "wallpaper.h"
#include "app_service_internal.h"
#include "storage_file.h"
#include "system_reset_guard.h"
#include "epd_memory.h"
#include "epd_image.h"
#include "../ui/platform/epd_gray_enhance.h"
#include "mem_section.h"
#include "epd_activity_work.h"
#include "epd_resource_runtime.h"
#include "icons/ui_icons.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/misc/cache/instance/lv_image_header_cache.h"
#include "../../modules/common/image/raster.h"
#include <dfs_posix.h>
#include <errno.h>
#include <string.h>
#include <strings.h>
#include "wallpaper_builtin.inc"

#define WALLPAPER_PATH STORAGE_FLASH_ROOT "/system/wallpaper.bin"
#define COVER_SOURCE_PATH STORAGE_FLASH_ROOT "/system/cover_source.txt"
#define COVER_DIR STORAGE_FLASH_ROOT "/system/covers"
#define WALLPAPER_SERVICE "wallpap"
#define FOLDER_MAGIC "EPD-WPF1\n"
#define WALLPAPER_ELZ4_MAGIC 0x345A4C45u /* "ELZ4" little-endian */
#define WALLPAPER_ELZ4_WIN 2048u         /* SF32LB57X EZIP sliding window limit */
_Static_assert(sizeof(WALLPAPER_SERVICE) <= RT_NAME_MAX, "wallpaper service name exceeds RT_NAME_MAX");

typedef enum { JOB_LOAD, JOB_IMPORT, JOB_DEFAULT, JOB_FOLDER, JOB_ROTATE, JOB_PUBLISH_COVER } job_kind_t;
/* A compressed stream contains this header followed by packed 16-level pixels. */
typedef struct { uint32_t custom, width, height; } wallpaper_record_t;
/* Offset +8 starts at [lz4_size][raw LZ4 block] for zero-copy 4B-aligned EZIP input. */
typedef struct { uint32_t magic, raw_size, lz4_size; } wallpaper_elz4_header_t;
typedef struct
{
    uint8_t *compressed;
    size_t size;
} wallpaper_image_t;
typedef struct { lv_image_dsc_t image; void *allocation; } wallpaper_bitmap_t;
typedef struct { char path[STORAGE_PATH_MAX], current[256]; } wallpaper_folder_t;
L2_RET_BSS_SECT_BEGIN(wallpaper_state)
static wallpaper_status_t state L2_RET_BSS_SECT(wallpaper_state);
static wallpaper_image_t *selected L2_RET_BSS_SECT(wallpaper_state);
static wallpaper_image_t *selected_cover L2_RET_BSS_SECT(wallpaper_state);
static char cover_source[32] L2_RET_BSS_SECT(wallpaper_state);
static wallpaper_folder_t *rotation L2_RET_BSS_SECT(wallpaper_state);
static bool rotation_ready L2_RET_BSS_SECT(wallpaper_state);
static bool rotation_attempted L2_RET_BSS_SECT(wallpaper_state);
static uint32_t rotation_session L2_RET_BSS_SECT(wallpaper_state);
static unsigned display_width L2_RET_BSS_SECT(wallpaper_state);
static unsigned display_height L2_RET_BSS_SECT(wallpaper_state);
L2_RET_BSS_SECT_END
static bool wallpaper_initialized;
static struct
{
    job_kind_t kind;
    char path[STORAGE_PATH_MAX];
    char cover_id[32];
    uint32_t session;
    bool card, accepted, success;
    rt_err_t error;
    wallpaper_image_t *image;
    wallpaper_image_t *cover;
    wallpaper_folder_t *folder;
    epd_activity_work_t *work;
    epd_service_t *service;
    epd_memory_owner_t image_owner;
} job;

static void image_wake(void *unused)
{
    (void)unused;
    rt_base_t level = rt_hw_interrupt_disable();
    if (job.service) epd_service_wake(job.service);
    rt_hw_interrupt_enable(level);
}

static void *image_alloc(size_t bytes)
{
    if (epd_resource_context_reserve(EPD_MEMORY_REGION_HCPU_PSRAM,
        epd_app_allocation_peak(bytes)) != EPD_RESOURCE_OK) return NULL;
    return epd_app_alloc(bytes, EPD_APP_PSRAM);
}

static void image_work_close(void)
{
    epd_activity_work_close(job.work);
    job.work = NULL;
    if (job.image_owner != EPD_MEMORY_OWNER_INVALID) {
        epd_resource_runtime_close_owner(job.image_owner);
        epd_memory_owner_close_trusted(job.image_owner);
        epd_memory_owner_release_trusted(job.image_owner);
        job.image_owner = EPD_MEMORY_OWNER_INVALID;
    }
}

static bool image_work_open(void)
{
    /* Resident settings have no dynamic-module PAGE. The accepted UI import
     * owns this foreground binding until its final file access has ended. */
    job.image_owner = epd_memory_scope_create_trusted(epd_memory_owner_current(), EPD_MEMORY_SCOPE_PAGE);
    if (job.image_owner == EPD_MEMORY_OWNER_INVALID) return false;
    epd_memory_owner_t previous = epd_memory_owner_enter_trusted(job.image_owner);
    if (previous != EPD_MEMORY_OWNER_INVALID) {
        if (epd_resource_runtime_page_state(job.image_owner, job.image_owner, true) == EPD_RESOURCE_OK)
            job.work = epd_activity_work_queue(EPD_RESOURCE_INTERACTIVE, 0,
                epd_app_allocation_peak(4096), epd_resource_file_io_peak(STORAGE_PATH_MAX), image_wake, NULL);
        epd_memory_owner_leave_trusted(previous);
    }
    if (job.work) return true;
    image_work_close();
    return false;
}

static void image_release(wallpaper_image_t *image)
{
    if (!image) return;
    epd_app_free(image->compressed);
    epd_app_free(image);
}

static bool cancelled(void *context)
{
    return epd_service_cancelled(context) || !system_reset_write_allowed() ||
        (job.card && (!storage_session_valid(STORAGE_SD, job.session) || storage_release_requested()));
}

static bool wallpaper_path_valid(const char *path)
{
    if (!path || !*path || strlen(path) >= STORAGE_PATH_MAX) return false;
    return !strcmp(path, STORAGE_FLASH_ROOT) || !strcmp(path, STORAGE_SD_ROOT) ||
        !strncmp(path, STORAGE_FLASH_ROOT "/", sizeof(STORAGE_FLASH_ROOT)) ||
        !strncmp(path, STORAGE_SD_ROOT "/", sizeof(STORAGE_SD_ROOT));
}

static size_t record_size(void)
{
    return sizeof(wallpaper_record_t) + ((size_t)display_width * display_height + 1u) / 2u;
}

static bool dimensions_valid(int32_t width, int32_t height)
{
    /* LVGL v9 stores width, height and byte stride in 16-bit fields, and
     * data_size in 32 bits. Include row/alignment padding in allocation bounds. */
    if (width <= 0 || height <= 0 || width > UINT16_MAX || height > UINT16_MAX) return false;
    uint64_t stride = ((uint64_t)width + 3u) & ~UINT64_C(3);
    uint64_t bytes = stride * (uint32_t)height;
    uint64_t packed = sizeof(wallpaper_record_t) + ((uint64_t)width * height + 1u) / 2u;
    return stride <= UINT16_MAX && bytes <= UINT32_MAX && bytes <= SIZE_MAX - 31u &&
           packed <= UINT32_MAX && packed <= SIZE_MAX;
}

static bool record_valid(const wallpaper_record_t *record, size_t size)
{
    return size >= sizeof(*record) &&
        ((!record->custom && !record->width && !record->height && size == sizeof(*record)) ||
         (record->custom == 1 && record->width == display_width && record->height == display_height &&
          size == record_size()));
}

static size_t elz4_compress_bound(size_t size)
{
    return sizeof(wallpaper_elz4_header_t) + size + (size / 255u) + 16u;
}

static bool cover_id_valid(const char *id)
{
    if (!id || !*id || strlen(id) >= sizeof(cover_source)) return false;
    for (const char *p = id; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-'))
            return false;
    return true;
}

static bool cover_file_path(const char *id, char *out, size_t cap)
{
    if (!cover_id_valid(id)) return false;
    int n = snprintf(out, cap, COVER_DIR "/%s.elz4", id);
    return n > 0 && (size_t)n < cap;
}

static bool cover_auto_activates(const char *id)
{
    /* All apps (including "books") now publish sleep covers only on explicit user action. */
    return id && id[0];
}

static size_t lz4_compress_win2k_buf(const uint8_t *src, size_t src_len, uint8_t *dst,
                                     size_t dst_cap, uint32_t *hash_tab)
{
    memset(hash_tab, 0, 512u * sizeof(*hash_tab));
    size_t ip = 0, anchor = 0, op = 0;
    size_t mflimit = src_len >= 12u ? src_len - 12u : 0;
    size_t match_limit = src_len >= 5u ? src_len - 5u : 0;

    while (ip <= mflimit && src_len >= 12u)
    {
        uint32_t v;
        memcpy(&v, src + ip, sizeof(v));
        uint32_t h = (v * 2654435761u) >> 23;
        size_t ref = hash_tab[h];
        hash_tab[h] = (uint32_t)ip;

        if (ref < ip && ip - ref <= WALLPAPER_ELZ4_WIN && memcmp(src + ref, src + ip, 4u) == 0)
        {
            size_t match_len = 4u;
            while (ip + match_len < match_limit && match_len < 65520u &&
                   src[ref + match_len] == src[ip + match_len])
                ++match_len;

            size_t lit_len = ip - anchor;
            size_t ml = match_len - 4u;
            size_t need = 1u + (lit_len >= 15u ? (lit_len - 15u) / 255u + 1u : 0u) + lit_len +
                          2u + (ml >= 15u ? (ml - 15u) / 255u + 1u : 0u);
            if (op + need > dst_cap) return 0;

            dst[op++] = (uint8_t)(((lit_len < 15u ? lit_len : 15u) << 4) | (ml < 15u ? ml : 15u));
            if (lit_len >= 15u)
            {
                size_t rem = lit_len - 15u;
                while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
                dst[op++] = (uint8_t)rem;
            }
            if (lit_len)
            {
                memcpy(dst + op, src + anchor, lit_len);
                op += lit_len;
            }
            uint32_t dist = (uint32_t)(ip - ref);
            dst[op++] = (uint8_t)(dist & 0xFFu);
            dst[op++] = (uint8_t)((dist >> 8) & 0xFFu);
            if (ml >= 15u)
            {
                size_t rem = ml - 15u;
                while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
                dst[op++] = (uint8_t)rem;
            }
            ip += match_len;
            anchor = ip;
        }
        else
        {
            ++ip;
        }
    }

    size_t last_lit = src_len - anchor;
    size_t tail_need = 1u + (last_lit >= 15u ? (last_lit - 15u) / 255u + 1u : 0u) + last_lit;
    if (op + tail_need > dst_cap) return 0;
    dst[op++] = (uint8_t)((last_lit < 15u ? last_lit : 15u) << 4);
    if (last_lit >= 15u)
    {
        size_t rem = last_lit - 15u;
        while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
        dst[op++] = (uint8_t)rem;
    }
    if (last_lit)
    {
        memcpy(dst + op, src + anchor, last_lit);
        op += last_lit;
    }
    return op;
}

static size_t lz4_compress_win2k(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap)
{
    uint32_t *hash_tab = image_alloc(512u * sizeof(*hash_tab));
    if (!hash_tab) return 0;
    size_t op = lz4_compress_win2k_buf(src, src_len, dst, dst_cap, hash_tab);
    epd_app_free(hash_tab);
    return op;
}

static bool lz4_decompress_block(const uint8_t *src, size_t src_len, uint8_t *dst,
                                 size_t dst_cap, size_t *out_len)
{
    size_t ip = 0, op = 0;
    while (ip < src_len)
    {
        uint8_t token = src[ip++];
        size_t lit_len = token >> 4;
        if (lit_len == 15u)
        {
            uint8_t s;
            do
            {
                if (ip >= src_len) return false;
                s = src[ip++];
                lit_len += s;
            } while (s == 255u);
        }
        if (lit_len > src_len - ip || lit_len > dst_cap - op) return false;
        if (lit_len)
        {
            memcpy(dst + op, src + ip, lit_len);
            ip += lit_len;
            op += lit_len;
        }
        if (ip >= src_len) break;
        if (src_len - ip < 2u) return false;
        size_t offset = (size_t)src[ip] | ((size_t)src[ip + 1u] << 8);
        ip += 2u;
        if (offset == 0 || offset > op) return false;
        size_t match_len = (token & 15u) + 4u;
        if ((token & 15u) == 15u)
        {
            uint8_t s;
            do
            {
                if (ip >= src_len) return false;
                s = src[ip++];
                match_len += s;
            } while (s == 255u);
        }
        if (match_len > dst_cap - op) return false;
        for (size_t i = 0; i < match_len; ++i)
            dst[op + i] = dst[op - offset + i];
        op += match_len;
    }
    *out_len = op;
    return true;
}

static wallpaper_image_t *compress_record(const wallpaper_record_t *record, size_t size)
{
    wallpaper_image_t *image = image_alloc(sizeof(*image));
    if (!image) return NULL;
    memset(image, 0, sizeof(*image));
    size_t capacity = elz4_compress_bound(size);
    uint8_t *temporary = image_alloc(capacity);
    bool ok = false;
    if (temporary)
    {
        size_t lz4_len = lz4_compress_win2k((const uint8_t *)record, size,
                                            temporary + sizeof(wallpaper_elz4_header_t),
                                            capacity - sizeof(wallpaper_elz4_header_t));
        if (lz4_len > 0)
        {
            wallpaper_elz4_header_t hdr = {
                .magic = WALLPAPER_ELZ4_MAGIC,
                .raw_size = (uint32_t)size,
                .lz4_size = (uint32_t)lz4_len
            };
            memcpy(temporary, &hdr, sizeof(hdr));
            image->size = sizeof(hdr) + lz4_len;
            ok = true;
        }
    }
    if (ok) image->compressed = image_alloc(image->size);
    if (image->compressed) memcpy(image->compressed, temporary, image->size);
    epd_app_free(temporary);
    if (!image->compressed) { image_release(image); return NULL; }
    return image;
}

static bool decompress_elz4(const uint8_t *input, size_t input_size,
                            uint8_t *output, size_t capacity, size_t *size)
{
    if (input_size < sizeof(wallpaper_elz4_header_t))
        return false;
    wallpaper_elz4_header_t hdr;
    memcpy(&hdr, input, sizeof(hdr));
    if (hdr.magic != WALLPAPER_ELZ4_MAGIC || hdr.raw_size > capacity ||
        (size_t)hdr.lz4_size != input_size - sizeof(hdr))
        return false;
    /* Decode in software rather than hardware EZIP LZ4: SF32LB57X EZIP LZ4
     * silently corrupts repeating non-4B-aligned offsets (such as 684px/2=342B
     * poster rows) and >64KB matches while still reporting HAL_OK. Software LZ4
     * verifies exact output length and takes ~2 ms during sleep entry. */
    return lz4_decompress_block(input + sizeof(hdr), hdr.lz4_size,
                                output, capacity, size) &&
           *size == hdr.raw_size;
}

static bool decompress_record(const wallpaper_image_t *image, wallpaper_record_t *record,
                              size_t capacity, size_t *size)
{
    return decompress_elz4(image->compressed, image->size, (uint8_t *)record, capacity, size) &&
           record_valid(record, *size);
}

/* Decode only for a visible wallpaper view directly into native L8 (GRAY8)
 * so EPIC can overwrite the display buffer with zero alpha blending. */
static wallpaper_bitmap_t *bitmap_create(const wallpaper_image_t *image)
{
    wallpaper_bitmap_t *bitmap = epd_app_alloc(sizeof(*bitmap), EPD_APP_PSRAM);
    if (!bitmap) return NULL;
    memset(bitmap, 0, sizeof(*bitmap));
    unsigned width = image ? display_width : DEFAULT_WALLPAPER_WIDTH;
    unsigned height = image ? display_height : DEFAULT_WALLPAPER_HEIGHT;
    unsigned stride = RT_ALIGN(width, 4);
    size_t bytes = (size_t)stride * height;
    size_t capacity = RT_ALIGN(bytes, 32);
    bitmap->allocation = epd_app_alloc(capacity + 31u, EPD_APP_PSRAM);
    if (!bitmap->allocation) { epd_app_free(bitmap); return NULL; }
    uint8_t *data = (uint8_t *)RT_ALIGN((uintptr_t)bitmap->allocation, 32);
    memset(data, 0xFF, bytes);
    size_t size;
    size_t packed = (size_t)(DEFAULT_WALLPAPER_WIDTH / 8u) * DEFAULT_WALLPAPER_HEIGHT;
    bool decoded = false;
    if (image)
    {
        wallpaper_record_t *record = (wallpaper_record_t *)data;
        decoded = decompress_record(image, record, capacity, &size) && record->custom == 1;
    }
    else
    {
        decoded = decompress_elz4(default_wallpaper_data, sizeof(default_wallpaper_data),
                                  data, capacity, &size) && size == packed;
    }
    if (!decoded)
    { epd_app_free(bitmap->allocation); epd_app_free(bitmap); return NULL; }
    /* Save the first 12 packed bytes (24 pixels) on stack so backwards in-place
     * expansion from data[12 + index/2] -> data[y * stride + x] never overlaps. */
    uint8_t head[sizeof(wallpaper_record_t)];
    if (image) memcpy(head, data + sizeof(wallpaper_record_t), sizeof(head));
    for (unsigned y = height; y-- > 0;)
    {
        uint8_t *row = data + (size_t)y * stride;
        for (unsigned x = width; x-- > 0;)
        {
            size_t index = (size_t)y * width + x;
            if (image)
            {
                uint8_t byte = index < sizeof(head) * 2u ? head[index / 2u] : data[sizeof(wallpaper_record_t) + index / 2u];
                unsigned gray = (byte >> (index % 2u ? 0 : 4)) & 15u;
                row[x] = (uint8_t)(gray * 17u);
            }
            else row[x] = data[index / 8u] & (0x80u >> (index % 8u)) ? 255u : 0u;
        }
        memset(row + width, 0xff, stride - width);
    }
    bitmap->image.header.magic = LV_IMAGE_HEADER_MAGIC;
    bitmap->image.header.cf = LV_COLOR_FORMAT_L8;
    bitmap->image.header.w = width;
    bitmap->image.header.h = height;
    bitmap->image.header.stride = stride;
    bitmap->image.data = data;
    bitmap->image.data_size = bytes;
    lv_draw_buf_t buffer = {.data = data, .data_size = bytes};
    epd_app_clean_draw_buffer(&buffer);
    return bitmap;
}

static wallpaper_image_t *load_elz4_file(const char *path)
{
    struct stat st;
    wallpaper_image_t *image = epd_app_alloc(sizeof(*image), EPD_APP_PSRAM);
    if (!image) return NULL;
    memset(image, 0, sizeof(*image));
    storage_lock();
    bool recovered = storage_file_recover(path);
    int fd = recovered ? open(path, O_RDONLY) : -1;
    size_t max_file_size = elz4_compress_bound(record_size());
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
              (uint64_t)st.st_size <= max_file_size;
    if (ok)
    {
        image->size = (size_t)st.st_size;
        image->compressed = epd_app_alloc(image->size, EPD_APP_PSRAM);
        ok = image->compressed != NULL;
        size_t offset = 0;
        while (ok && offset < image->size)
        {
            int count = read(fd, image->compressed + offset, image->size - offset);
            if (count <= 0) ok = false;
            else offset += (size_t)count;
        }
    }
    if (fd >= 0 && close(fd) != 0) ok = false;
    storage_unlock();
    if (!ok) { image_release(image); return NULL; }
    size_t record_cap = RT_ALIGN(record_size(), 32);
    void *record_mem = epd_app_alloc(record_cap + 31u, EPD_APP_PSRAM);
    if (!record_mem) { image_release(image); return NULL; }
    wallpaper_record_t *record = (wallpaper_record_t *)RT_ALIGN((uintptr_t)record_mem, 32);
    size_t size;
    ok = decompress_record(image, record, record_cap, &size) && record->custom == 1;
    epd_app_free(record_mem);
    if (!ok) { image_release(image); return NULL; }
    return image;
}

static void load_cover_config(void)
{
    char buf[sizeof(cover_source)] = {0};
    storage_lock();
    if (storage_file_recover(COVER_SOURCE_PATH))
    {
        int fd = open(COVER_SOURCE_PATH, O_RDONLY);
        if (fd >= 0)
        {
            int n = read(fd, buf, sizeof(buf) - 1);
            if (n > 0)
            {
                buf[n] = '\0';
                while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
                    buf[--n] = '\0';
            }
            close(fd);
        }
    }
    storage_unlock();
    if (cover_id_valid(buf))
    {
        strcpy(job.cover_id, buf);
        char path[STORAGE_PATH_MAX];
        if (cover_file_path(buf, path, sizeof(path)))
            job.cover = load_elz4_file(path);
    }
    else
    {
        job.cover_id[0] = '\0';
        job.cover = NULL;
    }
}

static void load_image(epd_service_t *service)
{
    load_cover_config();
    struct stat st;
    wallpaper_image_t *image = epd_app_alloc(sizeof(*image), EPD_APP_PSRAM);
    if (!image) { job.error = -RT_ENOMEM; return; }
    memset(image, 0, sizeof(*image));
    storage_lock();
    bool recovered = storage_file_recover(WALLPAPER_PATH);
    int fd = recovered ? open(WALLPAPER_PATH, O_RDONLY) : -1;
    bool missing = recovered && fd < 0 && errno == -ENOENT;
    size_t max_file_size = elz4_compress_bound(record_size());
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
              (uint64_t)st.st_size <= max_file_size;
    if (ok)
    {
        image->size = st.st_size;
        image->compressed = epd_app_alloc(image->size, EPD_APP_PSRAM);
        ok = image->compressed != NULL;
        if (!ok) job.error = -RT_ENOMEM;
        size_t offset = 0;
        while (ok && offset < image->size && !cancelled(service))
        {
            int count = read(fd, image->compressed + offset, image->size - offset);
            if (count <= 0) ok = false;
            else offset += (size_t)count;
        }
    }
    if (fd >= 0 && close(fd) != 0) ok = false;
    storage_unlock();
    if (!ok || cancelled(service))
    { image_release(image); job.success = missing && !cancelled(service); return; }
    const size_t marker = sizeof(FOLDER_MAGIC) - 1;
    if (image->size > marker && !memcmp(image->compressed, FOLDER_MAGIC, marker))
    {
        const char *path = (const char *)image->compressed + marker;
        size_t length = image->size - marker;
        if (memchr(path, 0, length) == path + length - 1u && wallpaper_path_valid(path))
        {
            job.folder = epd_app_alloc(sizeof(*job.folder), EPD_APP_PSRAM);
            if (job.folder)
            {
                strcpy(job.folder->path, path);
                job.folder->current[0] = 0;
                job.success = true;
            }
            else job.error = -RT_ENOMEM;
        }
        image_release(image);
        return;
    }
    size_t record_cap = RT_ALIGN(record_size(), 32);
    void *record_mem = epd_app_alloc(record_cap + 31u, EPD_APP_PSRAM);
    if (!record_mem) { image_release(image); job.error = -RT_ENOMEM; return; }
    wallpaper_record_t *record = (wallpaper_record_t *)RT_ALIGN((uintptr_t)record_mem, 32);
    size_t size;
    ok = decompress_record(image, record, record_cap, &size);
    if (!ok || !record->custom) { image_release(image); image = NULL; }
    job.image = image;
    job.success = ok && !cancelled(service);
    epd_app_free(record_mem);
}

static void import_image(epd_service_t *service)
{
    rt_tick_t start = rt_tick_get(), timeout = rt_tick_from_millisecond(500);
    int ready = -1;
    while (!cancelled(service) && (ready = epd_activity_work_ready(job.work)) == 0) {
        rt_tick_t elapsed = rt_tick_get() - start;
        if (elapsed >= timeout) { job.error = -RT_ENOMEM; return; }
        epd_service_wait(service, (rt_int32_t)(timeout - elapsed));
    }
    if (cancelled(service)) return;
    epd_activity_guard_t guard;
    if (ready < 0 || !epd_activity_work_enter(job.work, &guard)) { job.error = -RT_ENOMEM; return; }
    raster_decoder_t decoder = {0};
    decoder.fd = -1;
    decoder.path = job.path;
    decoder.context = service;
    decoder.cancel = cancelled;
    decoder.max_width = display_width;
    decoder.max_height = display_height;
    decoder.background = true;
    decoder.cover = true;
    void *record_mem = NULL;
    wallpaper_record_t *record = NULL;
    if (cancelled(service) || !raster_io_open(&decoder) || !raster_decode(&decoder)) goto done;
    size_t packed_bytes = record_size() - sizeof(*record);
    size_t packed_cap = RT_ALIGN(packed_bytes, 32);
    record_mem = image_alloc(packed_cap + sizeof(*record) + 63u);
    if (!record_mem) { job.error = -RT_ENOMEM; goto done; }
    uint8_t *packed = (uint8_t *)RT_ALIGN((uintptr_t)record_mem + sizeof(*record), 32);
    record = (wallpaper_record_t *)(packed - sizeof(*record));
    *record = (wallpaper_record_t){1, display_width, display_height};
    uint64_t crop_width = (uint64_t)decoder.width << 16;
    uint64_t crop_height = (uint64_t)decoder.height << 16;
    if ((uint64_t)decoder.width * display_height > (uint64_t)decoder.height * display_width)
        crop_width = crop_height * display_width / display_height;
    else crop_height = crop_width * display_height / display_width;
    unsigned cw = (unsigned)((crop_width + 32768u) >> 16);
    unsigned ch = (unsigned)((crop_height + 32768u) >> 16);
    if (cw == 0) cw = 1u;
    if (cw > decoder.width) cw = decoder.width;
    if (ch == 0) ch = 1u;
    if (ch > decoder.height) ch = decoder.height;
    unsigned cx = (decoder.width - cw) / 2u;
    unsigned cy = (decoder.height - ch) / 2u;
    {
        size_t scratch_bytes = (cw >= 16u && ch >= 16u) ? (size_t)cw * 2u : 0u;
        uint8_t *scratch = scratch_bytes ? image_alloc(scratch_bytes) : NULL;
        epd_gray_enhance_l8_rect(decoder.gray, decoder.width, cx, cy, cw, ch,
                                 scratch, scratch ? scratch_bytes : 0u);
        epd_app_free(scratch);
    }
    if ((display_width & 1u) != 0 ||
        !epd_image_epic_gray_transform(decoder.gray, decoder.width, cx, cy, cw, ch,
                                       packed, display_width, display_height,
                                       display_width / 2u, packed_cap,
                                       true, true, cancelled, service))
        goto done;
    /* Packing is complete; close the input before opening the replacement file. */
    raster_decoder_clear(&decoder);
    job.image = compress_record(record, record_size());
    if (!job.image) { job.error = -RT_ENOMEM; goto done; }
    if (epd_resource_context_reserve(EPD_MEMORY_REGION_SRAM,
        epd_resource_file_io_peak(STORAGE_PATH_MAX)) != EPD_RESOURCE_OK) {
        job.error = -RT_ENOMEM; goto done;
    }
    if (!cancelled(service))
    {
        if (job.kind == JOB_FOLDER)
        {
            char selection[sizeof(FOLDER_MAGIC) + STORAGE_PATH_MAX];
            int length = snprintf(selection, sizeof(selection), FOLDER_MAGIC "%s", job.folder->path);
            job.success = length > 0 && (size_t)length < sizeof(selection) &&
                storage_file_replace(WALLPAPER_PATH, selection, (size_t)length + 1u);
        }
        else if (job.kind == JOB_PUBLISH_COVER)
        {
            char out_path[STORAGE_PATH_MAX];
            storage_lock();
            mkdir(COVER_DIR, 0777);
            storage_unlock();
            job.success = cover_file_path(job.cover_id, out_path, sizeof(out_path)) &&
                storage_file_replace(out_path, job.image->compressed, job.image->size);
            if (job.success && cover_auto_activates(job.cover_id))
                (void)storage_file_replace(COVER_SOURCE_PATH, job.cover_id, strlen(job.cover_id));
        }
        else job.success = job.kind == JOB_ROTATE ||
            storage_file_replace(WALLPAPER_PATH, job.image->compressed, job.image->size);
    }
done:
    epd_app_free(record_mem);
    raster_decoder_clear(&decoder);
    if (!job.success) { image_release(job.image); job.image = NULL; }
    epd_activity_work_leave(&guard);
}

static bool folder_next(epd_service_t *service)
{
    wallpaper_folder_t *folder = job.folder;
    char first[sizeof(folder->current)] = {0}, next[sizeof(folder->current)] = {0};
    storage_lock();
    DIR *dir = !cancelled(service) ? opendir(folder->path) : NULL;
    storage_unlock();
    if (!dir) return false;
    while (!cancelled(service))
    {
        storage_lock();
        struct dirent *entry = !cancelled(service) ? readdir(dir) : NULL;
        if (!entry) { storage_unlock(); break; }
        const char *name = entry->d_name;
        const char *extension = strrchr(name, '.');
        bool image = name[0] != '.' && extension &&
            (!strcasecmp(extension, ".png") || !strcasecmp(extension, ".jpg") || !strcasecmp(extension, ".jpeg"));
        if (image && strlen(name) < sizeof(first))
        {
            int length = snprintf(job.path, sizeof(job.path), "%s/%s", folder->path, name);
            struct stat st;
            if (length > 0 && (size_t)length < sizeof(job.path) && stat(job.path, &st) == 0 && S_ISREG(st.st_mode))
            {
                if (!first[0] || strcmp(name, first) < 0) strcpy(first, name);
                if (strcmp(name, folder->current) > 0 && (!next[0] || strcmp(name, next) < 0)) strcpy(next, name);
            }
        }
        storage_unlock();
    }
    storage_lock();
    int close_result = closedir(dir);
    storage_unlock();
    if (close_result || cancelled(service) || !first[0]) return false;
    strcpy(folder->current, next[0] ? next : first);
    snprintf(job.path, sizeof(job.path), "%s/%s", folder->path, folder->current);
    return true;
}

static void worker(epd_service_t *service)
{
    /* Startup does no I/O until the UI has acquired the product sleep hold. */
    uint32_t events = epd_service_wait(service, RT_WAITING_FOREVER);
    if (!(events & EPD_SERVICE_WAKE) || !job.accepted || cancelled(service)) goto done;
    if (job.kind == JOB_LOAD) load_image(service);
    else if (job.kind == JOB_IMPORT || job.kind == JOB_PUBLISH_COVER) import_image(service);
    else if (job.kind == JOB_FOLDER || job.kind == JOB_ROTATE)
    {
        char first[sizeof(job.folder->current)] = {0};
        while (folder_next(service) && strcmp(first, job.folder->current))
        {
            if (!first[0]) strcpy(first, job.folder->current);
            import_image(service);
            if (job.success || job.error == -RT_ENOMEM || cancelled(service)) break;
        }
    }
    else
    {
        const wallpaper_record_t builtin = {0};
        wallpaper_image_t *image = compress_record(&builtin, sizeof(builtin));
        if (image)
            job.success = storage_file_replace(WALLPAPER_PATH, image->compressed, image->size);
        else job.error = -RT_ENOMEM;
        image_release(image);
    }
done:
    {
        rt_base_t level = rt_hw_interrupt_disable();
        job.service = NULL;
        rt_hw_interrupt_enable(level);
    }
    image_work_close();
}

static bool publish(epd_service_t *service, bool stopping)
{
    if (!stopping) return false;
    epd_service_ui_watch(service, EPD_SERVICE_UI_DISPLAY);
    if (!epd_app_refresh_done()) return false;
    if (job.success)
    {
        if (job.kind == JOB_PUBLISH_COVER)
        {
            if (cover_auto_activates(job.cover_id))
                strcpy(cover_source, job.cover_id);
            if (cover_source[0] && !strcmp(cover_source, job.cover_id))
            {
                wallpaper_image_t *old_cover = selected_cover;
                selected_cover = job.image;
                job.image = NULL;
                image_release(old_cover);
            }
        }
        else
        {
            wallpaper_image_t *old = selected;
            selected = job.image;
            job.image = NULL;
            image_release(old);
            epd_app_free(rotation);
            rotation = job.folder;
            job.folder = NULL;
            state.rotation = rotation != NULL;
            rotation_ready = rotation && selected;
            rotation_attempted = rotation_ready;
            state.custom = selected != NULL;
            state.ready = true;
            if (job.kind == JOB_LOAD)
            {
                strcpy(cover_source, job.cover_id);
                wallpaper_image_t *old_cover = selected_cover;
                selected_cover = job.cover;
                job.cover = NULL;
                image_release(old_cover);
            }
        }
    }
    else if (job.kind == JOB_LOAD)
    {
        strcpy(cover_source, job.cover_id);
        wallpaper_image_t *old_cover = selected_cover;
        selected_cover = job.cover;
        job.cover = NULL;
        image_release(old_cover);
        state.ready = true;
    }
    state.error = job.success ? 0 : job.error;
    state.busy = false;
    ++state.revision;
    app_service_ui_signal(EPD_SERVICE_UI_WALLPAPER);
    image_release(job.image);
    job.image = NULL;
    image_release(job.cover);
    job.cover = NULL;
    epd_app_free(job.folder);
    job.folder = NULL;
    epd_service_sleep_release(service);
    return true;
}

static bool flush(void) { return !state.busy; }

static const epd_background_t background = {
    .run = worker, .stack_size = 6144, .priority = 25, .ui_process = publish, .flush = flush
};

static rt_err_t start(job_kind_t kind, const char *path, const char *cover_id)
{
    if (state.busy || app_service_running(WALLPAPER_SERVICE) || storage_changing() || system_reset_blocks_apps())
        return -RT_EBUSY;
    memset(&job, 0, sizeof(job));
    job.image_owner = EPD_MEMORY_OWNER_INVALID;
    job.kind = kind;
    job.error = -RT_EIO;
    if (cover_id && cover_id[0]) strcpy(job.cover_id, cover_id);
    if (path)
    {
        if (!wallpaper_path_valid(path)) return -RT_EINVAL;
        strcpy(job.path, path);
        job.card = !strcmp(storage_path_root(path), STORAGE_SD_ROOT);
        job.session = storage_card_session();
    }
    if (kind == JOB_FOLDER || kind == JOB_ROTATE)
    {
        job.folder = epd_app_alloc(sizeof(*job.folder), EPD_APP_PSRAM);
        if (!job.folder) return -RT_ENOMEM;
        if (kind == JOB_ROTATE) *job.folder = *rotation;
        else
        {
            strcpy(job.folder->path, path);
            job.folder->current[0] = 0;
        }
    }
    if ((kind == JOB_IMPORT || kind == JOB_FOLDER || kind == JOB_ROTATE || kind == JOB_PUBLISH_COVER) && !image_work_open())
    { epd_app_free(job.folder); job.folder = NULL; return -RT_ENOMEM; }
    state.busy = true;
    state.error = 0;
    epd_service_t *service = app_service_start(WALLPAPER_SERVICE, &background, NULL);
    if (!service) {
        image_work_close();
        epd_app_free(job.folder);
        job.folder = NULL;
        state.busy = false; return -RT_ENOMEM;
    }
    job.service = service;
    if (!epd_service_sleep_acquire(service))
    {
        job.error = -RT_EBUSY;
        app_service_stop(WALLPAPER_SERVICE);
        return -RT_EBUSY;
    }
    job.accepted = true;
    epd_service_wake(service);
    return RT_EOK;
}

bool wallpaper_init(void)
{
    if (!wallpaper_initialized)
    {
        memset(&state, 0, sizeof(state));
        selected = NULL;
        selected_cover = NULL;
        cover_source[0] = '\0';
        rotation = NULL;
        rotation_ready = rotation_attempted = false;
        rotation_session = 0;
        wallpaper_initialized = true;
    }
    if (state.ready || state.busy) return true;
    lv_display_t *display = lv_display_get_default();
    if (!display) return false;
    int32_t width = lv_display_get_horizontal_resolution(display);
    int32_t height = lv_display_get_vertical_resolution(display);
    if (!dimensions_valid(width, height)) return false;
    display_width = (unsigned)width;
    display_height = (unsigned)height;
    return start(JOB_LOAD, NULL, NULL) == RT_EOK;
}

void wallpaper_get_status(wallpaper_status_t *out)
{
    if (out) *out = wallpaper_initialized ? state : (wallpaper_status_t){0};
}

rt_err_t wallpaper_import(const char *path)
{
    if (!path || !*path) return -RT_EINVAL;
    if (!state.ready) { wallpaper_init(); return -RT_EBUSY; }
    return start(JOB_IMPORT, path, NULL);
}

rt_err_t wallpaper_import_folder(const char *path)
{
    if (!wallpaper_path_valid(path)) return -RT_EINVAL;
    if (!state.ready) { wallpaper_init(); return -RT_EBUSY; }
    return start(JOB_FOLDER, path, NULL);
}

void wallpaper_rotation_prepare(void)
{
    if (!wallpaper_initialized || !rotation || rotation_ready || state.busy ||
        !storage_path_available(rotation->path)) return;
    uint32_t session = storage_card_session();
    if (rotation_attempted && session == rotation_session) return;
    rotation_session = session;
    rt_err_t result = start(JOB_ROTATE, rotation->path, NULL);
    if (result != -RT_EBUSY) rotation_attempted = true;
}

void wallpaper_rotation_shown(void)
{
    if (!rotation) return;
    if (rotation_ready) rt_kprintf("wallpaper rotation shown: %s\n", rotation->current);
    rotation_ready = rotation_attempted = false;
}

rt_err_t wallpaper_use_default(void)
{
    if (!state.ready) { wallpaper_init(); return -RT_EBUSY; }
    return start(JOB_DEFAULT, NULL, NULL);
}

void wallpaper_get_cover_source(char *out, size_t cap)
{
    if (!out || !cap) return;
    if (!wallpaper_initialized || !cover_source[0]) { out[0] = '\0'; return; }
    snprintf(out, cap, "%s", cover_source);
}

rt_err_t wallpaper_set_cover_source(const char *app_id)
{
    if (!wallpaper_initialized || !state.ready) return -RT_EBUSY;
    if (storage_changing() || system_reset_blocks_apps()) return -RT_EBUSY;
    const char *id = (app_id && *app_id) ? app_id : "";
    if (id[0] && !cover_id_valid(id)) return -RT_EINVAL;
    if (!storage_file_replace(COVER_SOURCE_PATH, id, strlen(id)))
        return -RT_EIO;
    strcpy(cover_source, id);
    wallpaper_image_t *old = selected_cover;
    selected_cover = NULL;
    if (id[0])
    {
        char path[STORAGE_PATH_MAX];
        if (cover_file_path(id, path, sizeof(path)))
            selected_cover = load_elz4_file(path);
    }
    image_release(old);
    ++state.revision;
    app_service_ui_signal(EPD_SERVICE_UI_WALLPAPER);
    return RT_EOK;
}

rt_err_t wallpaper_publish_app_cover(const char *app_id, const char *image_path)
{
    if (!cover_id_valid(app_id) || !wallpaper_path_valid(image_path)) return -RT_EINVAL;
    if (!state.ready) { wallpaper_init(); return -RT_EBUSY; }
    return start(JOB_PUBLISH_COVER, image_path, app_id);
}

rt_err_t wallpaper_publish_app_cover_l8(const char *app_id, const uint8_t *l8_pixels,
                                        uint16_t width, uint16_t height)
{
    if (!cover_id_valid(app_id) || !l8_pixels || !width || !height) return -RT_EINVAL;
    if (!wallpaper_initialized || !display_width || !display_height) return -RT_EBUSY;
    if (storage_changing() || system_reset_blocks_apps()) return -RT_EBUSY;

    size_t rec_sz = record_size();
    wallpaper_record_t *rec = epd_app_alloc(rec_sz, EPD_APP_PSRAM);
    if (!rec) return -RT_ENOMEM;
    rec->custom = 1;
    rec->width = display_width;
    rec->height = display_height;
    uint8_t *packed = (uint8_t *)(rec + 1);
    for (unsigned y = 0; y < display_height; ++y)
    {
        unsigned sy = (unsigned)((uint32_t)y * height / display_height);
        const uint8_t *srow = l8_pixels + (size_t)sy * width;
        for (unsigned x = 0; x < display_width; x += 2)
        {
            unsigned sx0 = (unsigned)((uint32_t)x * width / display_width);
            unsigned sx1 = (x + 1 < display_width) ? (unsigned)((uint32_t)(x + 1) * width / display_width) : sx0;
            uint8_t g0 = (uint8_t)((srow[sx0] + 8u) / 17u);
            uint8_t g1 = (uint8_t)((srow[sx1] + 8u) / 17u);
            if (g0 > 15u) g0 = 15u;
            if (g1 > 15u) g1 = 15u;
            packed[((size_t)y * display_width + x) / 2u] = (uint8_t)((g0 << 4) | g1);
        }
    }

    size_t cap = elz4_compress_bound(rec_sz);
    uint8_t *tmp = epd_app_alloc(cap, EPD_APP_PSRAM);
    uint32_t *ht = epd_app_alloc(512u * sizeof(*ht), EPD_APP_PSRAM);
    if (!tmp || !ht)
    {
        epd_app_free(ht); epd_app_free(tmp); epd_app_free(rec);
        return -RT_ENOMEM;
    }
    size_t lz4_len = lz4_compress_win2k_buf((const uint8_t *)rec, rec_sz,
                                            tmp + sizeof(wallpaper_elz4_header_t),
                                            cap - sizeof(wallpaper_elz4_header_t), ht);
    epd_app_free(ht);
    epd_app_free(rec);
    if (!lz4_len) { epd_app_free(tmp); return -RT_ERROR; }

    wallpaper_elz4_header_t hdr = {
        .magic = WALLPAPER_ELZ4_MAGIC,
        .raw_size = (uint32_t)rec_sz,
        .lz4_size = (uint32_t)lz4_len
    };
    memcpy(tmp, &hdr, sizeof(hdr));
    size_t total_sz = sizeof(hdr) + lz4_len;

    char out_path[STORAGE_PATH_MAX];
    bool same_file = false;
    bool have_path = cover_file_path(app_id, out_path, sizeof(out_path));
    storage_lock();
    mkdir(COVER_DIR, 0777);
    if (have_path && !storage_changing() && storage_available(STORAGE_FLASH))
    {
        int rfd = open(out_path, O_RDONLY, 0);
        if (rfd >= 0)
        {
            struct stat st;
            if (fstat(rfd, &st) == 0 && (size_t)st.st_size == total_sz)
            {
                uint8_t cmp[512];
                size_t off = 0;
                same_file = true;
                while (off < total_sz)
                {
                    size_t chunk = total_sz - off;
                    if (chunk > sizeof(cmp)) chunk = sizeof(cmp);
                    if (read(rfd, cmp, chunk) != (int)chunk ||
                        memcmp(cmp, tmp + off, chunk) != 0)
                    {
                        same_file = false;
                        break;
                    }
                    off += chunk;
                }
            }
            close(rfd);
        }
    }
    storage_unlock();
    bool wrote = have_path && (same_file || storage_file_replace(out_path, tmp, total_sz));
    if (wrote && cover_auto_activates(app_id) && strcmp(cover_source, app_id) != 0)
    {
        if (storage_file_replace(COVER_SOURCE_PATH, app_id, strlen(app_id)))
            strcpy(cover_source, app_id);
    }
    if (wrote && cover_source[0] && !strcmp(cover_source, app_id))
    {
        /* selected_cover is a persistent system-wide cache; allocate under SYSTEM
         * so closing the calling dynamic app never reclaims its pixels. */
        epd_memory_owner_t previous = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
        wallpaper_image_t *img = epd_app_alloc(sizeof(*img), EPD_APP_PSRAM);
        if (img)
        {
            img->size = total_sz;
            img->compressed = epd_app_alloc(total_sz, EPD_APP_PSRAM);
            if (img->compressed)
            {
                memcpy(img->compressed, tmp, total_sz);
                wallpaper_image_t *old = selected_cover;
                selected_cover = img;
                image_release(old);
            }
            else epd_app_free(img);
        }
        if (previous != EPD_MEMORY_OWNER_INVALID) epd_memory_owner_leave_trusted(previous);
    }
    epd_app_free(tmp);
    if (!wrote) return -RT_EIO;
    ++state.revision;
    app_service_ui_signal(EPD_SERVICE_UI_WALLPAPER);
    return RT_EOK;
}

rt_err_t wallpaper_clear_app_cover(const char *app_id)
{
    if (!cover_id_valid(app_id)) return -RT_EINVAL;
    char out_path[STORAGE_PATH_MAX];
    if (!cover_file_path(app_id, out_path, sizeof(out_path))) return -RT_EINVAL;
    storage_lock();
    unlink(out_path);
    storage_unlock();
    if (cover_source[0] && !strcmp(cover_source, app_id))
    {
        wallpaper_image_t *old = selected_cover;
        selected_cover = NULL;
        image_release(old);
        ++state.revision;
        app_service_ui_signal(EPD_SERVICE_UI_WALLPAPER);
    }
    return RT_EOK;
}

static void view_deleted(lv_event_t *event)
{
    wallpaper_bitmap_t *image = lv_event_get_user_data(event);
    /* UI-side deletion, outside drawing callbacks: EPIC's completion hook
     * joins the render thread/GPU without dispatching LVGL events. The image
     * destructor does not dereference variable-image source descriptors. */
    lv_draw_wait_for_finish();
    lv_image_cache_drop(&image->image);
    lv_image_header_cache_drop(&image->image);
    epd_app_free(image->allocation);
    epd_app_free(image);
}

lv_obj_t *wallpaper_view_create(lv_obj_t *parent)
{
    if (!parent || !wallpaper_initialized || !state.ready) return NULL;
    lv_obj_t *view = lv_obj_create(parent);
    if (!view) return NULL;
    lv_obj_remove_style_all(view);
    lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(view, 0, 0);
    lv_obj_set_size(view, display_width, display_height);
    lv_obj_set_style_bg_color(view, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(view, LV_OPA_COVER, 0);
    lv_obj_t *image = lv_image_create(view);
    if (!image) { lv_obj_delete(view); return NULL; }
    const wallpaper_image_t *active = (cover_source[0] && selected_cover) ? selected_cover : selected;
    wallpaper_bitmap_t *bitmap = bitmap_create(active);
    if (!bitmap && active == selected_cover) bitmap = bitmap_create(selected);
    if (bitmap)
    {
        if (!lv_obj_add_event_cb(image, view_deleted, LV_EVENT_DELETE, bitmap))
        { epd_app_free(bitmap->allocation); epd_app_free(bitmap); lv_obj_delete(view); return NULL; }
        lv_image_set_src(image, &bitmap->image);
        lv_obj_set_size(image, display_width, display_height);
        lv_image_set_inner_align(image, LV_IMAGE_ALIGN_CONTAIN);
    }
    else if (selected) { lv_obj_delete(view); return NULL; }
    else lv_image_set_src(image, &ui_icon_bookshelf);
    lv_obj_center(image);
    return view;
}
