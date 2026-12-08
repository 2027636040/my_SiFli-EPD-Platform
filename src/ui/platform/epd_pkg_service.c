/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_PKG_SERVICE_HOST_TEST
#include "storage_internal.h"
#include "storage_file_internal.h"
#include "epd_pkg_service_internal.h"
#include "app_catalog.h"
#include "app_installer.h"
#include "app_sap.h"
#include "epd_app.h"
#include "epd_locale.h"
#include "epd_memory.h"
#include "epd_memory_manager.h"
#include "epd_power.h"
#include "system_info.h"
#include "system_reset_guard.h"
#include "sleep_guard.h"
#include "usb_card_reader.h"
#include "boards/board_service.h"
#include "ui_navigation.h"
#include <dfs_posix.h>
#include <rtm.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#endif

#define PKG_CLEANUP_ATTEMPTS 3u
#define PKG_REPO_URL_PATH    STORAGE_FLASH_ROOT "/system/pkg_repo_url.bin"
#define PKG_REPO_URL_MAGIC   0x55474B50u /* "PKGU" */
#define PKG_REPO_URL_VERSION 1u
#define PKG_STORE_TMP_DIR    STORAGE_SD_ROOT "/.epd/store/tmp"

typedef struct
{
    epd_pkg_job_state_t state;
    uint32_t ticket;
    uint32_t installer_ticket;
    bool is_uninstall;
    bool auto_delete_sap;
    bool code_committed;
    bool data_pending_recovery;
    bool cleanup_pending;
    bool cleanup_failed;
    bool cleaning;
    unsigned cleanup_attempts;
    rt_tick_t cleanup_at;
    storage_volume_t target_volume;
    storage_volume_t sap_volume;
    uint32_t sap_session;
    uint64_t completed_bytes;
    uint64_t total_bytes;
    char app_id[EPD_PKG_ID_MAX];
    char sap_path[EPD_PKG_PATH_MAX];
    char phase[EPD_PKG_PHASE_MAX];
    char reason_code[EPD_PKG_REASON_MAX];
    char missing_symbol[EPD_PKG_SYMBOL_MAX];
    char message[EPD_PKG_MESSAGE_MAX];
} pkg_job_t;

static struct rt_mutex pkg_lock;
static bool pkg_lock_ready;
static pkg_job_t pkg_job;
static uint32_t pkg_next_ticket;
static sleep_guard_owner_t pkg_cleanup_hold = {.id = "pkg-sap-cleanup"};

static char repo_url_cache[EPD_PKG_URL_MAX];
static bool repo_url_loaded;

static bool lock_take(void)
{
    rt_enter_critical();
    if (!pkg_lock_ready)
        pkg_lock_ready = rt_mutex_init(&pkg_lock, "pkgsvc", RT_IPC_FLAG_PRIO) == RT_EOK;
    rt_exit_critical();
    return pkg_lock_ready && rt_mutex_take(&pkg_lock, RT_WAITING_FOREVER) == RT_EOK;
}

static bool lock_try_take(void)
{
    rt_enter_critical();
    if (!pkg_lock_ready)
        pkg_lock_ready = rt_mutex_init(&pkg_lock, "pkgsvc", RT_IPC_FLAG_PRIO) == RT_EOK;
    rt_exit_critical();
    return pkg_lock_ready && rt_mutex_take(&pkg_lock, 0) == RT_EOK;
}

static void lock_release(void)
{
    rt_mutex_release(&pkg_lock);
}

static bool caller_is_trusted(void)
{
    epd_memory_owner_t current = epd_memory_owner_current();
    epd_memory_owner_snapshot_t snap;
    if (!epd_memory_owner_get(current, &snap) || snap.closed) return false;
    if (snap.account == EPD_MEMORY_OWNER_SYSTEM) return true;
    epd_memory_owner_snapshot_t root;
    if (!epd_memory_owner_get(snap.account, &root) || root.closed) return false;
    return root.kind == EPD_MEMORY_SCOPE_APP && strcmp(root.appid, "store") == 0;
}

static bool valid_app_id(const char *id)
{
    if (!id || !*id) return false;
    size_t len = strlen(id);
    if (len >= EPD_PKG_ID_MAX || len >= RT_NAME_MAX) return false;
    for (size_t i = 0; i < len; ++i)
    {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    }
    return true;
}

