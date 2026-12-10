/* SPDX-License-Identifier: Apache-2.0 */
#include "epd_cloud.h"
#include "epd_cloud_build_config.h"
#include "epd_eval.h"
#include "epd_ota.h"
#include "epd_device_id.h"
#include "epd_crash_capture.h"
#include "epd_http_stream.h"
#include "epd_json.h"
#include "epd_memory.h"
#include "system_info.h"
#include "system_time.h"
#include "system_time_internal.h"
#include "storage.h"
#include "sleep_guard.h"
#include "network.h"
#include "wlan_service.h"
#include "bt_pan.h"
#include "battery.h"
#include "board_pm.h"
#include "epd_panel_pm.h"
#include "miniz.h"
#include "mem_section.h"
#include <cJSON.h>
#include <rtthread.h>
#include <rtm.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>
#endif

extern size_t epd_app_usage_snapshot(char (*out_ids)[32], uint32_t *out_counts, size_t cap, bool reset);

#define CLOUD_SECRET_PATH   "/flash/system/cloud_id.bin"
#define CLOUD_SECRET_SALT   "epd-cloud-secret-v1"
#define CLOUD_PREFS_PATH    "/flash/system/cloud_prefs.json"
#define CLOUD_OVERRIDE_PATH "/sdcard/.epd/cloud_override.json"

#define EV_NET        (1u << 0)
#define EV_CHECKIN    (1u << 1)
#define EV_EVAL_REQ   (1u << 2)
#define EV_EVAL_SYNC  (1u << 3)
#define EV_EVAL_EXIT  (1u << 4)
#define EV_OTA_CHECK  (1u << 5)
#define EV_GEO_FETCH  (1u << 6)

#define CLOUD_DEFAULT_COOLDOWN_S (6u * 3600u)
#define CLOUD_RESP_CAP           (32u * 1024u)

typedef struct
{
    bool initialized;
    bool configured;
    bool telemetry_enabled;
    bool registered;
    bool busy;

    char base_url[192];
    char host[128];
    uint16_t port;
    char path_prefix[64];
    char build_attest[96];
    char ota_pubkey_hex[68];
    char device_secret[96];
    char build_trust[16];

    int64_t time_offset_s;
    int64_t last_checkin_utc;
    uint32_t last_checkin_tick;
    uint32_t cooldown_s;
    uint32_t backoff_s;
    uint32_t next_retry_tick;
    uint32_t checkin_count;
    uint32_t crash_uploaded_count;
    int last_http_status;

    /* Delta baselines for passive telemetry */
    uint32_t prev_full_refresh;
    uint32_t prev_partial_refresh;
    uint64_t prev_deep_sleep_ms;
    uint64_t prev_uptime_ms;

    epd_cloud_geo_t cached_geo;
    epd_cloud_op_state_t eval_op_state;
    int eval_op_http_status;

    struct rt_event ev;
    struct rt_mutex lock;
    uint32_t net_sub;
    rt_thread_t worker;
} cloud_state_t;

L2_RET_BSS_SECT_BEGIN(epd_cloud_state)
static cloud_state_t s_cld L2_RET_BSS_SECT(epd_cloud_state);
L2_RET_BSS_SECT_END
static bool s_cld_zeroed;
static sleep_guard_owner_t s_cld_hold = { .id = "epd_cloud" };

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void ensure_cld_zeroed(void)
{
    if (!s_cld_zeroed)
    {
        memset(&s_cld, 0, sizeof(s_cld));
        rt_mutex_init(&s_cld.lock, "epd_cld", RT_IPC_FLAG_PRIO);
        rt_event_init(&s_cld.ev, "epd_cld", RT_IPC_FLAG_FIFO);
        s_cld.telemetry_enabled = true;
        s_cld.cooldown_s = CLOUD_DEFAULT_COOLDOWN_S;
        s_cld_zeroed = true;
    }
}

static bool parse_https_url(const char *url, char *host, size_t host_cap,
                            uint16_t *port, char *prefix, size_t prefix_cap)
{
    if (!url || strncmp(url, "https://", 8) != 0) return false;
    const char *p = url + 8;
    const char *slash = strchr(p, '/');
    const char *host_end = slash ? slash : (p + strlen(p));
    if (host_end <= p) return false;

    const char *colon = NULL;
    for (const char *c = p; c < host_end; ++c)
    {
        if (*c == ':') { colon = c; break; }
    }
    uint16_t parsed_port = 443u;
    const char *name_end = host_end;
    if (colon)
    {
        name_end = colon;
        long pv = strtol(colon + 1, NULL, 10);
        if (pv <= 0 || pv > 65535) return false;
        parsed_port = (uint16_t)pv;
    }
    size_t hlen = (size_t)(name_end - p);
    if (hlen == 0 || hlen >= host_cap) return false;
    memcpy(host, p, hlen);
    host[hlen] = '\0';
    *port = parsed_port;

    if (slash)
    {
        size_t plen = strlen(slash);
        while (plen > 0 && slash[plen - 1u] == '/') --plen;
        if (plen >= prefix_cap) return false;
        memcpy(prefix, slash, plen);
        prefix[plen] = '\0';
    }
    else
    {
        prefix[0] = '\0';
    }
    return true;
}

static void load_prefs(void)
{
    storage_lock();
    struct stat st;
    if (stat(CLOUD_PREFS_PATH, &st) == 0 && st.st_size > 0 && st.st_size <= 512)
    {
        char buf[516];
        int fd = open(CLOUD_PREFS_PATH, O_RDONLY);
        ssize_t r = (fd >= 0) ? read(fd, buf, (size_t)st.st_size) : -1;
        if (fd >= 0) close(fd);
        if (r > 0)
        {
            buf[r] = '\0';
            cJSON *root = NULL;
            if (epd_json_parse(buf, (size_t)r, &root) == EPD_JSON_OK && cJSON_IsObject(root))
            {
                const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "telemetry_enabled");
                if (cJSON_IsBool(t)) s_cld.telemetry_enabled = cJSON_IsTrue(t);
            }
            if (root) epd_json_delete(root);
        }
    }
    storage_unlock();
}

static bool save_prefs(void)
{
    char buf[96];
    int n = rt_snprintf(buf, sizeof(buf), "{\"telemetry_enabled\":%s}",
                        s_cld.telemetry_enabled ? "true" : "false");
    if (n <= 0) return false;
    bool ok = false;
    storage_lock();
    mkdir("/flash/system", 0755);
    int fd = open(CLOUD_PREFS_PATH ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0)
    {
        ssize_t w = write(fd, buf, (size_t)n);
        if (w == n) fsync(fd);
        close(fd);
        if (w == n)
        {
            unlink(CLOUD_PREFS_PATH);
            ok = (rename(CLOUD_PREFS_PATH ".tmp", CLOUD_PREFS_PATH) == 0);
        }
        else unlink(CLOUD_PREFS_PATH ".tmp");
    }
    storage_unlock();
    return ok;
}

static void load_secret(void)
{
    char sec[96];
    size_t len = 0;
    if (epd_device_decrypt_file(CLOUD_SECRET_PATH, CLOUD_SECRET_SALT, sec, sizeof(sec) - 1u, &len) && len >= 32u)
    {
        sec[len] = '\0';
        copy_str(s_cld.device_secret, sizeof(s_cld.device_secret), sec);
        s_cld.registered = true;
    }
    memset(sec, 0, sizeof(sec));
}

static void save_secret(const char *secret)
{
    if (!secret || strlen(secret) < 16u) return;
    storage_lock();
    mkdir("/flash/system", 0755);
    storage_unlock();
    if (epd_device_encrypt_file(CLOUD_SECRET_PATH, CLOUD_SECRET_SALT, secret, strlen(secret)))
    {
        copy_str(s_cld.device_secret, sizeof(s_cld.device_secret), secret);
        s_cld.registered = true;
    }
}

