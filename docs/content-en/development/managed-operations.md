---
title: "Managed Async Operations & Cold State"
description: "Use epd_operation managed tasks, dynamic resource admission upgrades, cold-state persistence, and Cold-State Checkpoints in Dynamic Apps for safely cancellable and unload-resilient asynchronous work."
---

# Managed Async Operations & Cold State

When an application needs to execute **cancellable, step-yielding, dynamically resizable** Managed Asynchronous Operations under Accounted Memory quotas, or restore lightweight business state after low-memory reclamation or module unload, integrate `epd_operation.h`, `epd_cold_state.h`, `epd_cold_budget.h`, and `epd_cold_runtime.h` (all automatically included by `platform/epd_app.h`).

::: tip Quick Selection Guide
- **Saving ordinary configuration files only**: Use `storage_record_save()` / `storage_file_replace()` from [Application Storage & Persistence](application-storage.md).
- **Restoring small critical state across exit or memory reclamation (≤ 4,084 bytes, such as counters, cursors, or reading anchors)**: Use the **`epd_checkpoint_*`** Cold-State Checkpoint (`epd_checkpoint_*`) APIs covered on this page.
- **Implementing heavy asynchronous tasks with Resource Admission, dynamic quota expansion, and strict cancellation settlement**: Combine **`epd_operation_*` + `epd_resource_*` + `epd_app_task_*`**, using the complete runnable template at [docs/examples/managed_app](../../examples/managed_app/README.md).
:::

## 1. Public Interfaces Available to Dynamic Apps

All public interfaces below are exported to dynamic modules via `RTM_EXPORT` (note: `epd_cold_state_*` in `epd_cold_state.h` is guarded by `#if !defined(BUILD_DLMODULE) && !defined(RTT_IN_MODULE)`—just like `*_init` / `*_pump` / `*_dispatch` / `epd_cold_runtime_*`, it is restricted to resident platform firmware internals and **is not exported to dynamic modules**; Dynamic Apps (`.sap`, ABI v2) must always use `epd_checkpoint_*` to persist cold state):

| Interface Family | Responsibility |
| --- | --- |
| `epd_operation_scope_open/get/close/release` | Open, query, close (rejecting new submissions), and release an operation scope. |
| `epd_operation_runtime_executors` | Retrieve platform shared worker, GUI receiver thread, and worker cleanup thread identifiers. |
| `epd_operation_submit/cancel/yield/complete` | Submit a Managed Asynchronous Operation, request cancellation, cooperatively yield execution between steps, and signal completion. |
| `epd_operation_get/retry_delivery/release` | Query operation status, retry result delivery once the receiver frees buffer space, and release observation handles. |
| `epd_operation_owner_drained` | Read-only check verifying whether a given owner and all of its descendant operations have fully drained. |
| `epd_cold_budget_begin/temporary/finish/snapshot` | Query and coordinate temporary budget quotas for cold-state persistence. |
| `epd_checkpoint_register/register_edits/changed/get/restore/retry/unregister` | High-level Cold-State Checkpoint (`epd_checkpoint_*`) protocol for Dynamic App models: capture, asynchronous restore, concurrent edit coalescing, and explicit retry (backed internally by resident `epd_cold_state`). |
| `epd_app_background_subscribe/unsubscribe` | Subscribe to background retention and persistence snapshots from a page or managed worker. |

## 2. Basic Managed Asynchronous Operation Pattern

For a minimal `epd_operation_*` state-machine reference, inspect lines 10–82 of [operation_example.c](../../examples/managed_operation/operation_example.c) (note: lines 91–108 of that file demonstrate firmware-resident `epd_cold_state_*` calls that dynamic `.sap` modules cannot compile or link directly). For a full Dynamic App template covering dynamic Resource Admission upgrades, Cold-State Checkpoints, and cancellation settlement, run `python tools/epd_dev.py init memdemo --template managed --dir <app-dir>` (source: [docs/examples/managed_app](../../examples/managed_app/README.md) and `modules/hello/hello_state.c`).

```c
/* Store handles inside an application-scoped state object outliving the entire task */
epd_app_task_group_t group;
epd_memory_owner_t task;
operation_example_t *job = &app->job;

if (epd_app_task_group_create(&group) != EPD_MEMORY_OK) {
    return false;
}
if (epd_app_task_begin(group, &task) != EPD_MEMORY_OK) {
    epd_app_task_group_release(group);
    return false;
}
if (!operation_example_start(job, task, instance_gen, input, input_size, timeout_ticks)) {
    epd_app_task_end(task);
    epd_app_task_group_release(group);
    return false;
}
```