static bool path_has_prefix_ci(const char *path, const char *prefix)
{
    while (*prefix)
    {
        unsigned char a = (unsigned char)*path++;
        unsigned char b = (unsigned char)*prefix++;
        if (tolower(a) != tolower(b)) return false;
    }
    return *path == '\0' || *path == '/';
}

static bool valid_sap_path(const char *path)
{
    if (!path) return false;
    size_t len = strlen(path);
    if (len < 6 || len >= EPD_PKG_PATH_MAX) return false;
    if (path[len - 4] != '.' ||
        tolower((unsigned char)path[len - 3]) != 's' ||
        tolower((unsigned char)path[len - 2]) != 'a' ||
        tolower((unsigned char)path[len - 1]) != 'p')
        return false;

    const char *rest = NULL;
    if (strncmp(path, STORAGE_SD_ROOT "/", sizeof(STORAGE_SD_ROOT)) == 0)
        rest = path + sizeof(STORAGE_SD_ROOT);
    else if (strncmp(path, STORAGE_FLASH_ROOT "/", sizeof(STORAGE_FLASH_ROOT)) == 0)
        rest = path + sizeof(STORAGE_FLASH_ROOT);
    else
        return false;

    static const char *const forbidden[] = {
        "/flash/.app-install", "/flash/.app-data", "/flash/.app-remove", "/flash/.app-old",
        "/sdcard/.epd/.app-install", "/sdcard/.epd/.app-data",
        "/sdcard/.epd/.app-remove", "/sdcard/.epd/.app-old"
    };
    for (unsigned i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); ++i)
        if (path_has_prefix_ci(path, forbidden[i])) return false;

    const char *seg = rest;
    for (const char *p = rest; ; ++p)
    {
        unsigned char ch = (unsigned char)*p;
        if (ch && (ch < 32u || ch == 127u || strchr("\\:<>\"|?*", (int)ch) != NULL))
            return false;
        if (*p == '/' || *p == '\0')
        {
            size_t seg_len = (size_t)(p - seg);
            if (!seg_len || p[-1] == '.' || p[-1] == ' ') return false;
            if ((seg_len == 1 && seg[0] == '.') ||
                (seg_len == 2 && seg[0] == '.' && seg[1] == '.'))
                return false;
            if (*p == '\0') break;
            seg = p + 1;
        }
    }
    return true;
}

static bool job_is_active_locked(void)
{
    return pkg_job.state == EPD_PKG_JOB_QUEUED || pkg_job.state == EPD_PKG_JOB_RUNNING ||
           pkg_job.cleanup_pending || pkg_job.cleaning;
}

static bool cleanup_storage_ready(storage_volume_t volume, uint32_t session)
{
    return !storage_changing() && !storage_release_requested() &&
           !board_power_pending() && system_reset_write_allowed() &&
           !(volume == STORAGE_SD && usb_card_reader_active()) &&
           storage_session_valid(volume, session);
}

static void fail_job_locked(const char *reason, const char *message)
{
    pkg_job.state = EPD_PKG_JOB_FAILED;
    pkg_job.code_committed = false;
    pkg_job.data_pending_recovery = false;
    snprintf(pkg_job.reason_code, sizeof(pkg_job.reason_code), "%s", reason ? reason : "failed");
    snprintf(pkg_job.message, sizeof(pkg_job.message), "%s", message ? message : "");
    if (pkg_job.auto_delete_sap && !pkg_job.is_uninstall && pkg_job.sap_path[0])
        pkg_job.cleanup_pending = true;
}

