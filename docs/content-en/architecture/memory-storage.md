---
title: "Memory Governance & Storage System"
---

# Memory Governance & Storage System

Simultaneously sustaining an E-Ink GUI, multiple Dynamic Apps, large-book reading caches, and networking/audio workloads within strict hardware limits—`445.75 KiB` HCPU SRAM, `13.5 MiB` HCPU PSRAM, and a `4.375 MiB` Internal Flash Volume (LittleFS)—requires explicit ownership and lifecycle governance over every byte of memory and every storage medium.

## Memory Topology & Isolation Principles

RAM and PSRAM partitions on the host SoC are statically locked in `project/sf32lb57-epd-gyd7n6_hcpu/ptab.json`:

| Memory Region | Address Range & Capacity | Allocation Ownership | Core Constraint |
| --- | --- | --- | --- |
| **HCPU SRAM** (`HCPU_RAM_DATA`) | `0x20000000`, 445.75 KiB (`0x6F700`) | RT-Thread kernel, thread stacks, mutexes, DMA-sensitive structures | Scarce resource; storing large text, images, caches, or network responses here is strictly prohibited |
| **ACPU SRAM** (`ACPU_RAM_DATA`) | `0x2006F700`, 64 KiB (`0x10000`) | ACPU kernel and high-frequency compute dispatch state | Dedicated exclusively to ACPU |
| **HCPU PSRAM** (`PSRAM_DATA`) | `0x60000000`, 13.5 MiB (`0xD80000`) | LVGL object pool, Dynamic App module code/data, reading caches, cross-core shared buffers, network/audio buffers | Primary pool for large Dynamic App allocations; allocation failure **never falls back to SRAM** |
| **ACPU PSRAM** (`ACPU_PSRAM`) | `0x60D80000`, 2.5 MiB (`0x280000`) | ACPU compute component private workspaces (document ≤ 1 MiB, font ≤ 704 KiB) | Physically isolated from HCPU and governed by per-component hard quotas |

::: warning One-Way Allocation Discipline
When PSRAM is exhausted, `epd_app_alloc(..., EPD_APP_PSRAM)` returns `NULL` immediately—it never silently degrades to SRAM. Falling back a multi-hundred-KiB application buffer into the 445.75 KiB HCPU SRAM pool would starve kernel threads, interrupt stacks, or Bluetooth/Wi-Fi control blocks and crash the entire device.
:::

## Accounted Memory Governance (`epd_memory_manager`)

Through `RT_USING_MEMHEAP_OWNER` hooks, the platform unifies `rt_malloc` / `lv_malloc` and `epd_app_alloc()` under ownership accounting, **deliberately omits unaccounted standard libc `malloc`/`free` from firmware exports**, and blocks 32 platform-internal accounting settlement and trusted-context primitives (`PRIVATE_MEMORY_IMPORTS`, such as `epd_memory_credit_*`, `epd_memory_*_trusted`, and `rt_memheap_owner_transfer*`) at both build time and Stage B Streaming Preflight. Dynamic Apps must allocate large business buffers via `epd_app_alloc(..., EPD_APP_PSRAM)`, allowing the unified accounting layer (`src/platform/epd_memory.h`, `epd_memory_manager`) to track ownership and peak high-water marks:

### Memory Scope

| Memory Scope | Typical Owned Objects | Release & Audit Semantics |
| --- | --- | --- |
| `APP` | Dynamic App-wide resident configuration and state | Audited down to zero bytes upon module unload |
| `PAGE` | Per-page view models and transient rendering buffers | Must be reclaimed completely on page `ONSTOP` |
| `TASK` | Background worker threads and async operation buffers | Freed upon completion or cancellation of the managed operation |
| `SERVICE` | Resident background services (e.g., Music, Calendar reminders, Bookshelf cache) | Eligible for orderly reclamation after pressure-coordinator `flush()` |
| `CLEANUP` | Deferred-cleanup shared buffers awaiting remote teardown confirmation | Released immediately once remote `CLOSE` succeeds |
| `SHARED` | Cross-core compute shared buffers (32-byte aligned) | Owned by HCPU; borrowed by the remote core strictly within an active session |
| `CREDIT` | Explicitly reserved activity memory quotas (`epd_memory_credit_t` / `epd_resource_credit_t`) | Declares peak memory demand upfront to Resource Admission before heavy workloads begin |

### Resource Admission & Pressure Reclamation

1. **Tiered Resource Admission & 1 MiB Safety Headroom**: `epd_resource` evaluates free capacity according to operation priority. In `src/platform/epd_memory_sdk.c`, non-critical prefetch tiers such as `NEARBY` and `OPTIONAL` are required to preserve a mandatory **1 MiB platform safety headroom**, preventing background prefetching from exhausting memory needed for foreground interactions or system dialogs.
2. **Three-Tier Deterministic Pressure Reclamation & Per-Generation Tracking**: When a high-priority request or foreground app encounters memory pressure, the pressure coordinator (`src/platform/app_memory_pressure.c`) pauses new background auto-loads and reclaims memory across three deterministic tiers (bounded by an overall round timeout `APP_MEMORY_PRESSURE_TIMEOUT_MS = 5000 ms`):
   - **Tier 1**: Reclaims registered rebuildable resource caches via `epd_resource_reclaim()`;
   - **Tier 2**: Evicts idle retained `EPD_APP_BG_STATE` app instances via `app_modules_reclaim()` (automatically capturing their Cold-State Checkpoints prior to unload);
   - **Tier 3**: Selects catalog background services marked `reclaimable` that have zero active `callers`, `reclaim_holds`, `cleanup_holds`, or in-flight background operations (foreground apps and protected active services such as playing Music are never force-killed), invokes `flush()` to persist state, and then stops the service and unloads its module.
   - **Per-Generation History Ring & Wakeup**: The coordinator maintains an 8-slot bounded history ring (`PRESSURE_HISTORY_COUNT = 8`) and exposes `app_memory_pressure_query_generation(generation, &out)` so concurrent callers whose allocations triggered reclamation can query the exact outcome of their own generation without being overwritten by subsequent reclamation rounds or over-budget rejections; at the end of every round, it notifies `EPD_SERVICE_UI_FONT` to wake font requests parked on low memory.
