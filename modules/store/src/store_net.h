/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_STORE_NET_H
#define EPD_STORE_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "store_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    STORE_NET_OK = 0,
    STORE_NET_NOT_MODIFIED,
    STORE_NET_OFFLINE,
    STORE_NET_CANCELLED,
    STORE_NET_HTTP_ERROR,
    STORE_NET_TLS_ERROR,
    STORE_NET_NO_SPACE,
    STORE_NET_IO_ERROR,
    STORE_NET_VERIFY_FAILED,
    STORE_NET_INVALID,
} store_net_err_t;

typedef bool (*store_net_cancel_fn)(void *user);
typedef void (*store_net_progress_fn)(uint64_t downloaded, uint64_t total, void *user);

/* Fetch catalog JSON with ETag / 304 support and redirect handling.
 * On STORE_NET_OK, *out_json is PSRAM-allocated (caller frees with epd_app_free). */
store_net_err_t store_net_fetch_catalog(const char *base_url, const char *target,
                                        uint32_t abi, const char *lang,
                                        const char *cached_etag,
                                        char **out_json, size_t *out_len,
                                        char *out_etag, size_t out_etag_cap,
                                        store_net_cancel_fn cancel, void *user,
                                        char *diag, size_t diag_cap);

/* Fetch a single normalized PNG icon into /sdcard/.epd/store/icons/. */
store_net_err_t store_net_fetch_icon(const char *base_url, const store_app_t *app,
                                     store_net_cancel_fn cancel, void *user);

/* Download a .sap package to /sdcard/.epd/store/tmp/<id>_v<ver>.sap with:
 * - double-space preflight check (TF + target volume)
 * - HTTP Range 2 MiB resumable chunking (supports 200+ MiB apps)
 * - 32 KiB PSRAM write coalescing buffer
 * - 302 redirect handling
 * - streaming SHA-256 verification before atomic rename .part -> .sap */
store_net_err_t store_net_download_sap(const char *base_url, const store_app_t *app,
                                       storage_volume_t target_volume,
                                       char *out_sap_path, size_t out_sap_cap,
                                       store_net_cancel_fn cancel,
                                       store_net_progress_fn on_progress, void *user,
                                       char *diag, size_t diag_cap);

#ifdef __cplusplus
}
#endif

#endif