static void cleanup_worker(void *unused)
{
    (void)unused;
    char path[EPD_PKG_PATH_MAX];
    storage_volume_t vol = STORAGE_SD;
    uint32_t session = 0;

    if (!lock_take())
    {
        sleep_guard_release(&pkg_cleanup_hold);
        return;
    }
    snprintf(path, sizeof(path), "%s", pkg_job.sap_path);
    vol = pkg_job.sap_volume;
    session = pkg_job.sap_session;
    lock_release();

    int err = 0;
    bool valid = false;
    bool ready = false;
    storage_lock();
    valid = storage_session_valid(vol, session);
    ready = cleanup_storage_ready(vol, session);
    if (ready && path[0] && unlink(path) != 0) err = errno;
    storage_unlock();

    if (lock_take())
    {
        if (!valid)
        {
            pkg_job.cleanup_pending = false;
            pkg_job.cleanup_failed = true;
        }
        else if (!ready)
        {
            pkg_job.cleanup_at = rt_tick_get();
            if (pkg_job.cleanup_attempts >= PKG_CLEANUP_ATTEMPTS)
            {
                pkg_job.cleanup_pending = false;
                pkg_job.cleanup_failed = true;
            }
        }
        else if (err == 0 || err == ENOENT || err == -ENOENT)
        {
            pkg_job.cleanup_pending = false;
            pkg_job.cleanup_failed = false;
        }
        else
        {
            pkg_job.cleanup_at = rt_tick_get();
            if (pkg_job.cleanup_attempts >= PKG_CLEANUP_ATTEMPTS)
            {
                pkg_job.cleanup_pending = false;
                pkg_job.cleanup_failed = true;
            }
        }
        pkg_job.cleaning = false;
        lock_release();
    }
    sleep_guard_release(&pkg_cleanup_hold);
}

bool epd_pkg_service_storage_idle(void)
{
    if (!lock_try_take()) return false;
    bool idle = !pkg_job.cleaning;
    lock_release();
    return idle;
}

void epd_pkg_service_cleanup_orphans(void)
{
    if (!storage_available(STORAGE_SD) || storage_changing() || storage_release_requested())
        return;
    uint32_t session = storage_card_session();
    storage_lock();
    if (!storage_session_valid(STORAGE_SD, session) || storage_release_requested())
    {
        storage_unlock();
        return;
    }
    DIR *dir = opendir(PKG_STORE_TMP_DIR);
    if (dir)
    {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL)
        {
            if (!storage_session_valid(STORAGE_SD, session) || storage_release_requested())
                break;
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                continue;
            char full[EPD_PKG_PATH_MAX];
            int n = snprintf(full, sizeof(full), "%s/%s", PKG_STORE_TMP_DIR, entry->d_name);
            if (n <= 0 || (size_t)n >= sizeof(full)) continue;
            struct stat st;
            if (stat(full, &st) == 0 && S_ISREG(st.st_mode))
                (void)unlink(full);
        }
        closedir(dir);
    }
    storage_unlock();
}

static void copy_installed_entry(const epd_app_entry_t *src, epd_pkg_installed_t *dst)
{
    memset(dst, 0, sizeof(*dst));
    snprintf(dst->id, sizeof(dst->id), "%s", src->id);
    snprintf(dst->name, sizeof(dst->name), "%s", src->name);
    dst->version = src->version;
    dst->data_version = src->data_version;
    dst->volume = src->volume;
    dst->builtin = app_catalog_is_builtin(src->id);
    dst->resources_only = src->resources_only;
    dst->background = src->background;
    dst->has_settings = src->has_settings;
}

bool epd_pkg_get_env(epd_pkg_env_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->abi = EPD_APP_ABI;
    const char *target = system_info_target();
    const char *build_id = system_info_build_id();
    const char *locale = epd_locale_get();
    snprintf(out->target, sizeof(out->target), "%s", target ? target : "");
    snprintf(out->build_id, sizeof(out->build_id), "%s", build_id ? build_id : "");
    snprintf(out->locale, sizeof(out->locale), "%s", locale ? locale : "zh_cn");

    storage_info_t info;
    out->flash_ready = app_installer_volume_ready(STORAGE_FLASH);
    if (storage_info(STORAGE_FLASH, &info) && info.mounted)
    {
        out->flash_total_bytes = info.total;
        out->flash_free_bytes = info.total > info.used ? info.total - info.used : 0;
    }
    out->sd_ready = app_installer_volume_ready(STORAGE_SD);
    if (storage_info(STORAGE_SD, &info) && info.mounted)
    {
        out->sd_total_bytes = info.total;
        out->sd_free_bytes = info.total > info.used ? info.total - info.used : 0;
    }

    out->catalog_revision = app_catalog_revision();
    out->sd_session = storage_card_session();
    bool busy = app_installer_busy();
    if (!busy && lock_try_take())
    {
        busy = job_is_active_locked();
        lock_release();
    }
    out->installer_busy = busy;
    return true;
}

