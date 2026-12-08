/* SPDX-License-Identifier: Apache-2.0 */
#include "store_net.h"
#include "epd_http_stream.h"
#include "epd_memory.h"
#include "network.h"
#include "storage_file.h"
#include <mbedtls/sha256.h>
#include <dfs_posix.h>
#include <rtthread.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STORE_MAX_REDIRECTS   3u
#define STORE_CATALOG_LIMIT   (256u * 1024u)
#define STORE_ICON_LIMIT      (64u * 1024u)
#define STORE_WRITE_BUF_BYTES (32u * 1024u)
#define STORE_RANGE_SEG_BYTES (2u * 1024u * 1024u)
#define STORE_SEG_RETRIES     3u

static bool header_eq_ci(const char *name, const char *want)
{
    while (*name && *want)
    {
        if (tolower((unsigned char)*name++) != tolower((unsigned char)*want++))
            return false;
    }
    return *name == '\0' && *want == '\0';
}

static bool is_redirect_status(int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

static void format_hex_lower(const uint8_t hash[32], char out[65])
{
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 32; ++i)
    {
        out[i * 2u] = hex[(hash[i] >> 4) & 0x0Fu];
        out[i * 2u + 1u] = hex[hash[i] & 0x0Fu];
    }
    out[64] = '\0';
}

/* ---------- Generic In-Memory Fetch (Catalog & Icon) ---------- */

typedef struct
{
    uint8_t *buf;
    size_t len;
    size_t cap;
    size_t limit;
    char etag[48];
    char location[224];
    store_net_cancel_fn cancel;
    void *user;
    bool oom;
    bool overflow;
} mem_fetch_ctx_t;

static bool mem_fetch_cancelled(void *user)
{
    mem_fetch_ctx_t *ctx = user;
    return ctx->cancel && ctx->cancel(ctx->user);
}

static bool mem_fetch_header(void *user, const char *name, const char *value)
{
    mem_fetch_ctx_t *ctx = user;
    if (header_eq_ci(name, "etag"))
        snprintf(ctx->etag, sizeof(ctx->etag), "%s", value);
    else if (header_eq_ci(name, "location"))
        snprintf(ctx->location, sizeof(ctx->location), "%s", value);
    return !mem_fetch_cancelled(ctx);
}

static epd_http_stream_action_t mem_fetch_body(void *user, const unsigned char *data,
                                               size_t size, bool *valid_data)
{
    mem_fetch_ctx_t *ctx = user;
    if (mem_fetch_cancelled(ctx)) return EPD_HTTP_STREAM_CANCEL;
    if (size == 0) return EPD_HTTP_STREAM_CONTINUE;
    if (ctx->len + size > ctx->limit)
    {
        ctx->overflow = true;
        return EPD_HTTP_STREAM_ERROR;
    }
    if (ctx->len + size + 1u > ctx->cap)
    {
        size_t next = ctx->cap ? ctx->cap * 2u : 8192u;
        while (next < ctx->len + size + 1u) next *= 2u;
        if (next > ctx->limit + 1u) next = ctx->limit + 1u;
        uint8_t *grown = epd_app_realloc(ctx->buf, next, EPD_APP_PSRAM);
        if (!grown)
        {
            ctx->oom = true;
            return EPD_HTTP_STREAM_ERROR;
        }
        ctx->buf = grown;
        ctx->cap = next;
    }
    memcpy(ctx->buf + ctx->len, data, size);
    ctx->len += size;
    ctx->buf[ctx->len] = '\0';
    *valid_data = true;
    return EPD_HTTP_STREAM_CONTINUE;
}

