/* SPDX-License-Identifier: Apache-2.0 */
#define EPD_PKG_SERVICE_HOST_TEST 1

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- Minimal RT-Thread & Platform Stubs ---------- */

#define RT_EOK 0
#define RT_IPC_FLAG_PRIO 1
#define RT_WAITING_FOREVER (-1)
#define RT_NAME_MAX 16
#define GUI_APP_ID_MAX_LEN 16
#define EPD_APP_ABI 2u

typedef int rt_err_t;
typedef uint32_t rt_tick_t;
struct rt_mutex { int locked; };
typedef void (*thread_fn_t)(void *);
typedef struct host_thread { thread_fn_t fn; void *arg; } *rt_thread_t;

static rt_tick_t mock_tick = 1000;
static rt_tick_t rt_tick_get(void) { return mock_tick; }
static rt_tick_t rt_tick_from_millisecond(uint32_t ms) { return ms; }
static void rt_enter_critical(void) {}
static void rt_exit_critical(void) {}
static rt_err_t rt_mutex_init(struct rt_mutex *m, const char *n, int f)
{ (void)n; (void)f; m->locked = 0; return RT_EOK; }
static rt_err_t rt_mutex_take(struct rt_mutex *m, int t)
{ (void)t; assert(!m->locked); m->locked = 1; return RT_EOK; }
static rt_err_t rt_mutex_release(struct rt_mutex *m)
{ assert(m->locked); m->locked = 0; return RT_EOK; }

typedef struct { const char *id; } sleep_guard_owner_t;
static int mock_sleep_holds = 0;
static bool mock_sleep_allow = true;
static bool sleep_guard_acquire(sleep_guard_owner_t *o)
{ (void)o; if (!mock_sleep_allow) return false; ++mock_sleep_holds; return true; }
static void sleep_guard_release(sleep_guard_owner_t *o)
{ (void)o; assert(mock_sleep_holds > 0); --mock_sleep_holds; }

static bool mock_thread_allow = true;
static struct host_thread mock_thread_slot;
static rt_thread_t epd_thread_create_psram(const char *n, thread_fn_t fn, void *arg,
                                           size_t st, int pr, int tk)
{
    (void)n; (void)st; (void)pr; (void)tk;
    if (!mock_thread_allow) return NULL;
    mock_thread_slot.fn = fn;
    mock_thread_slot.arg = arg;
    return &mock_thread_slot;
}
static rt_err_t rt_thread_startup(rt_thread_t t)
{
    /* Run synchronously on host for deterministic verification. */
    t->fn(t->arg);
    return RT_EOK;
}
static void rt_thread_delete(rt_thread_t t) { (void)t; }

/* Storage stubs */
#define STORAGE_FLASH_ROOT "/flash"
#define STORAGE_SD_ROOT "/sdcard"
typedef enum { STORAGE_FLASH = 0, STORAGE_SD = 1, STORAGE_COUNT = 2 } storage_volume_t;
typedef struct { bool mounted; uint64_t total, used; } storage_info_t;

static bool mock_vol_avail[STORAGE_COUNT] = {true, true};
static bool mock_vol_ready[STORAGE_COUNT] = {true, true};
static bool mock_storage_changing = false;
static bool mock_storage_release = false;
static bool mock_usb_msc = false;
static bool mock_power_pending = false;
static bool mock_reset_blocks = false;
static uint32_t mock_sd_session = 7;
static int mock_storage_locks = 0;

static bool storage_available(storage_volume_t v) { return (unsigned)v < STORAGE_COUNT && mock_vol_avail[v]; }
static bool storage_changing(void) { return mock_storage_changing; }
static bool storage_release_requested(void) { return mock_storage_release; }
static uint32_t storage_card_session(void) { return mock_sd_session; }
static bool storage_session_valid(storage_volume_t v, uint32_t s)
{ return storage_available(v) && (v != STORAGE_SD || s == mock_sd_session); }
static bool storage_info(storage_volume_t v, storage_info_t *info)
{
    if (!storage_available(v)) { info->mounted = false; return false; }
    info->mounted = true;
    info->total = (v == STORAGE_FLASH) ? (4ull * 1024 * 1024) : (32ull * 1024 * 1024 * 1024);
    info->used = (v == STORAGE_FLASH) ? (1ull * 1024 * 1024) : (2ull * 1024 * 1024 * 1024);
    return true;
}
static void storage_lock(void) { assert(mock_storage_locks == 0); ++mock_storage_locks; }
static void storage_unlock(void) { assert(mock_storage_locks == 1); --mock_storage_locks; }
static bool storage_path_available(const char *p) { (void)p; return mock_vol_avail[STORAGE_FLASH]; }
static bool storage_file_recover(const char *p) { (void)p; return true; }