#if defined(EPD_DEBUG_CONSOLE) || defined(EPD_TEST_DEBUG)
/* Debug-only runtime override from /sdcard/.epd/cloud_override.json for local LAN verification. */
static void load_debug_override(void)
{
    if (!storage_card_io_available()) return;
    storage_lock();
    struct stat st;
    if (stat(CLOUD_OVERRIDE_PATH, &st) != 0 || st.st_size <= 0 || st.st_size > 2048)
    {
        storage_unlock();
        return;
    }
    char *buf = epd_app_alloc((size_t)st.st_size + 1u, EPD_APP_PSRAM);
    if (!buf) { storage_unlock(); return; }
    int fd = open(CLOUD_OVERRIDE_PATH, O_RDONLY);
    ssize_t r = (fd >= 0) ? read(fd, buf, (size_t)st.st_size) : -1;
    if (fd >= 0) close(fd);
    storage_unlock();

    if (r == (ssize_t)st.st_size)
    {
        buf[r] = '\0';
        cJSON *root = NULL;
        if (epd_json_parse(buf, (size_t)r, &root) == EPD_JSON_OK && cJSON_IsObject(root))
        {
            const cJSON *en = cJSON_GetObjectItemCaseSensitive(root, "enabled");
            const cJSON *u  = cJSON_GetObjectItemCaseSensitive(root, "base_url");
            const cJSON *at = cJSON_GetObjectItemCaseSensitive(root, "build_attest");
            const cJSON *pk = cJSON_GetObjectItemCaseSensitive(root, "ota_pubkey_hex");
            if (cJSON_IsBool(en) && cJSON_IsTrue(en) && cJSON_IsString(u) && u->valuestring[0])
            {
                if (parse_https_url(u->valuestring, s_cld.host, sizeof(s_cld.host),
                                    &s_cld.port, s_cld.path_prefix, sizeof(s_cld.path_prefix)))
                {
                    copy_str(s_cld.base_url, sizeof(s_cld.base_url), u->valuestring);
                    s_cld.configured = true;
                }
            }
            if (cJSON_IsString(at) && at->valuestring[0])
                copy_str(s_cld.build_attest, sizeof(s_cld.build_attest), at->valuestring);
            if (cJSON_IsString(pk) && strlen(pk->valuestring) == 64u)
                copy_str(s_cld.ota_pubkey_hex, sizeof(s_cld.ota_pubkey_hex), pk->valuestring);
        }
        if (root) epd_json_delete(root);
    }
    epd_app_free(buf);
}
#endif

/* ---------- Streaming HTTPS collector (supports custom port & X-Server-Time) ---------- */

typedef struct
{
    char *buf;
    size_t len;
    size_t cap;
    int64_t server_time;
    bool overflow;
} http_collect_t;

static bool ascii_ieq(const char *a, const char *b)
{
    while (*a && *b)
    {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return false;
        ++a; ++b;
    }
    return *a == '\0' && *b == '\0';
}

static bool collect_on_header(void *user, const char *name, const char *value)
{
    http_collect_t *c = (http_collect_t *)user;
    if (name && value && ascii_ieq(name, "X-Server-Time"))
    {
        long long st = strtoll(value, NULL, 10);
        if (st > 1700000000LL && st < 4100000000LL)
            c->server_time = (int64_t)st;
    }
    return true;
}

static epd_http_stream_action_t collect_on_body(void *user, const unsigned char *data,
                                                size_t size, bool *valid_data)
{
    http_collect_t *c = (http_collect_t *)user;
    if (valid_data) *valid_data = true;
    if (size == 0) return EPD_HTTP_STREAM_CONTINUE;
    if (c->len + size + 1u > c->cap)
    {
        c->overflow = true;
        return EPD_HTTP_STREAM_ERROR;
    }
    memcpy(c->buf + c->len, data, size);
    c->len += size;
    c->buf[c->len] = '\0';
    return EPD_HTTP_STREAM_CONTINUE;
}

static int64_t effective_unix_time(void)
{
    int64_t utc = system_time_get_utc();
    if (utc > 1700000000LL) return utc + s_cld.time_offset_s;
    if (s_cld.time_offset_s > 1700000000LL)
        return s_cld.time_offset_s + (int64_t)((uint64_t)rt_tick_get() / RT_TICK_PER_SECOND);
    return (int64_t)((uint64_t)rt_tick_get() / RT_TICK_PER_SECOND);
}

static void sync_server_time(int64_t server_time)
{
    if (server_time <= 1700000000LL || server_time >= 4100000000LL) return;
    int64_t local_utc = system_time_get_utc();
    if (local_utc > 1700000000LL)
    {
        s_cld.time_offset_s = server_time - local_utc;
    }
    else
    {
        /* Also help RTC sync if automatic time is on and RTC isn't set yet. */
        uint32_t tok = system_time_ntp_token();
        if (tok && system_time_apply_ntp(tok, server_time))
            s_cld.time_offset_s = 0;
        else
            s_cld.time_offset_s = server_time - (int64_t)((uint64_t)rt_tick_get() / RT_TICK_PER_SECOND);
    }
}

static bool http_raw_perform(const char *method, const char *path_and_query,
                             const epd_http_header_t *headers, size_t header_count,
                             const void *req_body, size_t req_len,
                             int *out_status, char **out_body, size_t *out_len,
                             int64_t *out_server_time)
{
    if (out_status) *out_status = 0;
    if (out_body) *out_body = NULL;
    if (out_len) *out_len = 0;
    if (out_server_time) *out_server_time = 0;

    if (!s_cld.configured || !network_ready()) return false;

    char full_path[288];
    if (s_cld.path_prefix[0])
        rt_snprintf(full_path, sizeof(full_path), "%s%s", s_cld.path_prefix, path_and_query);
    else
        copy_str(full_path, sizeof(full_path), path_and_query);

    char *buf = epd_app_alloc(CLOUD_RESP_CAP, EPD_APP_PSRAM);
    if (!buf) return false;
    buf[0] = '\0';

    http_collect_t col = { .buf = buf, .len = 0, .cap = CLOUD_RESP_CAP, .server_time = 0, .overflow = false };
    epd_http_stream_request_t req;
    memset(&req, 0, sizeof(req));
    req.struct_size = sizeof(req);
    req.version = EPD_HTTP_STREAM_VERSION;
    req.options = EPD_HTTP_STREAM_FIRST_BODY_DATA;
    req.host = s_cld.host;
    req.port = s_cld.port;
    req.path = full_path;
    req.method = method;
    req.headers = headers;
    req.header_count = header_count;
    req.body = req_body;
    req.body_size = req_len;
    req.body_limit = CLOUD_RESP_CAP - 1u;
    req.connect_timeout_ms = 12000u;
    req.send_idle_timeout_ms = 10000u;
    req.first_data_timeout_ms = 15000u;
    req.idle_timeout_ms = 10000u;
    req.total_timeout_ms = 25000u;
    req.on_header = collect_on_header;
    req.on_body = collect_on_body;
    req.user = &col;

    epd_http_stream_response_t resp;
    memset(&resp, 0, sizeof(resp));
    resp.struct_size = sizeof(resp);
    resp.version = EPD_HTTP_STREAM_VERSION;

    bool ok = epd_http_stream_perform(&req, &resp);
    if (out_status) *out_status = resp.status;
    if (out_server_time) *out_server_time = col.server_time;
    s_cld.last_http_status = resp.status;

    if (!ok || col.overflow)
    {
        epd_app_free(buf);
        return false;
    }
    if (out_body) *out_body = buf;
    else epd_app_free(buf);
    if (out_len) *out_len = col.len;
    return true;
}

