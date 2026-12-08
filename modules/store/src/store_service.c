/* SPDX-License-Identifier: Apache-2.0 */
#include "store_service.h"
#include "store_net.h"
#include "epd_memory.h"
#include "network.h"
#include "storage_file.h"
#include "platform/epd_system.h"
#include <dfs_posix.h>
#include <dlmodule.h>
#include <stdio.h>
#include <string.h>

#define DBG_TAG "store.svc"
#define DBG_LVL DBG_INFO
#include <rtdbg.h>

#define STORE_WANT_ICONS_MAX 6u

static rt_mutex_t svc_lock;
static store_catalog_t *shared_catalog;
static epd_service_t *active_service;
static void (*ui_notify_cb)(void);

static store_task_t task_queue[STORE_QUEUE_MAX];
static unsigned task_queue_count;

static store_activity_t cur_activity;
static char cur_app_id[EPD_PKG_ID_MAX];
static char cur_app_name[EPD_PKG_NAME_MAX];
static uint64_t cur_done_bytes;
static uint64_t cur_total_bytes;
static char cur_phase[EPD_PKG_PHASE_MAX];
static volatile bool cur_cancel_req;

static bool req_refresh;
static bool req_refresh_force;
static bool req_clear_cache;
static bool is_refreshing;
static bool last_online;
static char last_error[128];

static char want_icons[STORE_WANT_ICONS_MAX][EPD_PKG_ID_MAX];
static unsigned want_icons_count;

static uint32_t status_rev;
static uint32_t icon_rev;
static uint32_t toast_rev;
static char toast_text[128];
static uint32_t notif_serial;

static volatile bool tf_release_req;
static volatile bool tf_io_busy;
static volatile bool ui_dirty;
static uint32_t tf_release_id_seen;

static void wake_worker(void)
{
    epd_service_t *svc = active_service;
    if (svc) epd_service_wake(svc);
}

static void notify_ui(uint32_t delay_ms)
{
    ui_dirty = true;
    epd_service_t *svc = active_service;
    if (svc) epd_service_ui_request(svc, delay_ms);
}

static void push_toast_locked(const char *text)
{
    ++toast_rev;
    snprintf(toast_text, sizeof(toast_text), "%s", text ? text : "");
    ++status_rev;
}

static void publish_system_notif(epd_service_t *svc, const char *title, const char *text, bool ongoing)
{
    if (!svc) return;
    epd_notification_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.id, sizeof(n.id), "store_%lu", (unsigned long)++notif_serial);
    snprintf(n.title, sizeof(n.title), "%s", title ? title : "应用商店");
    snprintf(n.text, sizeof(n.text), "%s", text ? text : "");
    n.ongoing = ongoing;
    (void)epd_notification_publish(svc, &n);
}

static bool worker_cancelled(void *user)
{
    epd_service_t *svc = user;
    return cur_cancel_req || tf_release_req || (svc && epd_service_cancelled(svc));
}

static void dl_progress_cb(uint64_t done, uint64_t total, void *user)
{
    (void)user;
    if (!svc_lock || rt_mutex_take(svc_lock, RT_WAITING_FOREVER) != RT_EOK) return;
    cur_done_bytes = done;
    cur_total_bytes = total;
    ++status_rev;
    rt_mutex_release(svc_lock);
    notify_ui(300);
}

static void clear_dir_files(const char *dir_path)
{
    if (!storage_card_io_available()) return;
    uint32_t session = storage_card_session();
    storage_lock();
    if (storage_session_valid(STORAGE_SD, session))
    {
        DIR *d = opendir(dir_path);
        if (d)
        {
            struct dirent *e;
            while ((e = readdir(d)) != NULL)
            {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char full[EPD_PKG_PATH_MAX];
                int n = snprintf(full, sizeof(full), "%s/%s", dir_path, e->d_name);
                if (n > 0 && (size_t)n < sizeof(full)) (void)unlink(full);
            }
            closedir(d);
        }
    }
    storage_unlock();
}

