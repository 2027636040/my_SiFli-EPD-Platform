/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_PKG_SERVICE_H
#define EPD_PKG_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "storage.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EPD_PKG_ID_MAX          16u
#define EPD_PKG_NAME_MAX        48u
#define EPD_PKG_TARGET_MAX      64u
#define EPD_PKG_BUILD_ID_MAX    65u
#define EPD_PKG_LOCALE_MAX      16u
#define EPD_PKG_PATH_MAX        256u
#define EPD_PKG_REASON_MAX      28u
#define EPD_PKG_SYMBOL_MAX      48u
#define EPD_PKG_MESSAGE_MAX     144u
#define EPD_PKG_PHASE_MAX       32u
#define EPD_PKG_URL_MAX         192u

typedef enum
{
    EPD_PKG_OK = 0,
    EPD_PKG_DENIED = -1,      /* Caller is not a trusted package manager */
    EPD_PKG_INVALID = -2,     /* Invalid arguments, path, or URL */
    EPD_PKG_BUSY = -3,        /* Installer or pending cleanup is busy */
    EPD_PKG_UNAVAILABLE = -4, /* Target storage, power, or reset blocks operation */
    EPD_PKG_CONFLICT = -5,    /* App is already installed on the other volume */
    EPD_PKG_NOT_FOUND = -6,   /* App or ticket not found */
    EPD_PKG_IO = -7,          /* Storage persistence failure */
} epd_pkg_err_t;

typedef enum
{
    EPD_PKG_JOB_IDLE = 0,
    EPD_PKG_JOB_QUEUED,
    EPD_PKG_JOB_RUNNING,
    EPD_PKG_JOB_DONE,
    EPD_PKG_JOB_FAILED,
} epd_pkg_job_state_t;

typedef struct
{
    uint32_t abi;
    char target[EPD_PKG_TARGET_MAX];
    char build_id[EPD_PKG_BUILD_ID_MAX];
    char locale[EPD_PKG_LOCALE_MAX];
    bool flash_ready;
    uint64_t flash_total_bytes;
    uint64_t flash_free_bytes;
    bool sd_ready;
    uint64_t sd_total_bytes;
    uint64_t sd_free_bytes;
    uint32_t catalog_revision;
    uint32_t sd_session;
    bool installer_busy;
} epd_pkg_env_t;

typedef struct
{
    char id[EPD_PKG_ID_MAX];
    char name[EPD_PKG_NAME_MAX];
    uint32_t version;
    uint32_t data_version;
    storage_volume_t volume;
    bool builtin;
    bool resources_only;
    bool background;
    bool has_settings;
} epd_pkg_installed_t;

typedef struct
{
    uint32_t ticket;
    epd_pkg_job_state_t state;
    bool is_uninstall;
    bool code_committed;
    bool data_pending_recovery;
    bool sap_cleanup_pending;
    bool sap_cleanup_failed;
    storage_volume_t volume;
    uint64_t completed_bytes;
    uint64_t total_bytes;
    char app_id[EPD_PKG_ID_MAX];
    char phase[EPD_PKG_PHASE_MAX];
    char reason_code[EPD_PKG_REASON_MAX];
    char missing_symbol[EPD_PKG_SYMBOL_MAX];
    char message[EPD_PKG_MESSAGE_MAX];
} epd_pkg_job_status_t;

/* Query device target, ABI, locale, volume free space, and installer readiness.
 * Safe from UI thread or ordinary worker threads. */
bool epd_pkg_get_env(epd_pkg_env_t *out);

/* Enumerate installed dynamic packages from the UI-thread catalog snapshot.
 * Returns total installed count; copies up to capacity entries into out.
 * UI thread only. */
size_t epd_pkg_list_installed(epd_pkg_installed_t *out, size_t capacity, uint32_t *revision);

/* Look up one installed package by id (UI thread only). */
bool epd_pkg_find_installed(const char *app_id, epd_pkg_installed_t *out);

/* Submit an asynchronous .sap installation (trusted caller only).
 * Callable from UI thread or trusted worker thread.
 * When auto_delete_sap is true, the firmware deletes sap_path deterministically
 * after completion or failure (including self-update), within its card session. */
epd_pkg_err_t epd_pkg_install_submit(const char *sap_path, storage_volume_t target_volume,
                                     bool auto_delete_sap, uint32_t *ticket);

/* Submit an asynchronous uninstallation of an installed dynamic app (trusted caller).
 * Rejects built-in apps. Callable from UI thread or trusted worker thread. */
epd_pkg_err_t epd_pkg_uninstall_submit(const char *app_id, storage_volume_t volume,
                                       uint32_t *ticket);

/* Poll job status (UI or worker thread, non-blocking). ticket == 0 returns latest job. */
bool epd_pkg_job_poll(uint32_t ticket, epd_pkg_job_status_t *out);

/* Launch an installed application by id (UI thread only, trusted caller). */
epd_pkg_err_t epd_pkg_launch(const char *app_id);

/* Persistent package repository base URL (/flash/system/pkg_repo_url.bin).
 * Empty string means unset. Only https:// URLs or empty string are accepted. */
bool epd_pkg_repo_url_get(char *out, size_t capacity);
epd_pkg_err_t epd_pkg_repo_url_set(const char *url);

#ifdef __cplusplus
}
#endif

#endif