size_t epd_pkg_list_installed(epd_pkg_installed_t *out, size_t capacity, uint32_t *revision)
{
    if (revision) *revision = app_catalog_revision();
    unsigned total = app_catalog_count();
    size_t written = 0;
    for (unsigned i = 0; i < total; ++i)
    {
        const epd_app_entry_t *entry = app_catalog_get(i);
        if (!entry) continue;
        if (out && written < capacity)
            copy_installed_entry(entry, &out[written]);
        ++written;
    }
    return written;
}

bool epd_pkg_find_installed(const char *app_id, epd_pkg_installed_t *out)
{
    if (!valid_app_id(app_id) || !out) return false;
    unsigned total = app_catalog_count();
    for (unsigned i = 0; i < total; ++i)
    {
        const epd_app_entry_t *entry = app_catalog_get(i);
        if (entry && strcmp(entry->id, app_id) == 0)
        {
            copy_installed_entry(entry, out);
            return true;
        }
    }
    return false;
}

epd_pkg_err_t epd_pkg_install_submit(const char *sap_path, storage_volume_t target_volume,
                                     bool auto_delete_sap, uint32_t *ticket)
{
    if (!caller_is_trusted()) return EPD_PKG_DENIED;
    if (!valid_sap_path(sap_path) || (unsigned)target_volume >= STORAGE_COUNT || !ticket)
        return EPD_PKG_INVALID;
    if (system_reset_blocks_apps() || board_power_pending() ||
        storage_changing() || storage_release_requested() ||
        !app_installer_volume_ready(target_volume))
        return EPD_PKG_UNAVAILABLE;

    storage_volume_t sap_vol = strncmp(sap_path, STORAGE_FLASH_ROOT "/", sizeof(STORAGE_FLASH_ROOT)) == 0
                                   ? STORAGE_FLASH : STORAGE_SD;
    if (!storage_available(sap_vol) || (sap_vol == STORAGE_SD && usb_card_reader_active()))
        return EPD_PKG_UNAVAILABLE;
    if (app_installer_busy()) return EPD_PKG_BUSY;

    if (!lock_take()) return EPD_PKG_UNAVAILABLE;
    if (job_is_active_locked())
    {
        lock_release();
        return EPD_PKG_BUSY;
    }

    if (++pkg_next_ticket == 0) ++pkg_next_ticket;
    memset(&pkg_job, 0, sizeof(pkg_job));
    pkg_job.state = EPD_PKG_JOB_QUEUED;
    pkg_job.ticket = pkg_next_ticket;
    pkg_job.is_uninstall = false;
    pkg_job.auto_delete_sap = auto_delete_sap;
    pkg_job.target_volume = target_volume;
    pkg_job.sap_volume = sap_vol;
    pkg_job.sap_session = storage_card_session();
    snprintf(pkg_job.sap_path, sizeof(pkg_job.sap_path), "%s", sap_path);
    snprintf(pkg_job.phase, sizeof(pkg_job.phase), "preparing");
    *ticket = pkg_job.ticket;
    lock_release();

    epd_power_notify();
    return EPD_PKG_OK;
}

