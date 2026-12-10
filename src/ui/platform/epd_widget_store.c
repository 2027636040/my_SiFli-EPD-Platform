/* SPDX-License-Identifier: Apache-2.0 */
#include "platform/epd_widget.h"
#include "storage_file.h"
#include "storage_internal.h"
#include "epd_memory.h"
#include <rtthread.h>
#ifdef AUDIO_USING_MANAGER
#include "platform/epd_pcm_output.h"
#endif
#include <rthw.h>
#include <dfs_posix.h>
#include <stdio.h>
#include <string.h>

#define WIDGET_DIR STORAGE_FLASH_ROOT "/system/widgets"
#define WIDGET_SNAP_MAGIC   0x54474457u /* "WDGT" */
#define WIDGET_SNAP_VERSION 1u
#define WIDGET_CANVAS_MAGIC 0x56434457u /* "WDCV" */

typedef struct
{
    uint32_t magic;
    uint16_t width;
    uint16_t height;
    uint32_t size;
} widget_canvas_header_t;

static volatile uint32_t widget_rev = 1u;

static void widget_bump_revision(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    ++widget_rev;
    if (!widget_rev) widget_rev = 1u;
    rt_hw_interrupt_enable(level);
}

static bool widget_id_safe(const char *s, size_t max_len)
{
    if (!s || !s[0]) return false;
    size_t len = 0;
    for (const char *p = s; *p; ++p, ++len)
    {
        unsigned char c = (unsigned char)*p;
        if (len + 1u >= max_len) return false;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return len > 0;
}

static bool widget_build_path(char *out, size_t out_size, const char *app_id,
                              const char *widget_id, const char *ext)
{
    if (!widget_id_safe(app_id, 32u) || !widget_id_safe(widget_id, EPD_WIDGET_ID_MAX))
        return false;
    int n = snprintf(out, out_size, "%s/%s__%s.%s", WIDGET_DIR, app_id, widget_id, ext);
    return n > 0 && (size_t)n < out_size;
}

uint32_t epd_widget_revision(void)
{
    return widget_rev;
}

bool epd_widget_publish(const char *app_id, const char *widget_id,
                        const epd_widget_snapshot_t *snapshot)
{
    char path[160];
    if (!snapshot || !widget_build_path(path, sizeof(path), app_id, widget_id, "wdat"))
        return false;
    epd_widget_snapshot_t clean = *snapshot;
    if (clean.progress > 100u) clean.progress = 100u;
    if (clean.item_count > EPD_WIDGET_ITEM_COUNT) clean.item_count = EPD_WIDGET_ITEM_COUNT;
    clean.title[EPD_WIDGET_TITLE_MAX - 1u] = '\0';
    clean.primary[EPD_WIDGET_PRIMARY_MAX - 1u] = '\0';
    clean.secondary[EPD_WIDGET_SECOND_MAX - 1u] = '\0';
    clean.badge[EPD_WIDGET_BADGE_MAX - 1u] = '\0';
    clean.action_page[EPD_WIDGET_PAGE_MAX - 1u] = '\0';
    clean.action_arg[EPD_WIDGET_ARG_MAX - 1u] = '\0';
    for (unsigned i = 0; i < EPD_WIDGET_ITEM_COUNT; ++i)
    {
        clean.items[i][EPD_WIDGET_ITEM_MAX - 1u] = '\0';
        clean.item_tags[i][EPD_WIDGET_TAG_MAX - 1u] = '\0';
    }
    epd_widget_snapshot_t existing;
    memset(&existing, 0, sizeof(existing));
    if (storage_record_load(path, WIDGET_SNAP_MAGIC, WIDGET_SNAP_VERSION, &existing, sizeof(existing)) &&
        memcmp(&existing, &clean, sizeof(clean)) == 0)
        return true;
#ifdef AUDIO_USING_MANAGER
    if (epd_audio_is_active()) return false;
#endif
    if (!storage_record_save(path, WIDGET_SNAP_MAGIC, WIDGET_SNAP_VERSION, &clean, sizeof(clean)))
        return false;
    widget_bump_revision();
    return true;
}
RTM_EXPORT(epd_widget_publish);

bool epd_widget_publish_canvas(const char *app_id, const char *widget_id,
                               const uint8_t *pixels, uint16_t width, uint16_t height)
{
    char path[160];
    if (!pixels || !width || !height) return false;
    size_t bytes = (size_t)width * (size_t)height;
    if (!bytes || bytes > EPD_WIDGET_CANVAS_MAX) return false;
    if (!widget_build_path(path, sizeof(path), app_id, widget_id, "wl8")) return false;

    char tmp[168];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    storage_lock();
    bool ok = false;
    bool identical = false;
    if (!storage_changing() && storage_available(STORAGE_FLASH))
    {
        int rfd = open(path, O_RDONLY, 0);
        if (rfd >= 0)
        {
            widget_canvas_header_t rhdr = {0};
            if (read(rfd, &rhdr, sizeof(rhdr)) == (int)sizeof(rhdr) &&
                rhdr.magic == WIDGET_CANVAS_MAGIC &&
                rhdr.width == width && rhdr.height == height && rhdr.size == (uint32_t)bytes)
            {
                uint8_t cmp[512];
                size_t off = 0;
                identical = true;
                while (off < bytes)
                {
                    size_t chunk = bytes - off;
                    if (chunk > sizeof(cmp)) chunk = sizeof(cmp);
                    if (read(rfd, cmp, chunk) != (int)chunk ||
                        memcmp(cmp, pixels + off, chunk) != 0)
                    {
                        identical = false;
                        break;
                    }
                    off += chunk;
                }
            }
            close(rfd);
        }
        if (identical)
        {
            storage_unlock();
            return true;
        }
#ifdef AUDIO_USING_MANAGER
        if (epd_audio_is_active())
        {
            storage_unlock();
            return false;
        }
#endif
        mkdir(STORAGE_FLASH_ROOT "/system", 0777);
        mkdir(WIDGET_DIR, 0777);
        int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0);
        if (fd >= 0)
        {
            widget_canvas_header_t hdr = {WIDGET_CANVAS_MAGIC, width, height, (uint32_t)bytes};
            ok = write(fd, &hdr, sizeof(hdr)) == (int)sizeof(hdr);
            size_t off = 0;
            while (ok && off < bytes)
            {
                size_t chunk = bytes - off;
                if (chunk > 4096u) chunk = 4096u;
                int n = write(fd, pixels + off, chunk);
                if (n <= 0) { ok = false; break; }
                off += (size_t)n;
            }
            if (ok && fsync(fd) != 0) ok = false;
            if (close(fd) != 0) ok = false;
            if (ok)
            {
                if (rename(tmp, path) != 0)
                {
                    unlink(path);
                    if (rename(tmp, path) != 0) ok = false;
                }
            }
            if (!ok) unlink(tmp);
        }
    }
    storage_unlock();
    if (ok) widget_bump_revision();
    return ok;
}
RTM_EXPORT(epd_widget_publish_canvas);

