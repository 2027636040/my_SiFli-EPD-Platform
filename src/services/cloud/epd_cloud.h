/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_CLOUD_H
#define EPD_CLOUD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    bool valid;
    char city[64];
    char adm1[64];
    char country[8];
    double lon;
    double lat;
    char source[32];
} epd_cloud_geo_t;

typedef struct
{
    bool configured;
    bool telemetry_enabled;
    bool registered;
    bool busy;
    char build_trust[16];     /* "official" / "unofficial" / "" */
    char host[128];
    uint16_t port;
    int last_http_status;
    int64_t last_checkin_utc;
    uint32_t checkin_count;
    uint32_t crash_uploaded_count;
} epd_cloud_status_t;

typedef enum
{
    EPD_CLOUD_OP_IDLE = 0,
    EPD_CLOUD_OP_RUNNING,
    EPD_CLOUD_OP_OK,
    EPD_CLOUD_OP_UNCONFIGURED,
    EPD_CLOUD_OP_OFFLINE,
    EPD_CLOUD_OP_ERROR,
} epd_cloud_op_state_t;

/** Initialize cloud service. In open-source default builds (OFF / empty URL),
 *  does zero network I/O, zero thread creation, zero timers, and zero wakeups. */
void epd_cloud_init(void);

/** True only when cloud is enabled and has a valid HTTPS base URL. */
bool epd_cloud_is_configured(void);

/** User privacy toggle ("匿名诊断与统计"). Persisted to /flash/system/cloud_prefs.json. */
bool epd_cloud_telemetry_enabled(void);
bool epd_cloud_set_telemetry_enabled(bool enabled);

/** Current firmware monotonic version code (EPD_FW_VERSION_CODE_VAL). */
uint32_t epd_cloud_fw_version_code(void);

/** Build-time (or debug override) Ed25519 OTA manifest verification public key hex (64 chars). */
const char *epd_cloud_ota_pubkey_hex(void);

/** Parsed cloud HTTPS endpoint components (valid when epd_cloud_is_configured()). */
bool epd_cloud_get_endpoint(char *host_out, size_t host_cap, uint16_t *port_out,
                            char *prefix_out, size_t prefix_cap);

/** Read cloud service status snapshot (nonblocking). */
void epd_cloud_get_status(epd_cloud_status_t *out);

/** Trigger nonblocking piggyback check-in (no-op if unconfigured or network down). */
void epd_cloud_trigger_checkin(void);

/** Async Eval-mode requests (used by About 5-tap modal). */
void epd_cloud_request_eval_async(void);
void epd_cloud_sync_eval_async(void);
void epd_cloud_exit_eval_async(void);
epd_cloud_op_state_t epd_cloud_eval_op_state(int *out_http_status);

/** Shared signed HTTPS helper for epd_ota & epd_cloud (runs on worker thread).
 *  path_and_query must start with '/' (e.g. "/api/v1/ota/check?lang=zh_cn").
 *  Signature is computed over path without query string to match FastAPI request.url.path.
 *  Caller frees *out_body with epd_app_free(). */
bool epd_cloud_signed_request(const char *method, const char *path_and_query,
                              const void *req_body, size_t req_len,
                              const char *content_type, const char *content_encoding,
                              int *out_status, char **out_body, size_t *out_len);

/** Ensure device is registered and has a valid device_secret (worker thread). */
bool epd_cloud_ensure_registered(void);

/** Geo-IP API (RTM_EXPORTed for Weather .sap module).
 *  get_cached_geo() is nonblocking; fetch_geo_ip() runs a bounded HTTPS GET /api/v1/geo/ip
 *  on the caller's worker thread (returns false cleanly when cloud unconfigured/offline). */
bool epd_cloud_get_cached_geo(epd_cloud_geo_t *out);
bool epd_cloud_fetch_geo_ip(epd_cloud_geo_t *out);

#ifdef __cplusplus
}
#endif

#endif /* EPD_CLOUD_H */
