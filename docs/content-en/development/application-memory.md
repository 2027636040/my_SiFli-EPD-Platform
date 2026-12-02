---
title: "App Memory & Resource Admission"
description: "Understand HCPU SRAM/PSRAM memory budgets, the Accounted Memory allocator, background retention policies, background state subscriptions, and activity capacity Resource Admission for heavy workloads."
---

# App Memory & Resource Admission

The SF32LB57 `HCPU` provides **445.75 KiB of on-chip SRAM** and **13.5 MiB of PSRAM**. SRAM is reserved for the RTOS kernel, interrupt stacks, and hardware-constrained structures; all Dynamic App domain data, decode buffers, network responses, and worker thread stacks must reside in **PSRAM**.

## 1. Default Memory Scope & Accounted Memory Allocator

Once `platform/epd_app.h` is included, the platform automatically establishes an Accounted Memory account for each running app instance, running page callbacks, Managed Background Services, and LVGL timer/event callbacks inside the corresponding Memory Scope.

```c
#include <stdbool.h>
#include "platform/epd_memory.h"

static bool process_buffer(size_t capacity)
{
    unsigned char *buf = epd_app_alloc(capacity, EPD_APP_PSRAM);
    if (!buf) {
        return false;
    }
    /* Process application data using buf */
    epd_app_free(buf);
    return true;
}
```