bool epd_cloud_ensure_registered(void)
{
    if (!s_cld_zeroed || !s_cld.configured) return false;
    if (s_cld.registered && s_cld.device_secret[0]) return true;
    if (!network_ready()) return false;

    system_info_t si;
    system_info_identity(&si);
    char bt_mac[24] = {0};
    if (btpan_is_ready()) btpan_get_local_addr(bt_mac, sizeof(bt_mac));

    uint8_t nonce_raw[8];
    epd_device_random_bytes(nonce_raw, sizeof(nonce_raw));
    char nonce_hex[17];
    for (int i = 0; i < 8; ++i)
        rt_snprintf(nonce_hex + i * 2, 3, "%02x", nonce_raw[i]);

    cJSON *body = cJSON_CreateObject();
    if (!body) return false;
    cJSON_AddStringToObject(body, "chip_id", epd_device_id_get());
    cJSON_AddStringToObject(body, "uid_source", epd_device_id_uid_source());
    cJSON_AddStringToObject(body, "board_target", system_info_target());
    cJSON_AddStringToObject(body, "chip_rev", "1");
    cJSON_AddStringToObject(body, "bt_mac", bt_mac);
    cJSON_AddStringToObject(body, "fw_ver", si.ui_version);
    cJSON_AddNumberToObject(body, "fw_code", (double)EPD_FW_VERSION_CODE_VAL);
    cJSON_AddStringToObject(body, "build_id", system_info_build_id());
    cJSON_AddStringToObject(body, "build_attest", s_cld.build_attest);
    cJSON_AddStringToObject(body, "dfu_layout", "sf57-16m-v1");
    cJSON_AddStringToObject(body, "nonce", nonce_hex);
    char *txt = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!txt) return false;

    epd_http_header_t hdrs[1] = { { "Content-Type", "application/json" } };
    int status = 0;
    char *resp_body = NULL;
    size_t resp_len = 0;
    int64_t srv_time = 0;
    bool ok = http_raw_perform("POST", "/api/v1/device/register", hdrs, 1,
                               txt, strlen(txt), &status, &resp_body, &resp_len, &srv_time);
    cJSON_free(txt);
    if (srv_time) sync_server_time(srv_time);

    bool reg_ok = false;
    if (ok && status == 200 && resp_body)
    {
        cJSON *root = NULL;
        if (epd_json_parse(resp_body, resp_len, &root) == EPD_JSON_OK && cJSON_IsObject(root))
        {
            const cJSON *sec = cJSON_GetObjectItemCaseSensitive(root, "device_secret");
            const cJSON *st  = cJSON_GetObjectItemCaseSensitive(root, "server_time");
            const cJSON *tr  = cJSON_GetObjectItemCaseSensitive(root, "build_trust");
            if (cJSON_IsNumber(st)) sync_server_time((int64_t)st->valuedouble);
            if (cJSON_IsString(tr)) copy_str(s_cld.build_trust, sizeof(s_cld.build_trust), tr->valuestring);
            if (cJSON_IsString(sec) && strlen(sec->valuestring) >= 16u)
            {
                save_secret(sec->valuestring);
                reg_ok = true;
            }
        }
        if (root) epd_json_delete(root);
    }
    if (resp_body) epd_app_free(resp_body);
    return reg_ok;
}

bool epd_cloud_signed_request(const char *method, const char *path_and_query,
                              const void *req_body, size_t req_len,
                              const char *content_type, const char *content_encoding,
                              int *out_status, char **out_body, size_t *out_len)
{
    if (!epd_cloud_ensure_registered()) return false;

    /* Extract pure path (including optional prefix, excluding query string) for HMAC. */
    char sign_path[256];
    if (s_cld.path_prefix[0])
        rt_snprintf(sign_path, sizeof(sign_path), "%s%s", s_cld.path_prefix, path_and_query);
    else
        copy_str(sign_path, sizeof(sign_path), path_and_query);
    char *q = strchr(sign_path, '?');
    if (q) *q = '\0';

    for (int attempt = 0; attempt < 2; ++attempt)
    {
        char ts_str[24];
        int64_t ts_val = effective_unix_time();
        rt_snprintf(ts_str, sizeof(ts_str), "%lu", (unsigned long)(ts_val > 0 ? ts_val : 0));
        char sig_hex[65];
        if (!epd_device_hmac_sign(s_cld.device_secret, method, sign_path, ts_str,
                                  req_body, req_len, sig_hex))
            return false;

        epd_http_header_t hdrs[5];
        size_t hc = 0;
        hdrs[hc++] = (epd_http_header_t){ "X-EPD-Chip-ID", epd_device_id_get() };
        hdrs[hc++] = (epd_http_header_t){ "X-EPD-Timestamp", ts_str };
        hdrs[hc++] = (epd_http_header_t){ "X-EPD-Signature", sig_hex };
        if (content_type && content_type[0])
            hdrs[hc++] = (epd_http_header_t){ "Content-Type", content_type };
        if (content_encoding && content_encoding[0])
            hdrs[hc++] = (epd_http_header_t){ "Content-Encoding", content_encoding };

        int status = 0;
        char *body = NULL;
        size_t len = 0;
        int64_t srv_time = 0;
        bool ok = http_raw_perform(method, path_and_query, hdrs, hc,
                                   req_body, req_len, &status, &body, &len, &srv_time);
        if (srv_time) sync_server_time(srv_time);

        if (ok && status == 401 && attempt == 0)
        {
            /* Either clock skew (X-Server-Time synced above) or device was re-created/cleared on server. */
            bool need_rereg = (body && strstr(body, "device_not_registered") != NULL);
            if (body) epd_app_free(body);
            if (need_rereg)
            {
                s_cld.registered = false;
                s_cld.device_secret[0] = '\0';
                if (!epd_cloud_ensure_registered()) return false;
            }
            continue;
        }
        if (out_status) *out_status = status;
        if (out_body) *out_body = body;
        else if (body) epd_app_free(body);
        if (out_len) *out_len = len;
        return ok;
    }
    return false;
}

/* ---------- Gzip helper (RFC 1952 over miniz raw deflate) ---------- */

static uint32_t gzip_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i)
    {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}

static uint8_t *gzip_compress_psram(const void *src, size_t src_len, size_t *out_len)
{
    if (!src || src_len == 0 || !out_len) return NULL;
    size_t dst_cap = src_len + 128u;
    uint8_t *dst = epd_app_alloc(dst_cap, EPD_APP_PSRAM);
    if (!dst) return NULL;
    static const uint8_t hdr[10] = { 0x1f, 0x8b, 0x08, 0x00, 0, 0, 0, 0, 0x00, 0xff };
    memcpy(dst, hdr, 10u);
    size_t comp = tdefl_compress_mem_to_mem(dst + 10u, dst_cap - 18u, src, src_len,
                                            TDEFL_DEFAULT_MAX_PROBES);
    if (comp == 0)
    {
        epd_app_free(dst);
        return NULL;
    }
    uint32_t crc = gzip_crc32((const uint8_t *)src, src_len);
    uint32_t isize = (uint32_t)src_len;
    uint8_t *tr = dst + 10u + comp;
    tr[0] = (uint8_t)(crc & 0xFFu);
    tr[1] = (uint8_t)((crc >> 8) & 0xFFu);
    tr[2] = (uint8_t)((crc >> 16) & 0xFFu);
    tr[3] = (uint8_t)((crc >> 24) & 0xFFu);
    tr[4] = (uint8_t)(isize & 0xFFu);
    tr[5] = (uint8_t)((isize >> 8) & 0xFFu);
    tr[6] = (uint8_t)((isize >> 16) & 0xFFu);
    tr[7] = (uint8_t)((isize >> 24) & 0xFFu);
    *out_len = 10u + comp + 8u;
    return dst;
}