static void handle_clear_cache(void)
{
    tf_io_busy = true;
    clear_dir_files(STORE_ICON_DIR);
    clear_dir_files(STORE_TMP_DIR);
    if (storage_card_io_available())
    {
        storage_lock();
        (void)unlink(STORE_CATALOG_PATH);
        (void)unlink(STORE_ETAG_PATH);
        storage_unlock();
    }
    tf_io_busy = false;

    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        if (shared_catalog) shared_catalog->etag[0] = '\0';
        ++icon_rev;
        push_toast_locked("缓存已清除");
        rt_mutex_release(svc_lock);
    }
    notify_ui(0);
}

static void handle_refresh(epd_service_t *svc, bool force)
{
    char cached_etag[48] = {0};
    bool need_disk_seed = false;

    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        is_refreshing = true;
        cur_activity = STORE_ACT_REFRESHING;
        last_error[0] = '\0';
        if (shared_catalog)
        {
            need_disk_seed = !shared_catalog->loaded;
            if (!force) snprintf(cached_etag, sizeof(cached_etag), "%s", shared_catalog->etag);
        }
        ++status_rev;
        rt_mutex_release(svc_lock);
    }
    notify_ui(0);

    /* Load offline disk cache immediately on cold boot so UI isn't blank while connecting */
    if (need_disk_seed && !tf_release_req)
    {
        store_catalog_t *tmp = epd_app_alloc(sizeof(*tmp), EPD_APP_PSRAM);
        if (tmp)
        {
            memset(tmp, 0, sizeof(*tmp));
            tf_io_busy = true;
            bool loaded = store_catalog_load_cache(tmp);
            tf_io_busy = false;
            if (loaded && rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
            {
                if (shared_catalog && !shared_catalog->loaded)
                {
                    *shared_catalog = *tmp;
                    if (!force && !cached_etag[0])
                        snprintf(cached_etag, sizeof(cached_etag), "%s", shared_catalog->etag);
                }
                ++status_rev;
                rt_mutex_release(svc_lock);
                notify_ui(0);
            }
            epd_app_free(tmp);
        }
    }

    epd_pkg_env_t env;
    epd_pkg_get_env(&env);
    char base_url[EPD_PKG_URL_MAX];
    store_effective_repo_url(base_url, sizeof(base_url));

    char *json_buf = NULL;
    size_t json_len = 0;
    char new_etag[48] = {0};
    char diag[96] = {0};

    store_net_err_t err = store_net_fetch_catalog(
        base_url, env.target, env.abi, env.locale,
        force ? NULL : cached_etag,
        &json_buf, &json_len, new_etag, sizeof(new_etag),
        worker_cancelled, svc, diag, sizeof(diag));

    if (err == STORE_NET_OK && json_buf && json_len > 0)
    {
        store_catalog_t *parsed = epd_app_alloc(sizeof(*parsed), EPD_APP_PSRAM);
        if (parsed)
        {
            memset(parsed, 0, sizeof(*parsed));
            if (store_catalog_parse_json(json_buf, json_len, parsed))
            {
                parsed->from_cache = false;
                snprintf(parsed->etag, sizeof(parsed->etag), "%s", new_etag);
                if (!tf_release_req)
                {
                    tf_io_busy = true;
                    (void)store_catalog_save_cache(json_buf, json_len, new_etag);
                    tf_io_busy = false;
                }
                if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
                {
                    if (shared_catalog)
                    {
                        uint32_t next_rev = shared_catalog->revision + 1u;
                        *shared_catalog = *parsed;
                        shared_catalog->revision = next_rev;
                    }
                    last_online = true;
                    last_error[0] = '\0';
                    rt_mutex_release(svc_lock);
                }
                LOG_I("catalog updated: apps=%u etag=%s", parsed->app_count, new_etag);
            }
            else
            {
                LOG_W("catalog JSON parse failed");
                if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
                {
                    snprintf(last_error, sizeof(last_error), "目录解析失败");
                    rt_mutex_release(svc_lock);
                }
            }
            epd_app_free(parsed);
        }
        epd_app_free(json_buf);
    }
    else if (err == STORE_NET_NOT_MODIFIED)
    {
        if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
        {
            if (shared_catalog)
            {
                shared_catalog->from_cache = false;
                if (new_etag[0]) snprintf(shared_catalog->etag, sizeof(shared_catalog->etag), "%s", new_etag);
                ++shared_catalog->revision;
            }
            last_online = true;
            last_error[0] = '\0';
            rt_mutex_release(svc_lock);
        }
        LOG_I("catalog unchanged (304)");
    }
    else if (err != STORE_NET_CANCELLED)
    {
        LOG_W("catalog fetch failed err=%d diag=%s", (int)err, diag);
        if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
        {
            last_online = false;
            if (err == STORE_NET_OFFLINE)
                snprintf(last_error, sizeof(last_error), "未连接网络");
            else if (err == STORE_NET_TLS_ERROR)
                snprintf(last_error, sizeof(last_error), "HTTPS 证书校验失败 (%s)", diag);
            else
                snprintf(last_error, sizeof(last_error), "连接商店失败 (%s)", diag[0] ? diag : "network");
            rt_mutex_release(svc_lock);
        }
    }

    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        is_refreshing = false;
        if (cur_activity == STORE_ACT_REFRESHING) cur_activity = STORE_ACT_IDLE;
        ++status_rev;
        rt_mutex_release(svc_lock);
    }
    notify_ui(0);
}