epd_pkg_err_t epd_pkg_uninstall_submit(const char *app_id, storage_volume_t volume,
                                       uint32_t *ticket)
{
    if (!caller_is_trusted()) return EPD_PKG_DENIED;
    if (!valid_app_id(app_id) || (unsigned)volume >= STORAGE_COUNT || !ticket)
        return EPD_PKG_INVALID;
    if (app_catalog_is_builtin(app_id)) return EPD_PKG_DENIED;
    if (system_reset_blocks_apps() || board_power_pending() ||
        storage_changing() || storage_release_requested() ||
        !app_installer_volume_ready(volume))
        return EPD_PKG_UNAVAILABLE;
    if (app_installer_busy()) return EPD_PKG_BUSY;

    if (!lock_take()) return EPD_PKG_UNAVAILABLE;
    if (job_is_active_locked())
    {
        lock_release();
        return EPD_PKG_BUSY;
    }

    if (++pkg_next_ticket == 0) ++pkg_next_ticket;
    memset(&pkg_job, 0, sizeof(pkg_job));
    pkg_job.state = EPD_PKG_JOB_QUEUED;
    pkg_job.ticket = pkg_next_ticket;
    pkg_job.is_uninstall = true;
    pkg_job.target_volume = volume;
    snprintf(pkg_job.app_id, sizeof(pkg_job.app_id), "%s", app_id);
    snprintf(pkg_job.phase, sizeof(pkg_job.phase), "preparing");
    *ticket = pkg_job.ticket;
    lock_release();

    epd_power_notify();
    return EPD_PKG_OK;
}