static bool usb_card_reader_active(void) { return mock_usb_msc; }
static bool board_power_pending(void) { return mock_power_pending; }
static bool system_reset_blocks_apps(void) { return mock_reset_blocks; }
static bool system_reset_write_allowed(void) { return !mock_reset_blocks; }
static void epd_power_notify(void) {}

/* Virtual in-memory file & record store */
static char mock_record_buf[256];
static bool mock_record_exists = false;
static bool storage_record_save(const char *path, uint32_t magic, uint32_t ver,
                                const void *data, size_t size)
{
    (void)path; (void)magic; (void)ver;
    assert(mock_storage_locks == 1);
    if (size > sizeof(mock_record_buf)) return false;
    memcpy(mock_record_buf, data, size);
    mock_record_exists = true;
    return true;
}
static bool storage_record_load(const char *path, uint32_t magic, uint32_t ver,
                                void *data, size_t size)
{
    (void)path; (void)magic; (void)ver;
    assert(mock_storage_locks == 1);
    if (!mock_record_exists || size > sizeof(mock_record_buf)) return false;
    memcpy(data, mock_record_buf, size);
    return true;
}

/* Minimal POSIX stat/unlink/dir mocks for virtual files */
#define S_IFREG 0100000
#define S_ISREG(m) (((m) & S_IFREG) != 0)
#define stat host_stat_fn
#define unlink host_unlink_fn
struct host_stat_s { uint32_t st_mode; };
struct dirent { char d_name[64]; };
typedef struct { unsigned idx; } DIR;

static struct { char path[256]; bool exists; } mock_files[16];
static int mock_unlink_fail_once = 0;

static void mock_file_put(const char *path)
{
    for (unsigned i = 0; i < 16; ++i)
    {
        if (!mock_files[i].exists || strcmp(mock_files[i].path, path) == 0)
        {
            snprintf(mock_files[i].path, sizeof(mock_files[i].path), "%s", path);
            mock_files[i].exists = true;
            return;
        }
    }
    assert(0);
}
static bool mock_file_exists(const char *path)
{
    for (unsigned i = 0; i < 16; ++i)
        if (mock_files[i].exists && strcmp(mock_files[i].path, path) == 0) return true;
    return false;
}
static int host_stat_fn(const char *path, struct host_stat_s *st)
{
    if (strcmp(path, "/flash/system/pkg_repo_url.bin") == 0)
    {
        if (!mock_record_exists) { errno = ENOENT; return -1; }
        st->st_mode = S_IFREG; return 0;
    }
    if (mock_file_exists(path)) { st->st_mode = S_IFREG; return 0; }
    errno = ENOENT;
    return -1;
}
#undef stat
#define stat(p, s) host_stat_fn((p), (struct host_stat_s *)(s))
struct stat { uint32_t st_mode; };
static int host_unlink_fn(const char *path)
{
    assert(mock_storage_locks == 1);
    if (mock_unlink_fail_once > 0) { --mock_unlink_fail_once; errno = EIO; return -1; }
    for (unsigned i = 0; i < 16; ++i)
    {
        if (mock_files[i].exists && strcmp(mock_files[i].path, path) == 0)
        {
            mock_files[i].exists = false;
            return 0;
        }
    }
    errno = ENOENT;
    return -1;
}
static DIR mock_dir;
static struct dirent mock_dirent;
static DIR *opendir(const char *path)
{
    (void)path;
    mock_dir.idx = 0;
    return &mock_dir;
}
static struct dirent *readdir(DIR *d)
{
    const char *prefix = "/sdcard/.epd/store/tmp/";
    size_t plen = strlen(prefix);
    while (d->idx < 16)
    {
        unsigned i = d->idx++;
        if (mock_files[i].exists && strncmp(mock_files[i].path, prefix, plen) == 0)
        {
            snprintf(mock_dirent.d_name, sizeof(mock_dirent.d_name), "%s", mock_files[i].path + plen);
            return &mock_dirent;
        }
    }
    return NULL;
}
static int closedir(DIR *d) { (void)d; return 0; }