static void run_install_task(epd_service_t *svc, const store_task_t *task)
{
    char base_url[EPD_PKG_URL_MAX];
    store_effective_repo_url(base_url, sizeof(base_url));

    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        cur_activity = STORE_ACT_DOWNLOADING;
        snprintf(cur_app_id, sizeof(cur_app_id), "%s", task->app_id);
        snprintf(cur_app_name, sizeof(cur_app_name), "%s", task->app_name);
        cur_done_bytes = 0;
        cur_total_bytes = task->app_snapshot.archive_bytes;
        snprintf(cur_phase, sizeof(cur_phase), "downloading");
        cur_cancel_req = false;
        ++status_rev;
        rt_mutex_release(svc_lock);
    }
    notify_ui(0);

    char sap_path[EPD_PKG_PATH_MAX] = {0};
    char diag[96] = {0};

    tf_io_busy = true;
    store_net_err_t dl_err = store_net_download_sap(
        base_url, &task->app_snapshot, task->target_volume,
        sap_path, sizeof(sap_path),
        worker_cancelled, dl_progress_cb, svc,
        diag, sizeof(diag));
    tf_io_busy = false;

    if (dl_err != STORE_NET_OK)
    {
        char msg[128];
        if (dl_err == STORE_NET_CANCELLED)
            snprintf(msg, sizeof(msg), "已取消下载 %s", task->app_name);
        else if (dl_err == STORE_NET_NO_SPACE)
            snprintf(msg, sizeof(msg), "%s 存储空间不足", task->app_name);
        else if (dl_err == STORE_NET_VERIFY_FAILED)
            snprintf(msg, sizeof(msg), "%s 安装包校验失败", task->app_name);
        else if (dl_err == STORE_NET_OFFLINE)
            snprintf(msg, sizeof(msg), "网络中断，稍后可续传 %s", task->app_name);
        else
            snprintf(msg, sizeof(msg), "下载 %.32s 失败 (%.48s)", task->app_name, diag[0] ? diag : "net");

        LOG_W("download %s failed err=%d diag=%s", task->app_id, (int)dl_err, diag);
        if (dl_err != STORE_NET_CANCELLED)
            publish_system_notif(svc, "应用商店", msg, false);
        if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
        {
            push_toast_locked(msg);
            rt_mutex_release(svc_lock);
        }
        notify_ui(0);
        return;
    }

    /* Hand off verified .sap to firmware thin bridge with auto_delete_sap=true */
    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        cur_activity = STORE_ACT_INSTALLING;
        cur_done_bytes = cur_total_bytes;
        snprintf(cur_phase, sizeof(cur_phase), "installing");
        ++status_rev;
        rt_mutex_release(svc_lock);
    }
    notify_ui(0);

    uint32_t ticket = 0;
    epd_pkg_err_t sub_err = EPD_PKG_BUSY;
    for (unsigned attempt = 0; attempt < 20 && !epd_service_cancelled(svc); ++attempt)
    {
        sub_err = epd_pkg_install_submit(sap_path, task->target_volume, true, &ticket);
        if (sub_err != EPD_PKG_BUSY) break;
        rt_thread_mdelay(250);
    }

    if (sub_err != EPD_PKG_OK)
    {
        /* Not accepted by firmware: clean up downloaded .sap ourselves */
        if (storage_card_io_available())
        {
            storage_lock();
            (void)unlink(sap_path);
            storage_unlock();
        }
        char msg[128];
        snprintf(msg, sizeof(msg), "无法安装 %s (err=%d)", task->app_name, (int)sub_err);
        LOG_W("install submit %s rejected err=%d", task->app_id, (int)sub_err);
        publish_system_notif(svc, "应用商店", msg, false);
        if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
        {
            push_toast_locked(msg);
            rt_mutex_release(svc_lock);
        }
        notify_ui(0);
        return;
    }

    /* Poll firmware installer until terminal state (self-update will cancel this worker cleanly) */
    epd_pkg_job_status_t st;
    memset(&st, 0, sizeof(st));
    while (!epd_service_cancelled(svc))
    {
        if (epd_pkg_job_poll(ticket, &st))
        {
            if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
            {
                snprintf(cur_phase, sizeof(cur_phase), "%s", st.phase);
                if (st.total_bytes > 0)
                {
                    cur_done_bytes = st.completed_bytes;
                    cur_total_bytes = st.total_bytes;
                }
                ++status_rev;
                rt_mutex_release(svc_lock);
            }
            notify_ui(300);
            if (st.state == EPD_PKG_JOB_DONE || st.state == EPD_PKG_JOB_FAILED)
                break;
        }
        rt_thread_mdelay(150);
    }

    if (epd_service_cancelled(svc)) return;

    char msg[128];
    if (st.state == EPD_PKG_JOB_DONE)
    {
        snprintf(msg, sizeof(msg), "%s %s完成",
                 task->app_name,
                 strcmp(st.reason_code, "updated") == 0 ? "更新" : "安装");
        LOG_I("install %s done (%s)", task->app_id, st.reason_code);
    }
    else
    {
        if (st.missing_symbol[0])
            snprintf(msg, sizeof(msg), "%s 不兼容: 缺少 %s", task->app_name, st.missing_symbol);
        else
            snprintf(msg, sizeof(msg), "%.32s 安装失败: %.64s",
                     task->app_name, st.message[0] ? st.message : st.reason_code);
        LOG_W("install %s failed reason=%s sym=%s", task->app_id, st.reason_code, st.missing_symbol);
    }
    publish_system_notif(svc, "应用商店", msg, false);
    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        if (st.state == EPD_PKG_JOB_DONE && shared_catalog)
            ++shared_catalog->revision;
        push_toast_locked(msg);
        rt_mutex_release(svc_lock);
    }
    notify_ui(0);
}