static store_net_err_t http_get_memory(const char *base_url, const char *initial_ref,
                                       const char *if_none_match, size_t limit,
                                       uint32_t timeout_ms,
                                       uint8_t **out_data, size_t *out_len,
                                       char *out_etag, size_t out_etag_cap,
                                       store_net_cancel_fn cancel, void *user,
                                       char *diag, size_t diag_cap)
{
    if (!network_ready())
    {
        if (diag && diag_cap) snprintf(diag, diag_cap, "offline");
        return STORE_NET_OFFLINE;
    }

    store_url_t current;
    if (!store_resolve_url(base_url, initial_ref, &current))
        return STORE_NET_INVALID;

    for (unsigned hop = 0; hop <= STORE_MAX_REDIRECTS; ++hop)
    {
        mem_fetch_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.limit = limit;
        ctx.cancel = cancel;
        ctx.user = user;

        epd_http_header_t hdrs[2];
        size_t hdr_count = 0;
        if (if_none_match && *if_none_match && hop == 0)
        {
            hdrs[hdr_count].name = "If-None-Match";
            hdrs[hdr_count].value = if_none_match;
            ++hdr_count;
        }

        epd_http_stream_request_t req;
        memset(&req, 0, sizeof(req));
        req.struct_size = sizeof(req);
        req.version = EPD_HTTP_STREAM_VERSION;
        req.options = EPD_HTTP_STREAM_FIRST_BODY_DATA;
        req.host = current.host;
        req.port = current.port;
        req.path = current.path;
        req.method = "GET";
        req.headers = hdr_count ? hdrs : NULL;
        req.header_count = hdr_count;
        req.body_limit = limit;
        req.connect_timeout_ms = 20000;
        req.first_data_timeout_ms = 30000;
        req.idle_timeout_ms = 20000;
        req.total_timeout_ms = timeout_ms;
        req.cancelled = mem_fetch_cancelled;
        req.on_header = mem_fetch_header;
        req.on_body = mem_fetch_body;
        req.user = &ctx;

        epd_http_stream_response_t resp;
        bool ok = false;
        for (unsigned adm = 0; adm < 4; ++adm)
        {
            memset(&resp, 0, sizeof(resp));
            resp.struct_size = sizeof(resp);
            resp.version = EPD_HTTP_STREAM_VERSION;

            ok = epd_http_stream_perform(&req, &resp);
            if (cancel && cancel(user)) break;
            if (!ok && resp.stage && strcmp(resp.stage, "memory-admission") == 0 && adm < 3)
            {
                rt_thread_mdelay(400);
                continue;
            }
            break;
        }
        if (cancel && cancel(user))
        {
            epd_app_free(ctx.buf);
            return STORE_NET_CANCELLED;
        }

        if (is_redirect_status(resp.status) && ctx.location[0] && hop < STORE_MAX_REDIRECTS)
        {
            char cur_base[128];
            snprintf(cur_base, sizeof(cur_base), "https://%s:%u", current.host, (unsigned)current.port);
            bool resolved = store_resolve_url(cur_base, ctx.location, &current);
            epd_app_free(ctx.buf);
            if (!resolved) return STORE_NET_HTTP_ERROR;
            continue;
        }

        if (resp.status == 304)
        {
            epd_app_free(ctx.buf);
            if (out_etag && out_etag_cap && ctx.etag[0])
                snprintf(out_etag, out_etag_cap, "%s", ctx.etag);
            return STORE_NET_NOT_MODIFIED;
        }

        if (!ok || resp.status != 200 || !resp.http_complete || ctx.oom || ctx.overflow)
        {
            epd_app_free(ctx.buf);
            if (diag && diag_cap)
                snprintf(diag, diag_cap, "http=%d stage=%s detail=%d v=%lx",
                         resp.status, resp.stage ? resp.stage : "net",
                         resp.detail, (unsigned long)resp.verify_flags);
            if (resp.verify_flags) return STORE_NET_TLS_ERROR;
            return STORE_NET_HTTP_ERROR;
        }

        if (out_etag && out_etag_cap)
            snprintf(out_etag, out_etag_cap, "%s", ctx.etag);
        *out_data = ctx.buf;
        *out_len = ctx.len;
        return STORE_NET_OK;
    }
    return STORE_NET_HTTP_ERROR;
}

store_net_err_t store_net_fetch_catalog(const char *base_url, const char *target,
                                        uint32_t abi, const char *lang,
                                        const char *cached_etag,
                                        char **out_json, size_t *out_len,
                                        char *out_etag, size_t out_etag_cap,
                                        store_net_cancel_fn cancel, void *user,
                                        char *diag, size_t diag_cap)
{
    if (!out_json || !out_len) return STORE_NET_INVALID;
    *out_json = NULL;
    *out_len = 0;

    char path[224];
    int n = snprintf(path, sizeof(path), "/api/v1/catalog?target=%s&abi=%lu&lang=%s",
                     target && *target ? target : "sf32lb57-epd-gyd7n6_hcpu",
                     (unsigned long)(abi ? abi : 2u),
                     lang && *lang ? lang : "zh_cn");
    if (n <= 0 || (size_t)n >= sizeof(path)) return STORE_NET_INVALID;

    uint8_t *raw = NULL;
    size_t len = 0;
    store_net_err_t err = http_get_memory(
        base_url, path, cached_etag, STORE_CATALOG_LIMIT, 60000,
        &raw, &len, out_etag, out_etag_cap, cancel, user, diag, diag_cap);
    if (err == STORE_NET_OK)
    {
        *out_json = (char *)raw;
        *out_len = len;
    }
    return err;
}