/* Memory owner identity stubs */
typedef uint32_t epd_memory_owner_t;
#define EPD_MEMORY_OWNER_SYSTEM ((epd_memory_owner_t)0)
#define EPD_MEMORY_APPID_SIZE 32u
typedef enum { EPD_MEMORY_SCOPE_APP = 0, EPD_MEMORY_SCOPE_PAGE = 1 } epd_memory_scope_kind_t;
typedef struct {
    epd_memory_owner_t owner, parent, account;
    epd_memory_scope_kind_t kind;
    bool closed;
    char appid[EPD_MEMORY_APPID_SIZE];
} epd_memory_owner_snapshot_t;

static epd_memory_owner_t mock_owner_cur = 0;
static epd_memory_owner_snapshot_t mock_owners[4];
static epd_memory_owner_t epd_memory_owner_current(void) { return mock_owner_cur; }
static bool epd_memory_owner_get(epd_memory_owner_t o, epd_memory_owner_snapshot_t *out)
{
    if (o >= 4) return false;
    *out = mock_owners[o];
    return true;
}

/* System info, locale, catalog, sap, installer, navigation stubs */
static const char *system_info_target(void) { return "sf32lb57-epd-gyd7n6_hcpu"; }
static const char *system_info_build_id(void) { return "deadbeef"; }
static const char *epd_locale_get(void) { return "zh_cn"; }

typedef struct {
    char id[GUI_APP_ID_MAX_LEN], name[48];
    uint32_t version, data_version;
    storage_volume_t volume;
    bool resources_only, background, has_settings;
} epd_app_entry_t;

static epd_app_entry_t mock_catalog[4];
static unsigned mock_catalog_n = 0;
static uint32_t mock_catalog_rev = 1;
static unsigned mock_catalog_refresh_calls = 0;
static unsigned app_catalog_count(void) { return mock_catalog_n; }
static const epd_app_entry_t *app_catalog_get(unsigned i) { return i < mock_catalog_n ? &mock_catalog[i] : NULL; }
static uint32_t app_catalog_revision(void) { return mock_catalog_rev; }
static bool app_catalog_refresh(void) { ++mock_catalog_refresh_calls; return true; }
static bool app_catalog_is_builtin(const char *id) { return strcmp(id, "settings") == 0; }
static bool storage_app_locate(const char *id, storage_volume_t *vol)
{
    assert(mock_storage_locks == 1);
    for (unsigned i = 0; i < mock_catalog_n; ++i)
    {
        if (strcmp(mock_catalog[i].id, id) == 0) { *vol = mock_catalog[i].volume; return true; }
    }
    return false;
}

typedef enum {
    APP_PACKAGE_OK = 0, APP_PACKAGE_BAD, APP_PACKAGE_WRONG_TARGET,
    APP_PACKAGE_INCOMPATIBLE, APP_PACKAGE_INTEGRITY_ERROR
} app_package_status_t;
static app_package_status_t mock_sap_meta_status = APP_PACKAGE_OK;
static char mock_sap_meta_id[16] = "other";
static app_package_status_t app_sap_metadata(const char *path, epd_app_entry_t *e)
{
    (void)path;
    memset(e, 0, sizeof(*e));
    snprintf(e->id, sizeof(e->id), "%s", mock_sap_meta_id);
    return mock_sap_meta_status;
}

