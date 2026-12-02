---
title: "App Lifecycle & Background Services"
description: "Master Dynamic App foreground page callbacks (ONSTART/ONRESUME/ONPAUSE/ONSTOP), multi-page navigation, managed background worker threads, UI step services, shutdown protocols, and background retention policies."
---

# App Lifecycle & Background Services

SiFli-EPD-Platform divides the runtime entity of a Dynamic App into two parts: **foreground pages** and a **Managed Background Service**, both sharing the reference count of the same dynamic module (`<id>.so`). As long as any page has not exited, a background worker thread has not returned, or managed callbacks remain in flight, the platform will never call `dlclose()` to unload the module code.

::: tip Threading Iron Rules
- **All LVGL object creation, modification, destruction, font queries, and `epd_get_str()` calls MUST run exclusively on the UI thread.**
- **All blocking network requests, long-running parsing, and heavy file I/O MUST run on a managed background worker thread**, driving UI thread updates via a mutex-protected snapshot plus `epd_service_ui_request()`.
:::

## 1. Foreground Page Lifecycle

An app is launched via `app_main(intent_t intent)`, which registers the message callback for its initial page and declares the size of its private page state (allocated and managed by `app_fwk`):

```text
app_main(intent)
   └─▶ GUI_APP_MSG_ONSTART   Create widgets, allocate page state buffers, listen for scale/locale & keys
         └─▶ GUI_APP_MSG_ONRESUME  Page visible: bind image assets, relayout & refresh display as needed
               │   ▲
               ▼   │  (Navigate to subpage / Screen Lock / leave foreground ↔ return to page)
         GUI_APP_MSG_ONPAUSE       Page hidden: release page image references, pause transient polling
               │
               ▼  (User navigates back to exit / framework closes page)
         GUI_APP_MSG_ONSTOP        Delete timers, free page buffers, unsubscribe from background state
```

### Page Callback Guidelines & Common Pitfalls

| Callback | Recommended Responsibilities | Caveats |
| --- | --- | --- |
| `GUI_APP_MSG_ONSTART` | Initialize the page state struct (`gui_app_this_page_memory()`), call `epd_app_header()` / `epd_app_set_immersive()`, create widgets, and register `epd_app_ui_listen()`. | If critical initialization fails, call `epd_app_page_start_failed(err)` before returning so the navigation layer reclaims the page cleanly without disrupting any resident Managed Background Service. |
| `GUI_APP_MSG_ONRESUME` | Call `epd_app_image_set()` to bind images; compare `page->scale_rev` against `epd_ui_scale_revision()` and `epd_locale_revision()` to decide whether to relayout and retranslate. | **Never** store `scale_rev` in a function-local `static` variable—keep it inside the per-page instance struct, or reopening the page will miss a pending relayout. |
| `GUI_APP_MSG_ONPAUSE` | Call `epd_app_image_release()` to release image cache references and pause non-essential UI timers. | The page object itself remains alive; do not destroy widgets here. |
| `GUI_APP_MSG_ONSTOP` | Delete `lv_timer_t` instances created by this page, free buffers allocated via `epd_app_alloc()`, call `epd_app_background_unsubscribe()`, and clear any global pointers referencing this page. | Once a page closes, the platform suppresses ordinary LVGL callbacks; LVGL widgets are destroyed automatically with the screen, so never dereference widget pointers after `ONSTOP`. |

### LVGL v9 Timer Conventions