/* ---------- Crash upload & remote commands ---------- */

static void upload_pending_crashes(void)
{
    if (!s_cld.telemetry_enabled || strcmp(s_cld.build_trust, "official") != 0)
        return;

    for (int i = 0; i < 3; ++i)
    {
        char path[160];
        if (!epd_crash_next_pending(path, sizeof(path))) break;

        storage_lock();
        struct stat st;
        if (stat(path, &st) != 0 || st.st_size <= 0 || st.st_size > 64 * 1024)
        {
            storage_unlock();
            epd_crash_mark_uploaded(path);
            continue;
        }
        size_t sz = (size_t)st.st_size;
        char *raw = epd_app_alloc(sz + 1u, EPD_APP_PSRAM);
        if (!raw) { storage_unlock(); break; }
        int fd = open(path, O_RDONLY);
        ssize_t r = (fd >= 0) ? read(fd, raw, sz) : -1;
        if (fd >= 0) close(fd);
        storage_unlock();

        if (r != (ssize_t)sz) { epd_app_free(raw); break; }
        raw[sz] = '\0';

        size_t gz_len = 0;
        uint8_t *gz = gzip_compress_psram(raw, sz, &gz_len);
        const void *payload = gz ? (const void *)gz : (const void *)raw;
        size_t payload_len = gz ? gz_len : sz;
        const char *enc = gz ? "gzip" : NULL;

        int status = 0;
        char *resp = NULL;
        size_t resp_len = 0;
        bool ok = epd_cloud_signed_request("POST", "/api/v1/logs/upload",
                                           payload, payload_len,
                                           "application/json", enc,
                                           &status, &resp, &resp_len);
        if (gz) epd_app_free(gz);
        epd_app_free(raw);
        if (resp) epd_app_free(resp);

        if (ok && (status == 200 || status == 400 || status == 403 || status == 413))
        {
            epd_crash_mark_uploaded(path);
            if (status == 200) s_cld.crash_uploaded_count++;
        }
        else
        {
            break; /* Network error or 429: retry on next check-in */
        }
    }
}

static void fetch_and_apply_eval_bundle(void)
{
    int status = 0;
    char *body = NULL;
    size_t len = 0;
    if (!epd_cloud_signed_request("GET", "/api/v1/eval/bundle", NULL, 0, NULL, NULL,
                                  &status, &body, &len))
        return;

    if (status == 200 && body)
    {
        cJSON *root = NULL;
        if (epd_json_parse(body, len, &root) == EPD_JSON_OK && cJSON_IsObject(root))
        {
            const cJSON *jst = cJSON_GetObjectItemCaseSensitive(root, "status");
            const char *st = cJSON_IsString(jst) ? jst->valuestring : "none";
            if (strcmp(st, "approved") == 0)
            {
                const cJSON *jver = cJSON_GetObjectItemCaseSensitive(root, "config_version");
                const cJSON *jbun = cJSON_GetObjectItemCaseSensitive(root, "bundle");
                uint32_t ver = (cJSON_IsNumber(jver) && jver->valuedouble > 0) ? (uint32_t)jver->valuedouble : 1u;
                if (cJSON_IsObject(jbun))
                {
                    char *btxt = cJSON_PrintUnformatted(jbun);
                    if (btxt)
                    {
                        (void)epd_eval_apply_bundle_json(btxt, strlen(btxt), ver);
                        cJSON_free(btxt);
                    }
                }
            }
            else if (strcmp(st, "pending") == 0) epd_eval_set_status(EPD_EVAL_PENDING);
            else if (strcmp(st, "rejected") == 0) epd_eval_set_status(EPD_EVAL_REJECTED);
            else if (strcmp(st, "revoked") == 0) epd_eval_set_status(EPD_EVAL_REVOKED);
            else epd_eval_set_status(EPD_EVAL_NONE);
        }
        if (root) epd_json_delete(root);
    }
    if (body) epd_app_free(body);
}

static void parse_geo_json(const cJSON *jgeo, epd_cloud_geo_t *out)
{
    if (!cJSON_IsObject(jgeo) || !out) return;
    const cJSON *jc = cJSON_GetObjectItemCaseSensitive(jgeo, "city");
    const cJSON *ja = cJSON_GetObjectItemCaseSensitive(jgeo, "adm1");
    const cJSON *jco = cJSON_GetObjectItemCaseSensitive(jgeo, "country");
    const cJSON *jlon = cJSON_GetObjectItemCaseSensitive(jgeo, "lon");
    const cJSON *jlat = cJSON_GetObjectItemCaseSensitive(jgeo, "lat");
    const cJSON *jsrc = cJSON_GetObjectItemCaseSensitive(jgeo, "source");
    if (cJSON_IsNumber(jlon) && cJSON_IsNumber(jlat) &&
        (jlon->valuedouble != 0.0 || jlat->valuedouble != 0.0))
    {
        out->valid = true;
        copy_str(out->city, sizeof(out->city), cJSON_IsString(jc) ? jc->valuestring : "");
        copy_str(out->adm1, sizeof(out->adm1), cJSON_IsString(ja) ? ja->valuestring : "");
        copy_str(out->country, sizeof(out->country), cJSON_IsString(jco) ? jco->valuestring : "");
        out->lon = jlon->valuedouble;
        out->lat = jlat->valuedouble;
        copy_str(out->source, sizeof(out->source), cJSON_IsString(jsrc) ? jsrc->valuestring : "ip");
    }
}

static void ack_remote_command(int cmd_id, const char *status_str, const char *detail)
{
    char path[96];
    rt_snprintf(path, sizeof(path), "/api/v1/device/commands/%d/ack", cmd_id);
    char body[160];
    int n = rt_snprintf(body, sizeof(body), "{\"status\":\"%s\",\"detail\":\"%s\"}",
                        status_str ? status_str : "acked", detail ? detail : "");
    int st = 0;
    char *resp = NULL;
    size_t rlen = 0;
    (void)epd_cloud_signed_request("POST", path, body, (size_t)n, "application/json", NULL,
                                   &st, &resp, &rlen);
    if (resp) epd_app_free(resp);
}

static void execute_remote_commands(const cJSON *cmds)
{
    if (!cJSON_IsArray(cmds)) return;
    const cJSON *c = NULL;
    cJSON_ArrayForEach(c, cmds)
    {
        if (!cJSON_IsObject(c)) continue;
        const cJSON *jid = cJSON_GetObjectItemCaseSensitive(c, "id");
        const cJSON *jtype = cJSON_GetObjectItemCaseSensitive(c, "command");
        if (!cJSON_IsString(jtype)) jtype = cJSON_GetObjectItemCaseSensitive(c, "command_type");
        if (!cJSON_IsNumber(jid) || !cJSON_IsString(jtype)) continue;
        int cid = (int)jid->valuedouble;
        const char *ct = jtype->valuestring;
        if (strcmp(ct, "revoke_eval") == 0)
        {
            epd_eval_clear();
            ack_remote_command(cid, "acked", "eval_cleared");
        }
        else if (strcmp(ct, "refresh_eval_bundle") == 0)
        {
            fetch_and_apply_eval_bundle();
            ack_remote_command(cid, "acked", "eval_refreshed");
        }
        else if (strcmp(ct, "clear_ota_cache") == 0)
        {
            epd_ota_clear_cache();
            ack_remote_command(cid, "acked", "ota_cache_cleared");
        }
        else if (strcmp(ct, "upload_diag_snapshot") == 0)
        {
            epd_error_report("system", "diag_snapshot", "Remote diag_snapshot requested");
            upload_pending_crashes();
            ack_remote_command(cid, "acked", "diag_uploaded");
        }
        else if (strcmp(ct, "set_log_level") == 0)
        {
            ack_remote_command(cid, "acked", "log_level_applied");
        }
        else if (strcmp(ct, "force_checkin") == 0)
        {
            ack_remote_command(cid, "acked", "checkin_done");
        }
        else
        {
            ack_remote_command(cid, "ignored", "unknown_command");
        }
    }
}