typedef enum { APP_JOB_IDLE, APP_JOB_RUNNING, APP_JOB_DONE, APP_JOB_FAILED } app_job_state_t;
typedef enum {
    APP_JOB_MESSAGE_NONE, APP_JOB_MESSAGE_FAILED, APP_JOB_MESSAGE_BUSY,
    APP_JOB_MESSAGE_CARD_CHANGED, APP_JOB_MESSAGE_REMOVED, APP_JOB_MESSAGE_REMOVE_FAILED,
    APP_JOB_MESSAGE_INSERT_CARD, APP_JOB_MESSAGE_BAD_PACKAGE, APP_JOB_MESSAGE_INCOMPATIBLE,
    APP_JOB_MESSAGE_VERIFY_FAILED, APP_JOB_MESSAGE_WRONG_TARGET, APP_JOB_MESSAGE_MISSING_IMPORT,
    APP_JOB_MESSAGE_INSTALLED, APP_JOB_MESSAGE_UPDATED, APP_JOB_MESSAGE_INSTALL_FAILED
} app_job_message_t;
typedef enum { APP_JOB_PHASE_PREPARING, APP_JOB_PHASE_COPYING, APP_JOB_PHASE_VERIFYING } app_job_phase_t;
typedef struct {
    uint32_t ticket;
    app_job_state_t state;
    app_job_message_t message;
    app_job_phase_t phase;
    uint64_t completed_bytes, total_bytes;
    bool code_committed, data_pending_recovery;
} app_job_result_t;

static app_job_result_t mock_inst_result;
static char mock_inst_missing_sym[48];
static uint32_t mock_inst_ticket = 10;
static bool mock_inst_busy = false;
static bool mock_inst_start_ok = true;

static bool app_installer_busy(void) { return mock_inst_busy || mock_inst_result.state == APP_JOB_RUNNING; }
static bool app_installer_volume_ready(storage_volume_t v) { return storage_available(v) && mock_vol_ready[v]; }
static void app_installer_result(app_job_result_t *out) { *out = mock_inst_result; }
static void app_installer_missing_symbol(char *o, size_t c) { snprintf(o, c, "%s", mock_inst_missing_sym); }
static const char *app_installer_phase_name(app_job_phase_t p)
{ return p == APP_JOB_PHASE_COPYING ? "copying" : p == APP_JOB_PHASE_VERIFYING ? "verifying" : "preparing"; }
static const char *app_installer_reason_code(app_job_message_t m)
{
    switch (m) {
    case APP_JOB_MESSAGE_INSTALLED: return "installed";
    case APP_JOB_MESSAGE_UPDATED: return "updated";
    case APP_JOB_MESSAGE_REMOVED: return "removed";
    case APP_JOB_MESSAGE_MISSING_IMPORT: return "missing_import";
    case APP_JOB_MESSAGE_VERIFY_FAILED: return "verify_failed";
    default: return "failed";
    }
}
static const char *app_installer_message(app_job_message_t m) { return app_installer_reason_code(m); }
static bool app_installer_start_package(const char *path, storage_volume_t v, uint32_t *ticket)
{
    (void)path; (void)v;
    if (!mock_inst_start_ok) return false;
    *ticket = ++mock_inst_ticket;
    mock_inst_result.ticket = *ticket;
    mock_inst_result.state = APP_JOB_RUNNING;
    mock_inst_result.phase = APP_JOB_PHASE_COPYING;
    mock_inst_result.completed_bytes = 512;
    mock_inst_result.total_bytes = 1024;
    return true;
}
static bool app_installer_start_uninstall(const char *id, storage_volume_t v, uint32_t *ticket)
{
    (void)id; (void)v;
    if (!mock_inst_start_ok) return false;
    *ticket = ++mock_inst_ticket;
    mock_inst_result.ticket = *ticket;
    mock_inst_result.state = APP_JOB_RUNNING;
    mock_inst_result.phase = APP_JOB_PHASE_PREPARING;
    return true;
}

static char mock_last_launch[32];
static bool ui_navigation_run(const char *app)
{ snprintf(mock_last_launch, sizeof(mock_last_launch), "%s", app); return true; }

/* Include real header & implementation under test */
#include "../../src/ui/platform/epd_pkg_service.h"
#include "../../src/ui/platform/epd_pkg_service_internal.h"
#include "../../src/ui/platform/epd_pkg_service.c"

