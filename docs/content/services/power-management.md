---
title: "电源管理与休眠锁"
description: "在动态应用受管后台服务中正确持有与释放休眠锁、实现非阻塞 flush() 持久化屏障，并适配锁屏、前台待机与墙纸休眠。"
---

# 电源管理与休眠锁

平台将**锁屏**、**前台待机**、**墙纸系统休眠**与**关机**分层管理。动态应用无需直接操作外设电源或 SDK 低功耗接口，只需通过受管后台服务声明持续工作的休眠锁与保存屏障，即可安全协同全机省电。底层状态机与外设挂起细节见 [电源状态机与恢复](../architecture/power-architecture.md)。

## 一、应用需要感知的四类电源状态

| 状态 | 表现与对应用的影响 |
| --- | --- |
| **前台待机（`EPD_FOREGROUND_STANDBY`）** | 解锁状态下满足**触摸屏已显式关闭断电（`bsp_touch_disabled()`）**、Wi-Fi 与 BT PAN 关闭、前光 0%、显示空闲、无弹窗/控制中心/导航切换/安装或存储交接、无休眠锁、空闲 ≥ 400 ms 且下次唤醒窗口 ≥ 30 ms 时，切入 `PM_SLEEP_MODE_DEEP`（最长 500 ms 有界节拍，并将面板 PMIC 切入冷休眠）；因触摸引脚非 AON 唤醒源，仅由实体按键（`KEY1`）或 ≤ 500 ms 定时唤醒。 |
| **锁屏（Screen Sleep）** | 短按 KEY1 或超时后进入；保留当前应用页面、模块与外设连接，屏蔽普通导航，非交互后台画面刷新自动节流至 60 s（`EPD_REFRESH_LOCK_INTERVAL_MS`）并随后挂起前光。 |
| **墙纸系统休眠（`POWER_ASLEEP`）** | 锁屏后继续空闲且无活跃休眠锁时，刷新墙纸、暂停普通 LVGL 定时并挂起外设进入 `PM_SLEEP_MODE_DEEP`（全构建变体均使用 `DEEP`；`LIGHT`/`IDLE` 仅区分运行态空闲策略）；**模块与内存状态保留**，唤醒后存活 worker 通过 `EPD_SERVICE_WAKE` 继续工作。 |
| **关机（Shutdown）** | 协调所有应用 `flush()` 保存、刷关机墙纸并断电；重启后从持久化存储/冷状态检查点重建应用。 |

## 二、后台持续任务的休眠锁

头文件：`#include "services/app_service.h"`：

```c
bool epd_service_sleep_acquire(epd_service_t *service);
void epd_service_sleep_release(epd_service_t *service);
```

- **返回值是 `bool`**（`true` 表示加锁成功，`false` 表示服务正在停止或系统已提交休眠，切勿与 `RT_EOK` 比较）。
- **幂等计数规则**：同一服务重复调用 `acquire` 幂等；若应用内有多个并行子任务，应在最后一个任务与清理全部结束后再调用 `epd_service_sleep_release()`。
- **保护范围**：休眠锁阻止进入墙纸系统休眠（不阻止锁屏）；系统 AI、语音、Portal 与安装器会各自持有独立休眠锁，但如果你的应用在收到结果后还需落盘或继续后处理，仍需自行持有服务休眠锁直至全部收尾完成。

## 三、实现非阻塞 `flush()` 保存屏障

当系统准备进入关机或存储交接时，平台会在 **UI 线程** 调用 `epd_app_background.flush()`：

- **禁止在 `flush()` 中阻塞等待工作线程**；应只提交取消/落盘意图并唤醒 worker，如果数据尚未持久化完成则返回 `false`，待所有脏数据落盘后再在后续轮询中返回 `true`。
- **向服务框架登记待写状态并处理停服排空**：接受新变更前应先获取 `epd_service_reclaim_hold()` 并调用 `epd_service_mark_dirty()` 登记待写版本；当收到 `STOP` 信号进入停服阶段后，`epd_service_sleep_acquire()` 会返回 `false`，此时必须通过 `epd_service_owner_acquire(service, true)` 切入清理作用域并持有 `epd_service_cleanup_hold()` 完成最后一次落盘，直至持久化成功后再退出。
- 休眠期间平台仍会在原 UI 线程调度 `epd_service_ui_request()` 显式申请的有界维护步骤（保持墙纸不提交普通页面绘制），回调必须短小有界。

### 完整可编译示例