static void parse_ota_offer_from_json(const cJSON *jota)
{
    if (!cJSON_IsObject(jota))
    {
        epd_ota_on_checkin_offer(NULL);
        return;
    }
    epd_ota_offer_t offer;
    memset(&offer, 0, sizeof(offer));
    const cJSON *f;
    f = cJSON_GetObjectItemCaseSensitive(jota, "release_id");
    if (cJSON_IsNumber(f)) offer.release_id = (uint32_t)f->valuedouble;
    f = cJSON_GetObjectItemCaseSensitive(jota, "version_name");
    if (cJSON_IsString(f)) copy_str(offer.version_name, sizeof(offer.version_name), f->valuestring);
    f = cJSON_GetObjectItemCaseSensitive(jota, "version_code");
    if (cJSON_IsNumber(f)) offer.version_code = (uint32_t)f->valuedouble;
    f = cJSON_GetObjectItemCaseSensitive(jota, "build_id");
    if (cJSON_IsString(f)) copy_str(offer.build_id, sizeof(offer.build_id), f->valuestring);
    f = cJSON_GetObjectItemCaseSensitive(jota, "changelog");
    if (cJSON_IsString(f)) copy_str(offer.changelog, sizeof(offer.changelog), f->valuestring);
    f = cJSON_GetObjectItemCaseSensitive(jota, "package_url");
    if (cJSON_IsString(f)) copy_str(offer.package_url, sizeof(offer.package_url), f->valuestring);
    f = cJSON_GetObjectItemCaseSensitive(jota, "package_size");
    if (!cJSON_IsNumber(f)) f = cJSON_GetObjectItemCaseSensitive(jota, "package_bytes");
    if (cJSON_IsNumber(f)) offer.package_size = (uint64_t)f->valuedouble;
    f = cJSON_GetObjectItemCaseSensitive(jota, "package_sha256");
    if (cJSON_IsString(f)) copy_str(offer.package_sha256, sizeof(offer.package_sha256), f->valuestring);
    f = cJSON_GetObjectItemCaseSensitive(jota, "package_sig");
    if (cJSON_IsString(f)) copy_str(offer.package_sig, sizeof(offer.package_sig), f->valuestring);
    f = cJSON_GetObjectItemCaseSensitive(jota, "is_mandatory");
    if (!cJSON_IsBool(f)) f = cJSON_GetObjectItemCaseSensitive(jota, "mandatory");
    offer.mandatory = cJSON_IsBool(f) && cJSON_IsTrue(f);
    f = cJSON_GetObjectItemCaseSensitive(jota, "migrate_flash_config");
    offer.migrate_flash_config = cJSON_IsBool(f) && cJSON_IsTrue(f);

    if (offer.release_id > 0 && offer.version_code > EPD_FW_VERSION_CODE_VAL && offer.package_sha256[0])
        epd_ota_on_checkin_offer(&offer);
    else
        epd_ota_on_checkin_offer(NULL);
}