- `epd_app_alloc(size, EPD_APP_PSRAM)` returns `NULL` immediately on failure and **never silently falls back to scarce SRAM**.
- Resize allocations with `epd_app_realloc(ptr, new_size, EPD_APP_PSRAM)` using the exact same memory region as the original allocation, capturing the return value in a temporary pointer first so the original pointer is not lost on failure.
- Point-in-time telemetry queries: `epd_app_psram_available()` (available PSRAM), `epd_app_psram_capacity()` (total PSRAM capacity, declared in `platform/epd_memory.h`), and `epd_app_ui_available()` (available bytes in the UI thread's private LVGL heap, declared in `platform/epd_app.h`). **Telemetry values do not constitute a reservation and cannot guarantee that a contiguous block of equal size will allocate successfully**—always check every allocation for `NULL` and provide a graceful fallback path.

| Resource Source | Proper Release Method |
| --- | --- |
| `epd_app_alloc` / `epd_app_realloc` | `epd_app_free()` (`NULL`-safe) |
| `lv_malloc` | `lv_free()` |
| LVGL widgets | Delete on the UI thread (child objects are deleted cascadingly with their parent) |
| `epd_app_font_create` / `epd_app_reading_font_create` | Remove all widget and draw references first, then call `epd_app_font_destroy()` |
| HTTP / AI / Speech results | `epd_http_response_clear()` / `epd_ai_result_clear()` / `epd_speech_event_release()` |
| Cross-core shared compute buffers | `epd_compute_buffer_alloc()` paired with `epd_compute_buffer_free()` |

For custom worker threads, always prefer a Managed Background Service (`epd_app_background`); when a standalone thread is genuinely required, call `epd_thread_create_psram()` to place its stack in PSRAM and never consume scarce SRAM thread stacks arbitrarily.

## 2. Background Retention Policies (`EPD_APP_BG_*`)

After leaving the foreground, an app declares its retention requirements via `epd_app_background_set()`:

| Policy | Behavior |
| --- | --- |
| `EPD_APP_BG_RELEASE` (default) | Stops background work, drains in-flight tasks, and releases the running instance after leaving the foreground. |
| `EPD_APP_BG_STATE` | Retains the live instance while memory is plentiful (`RETAINED`); under low-memory pressure reclamation, persists a Cold-State Checkpoint or app data first before safely unloading (`COLD` / `RELEASED`). |
| `EPD_APP_BG_TASKS` | Protects accepted work inside the specified task group so it continues running, then transitions automatically to `after_tasks` (`RELEASE` or `STATE`) upon completion. |

```c
#include "services/app_background.h"

epd_app_background_policy_t policy = {
    .mode = EPD_APP_BG_STATE,
    .group = EPD_APP_TASK_GROUP_NONE,
    .after_tasks = EPD_APP_BG_RELEASE,
};
uint32_t rev = 0;
epd_memory_result_t res = epd_app_background_set(&policy, &rev);
```

- Task group workflow: `epd_app_task_group_create()` → `epd_app_task_begin()` → set `EPD_APP_BG_TASKS` → call `epd_app_task_end()` when the task finishes → `epd_app_task_group_release()`. Idle threads must never be counted as active tasks; retention policies do not automatically hold a Sleep Lock (for power locks, see [Power Management & Sleep Locks](../services/power-management.md)).

## 3. Background State Subscription

When a page needs to display live retention and save status, call `epd_app_background_subscribe()` in `GUI_APP_MSG_ONSTART` and call `epd_app_background_unsubscribe()` in `ONSTOP` before destroying widgets:

```c
#include "services/app_background.h"

typedef struct {
    epd_app_background_subscription_t sub;
    epd_app_background_event_t latest;
    bool has_state;
} bg_view_t;

static void on_bg_event(const epd_app_background_event_t *event, void *ctx)
{
    bg_view_t *view = ctx;
    view->latest = *event; /* The event pointer is valid only during this callback; copy by value */
    view->has_state = true;
}
```

The event snapshot contains `instance_generation`, `state.actual` (`EPD_APP_BG_FOREGROUND` / `EPD_APP_BG_RUNNING` / `EPD_APP_BG_RETAINED` / `EPD_APP_BG_STOPPING` / `EPD_APP_BG_COLD` / `EPD_APP_BG_RELEASED`), `state.revision`, `state.applied_revision`, `state.dirty_revision`, `state.saved_revision`, `reason`, and `result`. Initial and subsequent state-change events may be coalesced automatically into the latest snapshot.

## 4. Resource Tiers & Capacity Resource Admission for Heavy Workloads

Shared image, reader, font, and audio components already have Resource Admission built in. Only when an app implements **its own large decoders or heavy compute workloads** does it need to declare per-job physical peak demand through `platform/epd_activity_work.h` (the platform reserves a unified **1 MiB** admission margin for `NEARBY` / `OPTIONAL` work to prevent speculative prefetching from starving foreground interaction):

| Priority | Intended Use Case |
| --- | --- |
| `EPD_RESOURCE_INTERACTIVE` | Directly required for active foreground page interaction |
| `EPD_RESOURCE_CONTINUOUS` | Already accepted continuous background tasks |
| `EPD_RESOURCE_NEARBY` | Nearby prefetching serving the active interactive activity (must link a parent activity) |
| `EPD_RESOURCE_OPTIONAL` | Speculative caches that can be discarded and rebuilt at any time |

```c
/* Illustrative heavy-compute Resource Admission snippet (signal_worker_event wakes the worker thread) */
#include "platform/epd_activity_work.h"

/* 1. Enqueue non-blockingly in a foreground page callback, declaring incremental peak demand
 *    (including allocator overhead; file-read SRAM peak can be estimated with epd_resource_file_io_peak()) */
epd_activity_work_t *work = epd_activity_work_queue(
    EPD_RESOURCE_INTERACTIVE, 0, psram_peak, sram_peak,
    signal_worker_event, NULL);

/* 2. Poll admission on the worker thread: 0 = waiting for wakeup, -1 = rejected/cancelled, 1 = admitted */
int ready = epd_activity_work_ready(work);
if (ready == 1) {
    epd_activity_guard_t guard;
    if (epd_activity_work_enter(work, &guard)) {
        /* Perform epd_app_alloc calls and this phase of heavy computation */
        epd_activity_work_leave(&guard);
    }
    epd_activity_work_close(work);
} else if (ready < 0) {
    /* Always close the handle even when admission is rejected or cancelled to avoid leaks */
    epd_activity_work_close(work);
}
```

- The wakeup callback `signal_worker_event` runs in a resident worker context and **must never access LVGL or page pointers**—only trigger a static event or semaphore.
- **Distinguish between the two activity work handle classes**:
  - **Non-blocking queued handles (`epd_activity_work_queue()`)**: After leaving `guard`, use `epd_activity_work_prepare()`, `epd_activity_work_reserve()`, `epd_activity_work_trim()`, and `epd_activity_work_settle()` (releasing unused headroom once initial display finishes and passing `epd_activity_work_activity(work)` as the parent activity for `NEARBY` prefetches); **never** call `replenish` / `pause` / `resume` on queued handles (they return `false` immediately).
  - **Synchronous worker resumable handles (`epd_activity_work_open(psram, sram)`)**: Designed for blocking standalone decode workers (such as `modules/music/music_flac_worker.c`), supporting `epd_activity_work_replenish()` / `replenish_to()` / `trim()` / `pause()` / `resume()` after leaving `guard`.
- For complete end-to-end wiring examples, see `modules/gallery/gallery_service.c` (queued activity Resource Admission), `modules/gallery/gallery_decode.c` (in-context `epd_resource_context_reserve()`), and [docs/examples/managed_app](../../examples/managed_app/README.md).

## Related Documentation

- [Managed Asynchronous Operations & Cold State](managed-operations.md)
- [Memory Governance & Storage Architecture](../architecture/memory-storage.md)