store_net_err_t store_net_fetch_icon(const char *base_url, const store_app_t *app,
                                     store_net_cancel_fn cancel, void *user)
{
    if (!app || !app->icon_url[0]) return STORE_NET_INVALID;
    if (!storage_card_io_available()) return STORE_NET_IO_ERROR;

    char cache_path[EPD_PKG_PATH_MAX];
    if (!store_icon_cache_path(app, cache_path, sizeof(cache_path)))
        return STORE_NET_INVALID;

    /* Skip if already cached on TF */
    struct stat st;
    bool exists = false;
    storage_lock();
    exists = (stat(cache_path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 32);
    storage_unlock();
    if (exists) return STORE_NET_OK;

    uint8_t *png = NULL;
    size_t png_len = 0;
    store_net_err_t err = http_get_memory(
        base_url, app->icon_url, NULL, STORE_ICON_LIMIT, 30000,
        &png, &png_len, NULL, 0, cancel, user, NULL, 0);
    if (err != STORE_NET_OK) return err;

    uint32_t session = storage_card_session();
    storage_lock();
    bool dir_ok = storage_mkdirs(STORE_ICON_DIR);
    storage_unlock();
    bool saved = dir_ok && storage_file_replace_session(cache_path, png, png_len, session);
    epd_app_free(png);
    return saved ? STORE_NET_OK : STORE_NET_IO_ERROR;
}

/* ---------- Chunked Resumable .sap Download + Streaming SHA-256 ---------- */

typedef struct
{
    int fd;
    uint32_t sd_session;
    uint8_t *wbuf;
    size_t wlen;
    size_t wcap;
    uint64_t seg_received;
    uint64_t file_offset;
    uint64_t total_expected;
    mbedtls_sha256_context *sha;
    bool sha_active;
    bool io_error;
    bool session_lost;
    int http_status;
    const epd_http_stream_response_t *resp;
    char location[224];
    store_net_cancel_fn cancel;
    store_net_progress_fn on_progress;
    void *user;
    uint64_t last_reported;
} sap_dl_ctx_t;

static bool sap_dl_flush(sap_dl_ctx_t *ctx)
{
    if (ctx->wlen == 0) return true;
    if (!storage_card_io_available())
    {
        ctx->session_lost = true;
        return false;
    }
    storage_lock();
    if (!storage_session_valid(STORAGE_SD, ctx->sd_session))
    {
        storage_unlock();
        ctx->session_lost = true;
        return false;
    }
    size_t off = 0;
    bool ok = true;
    while (off < ctx->wlen)
    {
        int n = write(ctx->fd, ctx->wbuf + off, ctx->wlen - off);
        if (n <= 0) { ok = false; break; }
        off += (size_t)n;
    }
    storage_unlock();
    if (!ok)
    {
        ctx->io_error = true;
        return false;
    }
    if (ctx->sha_active)
        mbedtls_sha256_update_ret(ctx->sha, ctx->wbuf, ctx->wlen);
    ctx->file_offset += ctx->wlen;
    ctx->wlen = 0;
    if (ctx->on_progress &&
        (ctx->file_offset - ctx->last_reported >= 65536u || ctx->file_offset >= ctx->total_expected))
    {
        ctx->last_reported = ctx->file_offset;
        ctx->on_progress(ctx->file_offset, ctx->total_expected, ctx->user);
    }
    return true;
}

static bool sap_dl_cancelled(void *user)
{
    sap_dl_ctx_t *ctx = user;
    return ctx->session_lost || !storage_card_io_available() ||
           (ctx->cancel && ctx->cancel(ctx->user));
}

static bool sap_dl_header(void *user, const char *name, const char *value)
{
    sap_dl_ctx_t *ctx = user;
    if (header_eq_ci(name, "location"))
        snprintf(ctx->location, sizeof(ctx->location), "%s", value);
    return !sap_dl_cancelled(ctx);
}

static epd_http_stream_action_t sap_dl_body(void *user, const unsigned char *data,
                                            size_t size, bool *valid_data)
{
    sap_dl_ctx_t *ctx = user;
    if (sap_dl_cancelled(ctx)) return EPD_HTTP_STREAM_CANCEL;
    if (ctx->resp && ctx->resp->status != 206 &&
        !(ctx->resp->status == 200 && ctx->file_offset == 0))
        return EPD_HTTP_STREAM_COMPLETE;
    if (size == 0) return EPD_HTTP_STREAM_CONTINUE;
    *valid_data = true;
    ctx->seg_received += size;

    size_t pos = 0;
    while (pos < size)
    {
        size_t avail = ctx->wcap - ctx->wlen;
        size_t take = (size - pos) < avail ? (size - pos) : avail;
        memcpy(ctx->wbuf + ctx->wlen, data + pos, take);
        ctx->wlen += take;
        pos += take;
        if (ctx->wlen == ctx->wcap)
        {
            if (!sap_dl_flush(ctx)) return EPD_HTTP_STREAM_ERROR;
        }
    }
    return EPD_HTTP_STREAM_CONTINUE;
}

static bool hash_existing_file(int fd, uint32_t sd_session, uint64_t bytes,
                               uint8_t *buf, size_t buf_cap,
                               mbedtls_sha256_context *sha,
                               store_net_cancel_fn cancel, void *user)
{
    uint64_t rem = bytes;
    storage_lock();
    bool ok = storage_session_valid(STORAGE_SD, sd_session) && (lseek(fd, 0, SEEK_SET) == 0);
    storage_unlock();
    while (ok && rem > 0)
    {
        if (cancel && cancel(user)) return false;
        size_t want = rem > buf_cap ? buf_cap : (size_t)rem;
        storage_lock();
        int got = storage_session_valid(STORAGE_SD, sd_session) ? read(fd, buf, want) : -1;
        storage_unlock();
        if (got <= 0) return false;
        mbedtls_sha256_update_ret(sha, buf, (size_t)got);
        rem -= (uint64_t)got;
    }
    return ok;
}

store_net_err_t store_net_download_sap(const char *base_url, const store_app_t *app,
                                       storage_volume_t target_volume,
                                       char *out_sap_path, size_t out_sap_cap,
                                       store_net_cancel_fn cancel,
                                       store_net_progress_fn on_progress, void *user,
                                       char *diag, size_t diag_cap)
{
    if (!app || !app->package_url[0] || !app->archive_bytes || !out_sap_path || !out_sap_cap)
        return STORE_NET_INVALID;
    if (!network_ready())
    {
        if (diag && diag_cap) snprintf(diag, diag_cap, "offline");
        return STORE_NET_OFFLINE;
    }

    epd_pkg_env_t env;
    if (!epd_pkg_get_env(&env) || !env.sd_ready || !storage_card_io_available())
    {
        if (diag && diag_cap) snprintf(diag, diag_cap, "sd_unavailable");
        return STORE_NET_IO_ERROR;
    }

    char part_path[EPD_PKG_PATH_MAX];
    char final_path[EPD_PKG_PATH_MAX];
    int pn = snprintf(part_path, sizeof(part_path), "%s/%s_v%lu.sap.part",
                      STORE_TMP_DIR, app->id, (unsigned long)app->version);
    int fn = snprintf(final_path, sizeof(final_path), "%s/%s_v%lu.sap",
                      STORE_TMP_DIR, app->id, (unsigned long)app->version);
    if (pn <= 0 || (size_t)pn >= sizeof(part_path) || fn <= 0 || (size_t)fn >= sizeof(final_path))
        return STORE_NET_INVALID;

    uint32_t sd_session = storage_card_session();
    uint64_t resume_offset = 0;

    storage_lock();
    bool dir_ok = storage_session_valid(STORAGE_SD, sd_session) && storage_mkdirs(STORE_TMP_DIR);
    struct stat st;
    if (dir_ok && stat(part_path, &st) == 0 && S_ISREG(st.st_mode))
    {
        if ((uint64_t)st.st_size > 0 && (uint64_t)st.st_size <= app->archive_bytes)
            resume_offset = (uint64_t)st.st_size;
        else
            (void)unlink(part_path);
    }
    storage_unlock();
    if (!dir_ok) return STORE_NET_IO_ERROR;

    /* Double-space preflight check */
    uint64_t remaining_dl = app->archive_bytes > resume_offset ? (app->archive_bytes - resume_offset) : 0;
    if (target_volume == STORAGE_SD)
    {
        uint64_t need_sd = remaining_dl + app->installed_bytes + (4ull * 1024u * 1024u);
        if (env.sd_free_bytes < need_sd)
        {
            if (diag && diag_cap) snprintf(diag, diag_cap, "sd_full");
            return STORE_NET_NO_SPACE;
        }
    }
    else
    {
        uint64_t need_sd = remaining_dl + (2ull * 1024u * 1024u);
        uint64_t need_flash = app->installed_bytes + (256ull * 1024u);
        if (env.sd_free_bytes < need_sd || !env.flash_ready || env.flash_free_bytes < need_flash)
        {
            if (diag && diag_cap) snprintf(diag, diag_cap, "flash_or_sd_full");
            return STORE_NET_NO_SPACE;
        }
    }

    uint8_t *wbuf = epd_app_alloc(STORE_WRITE_BUF_BYTES, EPD_APP_PSRAM);
    if (!wbuf) return STORE_NET_IO_ERROR;

    storage_lock();
    int fd = storage_session_valid(STORAGE_SD, sd_session)
                 ? open(part_path, O_RDWR | O_CREAT, 0)
                 : -1;
    storage_unlock();
    if (fd < 0)
    {
        epd_app_free(wbuf);
        return STORE_NET_IO_ERROR;
    }

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts_ret(&sha, 0);

    store_net_err_t result = STORE_NET_OK;
    if (resume_offset > 0)
    {
        if (!hash_existing_file(fd, sd_session, resume_offset, wbuf, STORE_WRITE_BUF_BYTES, &sha, cancel, user))
        {
            /* Corrupt or unreadable partial file: start over cleanly */
            resume_offset = 0;
            mbedtls_sha256_starts_ret(&sha, 0);
            storage_lock();
            close(fd);
            (void)unlink(part_path);
            fd = open(part_path, O_RDWR | O_CREAT | O_TRUNC, 0);
            storage_unlock();
            if (fd < 0) { result = STORE_NET_IO_ERROR; goto done; }
        }
    }

    if (on_progress) on_progress(resume_offset, app->archive_bytes, user);

    store_url_t current;
    if (!store_resolve_url(base_url, app->package_url, &current))
    {
        result = STORE_NET_INVALID;
        goto done;
    }

    uint64_t offset = resume_offset;
    unsigned seg_retry = 0;
    while (offset < app->archive_bytes)
    {
        if (cancel && cancel(user)) { result = STORE_NET_CANCELLED; goto done; }
        if (!network_ready()) { result = STORE_NET_OFFLINE; goto done; }

        uint64_t seg_end = offset + STORE_RANGE_SEG_BYTES - 1ull;
        if (seg_end >= app->archive_bytes) seg_end = app->archive_bytes - 1ull;
        uint64_t seg_want = seg_end - offset + 1ull;

        /* Seek fd to exact current offset before segment */
        storage_lock();
        bool seek_ok = storage_session_valid(STORAGE_SD, sd_session) &&
                       (lseek(fd, (off_t)offset, SEEK_SET) == (off_t)offset);
        storage_unlock();
        if (!seek_ok) { result = STORE_NET_IO_ERROR; goto done; }

        char range_val[64];
        snprintf(range_val, sizeof(range_val), "bytes=%llu-%llu",
                 (unsigned long long)offset, (unsigned long long)seg_end);
        epd_http_header_t hdrs[1] = {{"Range", range_val}};

        bool segment_done = false;
        for (unsigned hop = 0; hop <= STORE_MAX_REDIRECTS; ++hop)
        {
            sap_dl_ctx_t ctx;
            memset(&ctx, 0, sizeof(ctx));
            ctx.fd = fd;
            ctx.sd_session = sd_session;
            ctx.wbuf = wbuf;
            ctx.wcap = STORE_WRITE_BUF_BYTES;
            ctx.file_offset = offset;
            ctx.total_expected = app->archive_bytes;
            ctx.last_reported = offset;
            ctx.sha = &sha;
            ctx.sha_active = true;
            ctx.cancel = cancel;
            ctx.on_progress = on_progress;
            ctx.user = user;

            epd_http_stream_request_t req;
            memset(&req, 0, sizeof(req));
            req.struct_size = sizeof(req);
            req.version = EPD_HTTP_STREAM_VERSION;
            req.options = EPD_HTTP_STREAM_FIRST_BODY_DATA;
            req.host = current.host;
            req.port = current.port;
            req.path = current.path;
            req.method = "GET";
            req.headers = hdrs;
            req.header_count = 1;
            req.body_limit = 0;
            req.connect_timeout_ms = 25000;
            req.first_data_timeout_ms = 35000;
            req.idle_timeout_ms = 30000;
            req.total_timeout_ms = 600000;
            req.cancelled = sap_dl_cancelled;
            req.on_header = sap_dl_header;
            req.on_body = sap_dl_body;
            req.user = &ctx;

            epd_http_stream_response_t resp;
            memset(&resp, 0, sizeof(resp));
            resp.struct_size = sizeof(resp);
            resp.version = EPD_HTTP_STREAM_VERSION;
            ctx.resp = &resp;

            bool ok = epd_http_stream_perform(&req, &resp);
            if (cancel && cancel(user)) { result = STORE_NET_CANCELLED; goto done; }

            if (is_redirect_status(resp.status) && ctx.location[0] && hop < STORE_MAX_REDIRECTS)
            {
                char cur_base[128];
                snprintf(cur_base, sizeof(cur_base), "https://%s:%u", current.host, (unsigned)current.port);
                if (!store_resolve_url(cur_base, ctx.location, &current))
                {
                    result = STORE_NET_HTTP_ERROR;
                    goto done;
                }
                continue;
            }

            if (ok && (resp.status == 206 || (resp.status == 200 && offset == 0)) && resp.http_complete)
            {
                if (!sap_dl_flush(&ctx))
                {
                    result = STORE_NET_IO_ERROR;
                    goto done;
                }
                uint64_t expected_seg = (resp.status == 200) ? app->archive_bytes : seg_want;
                if (ctx.seg_received == expected_seg)
                {
                    offset = ctx.file_offset;
                    seg_retry = 0;
                    segment_done = true;
                    break;
                }
            }

            /* Segment interrupted or partial: flush committed bytes and retry from exact offset */
            if (!ctx.io_error && !ctx.session_lost && ctx.wlen > 0 &&
                (resp.status == 206 || (resp.status == 200 && offset == 0)))
            {
                (void)sap_dl_flush(&ctx);
                offset = ctx.file_offset;
            }

            if (ctx.io_error || ctx.session_lost)
            {
                result = STORE_NET_IO_ERROR;
                goto done;
            }
            if (resp.verify_flags)
            {
                if (diag && diag_cap)
                    snprintf(diag, diag_cap, "tls verify=%lx", (unsigned long)resp.verify_flags);
                result = STORE_NET_TLS_ERROR;
                goto done;
            }
            if (diag && diag_cap)
                snprintf(diag, diag_cap, "http=%d stage=%s detail=%d",
                         resp.status, resp.stage ? resp.stage : "dl", resp.detail);
            break;
        }

        if (!segment_done)
        {
            if (++seg_retry > STORE_SEG_RETRIES)
            {
                result = STORE_NET_HTTP_ERROR;
                goto done;
            }
            rt_thread_mdelay(1000 * seg_retry);
        }
    }

    /* Final fsync + close + SHA-256 verification */
    storage_lock();
    bool synced = storage_session_valid(STORAGE_SD, sd_session) && (fsync(fd) == 0);
    int closed = close(fd);
    fd = -1;
    storage_unlock();
    if (!synced || closed != 0)
    {
        result = STORE_NET_IO_ERROR;
        goto done;
    }

    if (app->archive_sha256[0])
    {
        uint8_t digest[32];
        char hex[65];
        mbedtls_sha256_finish_ret(&sha, digest);
        format_hex_lower(digest, hex);
        if (strcasecmp(hex, app->archive_sha256) != 0)
        {
            storage_lock();
            if (storage_session_valid(STORAGE_SD, sd_session)) (void)unlink(part_path);
            storage_unlock();
            if (diag && diag_cap) snprintf(diag, diag_cap, "sha256_mismatch");
            result = STORE_NET_VERIFY_FAILED;
            goto done;
        }
    }

    storage_lock();
    bool renamed = false;
    if (storage_session_valid(STORAGE_SD, sd_session))
    {
        (void)unlink(final_path);
        renamed = (rename(part_path, final_path) == 0);
    }
    storage_unlock();
    if (!renamed)
    {
        result = STORE_NET_IO_ERROR;
        goto done;
    }

    snprintf(out_sap_path, out_sap_cap, "%s", final_path);
    result = STORE_NET_OK;

done:
    mbedtls_sha256_free(&sha);
    if (fd >= 0)
    {
        storage_lock();
        close(fd);
        storage_unlock();
    }
    epd_app_free(wbuf);
    return result;
}