static bool perform_checkin(void)
{
    if (!s_cld.configured || !network_ready()) return false;
    if (!epd_cloud_ensure_registered()) return false;

    system_info_t si;
    system_info_identity(&si);
    epd_eval_snapshot_t evs;
    epd_eval_get_snapshot(&evs);

    cJSON *root = cJSON_CreateObject();
    if (!root) return false;
    cJSON_AddStringToObject(root, "fw_ver", si.ui_version);
    cJSON_AddNumberToObject(root, "fw_code", (double)EPD_FW_VERSION_CODE_VAL);
    cJSON_AddStringToObject(root, "build_id", system_info_build_id());
    cJSON_AddStringToObject(root, "build_attest", s_cld.build_attest);
    cJSON_AddStringToObject(root, "dfu_layout", "sf57-16m-v1");
    cJSON_AddStringToObject(root, "lang", "zh_cn");
    cJSON_AddNumberToObject(root, "eval_config_ver", (double)evs.config_version);
    cJSON_AddBoolToObject(root, "telemetry_enabled", s_cld.telemetry_enabled);

    /* Collect passive telemetry deltas ONLY when user privacy toggle is ON. */
    uint32_t cur_full = 0, cur_part = 0, cur_err = 0;
    board_pm_stats_t pm;
    uint64_t now_up_ms = (uint64_t)rt_tick_get() * 1000u / RT_TICK_PER_SECOND;
    if (s_cld.telemetry_enabled)
    {
        epd_panel_get_stats(&cur_full, &cur_part, &cur_err);
        board_pm_get_stats(&pm);
        battery_snapshot_t bat;
        battery_get_snapshot(&bat);
        wlan_radio_status_t wrs;
        memset(&wrs, 0, sizeof(wrs));
        (void)wlan_service_radio_status(&wrs);
        uint32_t boots = 0, crashes = 0, reset_r = 0;
        epd_crash_get_boot_stats(&boots, &crashes, &reset_r);

        uint32_t d_full = (cur_full >= s_cld.prev_full_refresh) ? (cur_full - s_cld.prev_full_refresh) : cur_full;
        uint32_t d_part = (cur_part >= s_cld.prev_partial_refresh) ? (cur_part - s_cld.prev_partial_refresh) : cur_part;
        uint64_t d_deep_s = (pm.deep_sleep_ms >= s_cld.prev_deep_sleep_ms)
                            ? ((pm.deep_sleep_ms - s_cld.prev_deep_sleep_ms) / 1000u)
                            : (pm.deep_sleep_ms / 1000u);
        uint64_t d_up_s = (now_up_ms >= s_cld.prev_uptime_ms)
                          ? ((now_up_ms - s_cld.prev_uptime_ms) / 1000u)
                          : (now_up_ms / 1000u);

        cJSON *m = cJSON_AddObjectToObject(root, "metrics");
        cJSON_AddNumberToObject(m, "uptime_s", (double)d_up_s);
        cJSON_AddNumberToObject(m, "deep_sleep_s", (double)d_deep_s);
        cJSON_AddNumberToObject(m, "epd_full_refresh", (double)d_full);
        cJSON_AddNumberToObject(m, "epd_partial_refresh", (double)d_part);
        cJSON_AddNumberToObject(m, "epd_errors", (double)cur_err);
        cJSON_AddNumberToObject(m, "boot_count", (double)boots);
        cJSON_AddNumberToObject(m, "crash_count", (double)crashes);
        if (bat.voltage_valid) cJSON_AddNumberToObject(m, "battery_mv", (double)bat.voltage_mv);
        if (bat.percentage_valid && bat.percentage >= 0) cJSON_AddNumberToObject(m, "battery_pct", (double)bat.percentage);
        cJSON_AddBoolToObject(m, "charging", bat.charging);
        if (wrs.connected && wrs.rssi != 0) cJSON_AddNumberToObject(m, "wifi_rssi", (double)wrs.rssi);

        char app_ids[12][32];
        uint32_t app_cnts[12];
        size_t app_n = epd_app_usage_snapshot(app_ids, app_cnts, 12, false);
        if (app_n > 0)
        {
            cJSON *usage = cJSON_AddObjectToObject(m, "app_opens");
            for (size_t i = 0; i < app_n; ++i)
                cJSON_AddNumberToObject(usage, app_ids[i], (double)app_cnts[i]);
        }
    }

    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!txt) return false;

    int status = 0;
    char *resp_body = NULL;
    size_t resp_len = 0;
    bool ok = epd_cloud_signed_request("POST", "/api/v1/device/checkin",
                                       txt, strlen(txt), "application/json", NULL,
                                       &status, &resp_body, &resp_len);
    cJSON_free(txt);

    bool success = false;
    if (ok && status == 200 && resp_body)
    {
        cJSON *jresp = NULL;
        if (epd_json_parse(resp_body, resp_len, &jresp) == EPD_JSON_OK && cJSON_IsObject(jresp))
        {
            success = true;
            const cJSON *jst = cJSON_GetObjectItemCaseSensitive(jresp, "server_time");
            if (cJSON_IsNumber(jst)) sync_server_time((int64_t)jst->valuedouble);

            const cJSON *jci = cJSON_GetObjectItemCaseSensitive(jresp, "checkin_interval_s");
            if (cJSON_IsNumber(jci) && jci->valuedouble >= 300.0 && jci->valuedouble <= 86400.0)
                s_cld.cooldown_s = (uint32_t)jci->valuedouble;

            const cJSON *jtr = cJSON_GetObjectItemCaseSensitive(jresp, "build_trust");
            if (cJSON_IsString(jtr)) copy_str(s_cld.build_trust, sizeof(s_cld.build_trust), jtr->valuestring);

            /* Advance telemetry delta baselines on accepted check-in. */
            if (s_cld.telemetry_enabled)
            {
                s_cld.prev_full_refresh = cur_full;
                s_cld.prev_partial_refresh = cur_part;
                s_cld.prev_deep_sleep_ms = pm.deep_sleep_ms;
                s_cld.prev_uptime_ms = now_up_ms;
                char dummy_ids[12][32]; uint32_t dummy_cnts[12];
                (void)epd_app_usage_snapshot(dummy_ids, dummy_cnts, 12, true);
            }

            /* Cache GeoIP */
            const cJSON *jgeo = cJSON_GetObjectItemCaseSensitive(jresp, "geo");
            if (cJSON_IsObject(jgeo))
            {
                rt_mutex_take(&s_cld.lock, RT_WAITING_FOREVER);
                parse_geo_json(jgeo, &s_cld.cached_geo);
                rt_mutex_release(&s_cld.lock);
            }

            /* OTA offer */
            parse_ota_offer_from_json(cJSON_GetObjectItemCaseSensitive(jresp, "ota"));

            /* Eval status & config_version sync (zero TTL) */
            const cJSON *jev = cJSON_GetObjectItemCaseSensitive(jresp, "eval");
            if (cJSON_IsObject(jev))
            {
                const cJSON *es = cJSON_GetObjectItemCaseSensitive(jev, "status");
                const cJSON *ev = cJSON_GetObjectItemCaseSensitive(jev, "config_version");
                const cJSON *ea = cJSON_GetObjectItemCaseSensitive(jev, "auto_activate");
                const char *st_str = cJSON_IsString(es) ? es->valuestring : "none";
                uint32_t srv_ver = (cJSON_IsNumber(ev) && ev->valuedouble > 0) ? (uint32_t)ev->valuedouble : 0u;
                bool allow_auto = !cJSON_IsBool(ea) || cJSON_IsTrue(ea);
                epd_eval_snapshot_t cur_ev;
                epd_eval_get_snapshot(&cur_ev);
                if (strcmp(st_str, "approved") == 0)
                {
                    if ((cur_ev.active && cur_ev.config_version != srv_ver) ||
                        (!cur_ev.active && allow_auto))
                        fetch_and_apply_eval_bundle();
                }
                else if (strcmp(st_str, "pending") == 0)
                {
                    epd_eval_set_status(EPD_EVAL_PENDING);
                }
                else if (strcmp(st_str, "rejected") == 0)
                {
                    epd_eval_set_status(EPD_EVAL_REJECTED);
                }
                else if (strcmp(st_str, "revoked") == 0 || strcmp(st_str, "none") == 0)
                {
                    if (cur_ev.active) epd_eval_clear();
                    else epd_eval_set_status(strcmp(st_str, "revoked") == 0 ? EPD_EVAL_REVOKED : EPD_EVAL_NONE);
                }
            }

            /* Remote commands */
            execute_remote_commands(cJSON_GetObjectItemCaseSensitive(jresp, "commands"));

            s_cld.checkin_count++;
            s_cld.last_checkin_utc = effective_unix_time();
            s_cld.last_checkin_tick = (uint32_t)rt_tick_get();
            s_cld.backoff_s = 0;
        }
        if (jresp) epd_json_delete(jresp);
    }
    if (resp_body) epd_app_free(resp_body);

    if (success)
    {
        epd_ota_confirm_boot_if_due();
        upload_pending_crashes();
    }
    else
    {
        /* Silent exponential backoff: 300s -> 900s -> 3600s -> 21600s */
        if (s_cld.backoff_s == 0) s_cld.backoff_s = 300u;
        else if (s_cld.backoff_s < 900u) s_cld.backoff_s = 900u;
        else if (s_cld.backoff_s < 3600u) s_cld.backoff_s = 3600u;
        else s_cld.backoff_s = CLOUD_DEFAULT_COOLDOWN_S;
        s_cld.next_retry_tick = (uint32_t)rt_tick_get() + rt_tick_from_millisecond(s_cld.backoff_s * 1000u);
    }
    return success;
}

static void handle_eval_request_op(void)
{
    if (!s_cld.configured) { s_cld.eval_op_state = EPD_CLOUD_OP_UNCONFIGURED; return; }
    if (!network_ready())  { s_cld.eval_op_state = EPD_CLOUD_OP_OFFLINE; return; }

    system_info_t si;
    system_info_identity(&si);
    cJSON *body = cJSON_CreateObject();
    if (!body) { s_cld.eval_op_state = EPD_CLOUD_OP_ERROR; return; }
    cJSON_AddStringToObject(body, "fw_ver", si.ui_version);
    cJSON_AddStringToObject(body, "build_id", system_info_build_id());
    char *txt = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!txt) { s_cld.eval_op_state = EPD_CLOUD_OP_ERROR; return; }

    int status = 0;
    char *resp = NULL;
    size_t len = 0;
    bool ok = epd_cloud_signed_request("POST", "/api/v1/eval/request",
                                       txt, strlen(txt), "application/json", NULL,
                                       &status, &resp, &len);
    cJSON_free(txt);
    s_cld.eval_op_http_status = status;

    if (ok && status == 200 && resp)
    {
        cJSON *root = NULL;
        if (epd_json_parse(resp, len, &root) == EPD_JSON_OK && cJSON_IsObject(root))
        {
            const cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "status");
            const char *ss = cJSON_IsString(st) ? st->valuestring : "pending";
            if (strcmp(ss, "approved") == 0) fetch_and_apply_eval_bundle();
            else if (strcmp(ss, "pending") == 0) epd_eval_set_status(EPD_EVAL_PENDING);
            else if (strcmp(ss, "rejected") == 0) epd_eval_set_status(EPD_EVAL_REJECTED);
        }
        if (root) epd_json_delete(root);
        s_cld.eval_op_state = EPD_CLOUD_OP_OK;
    }
    else
    {
        s_cld.eval_op_state = EPD_CLOUD_OP_ERROR;
    }
    if (resp) epd_app_free(resp);
}