3. **Fragmentation Boundary Awareness**: Following an allocation failure, `epd_memory_sdk.c` walks the full free-block list to verify contiguous block availability (matching pressure admission semantics). Even when cumulative freed bytes meet the requested total, large contiguous allocations can still fail under heap fragmentation—large workloads should stream in bounded chunks and reserve an activity credit via managed resource APIs before starting.

## Cold-State Checkpoints (`epd_cold_state` & `epd_checkpoint_*`)

To let apps release resident RAM aggressively under memory pressure and still restore user context instantaneously on return, the platform separates the firmware-internal persistent backing store from the Dynamic App checkpoint protocol:

- **Resident Cold State (`epd_cold_state_*`, firmware-internal only)**: Provisions **16 fixed slots** capped at **4,096 bytes** each (`16×4 KiB`), protected by checksummed headers and version tags to prevent unbounded wear or exhaustion of internal Flash. `epd_cold_state_*` symbols are not exported to dynamic `.sap` modules.
- **Dynamic App Cold-State Checkpoint Protocol (`epd_checkpoint_*`, `epd_cold_runtime.h`)**: Dynamic Apps register `capture` / `restore` / `detach` callbacks (maximum payload **4,084 bytes**, i.e., `4096 - 12` header bytes), call `epd_checkpoint_changed()` when mutating business state, and declare `EPD_APP_BG_STATE`. Whenever an instance is evicted or its module closes, the platform automatically invokes `capture()` on the GUI thread via `app_background_prepare_close()` to persist the snapshot, then seamlessly resumes context via `restore()` on next launch.

See [Managed Async Operations & Cold State](../development/managed-operations.md) for details.

## Dual Storage Volumes & Media Isolation

The platform exposes two independent filesystem volumes abstracted and arbitrated uniformly by `src/services/storage.c` and `storage_file.c`:

| Storage Volume | Mount Path | Filesystem & Capacity | Role & Typical Contents |
| --- | --- | --- | --- |
| **Internal Flash Volume** | `/flash` | LittleFS, 4.375 MiB | Power-fail resilient and permanently online; stores system settings, core preloaded apps, and compact high-reliability records such as Calendar/account state |
| **TF Card Volume** | `/sdcard` | FAT32, high-capacity removable expansion | Hot-swappable and exportable over USB; stores e-books, music, images, note attachments, external fonts, and large Dynamic Apps |

### Atomic Writes, Content Signatures & Card Session Guards

- **Safe Atomic Commits**: Critical configuration and index files must never overwrite target paths in place; instead, write to a temporary file and atomically commit via `storage_file` APIs so unexpected power loss cannot leave truncated JSON or corrupted indices behind.
- **Short-Hold Locking Discipline**: Background large-file readers and writers must acquire the storage lock in bounded chunks (e.g., 4 KiB) and never hold storage locks across pure in-memory compute or network waits, which would otherwise stall foreground UI responsiveness or card-removal handling.
- **Content Signatures vs. Card Sessions**: `storage_file_signature()` (32-bit FNV-1a hash) and `storage_path_revision()` detect file content mutations and drive cache invalidation (compensating for the absence of `mtime` on LittleFS), whereas `storage_card_session()`, `storage_session_valid()`, and `storage_file_replace_session()` / `storage_file_import_session()` guard against writing to the wrong medium after TF card removal, card swaps, or USB card-reader transitions.

### Selective TF Card Release & USB Card Reader Mode

When USB Card Reader mode is enabled, the USB host claims exclusive sector-level access to the TF card. By default, the platform performs a **full service stop and module unload** across Dynamic Apps, keeping eligible internal-Flash apps alive only through an explicit opt-in **selective TF release protocol (`bool epd_app_release_tf(epd_service_t *service, uint32_t release_id)`)**:

1. By default, **every Dynamic App (whether installed on `/sdcard` or `/flash`)** exits its UI pages, stops background services, and unloads its module to guarantee zero lingering TF card file descriptors;
2. Only when a Dynamic App simultaneously satisfies all three conditions—(a) installed on the Internal Flash Volume (`STORAGE_FLASH`), (b) running a single active root service with no auxiliary services, and (c) exporting `bool epd_app_release_tf(epd_service_t *service, uint32_t release_id)` and returning `true` for `release_id` after closing every TF handle (for example, a Music service playing audio stored on internal Flash)—may it **remain running uninterrupted** alongside resident core firmware services;
3. Once the host safely ejects the volume and USB Card Reader mode is closed, the system remounts `/sdcard` automatically and increments the card session generation so apps can resume TF card access cleanly.

## Related Documentation

- [App Memory & Resource Admission](../development/application-memory.md)
- [App Storage & Persistence](../development/application-storage.md)
- [Storage & File API](../reference/api-storage.md)
