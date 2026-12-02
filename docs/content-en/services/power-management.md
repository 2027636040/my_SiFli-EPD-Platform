---
title: "Power Management & Sleep Locks"
description: "Properly acquire and release Sleep Locks, implement Non-Blocking flush() Persistence Barriers in Managed Background Services, and adapt Dynamic Apps to Screen Lock, Foreground Standby, and Wallpaper System Sleep."
---

# Power Management & Sleep Locks

The platform manages **Screen Lock**, **Foreground Standby (`EPD_FOREGROUND_STANDBY`)**, **Wallpaper System Sleep (`POWER_ASLEEP`)**, and **Shutdown** in distinct tiers. Dynamic Apps (`.sap`, ABI v2) never manipulate peripheral power rails or low-level SDK sleep primitives directly—instead, declaring Sleep Locks for ongoing background work and implementing a Non-Blocking `flush()` Persistence Barrier inside a Managed Background Service safely coordinates system-wide power saving. For underlying state-machine transitions and peripheral suspend details, see [Power State Machine & Recovery](../architecture/power-architecture.md).

## 1. Four Power States Applications Should Understand

| Power State | Behavior & Impact on Applications |
| --- | --- |
| **Foreground Standby (`EPD_FOREGROUND_STANDBY`)** | Entered while unlocked when **the touch controller is explicitly powered off (`bsp_touch_disabled()`)**, Wi-Fi and BT PAN are off, frontlight is at `0%`, the display is idle, no popups / control center / navigation transitions / install or storage handoffs are active, no Sleep Locks are held, idle time is `≥ 400 ms`, and the next wakeup window is `≥ 30 ms`. Switches into `PM_SLEEP_MODE_DEEP` in bounded ticks of up to `500 ms` and places the panel PMIC into cold sleep; because the touch interrupt pin is not an AON wakeup source, wakeup occurs only via the physical button (`KEY1`) or a `≤ 500 ms` timer tick. |
| **Screen Lock (Screen Sleep)** | Entered on a short press of `KEY1` or inactivity timeout; retains the active application page, loaded module, and peripheral connections, blocks ordinary navigation, automatically throttles non-interactive background display refreshes to `60 s` (`EPD_REFRESH_LOCK_INTERVAL_MS`), and subsequently suspends the frontlight. |
| **Wallpaper System Sleep (`POWER_ASLEEP`)** | Entered when the device remains idle after Screen Lock with zero active Sleep Locks: refreshes the sleep wallpaper, pauses ordinary LVGL timers, and suspends peripherals into `PM_SLEEP_MODE_DEEP` (all build variants use `DEEP`; `LIGHT` / `IDLE` distinguish runtime idle policies only). **Loaded modules and RAM state remain intact**, and surviving workers resume via `EPD_SERVICE_WAKE` upon wakeup. |
| **Shutdown** | Coordinates `flush()` persistence barriers across all applications, renders the shutdown wallpaper, and cuts power; on next boot, applications reconstruct state from persistent storage or Cold-State Checkpoints (`epd_checkpoint_*`). |

## 2. Sleep Locks for Continuous Background Tasks

Header: `#include "services/app_service.h"`:

```c
bool epd_service_sleep_acquire(epd_service_t *service);
void epd_service_sleep_release(epd_service_t *service);
```

- **Return Type Is `bool`**: `true` indicates the Sleep Lock was acquired; `false` indicates the service is stopping or the system has already committed to sleep—never compare the return value against `RT_EOK`.
- **Idempotent Semantics**: Repeated `acquire` calls on the same service are idempotent; if your application runs multiple concurrent subtasks, call `epd_service_sleep_release()` only after the final subtask and its cleanup have completed.
- **Protection Scope**: A Sleep Lock prevents entering Wallpaper System Sleep (`POWER_ASLEEP`) (it does not block Screen Lock). System AI, speech, Device Web Portal, and installer subsystems hold their own independent Sleep Locks while active, but if your application still needs to persist data or post-process results after receiving a response, you must hold your own service Sleep Lock until all post-processing finishes.

## 3. Implementing a Non-Blocking `flush()` Persistence Barrier

When the system prepares for shutdown or a storage handoff, the platform invokes `epd_app_background.flush()` on the **UI thread**:

- **Never block waiting for a worker thread inside `flush()`**; instead, record cancellation/save intent and wake the worker, returning `false` if dirty data has not yet finished persisting to disk, and returning `true` on a subsequent poll once all dirty state is safely on disk.
- **Register dirty revisions with the service framework and drain on `STOP`**: Before mutating business state, acquire `epd_service_reclaim_hold()` and call `epd_service_mark_dirty()` so the framework tracks the unsaved revision; once `STOP` arrives (`stopping = true`), `epd_service_sleep_acquire()` returns `false`, so the worker must enter its cleanup scope via `epd_service_owner_acquire(service, true)` and hold `epd_service_cleanup_hold()` to complete the final write before exiting.
- During Wallpaper System Sleep (`POWER_ASLEEP`), the platform still dispatches bounded maintenance steps explicitly requested via `epd_service_ui_request()` on the UI thread (keeping the sleep wallpaper intact without committing ordinary page draws); callbacks must remain short and bounded.

### Complete Compilable Example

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

/* State mutation entry point: hold reclaim_hold against cancellation races, register dirty state, and wake worker */
bool pmapp_record_step(uint32_t delta)
{
    rt_enter_critical();
    epd_service_t *svc = g_service;
    rt_exit_critical();
    if (!svc || !epd_service_reclaim_hold(svc)) {
        return false; /* Service is not running or has entered stop-drain phase; reject new writes */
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
    /* storage_mkdirs creates the final path segment as a directory too, so call it on the "" root path first */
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
    /* Acquire an ordinary Sleep Lock while the service is active */
    if (epd_service_sleep_acquire(service)) {
        (void)write_snapshot_payload();
        epd_service_sleep_release(service);
        return;
    }
    if (!epd_service_cancelled(service)) {
        LOG_I("system sleeping, defer save until wakeup");
        return;
    }
    /* Stop-drain phase: enter the service cleanup scope and acquire cleanup_hold for the final write */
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
    /* Stop-drain retries aligned with cleanup_hold's 500 ms backoff window to persist registered dirty state */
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
        return false; /* Not yet persisted to disk; return non-blocking and wait for the next poll */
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

## Related Documentation

- [Power State Machine & Recovery](../architecture/power-architecture.md)
- [Application Lifecycle & Background Services](../development/application-lifecycle.md)
- [Application Storage & Persistence](../development/application-storage.md)
- [Touch UI, Input & System Integration](../development/touch-ui.md#7-dynamic-lockscreen-platformepd_lockh)