static void handle_eval_sync_op(void)
{
    if (!s_cld.configured) { s_cld.eval_op_state = EPD_CLOUD_OP_UNCONFIGURED; return; }
    if (!network_ready())  { s_cld.eval_op_state = EPD_CLOUD_OP_OFFLINE; return; }
    fetch_and_apply_eval_bundle();
    s_cld.eval_op_state = EPD_CLOUD_OP_OK;
}

static void handle_eval_exit_op(void)
{
    /* Always clear local eval vault immediately even if offline. */
    epd_eval_clear();
    if (s_cld.configured && network_ready())
    {
        int status = 0;
        char *resp = NULL;
        size_t len = 0;
        (void)epd_cloud_signed_request("POST", "/api/v1/eval/exit", "{}", 2,
                                       "application/json", NULL, &status, &resp, &len);
        s_cld.eval_op_http_status = status;
        if (resp) epd_app_free(resp);
    }
    s_cld.eval_op_state = EPD_CLOUD_OP_OK;
}

static void cloud_worker_entry(void *arg)
{
    (void)arg;
    for (;;)
    {
        rt_uint32_t recved = 0;
        /* Wait indefinitely — zero periodic wakeup while idle! */
        rt_event_recv(&s_cld.ev,
                      EV_NET | EV_CHECKIN | EV_EVAL_REQ | EV_EVAL_SYNC | EV_EVAL_EXIT | EV_OTA_CHECK | EV_GEO_FETCH,
                      RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR,
                      RT_WAITING_FOREVER, &recved);

        if (!sleep_guard_acquire_drain(&s_cld_hold)) continue;
        s_cld.busy = true;

        if (recved & EV_EVAL_EXIT)
            handle_eval_exit_op();
        if (recved & EV_EVAL_REQ)
            handle_eval_request_op();
        if (recved & EV_EVAL_SYNC)
            handle_eval_sync_op();
        if (recved & EV_GEO_FETCH)
        {
            epd_cloud_geo_t g;
            bool ok = epd_cloud_fetch_geo_ip(&g);
            long lon_e4 = (long)(g.lon * 10000.0);
            long lat_e4 = (long)(g.lat * 10000.0);
            rt_kprintf("epd_cloud: geo ok=%u city=%s adm1=%s lon_e4=%ld lat_e4=%ld src=%s\n",
                       (unsigned)ok, g.city, g.adm1, lon_e4, lat_e4, g.source);
        }

        if ((recved & EV_CHECKIN) || (recved & EV_NET))
        {
            if (network_ready())
            {
                bool forced = (recved & EV_CHECKIN) != 0;
                uint32_t now = (uint32_t)rt_tick_get();
                uint32_t elapsed_s = s_cld.checkin_count == 0
                                     ? s_cld.cooldown_s
                                     : (uint32_t)((uint64_t)(now - s_cld.last_checkin_tick) / RT_TICK_PER_SECOND);
                bool backoff_ok = (s_cld.backoff_s == 0) || ((int32_t)(now - s_cld.next_retry_tick) >= 0);
                if (forced || (elapsed_s >= s_cld.cooldown_s && backoff_ok))
                {
                    (void)perform_checkin();
                }
                else
                {
                    /* Still confirm pending post-DFU boot once 30s uptime passes. */
                    epd_ota_confirm_boot_if_due();
                }
            }
        }

        s_cld.busy = false;
        sleep_guard_release(&s_cld_hold);
    }
}

void epd_cloud_init(void)
{
    ensure_cld_zeroed();
    if (s_cld.initialized) return;
    s_cld.initialized = true;

    load_prefs();
    load_secret();

    copy_str(s_cld.build_attest, sizeof(s_cld.build_attest), EPD_BUILD_ATTEST_STR);
    copy_str(s_cld.ota_pubkey_hex, sizeof(s_cld.ota_pubkey_hex), EPD_OTA_PUBKEY_HEX_STR);

#if EPD_CLOUD_DEFAULT_ENABLED
    if (EPD_CLOUD_DEFAULT_BASE_URL[0] &&
        parse_https_url(EPD_CLOUD_DEFAULT_BASE_URL, s_cld.host, sizeof(s_cld.host),
                        &s_cld.port, s_cld.path_prefix, sizeof(s_cld.path_prefix)))
    {
        copy_str(s_cld.base_url, sizeof(s_cld.base_url), EPD_CLOUD_DEFAULT_BASE_URL);
        s_cld.configured = true;
    }
#endif

#if defined(EPD_DEBUG_CONSOLE) || defined(EPD_TEST_DEBUG)
    load_debug_override();
#endif

    /* Open-source default OFF: do NOT create worker or subscribe to network events. */
    if (!s_cld.configured)
    {
        rt_kprintf("epd_cloud: disabled (community/offline build — 0 cloud traffic)\n");
        return;
    }

    s_cld.net_sub = network_subscribe(&s_cld.ev, EV_NET);
    s_cld.worker = epd_thread_create_psram("epd_cld", cloud_worker_entry, NULL, 10240u, 24u, 10u);
    if (s_cld.worker) rt_thread_startup(s_cld.worker);
    rt_kprintf("epd_cloud: enabled host=%s:%u flavor=%s\n",
               s_cld.host, (unsigned)s_cld.port, EPD_BUILD_FLAVOR_STR);
}

bool epd_cloud_is_configured(void)
{
    return s_cld_zeroed && s_cld.configured;
}

bool epd_cloud_telemetry_enabled(void)
{
    return s_cld_zeroed ? s_cld.telemetry_enabled : false;
}

bool epd_cloud_set_telemetry_enabled(bool enabled)
{
    ensure_cld_zeroed();
    s_cld.telemetry_enabled = enabled;
    return save_prefs();
}

uint32_t epd_cloud_fw_version_code(void)
{
    return (uint32_t)EPD_FW_VERSION_CODE_VAL;
}

const char *epd_cloud_ota_pubkey_hex(void)
{
    return s_cld_zeroed ? s_cld.ota_pubkey_hex : EPD_OTA_PUBKEY_HEX_STR;
}

bool epd_cloud_get_endpoint(char *host_out, size_t host_cap, uint16_t *port_out,
                            char *prefix_out, size_t prefix_cap)
{
    if (!s_cld_zeroed || !s_cld.configured) return false;
    if (host_out && host_cap > 0) copy_str(host_out, host_cap, s_cld.host);
    if (port_out) *port_out = s_cld.port;
    if (prefix_out && prefix_cap > 0) copy_str(prefix_out, prefix_cap, s_cld.path_prefix);
    return true;
}

void epd_cloud_get_status(epd_cloud_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s_cld_zeroed) return;
    out->configured = s_cld.configured;
    out->telemetry_enabled = s_cld.telemetry_enabled;
    out->registered = s_cld.registered;
    out->busy = s_cld.busy;
    copy_str(out->build_trust, sizeof(out->build_trust), s_cld.build_trust);
    copy_str(out->host, sizeof(out->host), s_cld.host);
    out->port = s_cld.port;
    out->last_http_status = s_cld.last_http_status;
    out->last_checkin_utc = s_cld.last_checkin_utc;
    out->checkin_count = s_cld.checkin_count;
    out->crash_uploaded_count = s_cld.crash_uploaded_count;
}

void epd_cloud_trigger_checkin(void)
{
    if (!s_cld_zeroed || !s_cld.configured) return;
    rt_event_send(&s_cld.ev, EV_CHECKIN);
}