static void setup_owners(void)
{
    memset(mock_owners, 0, sizeof(mock_owners));
    /* 0: system */
    mock_owners[0] = (epd_memory_owner_snapshot_t){.owner = 0, .account = 0, .kind = EPD_MEMORY_SCOPE_APP};
    /* 1: trusted "store" app */
    mock_owners[1] = (epd_memory_owner_snapshot_t){.owner = 1, .account = 1, .kind = EPD_MEMORY_SCOPE_APP, .appid = "store"};
    /* 2: untrusted "other" app */
    mock_owners[2] = (epd_memory_owner_snapshot_t){.owner = 2, .account = 2, .kind = EPD_MEMORY_SCOPE_APP, .appid = "other"};
    /* 3: child page scope of "store" */
    mock_owners[3] = (epd_memory_owner_snapshot_t){.owner = 3, .parent = 1, .account = 1, .kind = EPD_MEMORY_SCOPE_PAGE};
}

static void reset_state(void)
{
    setup_owners();
    mock_owner_cur = 1;
    mock_vol_avail[0] = mock_vol_avail[1] = true;
    mock_vol_ready[0] = mock_vol_ready[1] = true;
    mock_storage_changing = mock_storage_release = mock_usb_msc = false;
    mock_power_pending = mock_reset_blocks = false;
    mock_sd_session = 7;
    mock_sleep_holds = 0;
    mock_sleep_allow = true;
    mock_thread_allow = true;
    mock_unlink_fail_once = 0;
    mock_record_exists = false;
    repo_url_loaded = false;
    repo_url_cache[0] = '\0';
    memset(&pkg_job, 0, sizeof(pkg_job));
    memset(&mock_inst_result, 0, sizeof(mock_inst_result));
    mock_inst_missing_sym[0] = '\0';
    mock_inst_busy = false;
    mock_inst_start_ok = true;
    mock_sap_meta_status = APP_PACKAGE_OK;
    strcpy(mock_sap_meta_id, "other");
    memset(mock_files, 0, sizeof(mock_files));
    mock_catalog_n = 2;
    mock_catalog[0] = (epd_app_entry_t){.id = "books", .name = "阅读", .version = 10, .data_version = 1, .volume = STORAGE_SD};
    mock_catalog[1] = (epd_app_entry_t){.id = "notes", .name = "笔记", .version = 5, .data_version = 1, .volume = STORAGE_FLASH};
}

static void test_trusted_caller_and_env(void)
{
    reset_state();
    epd_pkg_env_t env;
    mock_owner_cur = 2; /* untrusted "other" can still read env & catalog */
    assert(epd_pkg_get_env(&env));
    assert(env.abi == EPD_APP_ABI);
    assert(strcmp(env.target, "sf32lb57-epd-gyd7n6_hcpu") == 0);
    assert(env.flash_free_bytes == 3ull * 1024 * 1024);

    epd_pkg_installed_t list[4];
    uint32_t rev = 0;
    assert(epd_pkg_list_installed(list, 4, &rev) == 2);
    assert(strcmp(list[0].id, "books") == 0 && list[0].volume == STORAGE_SD);
    epd_pkg_installed_t one;
    assert(epd_pkg_find_installed("notes", &one) && one.version == 5);

    /* Untrusted caller blocked on mutating APIs */
    uint32_t t = 0;
    assert(epd_pkg_install_submit("/sdcard/.epd/store/tmp/a.sap", STORAGE_SD, true, &t) == EPD_PKG_DENIED);
    assert(epd_pkg_uninstall_submit("books", STORAGE_SD, &t) == EPD_PKG_DENIED);
    assert(epd_pkg_launch("books") == EPD_PKG_DENIED);
    assert(epd_pkg_repo_url_set("https://47.100.214.25:8443") == EPD_PKG_DENIED);

    /* Closed store owner also denied */
    mock_owner_cur = 1;
    mock_owners[1].closed = true;
    assert(epd_pkg_launch("books") == EPD_PKG_DENIED);
    mock_owners[1].closed = false;

    /* Child page scope of trusted "store" allowed */
    mock_owner_cur = 3;
    assert(epd_pkg_launch("books") == EPD_PKG_OK);
    assert(strcmp(mock_last_launch, "books") == 0);
    assert(epd_pkg_launch("missing") == EPD_PKG_NOT_FOUND);
}