static void run_uninstall_task(epd_service_t *svc, const store_task_t *task)
{
    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        cur_activity = STORE_ACT_UNINSTALLING;
        snprintf(cur_app_id, sizeof(cur_app_id), "%s", task->app_id);
        snprintf(cur_app_name, sizeof(cur_app_name), "%s", task->app_name);
        cur_done_bytes = 0;
        cur_total_bytes = 0;
        snprintf(cur_phase, sizeof(cur_phase), "removing");
        ++status_rev;
        rt_mutex_release(svc_lock);
    }
    notify_ui(0);

    uint32_t ticket = 0;
    epd_pkg_err_t err = epd_pkg_uninstall_submit(task->app_id, task->target_volume, &ticket);
    if (err != EPD_PKG_OK)
    {
        char msg[128];
        snprintf(msg, sizeof(msg), "卸载 %s 失败 (%d)", task->app_name, (int)err);
        if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
        {
            push_toast_locked(msg);
            rt_mutex_release(svc_lock);
        }
        notify_ui(0);
        return;
    }

    epd_pkg_job_status_t st;
    memset(&st, 0, sizeof(st));
    while (!epd_service_cancelled(svc))
    {
        if (epd_pkg_job_poll(ticket, &st) &&
            (st.state == EPD_PKG_JOB_DONE || st.state == EPD_PKG_JOB_FAILED))
            break;
        rt_thread_mdelay(150);
    }
    if (epd_service_cancelled(svc)) return;

    char msg[128];
    if (st.state == EPD_PKG_JOB_DONE)
        snprintf(msg, sizeof(msg), "已卸载 %s", task->app_name);
    else
        snprintf(msg, sizeof(msg), "卸载 %s 失败 (%s)", task->app_name, st.reason_code);

    publish_system_notif(svc, "应用商店", msg, false);
    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        if (st.state == EPD_PKG_JOB_DONE && shared_catalog)
            ++shared_catalog->revision;
        push_toast_locked(msg);
        rt_mutex_release(svc_lock);
    }
    notify_ui(0);
}