void epd_cloud_request_eval_async(void)
{
    ensure_cld_zeroed();
    if (!s_cld.configured) { s_cld.eval_op_state = EPD_CLOUD_OP_UNCONFIGURED; return; }
    s_cld.eval_op_state = EPD_CLOUD_OP_RUNNING;
    rt_event_send(&s_cld.ev, EV_EVAL_REQ);
}

void epd_cloud_sync_eval_async(void)
{
    ensure_cld_zeroed();
    if (!s_cld.configured) { s_cld.eval_op_state = EPD_CLOUD_OP_UNCONFIGURED; return; }
    s_cld.eval_op_state = EPD_CLOUD_OP_RUNNING;
    rt_event_send(&s_cld.ev, EV_EVAL_SYNC);
}

void epd_cloud_exit_eval_async(void)
{
    ensure_cld_zeroed();
    if (!s_cld.configured)
    {
        epd_eval_clear();
        s_cld.eval_op_state = EPD_CLOUD_OP_OK;
        return;
    }
    s_cld.eval_op_state = EPD_CLOUD_OP_RUNNING;
    rt_event_send(&s_cld.ev, EV_EVAL_EXIT);
}

epd_cloud_op_state_t epd_cloud_eval_op_state(int *out_http_status)
{
    if (out_http_status) *out_http_status = s_cld_zeroed ? s_cld.eval_op_http_status : 0;
    return s_cld_zeroed ? s_cld.eval_op_state : EPD_CLOUD_OP_IDLE;
}

/* ---------- Geo-IP API (RTM_EXPORTed for Weather .sap) ---------- */

bool epd_cloud_get_cached_geo(epd_cloud_geo_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!s_cld_zeroed) return false;
    rt_mutex_take(&s_cld.lock, RT_WAITING_FOREVER);
    bool ok = s_cld.cached_geo.valid;
    if (ok) *out = s_cld.cached_geo;
    rt_mutex_release(&s_cld.lock);
    return ok;
}
RTM_EXPORT(epd_cloud_get_cached_geo);

bool epd_cloud_fetch_geo_ip(epd_cloud_geo_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!s_cld_zeroed || !s_cld.configured || !network_ready()) return false;

    int status = 0;
    char *body = NULL;
    size_t len = 0;
    int64_t srv_time = 0;
    bool ok = http_raw_perform("GET", "/api/v1/geo/ip", NULL, 0, NULL, 0,
                               &status, &body, &len, &srv_time);
    if (srv_time) sync_server_time(srv_time);

    bool valid = false;
    if (ok && status == 200 && body)
    {
        cJSON *root = NULL;
        if (epd_json_parse(body, len, &root) == EPD_JSON_OK && cJSON_IsObject(root))
        {
            epd_cloud_geo_t parsed;
            memset(&parsed, 0, sizeof(parsed));
            parse_geo_json(root, &parsed);
            if (parsed.valid)
            {
                rt_mutex_take(&s_cld.lock, RT_WAITING_FOREVER);
                s_cld.cached_geo = parsed;
                rt_mutex_release(&s_cld.lock);
                *out = parsed;
                valid = true;
            }
        }
        if (root) epd_json_delete(root);
    }
    if (body) epd_app_free(body);
    return valid;
}
RTM_EXPORT(epd_cloud_fetch_geo_ip);

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static void epd_cloud_cmd(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0)
    {
        epd_cloud_status_t st;
        epd_cloud_get_status(&st);
        epd_eval_snapshot_t ev;
        epd_eval_get_snapshot(&ev);
        epd_ota_snapshot_t ota;
        epd_ota_get_snapshot(&ota);
        rt_kprintf("epd_cloud: cfg=%u host=%s:%u reg=%u trust=%s tele=%u checkins=%lu crashes_up=%lu http=%d\n",
                   (unsigned)st.configured, st.host, (unsigned)st.port,
                   (unsigned)st.registered, st.build_trust, (unsigned)st.telemetry_enabled,
                   (unsigned long)st.checkin_count, (unsigned long)st.crash_uploaded_count, st.last_http_status);
        rt_kprintf("epd_id: chip_id=%s short=%s src=%s\n",
                   epd_device_id_get(), epd_device_id_short(), epd_device_id_uid_source());
        rt_kprintf("epd_eval: active=%u status=%d ver=%lu ai=%lu speech=%u weather=%u\n",
                   (unsigned)ev.active, (int)ev.status, (unsigned long)ev.config_version,
                   (unsigned long)ev.ai_profile_count, (unsigned)ev.has_speech, (unsigned)ev.has_weather);
        rt_kprintf("epd_ota: state=%d err=%d has_offer=%u ver=%s(%lu) prog=%u%%\n",
                   (int)ota.state, (int)ota.error, (unsigned)ota.has_offer,
                   ota.offer.version_name, (unsigned long)ota.offer.version_code, (unsigned)ota.progress_pct);
        return;
    }
    if (strcmp(argv[1], "checkin") == 0)      { epd_cloud_trigger_checkin(); rt_kprintf("epd_cloud: checkin triggered\n"); }
    else if (strcmp(argv[1], "eval_req") == 0){ epd_cloud_request_eval_async(); rt_kprintf("epd_cloud: eval_req triggered\n"); }
    else if (strcmp(argv[1], "eval_sync") == 0){ epd_cloud_sync_eval_async(); rt_kprintf("epd_cloud: eval_sync triggered\n"); }
    else if (strcmp(argv[1], "eval_exit") == 0){ epd_cloud_exit_eval_async(); rt_kprintf("epd_cloud: eval_exit triggered\n"); }
    else if (strcmp(argv[1], "ota_check") == 0){ (void)epd_ota_check_now(); rt_kprintf("epd_cloud: ota_check triggered\n"); }
    else if (strcmp(argv[1], "ota_dl") == 0)   { (void)epd_ota_start_download(); rt_kprintf("epd_cloud: ota_dl triggered\n"); }
    else if (strcmp(argv[1], "ota_install") == 0){ bool ok = epd_ota_install_now(); rt_kprintf("epd_cloud: ota_install=%d\n", (int)ok); }
    else if (strcmp(argv[1], "geo") == 0)
    {
        if (s_cld.configured && s_cld.worker)
        {
            rt_event_send(&s_cld.ev, EV_GEO_FETCH);
            rt_kprintf("epd_cloud: geo fetch queued\n");
        }
        else
        {
            rt_kprintf("epd_cloud: geo ok=0 (unconfigured)\n");
        }
    }
    else if (strcmp(argv[1], "privacy") == 0 && argc >= 3)
    {
        bool en = atoi(argv[2]) != 0;
        epd_cloud_set_telemetry_enabled(en);
        rt_kprintf("epd_cloud: telemetry_enabled=%u\n", (unsigned)en);
    }
    else if (strcmp(argv[1], "reload_override") == 0)
    {
        load_debug_override();
        if (s_cld.configured && !s_cld.worker)
        {
            s_cld.net_sub = network_subscribe(&s_cld.ev, EV_NET);
            s_cld.worker = epd_thread_create_psram("epd_cld", cloud_worker_entry, NULL, 10240u, 24u, 10u);
            if (s_cld.worker) rt_thread_startup(s_cld.worker);
        }
        rt_kprintf("epd_cloud: override cfg=%u host=%s:%u\n", (unsigned)s_cld.configured, s_cld.host, (unsigned)s_cld.port);
    }
    else
    {
        rt_kprintf("usage: epd_cloud [status|checkin|geo|eval_req|eval_sync|eval_exit|ota_check|ota_dl|ota_install|privacy <0|1>|reload_override]\n");
    }
}
MSH_CMD_EXPORT_ALIAS(epd_cloud_cmd, epd_cloud, Cloud ops diagnostic and test commands);
#endif