The platform runs **LVGL v9**, where `lv_timer_t` is an opaque struct. Always retrieve context data via `lv_timer_get_user_data(timer)` (accessing LVGL v8's `timer->user_data` directly is invalid):

```c
#include <stdbool.h>
#include "platform/epd_app.h"

typedef struct {
    bool active;
    lv_obj_t *status_label;
} my_page_t;

static void on_poll_timer(lv_timer_t *timer)
{
    my_page_t *page = lv_timer_get_user_data(timer);
    if (!page || !page->active) {
        return;
    }
    epd_app_text(page->status_label, "Updated");
}
```

### Multi-Page Navigation

- Open a subpage: `gui_app_create_page_for_app_ext("myapp", "detail", detail_msg_handler, NULL, sizeof(detail_page_t));` (the page state struct must be completely defined before taking `sizeof(...)`).
- Navigate back to the previous level: `gui_app_goback();`, and bind system back gestures/keys to the standard back button via `epd_app_input_back(screen, back_btn)`.

---

## 2. Managed Background Service (`epd_app_background`)

Apps that need to continue downloading, periodic refreshing, streaming AI calls, media playback, or publishing summaries to the Content Board (`board`) after their foreground page closes must integrate with the platform's Managed Background Service manager. **Spawning unmanaged raw threads via `rt_thread_create()` is strictly prohibited.**

### 1. Manifest & Symbol Export

1. Declare `"background": true` in `app.json`;
2. Export `epd_app_background` in the `global:` section of `exports.map`;
3. Define `const epd_background_t epd_app_background = { ... };` directly at file scope in your C source file.

::: warning Mandatory Parameter Bounds (Out-of-Range Configs Are Rejected)
When `.run` is configured for a worker thread, the service manager ([app_service.c](../../../src/services/app_service.c#L1077-L1078)) strictly validates:
- `.stack_size`: must be within **`[2048, 32768]`** bytes (`2048`–`32768` bytes; stack is allocated automatically from PSRAM);
- `.priority`: must be within **`[20, RT_THREAD_PRIORITY_MAX - 1]`** (`20`–`RT_THREAD_PRIORITY_MAX - 1`; `24` is recommended; passing `10` causes `app_service_start()` to reject startup, log `stage=worker_config rc=-10` i.e. `-RT_EINVAL`, and return `NULL`).
:::

### 2. Full Worker Thread + UI Step + Stop Callback Pattern

```c
#define LOG_TAG "bgdemo"
#include <rtdbg.h>
#include "services/app_service.h"
#include "services/net/network.h"

static void on_stop_signal(void *ctx)
{
    /* Immediately signal any blocking AI / HTTP / compute operation to cancel on stop request */
    (void)ctx;
}

static void my_service_run(epd_service_t *service)
{
    epd_service_on_stop(service, on_stop_signal, NULL);
    LOG_I("background worker started");

    while (!epd_service_cancelled(service)) {
        /* Timeout is in RT-Thread ticks; use RT_TICK_PER_SECOND or rt_tick_from_millisecond() */
        uint32_t events = epd_service_wait(service, RT_TICK_PER_SECOND * 5);

        if (events & EPD_SERVICE_STOP) {
            break;
        }
        if (events & (EPD_SERVICE_WAKE | EPD_SERVICE_NETWORK)) {
            if (!network_ready()) {
                continue;
            }
            /* epd_service_sleep_acquire returns bool (true when the Sleep Lock is acquired) */
            if (!epd_service_sleep_acquire(service)) {
                continue;
            }
            /* Execute protected background work */
            epd_service_sleep_release(service);

            /* Request a coalesced ui_process pass on the UI thread within 100 ms */
            epd_service_ui_request(service, 100u);
        }
    }

    epd_service_on_stop(service, NULL, NULL);
    LOG_I("background worker exited");
}

static bool my_ui_process(epd_service_t *service, bool stopping)
{
    (void)service;
    if (stopping) {
        /* Both the worker and command entry points have returned; free any UI-owned service resources */
        return true;
    }
    /* Bounded UI update (never block waiting on network I/O or semaphores) */
    return false;
}

const epd_background_t epd_app_background = {
    .run = my_service_run,
    .stack_size = 8192u,
    .priority = 24u,
    .network = true,
    .ui_process = my_ui_process,
};
```

### 3. UI-Only Step Service (No Dedicated Worker Thread)

If a service only needs to execute incremental steps on the UI thread (for example, safely updating summary text or reading localized string tables), set `.ui_process` alone (leaving `.run`, `.network`, `.stack_size`, and `.priority` unset):

```c
const epd_background_t epd_app_background = {
    .ui_process = my_ui_process,
};
```

At least one of `run` or `ui_process` must be set, or both may be set together (sharing the same service slot and module reference). For a complete real-world example combining AI, TTS, and Content Board (`board`) summaries, see [docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c).

### 4. On-Demand Startup vs. Resident Startup

- Apps declaring `"background": true` and installed on the Internal Flash Volume start their Managed Background Service automatically during boot directory scanning or right after installation; apps installed on the TF Card Volume (`/sdcard`) start after the user confirms loading for the active card insertion session.
- Apps declaring `"background": false` (such as `books`) do not stay resident at boot; they can start a service on demand when a page opens via `app_service_start("<id>", &epd_app_background, dlmodule_find("<id>"))` (calling `dlmodule_find()` requires an explicit `#include <dlmodule.h>`) and stop it after the page exits via `app_service_stop("<id>")`.

---

## 3. Shutdown Protocol & Background Retention Policies

### Platform Graceful Shutdown Sequence

Whether triggered by user uninstallation, in-place upgrade (after Stage B Streaming Preflight symbol verification passes), system shutdown, or TF card USB reader Storage Handoff, the platform stops apps in the following strict order and **never forcibly kills threads with `rt_thread_delete()`**:

1. Block new page-open and service-start requests;
2. Instruct the UI thread to exit all active pages of the app in order (triggering `ONPAUSE` → `ONSTOP`);
3. Invoke the `epd_service_on_stop()` callback, set the stop flag, and post `EPD_SERVICE_STOP` to the worker thread;
4. Wait for the `run()` thread to cancel in-flight requests, release its Sleep Lock and file handles, unsubscribe from network events (`network_unsubscribe()`), and return naturally, while also waiting for in-flight `command` calls and `reclaim_holds` / `cleanup_holds` to reach zero;
5. If the service is marked dirty, invoke `flush()` first, then call `ui_process()` with `stopping = true`; once it returns `true`, release the module reference so `app_modules_process()` sequentially finishes `app_background_prepare_close()` (capturing a Cold-State Checkpoint via `epd_checkpoint` in `EPD_APP_BG_STATE` mode), drains Cold-State Checkpoint / `epd_operation` / `epd_resource` owners, runs `cleanup_func`, and finally calls `dlclose()`.

### Background Retention Policies (`epd_app_background_set`)

After the foreground page exits, the platform defaults to `EPD_APP_BG_RELEASE` (stopping and releasing the instance). Apps can declare an explicit retention intent to the platform via `services/app_background.h`:

```c
#include "services/app_background.h"

epd_app_background_policy_t policy = {
    .mode = EPD_APP_BG_STATE,          /* EPD_APP_BG_RELEASE / STATE / TASKS */
    .group = EPD_APP_TASK_GROUP_NONE,  /* Pass a task group only when using EPD_APP_BG_TASKS */
    .after_tasks = EPD_APP_BG_RELEASE, /* Policy transitioned to once all tasks complete */
};
uint32_t revision = 0;
epd_memory_result_t res = epd_app_background_set(&policy, &revision);
```

- `EPD_APP_BG_STATE`: Retains the live instance while memory is plentiful, and safely unloads it after saving a Cold-State Checkpoint or app-specific persistent data prior to low-memory reclamation.
- `EPD_APP_BG_TASKS`: Protects accepted asynchronous work inside the specified task group (`epd_app_task_group_create()` + `epd_app_task_begin()`) until completion, then transitions automatically to `after_tasks`.
- When a page needs to display live background retention and persistence status, use `epd_app_background_subscribe()`; see [App Memory & Resource Admission](application-memory.md#3-background-state-subscription).

### Installation Transactions & TF Card Release Notes

For Dynamic App Stage B Streaming Preflight, atomic directory switching (`.app-install` / `.app-old` / `app-transaction.bin`), and the 35-second TF card unload protection protocol, see [App Runtime & Installation Transactions](../architecture/application-runtime.md) and [SAP Package Format & Preflight](../reference/sap-format.md). For network event details, see [Network Services & Status Subscription](../services/wifi.md).

## Related Documentation

- [App Memory & Resource Admission](application-memory.md)
- [Managed Asynchronous Operations & Cold State](managed-operations.md)
- [Power Management & Sleep Locks](../services/power-management.md)
- [App Runtime & Installation Transactions](../architecture/application-runtime.md)
