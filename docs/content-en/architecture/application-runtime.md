---
title: "App Runtime & Install Transactions"
---

# App Runtime & Install Transactions

The Dynamic App subsystem in SiFli EPD Platform builds upon RT-Thread's `dlmodule` loader, extending it for production embedded reliability and cross-release evolution with an **ABI v2 compatibility contract**, a **zero-bloat exported symbol table**, **Stage B Streaming Preflight**, **Atomic Publish Transactions with cross-volume data recovery**, and **reference-counted lifecycle governance**.

## Dynamic Modules & ABI v2 Compatibility Contract

Each Dynamic App compiles into a relocatable ARM32 ELF shared module (`.so`) packaged alongside `app.json`, icons, localized strings, and assets inside a `.sap` archive.

### Exported Symbol Boundaries & Zero Code Bloat

The firmware exposes two classes of runtime symbols for dynamic linking:

1. **Platform API Exports**: Public platform APIs distributed across `src/` and `components/` (registered via `RTM_EXPORT` into the main firmware `main.elf` `RTMSymTab`; see the auto-generated [Exported Symbols & Header Index](../reference/api-index.md) for live counts and the full symbol catalog).
2. **Incremental Standard Runtime & Graphics Exports**: Centralized in `src/ui/platform/app_runtime_exports.c` and maintained by `tools/gen_platform_exports.py`, incrementally exporting commonly used LVGL v9, cJSON, libc, POSIX, and libm symbols via `RTM_EXPORT` (complementing high-frequency LVGL and read-only cJSON symbols exported directly by core modules such as `epd_app.c`; see [Exported Symbols & Header Index](../reference/api-index.md) for the complete list). Because these export entries simply reference function addresses already linked into the main firmware image, they introduce zero wrapper-function code bloat.

At the same time, to prevent Dynamic Apps from tampering with Accounted Memory ownership or bypassing trusted Memory Scope governance, both build-time verifiers (`tools/check_app_imports.py`, `tools/check_community_sap.py`) and on-device Stage B Streaming Preflight explicitly block **32 platform-internal accounting settlement and trusted-context primitives** (`PRIVATE_MEMORY_IMPORTS`, such as `epd_memory_init`, `epd_memory_credit_*`, `epd_memory_*_trusted`, `epd_activity_work_*_trusted`, `rt_thread_mem_context_set`, and `rt_memheap_owner_transfer*`). Unaccounted standard libc `malloc`/`free` are deliberately excluded from the firmware export table; large application buffers must be allocated uniformly via `epd_app_alloc(..., EPD_APP_PSRAM)`.

### Target Board Matching & `build_id` Compatibility Policy

Every packaged `.sap` archive has compatibility metadata injected by `tools/package_app.py`:

- **`abi`**: Currently `2`, validated against `EPD_APP_ABI` in platform firmware.
- **`target`**: Target board identifier (e.g., `sf32lb57-epd-gyd7n6_hcpu`), matched strictly against `EPD_APP_TARGET`; cross-board packages are rejected during installation (`wrong_target`).
- **`build_id`**: Computed by `tools/app_profile.py` as the SHA-256 digest of the canonical profile JSON covering `platform_commit`, `sdk_commit`, compiler toolchain and flags, `rtconfig.h`/`cconfig.h`, all public platform `.h` headers, and compute component interfaces (`release`, `DEBUG_CONSOLE=1`, and `TEST_DEBUG=1` built from the same commit share an identical `build_id`, whereas any new commit updates `build_id`). After a firmware upgrade, compatibility for existing `.sap` packages is guaranteed jointly by **`abi == 2` + `target` match + Stage B symbol resolution**—exact `build_id` string equality is not required.

## Install Transactions & Stage B Streaming Preflight

Dynamic Apps can be installed or upgraded in place via the on-device File Manager, Device Web Portal, or `epd_dev.py push`. To guarantee that a failed upgrade never corrupts a working installation, the installer (`src/ui/platform/app_installer.c`, `app_package.c`, `app_sap.c`) structures installation as a strict multi-stage Atomic Publish Transaction:

```text
[Stage A: Package Container & Manifest Validation]
  1. Parse .sap header and entry table; verify SHA-256 digests
  2. Parse app.json: validate app_id syntax, abi == 2, target == EPD_APP_TARGET, and same-ID volume consistency
     (at most one active installation per app_id; direct cross-volume overwrite is prohibited—uninstall first to switch volumes)
  3. Verify free space and write permissions on the target volume (/flash or /sdcard)
        │
        ▼
[Stage B: Streaming ELF32 Symbol & Entry Preflight (existing app is NOT stopped yet!)]
  4. Stream-scan ELF32 section headers directly from the staged .so using minimal RAM (without loading the entire .so into memory)
  5. Walk SHT_DYNSYM: verify required exported entry points app_main, epd_app_info, and optional epd_app_background
  6. Walk SHT_REL relocation entries (including STB_WEAK weak symbols):
       - Hits the 32-symbol private memory denylist or fails resolution against the firmware RTM table → reject uniformly
         (reason_code = "missing_import", reporting the first missing or blocked symbol in missing_symbol)
        │
        ▼ (Only after BOTH Stage A and Stage B pass does the installer touch the running old version)
[Stage C: Service Quiesce, Data Staging & Atomic Publish Transaction]
  7. Stop the previous version's background service and foreground pages, wait for module refcount to reach zero, and unload the old .so
  8. Stage historical data (stage_data()), then atomically rename and publish the application code directory (code_committed = true)
  9. Publish the application data directory (publish_data()); if interrupted mid-finalization, record data_pending_recovery
     so recover_data() can resume completion later
 10. Refresh the app catalog and publish the structured install result (reason_code / missing_symbol)
```