static bool prefetch_one_icon(epd_service_t *svc)
{
    if (tf_release_req || !network_ready() || !storage_card_io_available()) return false;

    store_app_t *target_app = epd_app_alloc(sizeof(*target_app), EPD_APP_PSRAM);
    if (!target_app) return false;
    bool found = false;

    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        if (shared_catalog && shared_catalog->loaded)
        {
            for (unsigned i = 0; i < want_icons_count && !found; ++i)
            {
                const store_app_t *a = store_catalog_find(shared_catalog, want_icons[i]);
                if (!a || !a->icon_url[0]) continue;
                char path[EPD_PKG_PATH_MAX];
                if (!store_icon_cache_path(a, path, sizeof(path))) continue;
                struct stat st;
                storage_lock();
                bool cached = (stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 32);
                storage_unlock();
                if (!cached)
                {
                    *target_app = *a;
                    found = true;
                }
            }
        }
        rt_mutex_release(svc_lock);
    }
    if (!found)
    {
        epd_app_free(target_app);
        return false;
    }

    char base_url[EPD_PKG_URL_MAX];
    store_effective_repo_url(base_url, sizeof(base_url));
    tf_io_busy = true;
    store_net_err_t err = store_net_fetch_icon(base_url, target_app, worker_cancelled, svc);
    tf_io_busy = false;
    epd_app_free(target_app);

    if (err == STORE_NET_OK)
    {
        if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
        {
            ++icon_rev;
            rt_mutex_release(svc_lock);
        }
        notify_ui(0);
        return true;
    }
    return false;
}

static void store_worker_run(epd_service_t *svc)
{
    active_service = svc;
    epd_service_set_reclaimable(svc, true);
    bool sleep_held = false;
    store_task_t *task = epd_app_alloc(sizeof(*task), EPD_APP_PSRAM);
    if (!task)
    {
        active_service = NULL;
        return;
    }

    while (!epd_service_cancelled(svc))
    {
        if (tf_release_req)
        {
            if (sleep_held) { epd_service_sleep_release(svc); sleep_held = false; }
            if (storage_card_io_available())
                tf_release_req = false;
            else
            {
                (void)epd_service_wait(svc, rt_tick_from_millisecond(500));
                continue;
            }
        }

        bool do_clear = false, do_refresh = false, do_force = false, have_task = false;
        memset(task, 0, sizeof(*task));

        if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
        {
            if (req_clear_cache)
            {
                do_clear = true;
                req_clear_cache = false;
            }
            else if (task_queue_count > 0)
            {
                *task = task_queue[0];
                if (task_queue_count > 1)
                    memmove(&task_queue[0], &task_queue[1], (task_queue_count - 1u) * sizeof(task_queue[0]));
                --task_queue_count;
                have_task = true;
            }
            else if (req_refresh)
            {
                do_refresh = true;
                do_force = req_refresh_force;
                req_refresh = false;
                req_refresh_force = false;
            }
            rt_mutex_release(svc_lock);
        }

        if (do_clear)
        {
            handle_clear_cache();
            continue;
        }
        if (have_task)
        {
            if (!sleep_held) sleep_held = epd_service_sleep_acquire(svc);
            if (task->is_uninstall)
                run_uninstall_task(svc, task);
            else
                run_install_task(svc, task);

            if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
            {
                cur_activity = STORE_ACT_IDLE;
                cur_app_id[0] = '\0';
                cur_app_name[0] = '\0';
                cur_done_bytes = 0;
                cur_total_bytes = 0;
                cur_phase[0] = '\0';
                cur_cancel_req = false;
                ++status_rev;
                rt_mutex_release(svc_lock);
            }
            notify_ui(0);
            continue;
        }

        if (sleep_held)
        {
            epd_service_sleep_release(svc);
            sleep_held = false;
        }

        if (do_refresh)
        {
            handle_refresh(svc, do_force);
            continue;
        }

        if (prefetch_one_icon(svc))
            continue;

        (void)epd_service_wait(svc, RT_WAITING_FOREVER);
    }

    epd_app_free(task);
    if (sleep_held) epd_service_sleep_release(svc);
    active_service = NULL;
}