### Golden Rules for Ownership & Cancellation Settlement

1. **Cancellation Is Not Immediate Deallocation**: Calling `epd_operation_cancel()` only records cancellation intent—**never immediately free input buffers, workspaces, or module state objects**. You must wait until the executor finishes all memory accesses, calls `epd_operation_complete()`, and completes cleanup before freeing buffers, closing activities, and calling `epd_app_task_end(task)` and `epd_app_task_group_release(group)`.
2. **Delivery & Retry**: Result ownership transfers only when `receive()` returns `true`; when it returns `false`, the result remains parked in its fixed slot until the receiver frees capacity and calls `epd_operation_retry_delivery()`.
3. **Dedicated Cleanup Scope**: Keep the cleanup scope separate from the business operation scope, and never allocate large new business buffers inside a cleanup callback.
4. **Non-Destructive Quota Expansion**: When expanding a working buffer (for example, `managed_app` growing from `1 KiB` to `4 KiB`), first request the combined old-plus-new coexistence peak via `epd_resource_context_update()`, wait until the `ADMITTED` revision matches, and only then allocate the new buffer, copy existing contents, and free the old buffer.

## 3. High-Level Cold-State Checkpoints (`epd_checkpoint_*`)

To restore a compact business model across instance unloads (maximum effective payload **4,084 bytes**), call `epd_checkpoint_register()` to register three callbacks—`capture` (serialize on the UI thread), `restore` (validate and restore), and `detach` (safely unbind and release model references)—as demonstrated in production by `modules/hello/hello_state.c`:

```c
epd_checkpoint_spec_t spec = {
    .key = "position",
    .format_version = 1u,
    .source_version = doc_version,
    .maximum_bytes = 8u,
    .optional = false,
    .user = model,
    .capture = capture_position,
    .restore = restore_position,
    .detach = detach_model,
};
if (!epd_checkpoint_register(&spec, &model->checkpoint)) {
    return false;
}
epd_app_background_policy_t policy = {
    .mode = EPD_APP_BG_STATE,
    .group = EPD_APP_TASK_GROUP_NONE,
    .after_tasks = EPD_APP_BG_RELEASE,
};
if (epd_app_background_set(&policy, NULL) != EPD_MEMORY_OK) {
    epd_checkpoint_unregister(model->checkpoint);
    return false;
}
/* Mark a dirty revision before mutating the model so late restores never overwrite newer edits */
if (epd_checkpoint_changed(model->checkpoint)) {
    model->position = new_position;
}
```

- **Model Lifetime**: `model` must have application-level lifetime (do not embed it inside a page struct destroyed on `ONSTOP`) and remain valid until the `detach` callback returns on the GUI thread.
- **Data Safety**: Required state (`optional = false`) retains its serialized bytes and instance on save failure, blocking unload until saved successfully via `epd_checkpoint_retry()`; optional state (`optional = true`) permits abandoning the save as `RELEASED` when storage is full or I/O fails while reporting the error in the status snapshot.
- **Not a Replacement for Business Databases**: High-volume application data—such as full notes, vocabulary banks, or music queues—should remain in the application's own storage format and flush to disk during the `RELEASE` exit cleanup phase using `epd_service_cleanup_hold()` / `epd_service_cleanup_release()` together with `epd_service_owner_acquire(service, true)` (platform failure retries are bounded to `500 ms`–`5 s`; see convenience wrappers in `modules/common/app_work.h`, `modules/common/app_cleanup.h`, and `src/services/app_service.h`).

## 4. Platform Slot Capacity Limits

| Mechanism | Fixed Platform Ceiling |
| --- | --- |
| `epd_operation` | 32 operation slots, 64 scope slots |
| `epd_cold_state` | 8 job slots, up to 4,096 bytes per entry, up to 16 persistent slot files |
| `epd_checkpoint` | 16 provider slots, up to 4,084 bytes of effective payload per entry |

The platform runs a single shared operation worker; new submissions are rejected when slots are full, whereas cancellation and settlement of already-accepted tasks always retain their reserved slots without blocking.

## Related Documentation

- [Standard Managed App Example (`memdemo`)](../../examples/managed_app/README.md)
- [Application Memory & Resource Admission](application-memory.md)
- [Application Lifecycle & Background Services](application-lifecycle.md)
