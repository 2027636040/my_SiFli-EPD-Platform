/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_CRASH_CAPTURE_H
#define EPD_CRASH_CAPTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    EPD_CRASH_NONE      = 0,
    EPD_CRASH_HARDFAULT = 1,
    EPD_CRASH_MEMMANAGE = 2,
    EPD_CRASH_ASSERT    = 3,
    EPD_CRASH_WDT       = 4,
    EPD_CRASH_APP_ERROR = 5,
} epd_crash_type_t;

#define EPD_CRASH_MAX_MODULES 8u
#define EPD_CRASH_PENDING_DIR "/flash/system/crash"
#define EPD_CRASH_SD_LOG_DIR  "/sdcard/logs"

/**
 * Call once during boot AFTER board_start_filesystem(), app_installer_init(),
 * and epd_device_id_init().
 * 1) Checks RETM_RAM1 noinit crash record from previous boot; if valid,
 *    persists crash JSON to /flash/system/crash/ (for cloud upload) and
 *    mirrors to /sdcard/logs/ (when TF is mounted), checks 3-in-60s crash
 *    loop auto-recovery, and clears pending flag.
 * 2) Installs the secret-redacting ulog ring backend and RT_ASSERT hook.
 */
void epd_crash_capture_post_boot(void);

/* Mirror pending /flash/system/crash records to /sdcard/logs once TF card mounts (fast no-op otherwise). */
void epd_crash_mirror_pending_to_sd(void);

/**
 * Lock-free registration of loaded dynamic .so module text ranges so crash
 * handler can capture exact load addresses without taking any RTOS locks.
 */
void epd_crash_register_module(const char *name, uint32_t text_base,
                               uint32_t text_size, const char *version);
void epd_crash_unregister_module(const char *name);

/**
 * Record a non-fatal runtime / application error for local logging and
 * next cloud upload cycle (no reboot).
 */
void epd_error_report(const char *app_id, const char *category, const char *detail);

/**
 * Return count of pending crash/error JSON files in /flash/system/crash/
 * waiting for cloud upload.
 */
uint32_t epd_crash_pending_count(void);

/**
 * Copy path of the oldest pending crash JSON file in /flash/system/crash/.
 * Returns true if a file was found.
 */
bool epd_crash_next_pending(char *out_path, size_t out_cap);

/**
 * Remove a pending crash file after successful cloud upload (local TF copy in
 * /sdcard/logs/ is preserved for user debugging).
 */
void epd_crash_mark_uploaded(const char *path);

/**
 * Return crash/reboot summary counters for telemetry Check-in.
 */
void epd_crash_get_boot_stats(uint32_t *out_boot_count,
                              uint32_t *out_crash_count,
                              uint32_t *out_last_reset_reason);

#ifdef __cplusplus
}
#endif

#endif /* EPD_CRASH_CAPTURE_H */