static bool store_service_ui_process(epd_service_t *svc, bool stopping)
{
    (void)svc;
    if (stopping) return true;
    if (!ui_dirty) return false;
    ui_dirty = false;
    if (ui_notify_cb) ui_notify_cb();
    return false;
}

bool epd_app_release_tf(epd_service_t *svc, uint32_t release_id)
{
    if (tf_release_id_seen != release_id)
    {
        tf_release_id_seen = release_id;
        tf_release_req = true;
        if (svc) epd_service_wake(svc);
    }
    return !tf_io_busy;
}

static int store_service_command(int argc, char **argv)
{
    if (argc < 1 || strcmp(argv[0], "status") == 0)
    {
        store_status_t st;
        store_service_get_status(&st);
        char url[EPD_PKG_URL_MAX];
        store_effective_repo_url(url, sizeof(url));
        unsigned apps = 0;
        if (svc_lock && rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
        {
            apps = shared_catalog ? shared_catalog->app_count : 0;
            rt_mutex_release(svc_lock);
        }
        rt_kprintf("store: url=%s apps=%u act=%d app=%s done=%lu/%lu queue=%u err=%s\n",
                   url, apps, (int)st.activity, st.app_id[0] ? st.app_id : "-",
                   (unsigned long)st.done_bytes, (unsigned long)st.total_bytes,
                   st.queue_count, st.last_error[0] ? st.last_error : "none");
        return 0;
    }
    if (strcmp(argv[0], "refresh") == 0)
    {
        store_service_request_refresh(true);
        rt_kprintf("store: refresh queued\n");
        return 0;
    }
    if (strcmp(argv[0], "url") == 0)
    {
        if (argc >= 2)
        {
            const char *val = strcmp(argv[1], "default") == 0 ? "" : argv[1];
            epd_pkg_err_t err = epd_pkg_repo_url_set(val);
            rt_kprintf("store: set url err=%d\n", (int)err);
            return err == EPD_PKG_OK ? 0 : -1;
        }
        char url[EPD_PKG_URL_MAX];
        store_effective_repo_url(url, sizeof(url));
        rt_kprintf("store: url=%s\n", url);
        return 0;
    }
    if (strcmp(argv[0], "install") == 0 && argc >= 2)
    {
        storage_volume_t vol = (argc >= 3 && strcmp(argv[2], "flash") == 0) ? STORAGE_FLASH : STORAGE_SD;
        store_app_t *app = epd_app_alloc(sizeof(*app), EPD_APP_PSRAM);
        if (!app) { rt_kprintf("store: oom\n"); return -1; }
        bool found = false;
        if (svc_lock && rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
        {
            const store_app_t *p = store_catalog_find(shared_catalog, argv[1]);
            if (p) { *app = *p; found = true; }
            rt_mutex_release(svc_lock);
        }
        if (!found)
        {
            epd_app_free(app);
            rt_kprintf("store: app '%s' not in catalog\n", argv[1]);
            return -1;
        }
        bool ok = store_service_enqueue_install(app, vol);
        epd_app_free(app);
        rt_kprintf("store: enqueue install %s vol=%d ok=%d\n", argv[1], (int)vol, (int)ok);
        return ok ? 0 : -1;
    }
    if (strcmp(argv[0], "uninstall") == 0 && argc >= 2)
    {
        storage_volume_t vol = (argc >= 3 && strcmp(argv[2], "flash") == 0) ? STORAGE_FLASH : STORAGE_SD;
        bool ok = store_service_enqueue_uninstall(argv[1], argv[1], vol);
        rt_kprintf("store: enqueue uninstall %s vol=%d ok=%d\n", argv[1], (int)vol, (int)ok);
        return ok ? 0 : -1;
    }
    rt_kprintf("usage: svc store <status|refresh|url [https://..]|install <id> [sd|flash]|uninstall <id> [sd|flash]>\n");
    return 0;
}

const epd_background_t epd_app_background = {
    .run = store_worker_run,
    .stack_size = 16384,
    .priority = 21,
    .network = true,
    .command = store_service_command,
    .ui_process = store_service_ui_process,
};

bool store_service_init(void)
{
    if (!svc_lock)
        svc_lock = rt_mutex_create("stsvc", RT_IPC_FLAG_PRIO);
    if (!shared_catalog)
    {
        shared_catalog = epd_app_alloc(sizeof(*shared_catalog), EPD_APP_PSRAM);
        if (shared_catalog) memset(shared_catalog, 0, sizeof(*shared_catalog));
    }
    return svc_lock != NULL && shared_catalog != NULL;
}

void store_service_deinit(void)
{
    if (shared_catalog)
    {
        epd_app_free(shared_catalog);
        shared_catalog = NULL;
    }
    if (svc_lock)
    {
        rt_mutex_delete(svc_lock);
        svc_lock = NULL;
    }
}

bool store_service_ready(void)
{
    return svc_lock != NULL && shared_catalog != NULL;
}

void store_service_ensure_started(void)
{
    if (!app_service_running("store"))
        (void)app_service_start("store", &epd_app_background, dlmodule_find("store"));
}

void store_service_set_ui_notify(void (*notify)(void))
{
    ui_notify_cb = notify;
}

bool store_service_get_catalog(store_catalog_t *out)
{
    if (!out || !svc_lock || !shared_catalog) return false;
    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) != RT_EOK) return false;
    *out = *shared_catalog;
    rt_mutex_release(svc_lock);
    return true;
}

