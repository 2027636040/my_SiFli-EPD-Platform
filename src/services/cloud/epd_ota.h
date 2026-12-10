/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_OTA_H
#define EPD_OTA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    EPD_OTA_IDLE = 0,
    EPD_OTA_CHECKING,
    EPD_OTA_UP_TO_DATE,
    EPD_OTA_AVAILABLE,
    EPD_OTA_DOWNLOADING,
    EPD_OTA_PAUSED,
    EPD_OTA_VERIFYING,
    EPD_OTA_READY_TO_INSTALL,
    EPD_OTA_REBOOTING,
    EPD_OTA_ERROR,
} epd_ota_state_t;

typedef enum
{
    EPD_OTA_ERR_NONE = 0,
    EPD_OTA_ERR_UNCONFIGURED,
    EPD_OTA_ERR_OFFLINE,
    EPD_OTA_ERR_NO_SDCARD,
    EPD_OTA_ERR_NO_SPACE,
    EPD_OTA_ERR_LOW_BATTERY,
    EPD_OTA_ERR_NETWORK,
    EPD_OTA_ERR_SHA256,
    EPD_OTA_ERR_SIGNATURE,
    EPD_OTA_ERR_DFU_REQUEST,
    EPD_OTA_ERR_UNOFFICIAL,
} epd_ota_error_t;

typedef struct
{
    uint32_t release_id;
    char version_name[32];
    uint32_t version_code;
    char build_id[68];
    char changelog[512];
    char package_url[256];
    uint64_t package_size;
    char package_sha256[65];
    char package_sig[129];   /* 64-byte Ed25519 signature hex over package_sha256 */
    bool mandatory;
    bool migrate_flash_config;
} epd_ota_offer_t;

typedef struct
{
    epd_ota_state_t state;
    epd_ota_error_t error;
    uint32_t revision;
    bool has_offer;
    epd_ota_offer_t offer;
    uint64_t downloaded_bytes;
    uint64_t total_bytes;
    uint8_t progress_pct;
    char local_zip_path[128];
} epd_ota_snapshot_t;

/** Initialize OTA subsystem and check pending post-DFU boot confirmation. */
void epd_ota_init(void);

/** Called by epd_cloud on check-in / periodic wakeup to confirm post-DFU boot after 30s. */
void epd_ota_confirm_boot_if_due(void);

/** Called by epd_cloud when a Check-in response includes an OTA offer (NULL clears offer). */
void epd_ota_on_checkin_offer(const epd_ota_offer_t *offer);

/** Nonblocking UI / service commands. */
bool epd_ota_check_now(void);
bool epd_ota_start_download(void);
void epd_ota_pause_download(void);
void epd_ota_cancel_download(void);
bool epd_ota_install_now(void);

/** Clear cached OTA packages from /sdcard/.epd/ota/. */
void epd_ota_clear_cache(void);

/** Thread-safe snapshot for Bloom Firmware Update UI & Settings badge. */
void epd_ota_get_snapshot(epd_ota_snapshot_t *out);

/** True if L2 Settings row badge should show (available / downloading / ready). */
bool epd_ota_has_badge(bool *out_ready_to_install);

/** True once per 24h when a mandatory OTA offer is waiting (for L3 Home sheet). */
bool epd_ota_consume_mandatory_prompt(epd_ota_offer_t *out_offer);

#ifdef __cplusplus
}
#endif

#endif /* EPD_OTA_H */