bool epd_pkg_job_poll(uint32_t ticket, epd_pkg_job_status_t *out)
{
    if (!out) return false;
    if (!lock_take()) return false;
    if (!pkg_job.ticket || (ticket != 0 && pkg_job.ticket != ticket))
    {
        lock_release();
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->ticket = pkg_job.ticket;
    out->state = pkg_job.state;
    out->is_uninstall = pkg_job.is_uninstall;
    out->code_committed = pkg_job.code_committed;
    out->data_pending_recovery = pkg_job.data_pending_recovery;
    out->sap_cleanup_pending = pkg_job.cleanup_pending || pkg_job.cleaning;
    out->sap_cleanup_failed = pkg_job.cleanup_failed;
    out->volume = pkg_job.target_volume;
    out->completed_bytes = pkg_job.completed_bytes;
    out->total_bytes = pkg_job.total_bytes;
    snprintf(out->app_id, sizeof(out->app_id), "%s", pkg_job.app_id);
    snprintf(out->phase, sizeof(out->phase), "%s", pkg_job.phase);
    snprintf(out->reason_code, sizeof(out->reason_code), "%s", pkg_job.reason_code);
    snprintf(out->missing_symbol, sizeof(out->missing_symbol), "%s", pkg_job.missing_symbol);
    snprintf(out->message, sizeof(out->message), "%s", pkg_job.message);
    lock_release();
    return true;
}

epd_pkg_err_t epd_pkg_launch(const char *app_id)
{
    if (!caller_is_trusted()) return EPD_PKG_DENIED;
    if (!valid_app_id(app_id)) return EPD_PKG_INVALID;
    if (system_reset_blocks_apps() || board_power_pending()) return EPD_PKG_UNAVAILABLE;
    if (!app_catalog_is_builtin(app_id))
    {
        bool found = false;
        unsigned total = app_catalog_count();
        for (unsigned i = 0; i < total; ++i)
        {
            const epd_app_entry_t *entry = app_catalog_get(i);
            if (entry && strcmp(entry->id, app_id) == 0) { found = true; break; }
        }
        if (!found) return EPD_PKG_NOT_FOUND;
    }
    return ui_navigation_run(app_id) ? EPD_PKG_OK : EPD_PKG_BUSY;
}

static uint32_t pkg_synced_catalog_rev = UINT32_MAX;

void epd_pkg_service_process(void)
{
    if (!storage_changing() && !app_installer_busy() && !system_reset_blocks_apps())
    {
        uint32_t rev = app_catalog_revision();
        if (rev != pkg_synced_catalog_rev)
        {
            if (app_catalog_refresh()) pkg_synced_catalog_rev = rev;
        }
    }

    if (!lock_try_take()) return;

    /* Phase 1: Dispatch queued request to app_installer on the UI thread. */
    if (pkg_job.state == EPD_PKG_JOB_QUEUED)
    {
        bool is_uninstall = pkg_job.is_uninstall;
        storage_volume_t target_vol = pkg_job.target_volume;
        storage_volume_t sap_vol = pkg_job.sap_volume;
        uint32_t sap_session = pkg_job.sap_session;
        char sap_path[EPD_PKG_PATH_MAX];
        char app_id[EPD_PKG_ID_MAX];
        snprintf(sap_path, sizeof(sap_path), "%s", pkg_job.sap_path);
        snprintf(app_id, sizeof(app_id), "%s", pkg_job.app_id);
        lock_release();

        const char *reason = NULL;
        const char *message = NULL;
        uint32_t inst_ticket = 0;
        bool started = false;
        epd_app_entry_t entry;
        memset(&entry, 0, sizeof(entry));

        if (app_installer_busy())
        {
            reason = "busy";
            message = app_installer_message(APP_JOB_MESSAGE_BUSY);
        }
        else if (!app_installer_volume_ready(target_vol))
        {
            reason = "storage_unavailable";
            message = app_installer_message(APP_JOB_MESSAGE_INSERT_CARD);
        }
        else if (is_uninstall)
        {
            started = app_installer_start_uninstall(app_id, target_vol, &inst_ticket);
            if (!started)
            {
                reason = "remove_failed";
                message = app_installer_message(APP_JOB_MESSAGE_REMOVE_FAILED);
            }
        }
        else
        {
            if (!storage_session_valid(sap_vol, sap_session))
            {
                reason = "card_changed";
                message = app_installer_message(APP_JOB_MESSAGE_CARD_CHANGED);
            }
            else
            {
                app_package_status_t st = app_sap_metadata(sap_path, &entry);
                if (st != APP_PACKAGE_OK)
                {
                    reason = st == APP_PACKAGE_WRONG_TARGET ? "wrong_target" :
                             st == APP_PACKAGE_INCOMPATIBLE ? "incompatible_abi" :
                             st == APP_PACKAGE_INTEGRITY_ERROR ? "verify_failed" : "bad_package";
                    message = app_installer_message(
                        st == APP_PACKAGE_WRONG_TARGET ? APP_JOB_MESSAGE_WRONG_TARGET :
                        st == APP_PACKAGE_INCOMPATIBLE ? APP_JOB_MESSAGE_INCOMPATIBLE :
                        st == APP_PACKAGE_INTEGRITY_ERROR ? APP_JOB_MESSAGE_VERIFY_FAILED :
                        APP_JOB_MESSAGE_BAD_PACKAGE);
                }
                else
                {
                    storage_volume_t existing = STORAGE_FLASH;
                    storage_lock();
                    bool located = storage_app_locate(entry.id, &existing);
                    storage_unlock();
                    if (located && existing != target_vol)
                    {
                        reason = "volume_conflict";
                        message = app_installer_message(APP_JOB_MESSAGE_INSTALL_FAILED);
                    }
                    else
                    {
                        started = app_installer_start_package(sap_path, target_vol, &inst_ticket);
                        if (!started)
                        {
                            reason = "install_failed";
                            message = app_installer_message(APP_JOB_MESSAGE_INSTALL_FAILED);
                        }
                    }
                }
            }
        }

        if (!lock_take()) return;
        if (entry.id[0]) snprintf(pkg_job.app_id, sizeof(pkg_job.app_id), "%s", entry.id);
        if (started)
        {
            pkg_job.installer_ticket = inst_ticket;
            pkg_job.state = EPD_PKG_JOB_RUNNING;
        }
        else
        {
            fail_job_locked(reason, message);
        }
        lock_release();
        return;
    }

    /* Phase 2: Poll running installer job. */
    if (pkg_job.state == EPD_PKG_JOB_RUNNING)
    {
        uint32_t expected_ticket = pkg_job.installer_ticket;
        lock_release();

        app_job_result_t r;
        app_installer_result(&r);
        char sym[EPD_PKG_SYMBOL_MAX] = {0};
        if (r.ticket == expected_ticket && r.state != APP_JOB_RUNNING)
            app_installer_missing_symbol(sym, sizeof(sym));
        if (r.ticket == expected_ticket && r.state == APP_JOB_DONE)
        {
            if (app_catalog_refresh()) pkg_synced_catalog_rev = app_catalog_revision();
        }

        if (!lock_take()) return;
        if (pkg_job.state == EPD_PKG_JOB_RUNNING && pkg_job.installer_ticket == expected_ticket)
        {
            if (r.ticket != expected_ticket)
            {
                fail_job_locked("failed", app_installer_message(APP_JOB_MESSAGE_FAILED));
            }
            else
            {
                snprintf(pkg_job.phase, sizeof(pkg_job.phase), "%s", app_installer_phase_name(r.phase));
                pkg_job.completed_bytes = r.completed_bytes;
                pkg_job.total_bytes = r.total_bytes;
                if (r.state != APP_JOB_RUNNING)
                {
                    pkg_job.state = r.state == APP_JOB_DONE ? EPD_PKG_JOB_DONE : EPD_PKG_JOB_FAILED;
                    pkg_job.code_committed = r.code_committed;
                    pkg_job.data_pending_recovery = r.data_pending_recovery;
                    snprintf(pkg_job.reason_code, sizeof(pkg_job.reason_code), "%s",
                             app_installer_reason_code(r.message));
                    snprintf(pkg_job.missing_symbol, sizeof(pkg_job.missing_symbol), "%s", sym);
                    snprintf(pkg_job.message, sizeof(pkg_job.message), "%s",
                             app_installer_message(r.message));
                    if (pkg_job.auto_delete_sap && !pkg_job.is_uninstall && pkg_job.sap_path[0])
                        pkg_job.cleanup_pending = true;
                }
            }
        }
        lock_release();
        return;
    }

    /* Phase 3: Deterministic temporary .sap cleanup after completion or failure. */
    bool spawn_cleanup = pkg_job.cleanup_pending && !pkg_job.cleaning &&
                         (pkg_job.state == EPD_PKG_JOB_DONE || pkg_job.state == EPD_PKG_JOB_FAILED);
    if (spawn_cleanup)
    {
        if (!storage_session_valid(pkg_job.sap_volume, pkg_job.sap_session))
        {
            pkg_job.cleanup_pending = false;
            pkg_job.cleanup_failed = true;
            spawn_cleanup = false;
        }
        else if (!cleanup_storage_ready(pkg_job.sap_volume, pkg_job.sap_session))
        {
            spawn_cleanup = false;
        }
        else if (pkg_job.cleanup_attempts > 0 &&
                 (rt_tick_t)(rt_tick_get() - pkg_job.cleanup_at) < rt_tick_from_millisecond(1000))
        {
            spawn_cleanup = false;
        }
        else if (!sleep_guard_acquire(&pkg_cleanup_hold))
        {
            pkg_job.cleanup_at = rt_tick_get();
            if (++pkg_job.cleanup_attempts >= PKG_CLEANUP_ATTEMPTS)
            {
                pkg_job.cleanup_pending = false;
                pkg_job.cleanup_failed = true;
            }
            spawn_cleanup = false;
        }
        else
        {
            pkg_job.cleaning = true;
            ++pkg_job.cleanup_attempts;
        }
    }
    lock_release();

    if (spawn_cleanup)
    {
        rt_thread_t thread = epd_thread_create_psram("pkgclean", cleanup_worker, NULL, 2048, 23, 10);
        if (thread && rt_thread_startup(thread) == RT_EOK) return;
        if (thread) rt_thread_delete(thread);
        if (lock_take())
        {
            pkg_job.cleaning = false;
            pkg_job.cleanup_at = rt_tick_get();
            if (pkg_job.cleanup_attempts >= PKG_CLEANUP_ATTEMPTS)
            {
                pkg_job.cleanup_pending = false;
                pkg_job.cleanup_failed = true;
            }
            lock_release();
        }
        sleep_guard_release(&pkg_cleanup_hold);
    }
}

/* ---------- Persistent Repository Base URL ---------- */

bool epd_pkg_repo_url_valid(const char *url)
{
    if (!url) return false;
    if (*url == '\0') return true;
    size_t len = strlen(url);
    if (len <= 8 || len >= EPD_PKG_URL_MAX) return false;
    if (strncmp(url, "https://", 8) != 0) return false;
    /* Host must begin with an ASCII hostname or IPv4 character. */
    unsigned char first = (unsigned char)url[8];
    if (!isalnum(first)) return false;
    for (size_t i = 8; i < len; ++i)
    {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20u || c >= 0x7fu || c == '"' || c == '\'' || c == '\\' || c == '<' || c == '>')
            return false;
    }
    return true;
}