void store_service_get_status(store_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!svc_lock || rt_mutex_take(svc_lock, RT_WAITING_FOREVER) != RT_EOK) return;
    out->activity = cur_activity;
    snprintf(out->app_id, sizeof(out->app_id), "%s", cur_app_id);
    snprintf(out->app_name, sizeof(out->app_name), "%s", cur_app_name);
    out->done_bytes = cur_done_bytes;
    out->total_bytes = cur_total_bytes;
    snprintf(out->phase, sizeof(out->phase), "%s", cur_phase);
    out->queue_count = task_queue_count;
    for (unsigned i = 0; i < task_queue_count && i < STORE_QUEUE_MAX; ++i)
        snprintf(out->queued_ids[i], sizeof(out->queued_ids[i]), "%.15s", task_queue[i].app_id);
    out->refreshing = is_refreshing;
    out->online = last_online;
    snprintf(out->last_error, sizeof(out->last_error), "%s", last_error);
    out->catalog_rev = shared_catalog ? shared_catalog->revision : 0;
    out->status_rev = status_rev;
    out->icon_rev = icon_rev;
    out->toast_rev = toast_rev;
    snprintf(out->toast_text, sizeof(out->toast_text), "%s", toast_text);
    rt_mutex_release(svc_lock);
}

bool store_service_is_queued_or_active(const char *app_id)
{
    if (!app_id || !*app_id || !svc_lock) return false;
    bool found = false;
    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        if (cur_activity >= STORE_ACT_DOWNLOADING && strcmp(cur_app_id, app_id) == 0)
            found = true;
        for (unsigned i = 0; !found && i < task_queue_count; ++i)
            if (strcmp(task_queue[i].app_id, app_id) == 0) found = true;
        rt_mutex_release(svc_lock);
    }
    return found;
}

void store_service_request_refresh(bool force_ignore_etag)
{
    if (!svc_lock || rt_mutex_take(svc_lock, RT_WAITING_FOREVER) != RT_EOK) return;
    req_refresh = true;
    if (force_ignore_etag) req_refresh_force = true;
    rt_mutex_release(svc_lock);
    wake_worker();
}

void store_service_request_clear_cache(void)
{
    if (!svc_lock || rt_mutex_take(svc_lock, RT_WAITING_FOREVER) != RT_EOK) return;
    req_clear_cache = true;
    rt_mutex_release(svc_lock);
    wake_worker();
}

bool store_service_enqueue_install(const store_app_t *app, storage_volume_t target_volume)
{
    if (!app || !app->id[0] || !svc_lock) return false;
    bool ok = false;
    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        bool dup = (cur_activity >= STORE_ACT_DOWNLOADING && strcmp(cur_app_id, app->id) == 0);
        for (unsigned i = 0; !dup && i < task_queue_count; ++i)
            if (strcmp(task_queue[i].app_id, app->id) == 0) dup = true;
        if (!dup && task_queue_count < STORE_QUEUE_MAX)
        {
            store_task_t *slot = &task_queue[task_queue_count++];
            memset(slot, 0, sizeof(*slot));
            snprintf(slot->app_id, sizeof(slot->app_id), "%s", app->id);
            snprintf(slot->app_name, sizeof(slot->app_name), "%s", app->name);
            slot->is_uninstall = false;
            slot->target_volume = target_volume;
            slot->app_snapshot = *app;
            ++status_rev;
            ok = true;
        }
        rt_mutex_release(svc_lock);
    }
    if (ok) wake_worker();
    return ok;
}