bool epd_widget_clear(const char *app_id, const char *widget_id)
{
    char p_dat[160], p_l8[160];
    if (!widget_build_path(p_dat, sizeof(p_dat), app_id, widget_id, "wdat") ||
        !widget_build_path(p_l8, sizeof(p_l8), app_id, widget_id, "wl8"))
        return false;
    storage_lock();
    bool ok = !storage_changing() && storage_available(STORAGE_FLASH);
    if (ok)
    {
        unlink(p_dat);
        unlink(p_l8);
    }
    storage_unlock();
    if (ok) widget_bump_revision();
    return ok;
}
RTM_EXPORT(epd_widget_clear);

bool epd_widget_read(const char *app_id, const char *widget_id,
                     epd_widget_snapshot_t *out)
{
    char path[160];
    if (!out || !widget_build_path(path, sizeof(path), app_id, widget_id, "wdat"))
        return false;
    return storage_record_load(path, WIDGET_SNAP_MAGIC, WIDGET_SNAP_VERSION, out, sizeof(*out));
}
RTM_EXPORT(epd_widget_read);

bool epd_widget_read_canvas(const char *app_id, const char *widget_id,
                            uint8_t **out_pixels, uint16_t *out_w, uint16_t *out_h)
{
    char path[160];
    if (!out_pixels || !out_w || !out_h) return false;
    *out_pixels = NULL;
    *out_w = *out_h = 0;
    if (!widget_build_path(path, sizeof(path), app_id, widget_id, "wl8")) return false;

    uint8_t *buf = NULL;
    widget_canvas_header_t hdr = {0};
    bool ok = false;
    storage_lock();
    if (!storage_changing() && storage_available(STORAGE_FLASH))
    {
        int fd = open(path, O_RDONLY, 0);
        if (fd >= 0)
        {
            if (read(fd, &hdr, sizeof(hdr)) == (int)sizeof(hdr) &&
                hdr.magic == WIDGET_CANVAS_MAGIC &&
                hdr.width > 0 && hdr.height > 0 &&
                hdr.size == (uint32_t)hdr.width * (uint32_t)hdr.height &&
                hdr.size <= EPD_WIDGET_CANVAS_MAX)
            {
                buf = epd_app_alloc(hdr.size, EPD_APP_PSRAM);
                if (buf)
                {
                    size_t off = 0;
                    ok = true;
                    while (off < hdr.size)
                    {
                        size_t chunk = hdr.size - off;
                        if (chunk > 4096u) chunk = 4096u;
                        int n = read(fd, buf + off, chunk);
                        if (n <= 0) { ok = false; break; }
                        off += (size_t)n;
                    }
                    if (!ok) { epd_app_free(buf); buf = NULL; }
                }
            }
            close(fd);
        }
    }
    storage_unlock();
    if (ok)
    {
        *out_pixels = buf;
        *out_w = hdr.width;
        *out_h = hdr.height;
    }
    return ok;
}