::: tip Why Run ELF32 Preflight Before Stopping the Existing App?
If symbol verification were deferred until runtime `dlmodule_load()`, a broken package would overwrite a healthy app first and only fail with a crash or missing symbol when the user taps its icon. Stage B Streaming Preflight validates every relocation dependency directly against the on-disk file using only a few KiB of buffer RAM, rejecting incompatible or malformed packages before commit.
:::

For the complete `reason_code` dictionary and Portal response schema, see [SAP Package Format & Preflight](../reference/sap-format.md), [Device Portal HTTP API](../reference/portal-api.md), and [Troubleshooting & Installer Error Codes](../troubleshooting/troubleshooting.md).

## Module Lifecycle & Reference Counting

Once loaded, a Dynamic App is not naively tied to "load on open, unload on close"; instead, the runtime governs module unloading via a combined reference count spanning **page handles + managed background services + file-handoff sessions**:

1. **Page Startup & Failure Rollback**: After invoking `app_main()`, the framework drives the standard LVGL page lifecycle (`ONSTART` → `ONRESUME` → `ONPAUSE` → `ONSTOP`). If initialization fails during startup, the app must call `epd_app_page_start_failed()` before returning from `ONSTART`, recording the failure state and triggering back-navigation (`gui_app_goback()`) so the teardown path reclaims the module reference count rather than stranding the module in a "referenced with no active page" zombie state.
2. **Managed Background Services & Bounded UI Steps**: Apps register background worker threads by exporting `epd_app_background` (launched by the runtime via `app_service_start()`) and post state updates safely onto the UI thread via `epd_service_ui_request()`, never mutating LVGL objects directly across threads.
3. **File Associations & Volume Declarations**: Apps may declare `file_extensions` and an optional `file_volume` (`"flash"` or `"sdcard"`; omit when volume-agnostic) in `app.json`. File Manager filters eligible handlers accordingly and passes the target file path safely through the content handoff slot on open.
4. **Orderly Teardown Protocol**: When uninstallation, in-place upgrade, or memory pressure reclamation initiates shutdown, the runtime converges in strict order:
   - Reject new incoming requests and signal cancellation to active operations
   - Trigger service `flush()` to persist critical state or capture `epd_checkpoint_*` Cold-State Checkpoints
   - Reclaim background worker threads, open file descriptors, and network/compute sessions
   - Destroy UI pages and wait for the module reference count to drop to zero
   - Drain cold state, managed operations, and resource owners via `app_modules_process()`, invoke `cleanup_func`, and call `dlmodule_exit()` to release the code segment and module heap

## Zero-Resident Presentation Layer (Icon Cache, Home Widgets & Sleep Covers)

To avoid loading third-party `.so` modules merely to render the home launcher or enter system sleep, `src/ui/platform/` implements three persistent presentation subsystems completely decoupled from `.so` module residency:

- **App Icon Cache (`app_icon_cache.c`)**: Caches `icon.ezip` image descriptors indexed from `app_catalog`, enabling zero-redundant-I/O launcher rendering.
- **Home Widget Store (`epd_widget_store.c` / `platform/epd_widget.h`)**: Apps declaring `"widgets"` persist structured snapshots (`.wdat`) and optional L8 thumbnail canvases (`.wl8`, capped at 32 KiB) under `/flash/system/widgets/<app>__<widget>.*`, paired with a monotonically increasing revision counter `epd_widget_revision()` so the home screen renders widgets directly without loading app code.
- **Sleep Cover Protocol (`epd_app_publish_cover_*` / `wallpaper.c`)**: Apps declaring `"sleep_cover": true` pre-publish images, L8 buffers, or typeset posters while running in the foreground or during background updates; when entering Wallpaper System Sleep, the wallpaper service displays the pre-published cover directly without ever loading the app's `.so`.

## Data Recovery & Fault Self-Healing

- **Decoupled Code Commit & Data Finalization**: The installer runs `stage_data()` first to prepare historical data migration (covering uninstall-then-reinstall scenarios with residual data on an earlier volume), writes the transaction journal `app-transaction.bin` during in-place upgrades or cross-volume migrations, atomically publishes the code directory (`code_committed = true`), and then executes `publish_data()`. If interrupted mid-flight by TF card removal or power loss, the system preserves the `data_pending_recovery` marker and automatically resumes migration and cleanup via `recover_data()` once the target volume comes back online.
- **App Recovery Mode Safety Net**: If a faulty Dynamic App prevents the device from reaching the home launcher, run the MSH command `recovery on` over the debug UART or flash an `APP_RECOVERY=1` firmware build to boot into [App Recovery Mode & Fault Isolation](../troubleshooting/recovery.md), bypassing all third-party app loads so the offending package can be safely uninstalled.

## Related Documentation

- [App Lifecycle & Background Services](../development/application-lifecycle.md)
- [SAP Package Format & Preflight](../reference/sap-format.md)
- [App Manifest (app.json)](../reference/app-manifest.md)