static void test_path_and_repo_url_validation(void)
{
    reset_state();
    uint32_t t = 0;
    assert(epd_pkg_install_submit("relative.sap", STORAGE_SD, true, &t) == EPD_PKG_INVALID);
    assert(epd_pkg_install_submit("/sdcard/foo.txt", STORAGE_SD, true, &t) == EPD_PKG_INVALID);
    assert(epd_pkg_install_submit("/sdcard/../evil.sap", STORAGE_SD, true, &t) == EPD_PKG_INVALID);
    assert(epd_pkg_install_submit("/sdcard/.epd/.app-install/x.sap", STORAGE_SD, true, &t) == EPD_PKG_INVALID);
    assert(epd_pkg_install_submit("/sdcard/bad:name.sap", STORAGE_SD, true, &t) == EPD_PKG_INVALID);

    assert(!epd_pkg_repo_url_valid("http://47.100.214.25:8443"));
    assert(!epd_pkg_repo_url_valid("https://"));
    assert(!epd_pkg_repo_url_valid("https://bad host/x"));
    assert(!epd_pkg_repo_url_valid("https://47.100.214.25/\"quote"));
    assert(epd_pkg_repo_url_valid(""));
    assert(epd_pkg_repo_url_valid("https://47.100.214.25:8443/"));

    assert(epd_pkg_repo_url_set("https://47.100.214.25:8443///") == EPD_PKG_OK);
    char buf[EPD_PKG_URL_MAX];
    assert(epd_pkg_repo_url_get(buf, sizeof(buf)));
    assert(strcmp(buf, "https://47.100.214.25:8443") == 0);

    /* Reload from persisted storage record */
    repo_url_loaded = false;
    repo_url_cache[0] = '\0';
    assert(epd_pkg_repo_url_get(buf, sizeof(buf)));
    assert(strcmp(buf, "https://47.100.214.25:8443") == 0);

    /* Clear back to empty */
    assert(epd_pkg_repo_url_set("") == EPD_PKG_OK);
    assert(epd_pkg_repo_url_get(buf, sizeof(buf)) && buf[0] == '\0');
}

static void test_install_auto_delete_and_self_update(void)
{
    reset_state();
    const char *sap = "/sdcard/.epd/store/tmp/store_v2.sap";
    mock_file_put(sap);
    strcpy(mock_sap_meta_id, "store");

    uint32_t ticket = 0;
    assert(epd_pkg_install_submit(sap, STORAGE_SD, true, &ticket) == EPD_PKG_OK);
    epd_pkg_job_status_t st;
    assert(epd_pkg_job_poll(ticket, &st) && st.state == EPD_PKG_JOB_QUEUED);

    /* UI loop dispatches to app_installer */
    epd_pkg_service_process();
    assert(epd_pkg_job_poll(ticket, &st) && st.state == EPD_PKG_JOB_RUNNING);
    assert(strcmp(st.app_id, "store") == 0);

    /* Simulate self-update: "store" exits mid-install, closing its owner */
    mock_owners[1].closed = true;

    /* Installer completes */
    mock_inst_result.state = APP_JOB_DONE;
    mock_inst_result.message = APP_JOB_MESSAGE_UPDATED;
    mock_inst_result.code_committed = true;

    epd_pkg_service_process(); /* transitions to DONE & arms cleanup */
    assert(epd_pkg_job_poll(ticket, &st));
    assert(st.state == EPD_PKG_JOB_DONE && st.code_committed && st.sap_cleanup_pending);
    assert(mock_file_exists(sap));

    /* Next tick spawns cleanup_worker (fail first unlink, retry after 1000ms) */
    mock_unlink_fail_once = 1;
    epd_pkg_service_process();
    assert(mock_file_exists(sap));
    assert(mock_sleep_holds == 0);

    mock_tick += 1000;
    epd_pkg_service_process();
    assert(!mock_file_exists(sap));
    assert(mock_sleep_holds == 0);
    assert(epd_pkg_job_poll(ticket, &st) && !st.sap_cleanup_pending && !st.sap_cleanup_failed);
}