unsigned store_service_enqueue_update_all(void)
{
    epd_pkg_installed_t inst[STORE_MAX_APPS];
    size_t inst_count = epd_pkg_list_installed(inst, STORE_MAX_APPS, NULL);
    store_catalog_t *snap = epd_app_alloc(sizeof(*snap), EPD_APP_PSRAM);
    if (!snap) return 0;
    unsigned queued = 0;
    if (store_service_get_catalog(snap))
    {
        store_catalog_merge_installed(snap, inst, inst_count);
        /* Enqueue non-store apps first, and self-update ("store") strictly last! */
        const store_app_t *self_update = NULL;
        for (unsigned i = 0; i < snap->app_count; ++i)
        {
            if (!snap->apps[i].has_update) continue;
            if (strcmp(snap->apps[i].id, "store") == 0)
            {
                self_update = &snap->apps[i];
                continue;
            }
            if (store_service_enqueue_install(&snap->apps[i], snap->apps[i].installed_volume))
                ++queued;
        }
        if (self_update && store_service_enqueue_install(self_update, self_update->installed_volume))
            ++queued;
    }
    epd_app_free(snap);
    return queued;
}

bool store_service_enqueue_uninstall(const char *app_id, const char *app_name, storage_volume_t volume)
{
    if (!app_id || !*app_id || !svc_lock) return false;
    if (strcmp(app_id, "store") == 0) return false;
    bool ok = false;
    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        bool dup = (cur_activity >= STORE_ACT_DOWNLOADING && strcmp(cur_app_id, app_id) == 0);
        for (unsigned i = 0; !dup && i < task_queue_count; ++i)
            if (strcmp(task_queue[i].app_id, app_id) == 0) dup = true;
        if (!dup && task_queue_count < STORE_QUEUE_MAX)
        {
            store_task_t *slot = &task_queue[task_queue_count++];
            memset(slot, 0, sizeof(*slot));
            snprintf(slot->app_id, sizeof(slot->app_id), "%s", app_id);
            snprintf(slot->app_name, sizeof(slot->app_name), "%s", app_name ? app_name : app_id);
            slot->is_uninstall = true;
            slot->target_volume = volume;
            ++status_rev;
            ok = true;
        }
        rt_mutex_release(svc_lock);
    }
    if (ok) wake_worker();
    return ok;
}

bool store_service_cancel_task(const char *app_id)
{
    if (!app_id || !*app_id || !svc_lock) return false;
    bool cancelled = false;
    if (rt_mutex_take(svc_lock, RT_WAITING_FOREVER) == RT_EOK)
    {
        if (cur_activity == STORE_ACT_DOWNLOADING && strcmp(cur_app_id, app_id) == 0)
        {
            cur_cancel_req = true;
            cancelled = true;
        }
        for (unsigned i = 0; i < task_queue_count; ++i)
        {
            if (strcmp(task_queue[i].app_id, app_id) == 0)
            {
                if (i + 1u < task_queue_count)
                    memmove(&task_queue[i], &task_queue[i + 1u],
                            (task_queue_count - i - 1u) * sizeof(task_queue[0]));
                --task_queue_count;
                ++status_rev;
                cancelled = true;
                break;
            }
        }
        rt_mutex_release(svc_lock);
    }
    return cancelled;
}

void store_service_want_icons(const char ids[][EPD_PKG_ID_MAX], unsigned count)
{
    if (!svc_lock || rt_mutex_take(svc_lock, RT_WAITING_FOREVER) != RT_EOK) return;
    want_icons_count = count > STORE_WANT_ICONS_MAX ? STORE_WANT_ICONS_MAX : count;
    for (unsigned i = 0; i < want_icons_count; ++i)
        snprintf(want_icons[i], sizeof(want_icons[i]), "%s", ids[i]);
    rt_mutex_release(svc_lock);
    wake_worker();
}