static void repo_url_ensure_loaded(void)
{
    if (!lock_take()) return;
    bool loaded = repo_url_loaded;
    lock_release();
    if (loaded || !storage_available(STORAGE_FLASH) || storage_changing()) return;

    char saved[EPD_PKG_URL_MAX] = {0};
    bool have = false;
    struct stat st;
    storage_lock();
    if (storage_path_available(PKG_REPO_URL_PATH) && storage_file_recover(PKG_REPO_URL_PATH))
    {
        if (stat(PKG_REPO_URL_PATH, &st) == 0 && S_ISREG(st.st_mode))
        {
            if (storage_record_load(PKG_REPO_URL_PATH, PKG_REPO_URL_MAGIC, PKG_REPO_URL_VERSION,
                                    saved, sizeof(saved)))
            {
                saved[sizeof(saved) - 1] = '\0';
                if (epd_pkg_repo_url_valid(saved)) have = true;
            }
        }
        else if (errno == ENOENT || errno == -ENOENT)
        {
            have = true;
        }
    }
    storage_unlock();

    if (lock_take())
    {
        if (!repo_url_loaded && have)
        {
            snprintf(repo_url_cache, sizeof(repo_url_cache), "%s", saved);
            repo_url_loaded = true;
        }
        lock_release();
    }
}