```c
#define LOG_TAG "pmapp"
#include <stdbool.h>
#include <stdint.h>
#include <rtthread.h>
#include <rtdbg.h>
#include "services/app_service.h"
#include "services/storage_file.h"

#define PMAPP_CFG_MAGIC 0x504D4150u

static epd_service_t *g_service;
static volatile bool g_dirty;
static volatile bool g_saving;
static uint32_t g_counter;
static uint32_t g_saved_counter;

/* 业务状态变更入口：持有 reclaim_hold 防止取消竞态，向框架登记 dirty 后唤醒后台 worker */
bool pmapp_record_step(uint32_t delta)
{
    rt_enter_critical();
    epd_service_t *svc = g_service;
    rt_exit_critical();
    if (!svc || !epd_service_reclaim_hold(svc)) {
        return false; /* 服务未运行或已进入停止排空阶段，拒绝新业务写入 */
    }
    rt_enter_critical();
    g_counter += delta;
    g_dirty = true;
    rt_exit_critical();

    (void)epd_service_mark_dirty(svc);
    epd_service_reclaim_release(svc);
    epd_service_wake(svc);
    return true;
}

static bool write_snapshot_payload(void)
{
    char dir[STORAGE_PATH_MAX];
    char path[STORAGE_PATH_MAX];
    rt_enter_critical();
    uint32_t val = g_counter;
    g_saving = true;
    rt_exit_critical();

    bool ok = false;
    /* storage_mkdirs 会把传入路径的最后一级也创建为目录，因此必须先对 "" 根目录调用 */
    if (storage_app_path(dir, sizeof(dir), "pmapp", STORAGE_APP_DATA, "") &&
        storage_mkdirs(dir) &&
        storage_app_path(path, sizeof(path), "pmapp", STORAGE_APP_DATA, "state.bin")) {
        ok = storage_record_save(path, PMAPP_CFG_MAGIC, 1u, &val, sizeof(val));
    }

    rt_enter_critical();
    g_saving = false;
    if (ok) {
        g_saved_counter = val;
        if (g_counter == g_saved_counter) {
            g_dirty = false;
        }
    }
    rt_exit_critical();
    return ok;
}

static void save_snapshot(epd_service_t *service)
{
    /* 运行态优先持有普通休眠锁 */
    if (epd_service_sleep_acquire(service)) {
        (void)write_snapshot_payload();
        epd_service_sleep_release(service);
        return;
    }
    if (!epd_service_cancelled(service)) {
        LOG_I("system sleeping, defer save until wakeup");
        return;
    }
    /* 停服排空阶段：切入服务 cleanup 作用域并持有 cleanup_hold 完成最后一次持久化 */
    epd_memory_owner_t scope = epd_service_owner_acquire(service, true);
    if (scope == EPD_MEMORY_OWNER_INVALID) {
        return;
    }
    epd_memory_owner_t prev = epd_memory_owner_enter(scope);
    epd_memory_owner_release(scope);
    if (prev == EPD_MEMORY_OWNER_INVALID) {
        return;
    }
    if (epd_service_cleanup_hold(service)) {
        (void)write_snapshot_payload();
        epd_service_cleanup_release(service);
    }
    epd_memory_owner_leave(prev);
}

static void my_worker(epd_service_t *service)
{
    rt_enter_critical();
    g_service = service;
    rt_exit_critical();

    while (!epd_service_cancelled(service)) {
        uint32_t ev = epd_service_wait(service, RT_TICK_PER_SECOND * 10);
        if (ev & EPD_SERVICE_STOP) {
            break;
        }
        if (g_dirty || (ev & EPD_SERVICE_WAKE)) {
            save_snapshot(service);
        }
    }
    /* 停服排空：配合框架 cleanup_hold 的 500 ms 退避窗口重试有界次数，确保已登记脏数据落盘 */
    for (int attempt = 0; attempt < 3 && g_dirty && storage_app_available("pmapp"); ++attempt) {
        save_snapshot(service);
        if (!g_dirty) {
            break;
        }
        rt_thread_mdelay(500);
    }
    rt_enter_critical();
    g_service = NULL;
    rt_exit_critical();
}

static bool my_flush(void)
{
    rt_enter_critical();
    bool pending = g_dirty || g_saving;
    epd_service_t *svc = g_service;
    rt_exit_critical();
    if (pending) {
        if (svc) {
            epd_service_wake(svc);
        }
        return false; /* 尚未落盘，非阻塞返回等待下轮确认 */
    }
    return true;
}

const epd_background_t epd_app_background = {
    .run = my_worker,
    .stack_size = 8192u,
    .priority = 24u,
    .network = false,
    .flush = my_flush,
};
```

## 相关文档

- [电源状态机与恢复](../architecture/power-architecture.md)
- [应用生命周期与后台服务](../development/application-lifecycle.md)
- [应用存储与持久化](../development/application-storage.md)
- [界面、输入与系统集成](../development/touch-ui.md#七动态锁屏platformepd_lockh)