static void test_failure_conflict_and_session_guard(void)
{
    reset_state();
    /* 1. Volume conflict: "notes" is on FLASH, submit to SD -> fails & auto-deletes .sap */
    const char *sap1 = "/sdcard/.epd/store/tmp/notes.sap";
    mock_file_put(sap1);
    strcpy(mock_sap_meta_id, "notes");
    uint32_t t1 = 0;
    assert(epd_pkg_install_submit(sap1, STORAGE_SD, true, &t1) == EPD_PKG_OK);
    epd_pkg_service_process();
    epd_pkg_job_status_t st;
    assert(epd_pkg_job_poll(t1, &st) && st.state == EPD_PKG_JOB_FAILED);
    assert(strcmp(st.reason_code, "volume_conflict") == 0 && st.sap_cleanup_pending);
    epd_pkg_service_process();
    assert(!mock_file_exists(sap1) && mock_sleep_holds == 0);

    /* 2. Missing symbol failure + card session change must NOT unlink new card */
    const char *sap2 = "/sdcard/.epd/store/tmp/bad.sap";
    mock_file_put(sap2);
    strcpy(mock_sap_meta_id, "newapp");
    uint32_t t2 = 0;
    assert(epd_pkg_install_submit(sap2, STORAGE_SD, true, &t2) == EPD_PKG_OK);
    epd_pkg_service_process();
    mock_inst_result.state = APP_JOB_FAILED;
    mock_inst_result.message = APP_JOB_MESSAGE_MISSING_IMPORT;
    strcpy(mock_inst_missing_sym, "epd_unknown_api");
    epd_pkg_service_process();
    assert(epd_pkg_job_poll(t2, &st) && strcmp(st.missing_symbol, "epd_unknown_api") == 0);

    mock_sd_session = 99; /* Card swapped before cleanup */
    epd_pkg_service_process();
    assert(mock_file_exists(sap2)); /* Must NOT unlink on wrong card session */
    assert(epd_pkg_job_poll(t2, &st) && !st.sap_cleanup_pending && st.sap_cleanup_failed);
    assert(mock_sleep_holds == 0);
}

static void test_uninstall_and_orphan_gc(void)
{
    reset_state();
    uint32_t t = 0;
    /* Built-in uninstall rejected */
    assert(epd_pkg_uninstall_submit("settings", STORAGE_FLASH, &t) == EPD_PKG_DENIED);

    assert(epd_pkg_uninstall_submit("books", STORAGE_SD, &t) == EPD_PKG_OK);
    epd_pkg_service_process();
    mock_inst_result.state = APP_JOB_DONE;
    mock_inst_result.message = APP_JOB_MESSAGE_REMOVED;
    mock_inst_result.code_committed = true;
    epd_pkg_service_process();
    epd_pkg_job_status_t st;
    assert(epd_pkg_job_poll(t, &st) && st.state == EPD_PKG_JOB_DONE && st.is_uninstall);

    /* Orphan GC removes only /sdcard/.epd/store/tmp/* regular files */
    mock_file_put("/sdcard/.epd/store/tmp/stale.sap");
    mock_file_put("/sdcard/.epd/store/tmp/interrupted.part");
    mock_file_put("/sdcard/.epd/store/catalog.json");
    epd_pkg_service_cleanup_orphans();
    assert(!mock_file_exists("/sdcard/.epd/store/tmp/stale.sap"));
    assert(!mock_file_exists("/sdcard/.epd/store/tmp/interrupted.part"));
    assert(mock_file_exists("/sdcard/.epd/store/catalog.json"));
}

int main(void)
{
    test_trusted_caller_and_env();
    test_path_and_repo_url_validation();
    test_install_auto_delete_and_self_update();
    test_failure_conflict_and_session_guard();
    test_uninstall_and_orphan_gc();
    printf("pkg_service host tests: 5/5 passed\n");
    return 0;
}