bool epd_pkg_repo_url_get(char *out, size_t capacity)
{
    if (!out || !capacity) return false;
    repo_url_ensure_loaded();
    if (!lock_take())
    {
        out[0] = '\0';
        return false;
    }
    snprintf(out, capacity, "%s", repo_url_cache);
    lock_release();
    return true;
}

epd_pkg_err_t epd_pkg_repo_url_set(const char *url)
{
    if (!caller_is_trusted()) return EPD_PKG_DENIED;
    if (!epd_pkg_repo_url_valid(url)) return EPD_PKG_INVALID;
    if (!system_reset_write_allowed() || board_power_pending() ||
        storage_changing() || !storage_available(STORAGE_FLASH))
        return EPD_PKG_UNAVAILABLE;

    char clean[EPD_PKG_URL_MAX] = {0};
    snprintf(clean, sizeof(clean), "%s", url);
    size_t len = strlen(clean);
    while (len > 8 && clean[len - 1] == '/') clean[--len] = '\0';

    storage_lock();
    bool ok = storage_record_save(PKG_REPO_URL_PATH, PKG_REPO_URL_MAGIC, PKG_REPO_URL_VERSION,
                                  clean, sizeof(clean));
    storage_unlock();
    if (!ok) return EPD_PKG_IO;

    if (lock_take())
    {
        snprintf(repo_url_cache, sizeof(repo_url_cache), "%s", clean);
        repo_url_loaded = true;
        lock_release();
    }
    return EPD_PKG_OK;
}

#ifndef EPD_PKG_SERVICE_HOST_TEST
RTM_EXPORT(epd_pkg_get_env);
RTM_EXPORT(epd_pkg_list_installed);
RTM_EXPORT(epd_pkg_find_installed);
RTM_EXPORT(epd_pkg_install_submit);
RTM_EXPORT(epd_pkg_uninstall_submit);
RTM_EXPORT(epd_pkg_job_poll);
RTM_EXPORT(epd_pkg_launch);
RTM_EXPORT(epd_pkg_repo_url_get);
RTM_EXPORT(epd_pkg_repo_url_set);

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE) && EPD_DEBUG_CONSOLE
#include <finsh.h>
static int pkg_repo_cmd(int argc, char **argv)
{
    if (argc >= 2)
    {
        const char *val = strcmp(argv[1], "clear") == 0 ? "" : argv[1];
        epd_pkg_err_t err = epd_pkg_repo_url_set(val);
        rt_kprintf("pkg_repo: set err=%d url=%s\n", (int)err, val);
        return err == EPD_PKG_OK ? 0 : -1;
    }
    char url[EPD_PKG_URL_MAX] = {0};
    epd_pkg_repo_url_get(url, sizeof(url));
    rt_kprintf("pkg_repo: %s\n", url[0] ? url : "(unset)");
    return 0;
}
MSH_CMD_EXPORT_ALIAS(pkg_repo_cmd, pkg_repo, Get or set package repository HTTPS URL);
#endif
#endif
