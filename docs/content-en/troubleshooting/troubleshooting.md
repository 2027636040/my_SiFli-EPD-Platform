---
title: "Troubleshooting & Installer Error Codes"
description: "Quickly isolate build, install, network, storage, display, and memory issues by symptom, with the complete device installer and Device Web Portal reason_code reference."
---

# Troubleshooting & Installer Error Codes

This guide provides an **at-a-glance symptom triage table** and the **complete installer `reason_code` dictionary** to help Dynamic App and firmware developers isolate build, push, installation, and runtime failures rapidly.

## 1. Quick Triage by Symptom

| Symptom | Common Root Cause | First Check |
| --- | --- | --- |
| `epd_dev.py push` or browser upload fails | Target board mismatch, missing exported symbol, non-incremented `version`, modified `data_version`, volume conflict, or insufficient storage | Inspect the returned `reason_code` and `missing_symbol`, then resolve using the error code dictionary below |
| Background service never starts without crashing | `epd_app_background.priority < 20`, `stack_size` outside `2048`–`32768`, `epd_app_background` missing from `exports.map`, or `"background": true` missing from `app.json` | Check `app_service.c` constraints and run `epd_dev.py check` |
| App icon appears on Home, but tapping fails to open or crashes immediately | Allocation failure inside `GUI_APP_MSG_ONSTART`, out-of-bounds memory access, LVGL widgets mutated from a background worker thread, or use-after-free | Inspect serial output via `epd_dev.py logs`; for hard faults follow [Crash Forensics & Symbolication](dynamic-app-debugging.md) |
| Installation succeeds, yet the app does not appear on Home | Installed on the TF Card Volume (`/sdcard`) before confirming TF-card app loading on-device, or the TF card is currently handed over to USB Mass Storage | Exit USB card reader mode, confirm TF-card app loading on the device, then verify `/api/apps` with `epd_dev.py device-info` |
| Written files disappear across power loss or config reads/writes fail | Forgot to create parent directories with `storage_mkdirs()`, compared a `bool`-returning storage API against `== RT_EOK`, or the TF-card mount session changed | Review `bool` return conventions and `storage_card_session()` in [Storage & File API](../reference/api-storage.md) |
| HTTPS / AI / Speech requests fail | Network not ready, skewed device clock causing TLS certificate validation failure, AI capability not explicitly authorized by the user, payload exceeding size budget, or missing sleep lock | Log `resp.stage` / `resp.detail` / `resp.verify_flags` or `epd_ai_error_name()` / `epd_speech_error_name()` |
| Serial console ignores input or drops characters | Running default `release` firmware (enters `LIGHT` sleep when idle, masking UART RX) or `RELEASE_SLIM=1` (FinSH removed) | Check `variant` in `epd_boot:`; switch to `TEST_DEBUG=1` for interactive serial debugging |
| Overlapping UI text or undersized touch buttons | Hardcoded pixel sizes instead of `epd_ui_px()` / `epd_ui_touch()`, or not listening for `EPD_SERVICE_UI_SETTINGS` relayout events | Review [UI Controls & Refresh API](../reference/api-ui-controls.md) |
| Noticeable e-paper ghosting or excessive full-screen flashing | Triggering repeated full refreshes, skipping `epd_app_text()` dirty checks, or failing to throttle rapid UI updates | Coalesce updates with `epd_app_text()` / `epd_service_ui_request()`, and call `epd_app_request_full_refresh()` only when strictly needed |

## 2. Installer Error Code Dictionary (`reason_code`)

When pushing a `.sap` Dynamic App via Device Web Portal `GET /api/package?upload=<id>` or `epd_dev.py push`, the installer reports a stable ASCII `reason_code` at every transaction stage (sources: [app_installer.c](../../../src/ui/platform/app_installer.c), [portal_package.c](../../../src/services/portal/portal_package.c)).

### Terminal Success States

| `reason_code` | Meaning |
| --- | --- |
| `installed` | New Dynamic App installed and atomically committed to the target volume. |
| `updated` | Existing Dynamic App updated in place and committed. |
| `removed` | Dynamic App uninstallation completed. |
| `committed_cleanup_failed` | **New code committed successfully** (`code_committed: true`), but cleanup of the previous `.app-old` backup or staging cache failed; the device automatically retries cleanup on the next boot or volume rescan. |

### Preflight & Compatibility Rejections (Existing App Uninterrupted)

All errors below are raised before stopping any currently installed version, leaving the previously installed app untouched and running:

| `reason_code` | Trigger Condition | Triage & Resolution |
| --- | --- | --- |
| `wrong_target` | `target` inside packaged `app.json` does not match the device firmware's `EPD_APP_TARGET` | Rebuild and repackage using the Portable App SDK (`epd-app-sdk`) paired with the target board (e.g., `sf32lb57-epd-gyd7n6_hcpu`). |
| `incompatible_abi` | Stage A detected `abi != 2` or `package_format != 1` (note: if secondary manifest validation after unpacking encounters `package_format != 1`, it returns `bad_package`) | Update `app.json` to `"abi": 2` and rebuild the `.sap` with the paired packager. |
| `missing_import` | Stage B Streaming Preflight ELF32 validation detected an unexported symbol, one of the 32 Blocked Private Memory Primitives (`PRIVATE_MEMORY_IMPORTS`), or a missing required entry export (`app_main` / `epd_app_info` / `epd_app_background`) | **Inspect the `missing_symbol` field in the response first**; reproduce locally with `python tools/check_community_sap.py <app.sap> --exports firmware/exports.json`, then remove the disallowed/unexported call or update to paired firmware. |
| `bad_package` | Corrupted `.sap` frame header or record length, `app.json` exceeding 64 KiB or nesting depth 16, invalid manifest fields, or non-compliant archive paths | Validate archive integrity with `tools/check_community_sap.py` and repackage via `epd_dev.py build`. |
| `verify_failed` | File SHA-256 mismatch against the archive record header or `files.sha256`, or ELF `load_bytes` mismatch | Check for truncated network uploads, rebuild, and upload again. |
| `already_installed` | An equal or higher `version` of the same app ID is already installed | Increment the positive integer `version` in `app.json` and rebuild; downgrading requires uninstalling the existing version first. |
| `data_incompatible` | In-place update carries a `data_version` different from the installed app's non-zero `data_version` | Keep `data_version` unchanged and migrate data formats inside application code; if a breaking schema reset is unavoidable, uninstall the old app before installing. |
| `kind_changed` | Attempted to overwrite a `module` package directly with a `resources` package or vice versa (only legacy `weather` v1 has a built-in migration exception) | Uninstall the existing package first, then install the package of the new kind. |
| `volume_conflict` | The same app ID is already installed on the other storage volume (e.g., installed on Internal Flash Volume while pushing with `--volume sd`; returned by `portal_package.c` before queuing an install job) | Update in place on the current volume, or uninstall first before installing onto the other volume. |

### Storage, Resource & Concurrency Errors

| `reason_code` | Trigger Condition | Triage & Resolution |
| --- | --- | --- |
| `busy` | Another install/uninstall job is running, stopping the old app timed out after 35 seconds, or the device is entering sleep/shutdown | Wait for the active task to finish and retry; if stopping the old version timed out, verify that its background service handles `EPD_SERVICE_STOP` and `epd_service_on_stop()` promptly. |
| `storage_unavailable` | Target storage volume is unmounted, not ready, or the TF card is handed over to USB Mass Storage | Close USB card reader mode and verify that the target volume is mounted before pushing. |
| `insert_card` | Target volume is TF Card Volume (`sd`), but no valid card is detected | Insert a **FAT32**-formatted TF card and wait for mounting to complete (main firmware does not support exFAT and returns `-RT_ENOSYS`). |
| `card_changed` | TF card was ejected, swapped, or requested by USB Mass Storage mid-installation | Keep the TF card seated steadily and restart the installation. |
| `flash_full` | Free space on the Internal Flash Volume (`4.375 MiB` total LittleFS) cannot hold both the uploaded `.sap` and `.app-install` staging directory | Trim asset sizes, uninstall unused Flash apps, or install onto the TF Card Volume with `--volume sd`. |
| `card_full` | Insufficient free space on the TF Card Volume | Free space on the TF card and retry (installation requires roughly `2 × sap_bytes + 16 KiB` of temporary staging space). |
| `no_memory` | Failed to allocate PSRAM for verification buffers or staging metadata | Close memory-heavy foreground apps (such as large reader documents) and retry. |
| `read_failed` | I/O error while reading the source `.sap` or staged files | Check TF card health or re-upload through the Device Web Portal. |
| `migration_failed` | Cross-volume app data migration failed | Check free space and card stability on the destination volume; failure isolates only the affected app without impacting other apps. |
| `install_failed` / `failed` | Staged publish or underlying filesystem commit failed | Run `epd_dev.py diag` to collect diagnostics and check whether the target volume is fault-isolated or read-only. |
| `cleanup_failed` / `remove_failed` | Deleting old directories failed during uninstallation or post-commit cleanup | Reboot the device so boot-time transaction recovery retries cleanup automatically. |

### Special Response Fields: `code_committed` & `data_pending_recovery`

- If the response reports both `code_committed: true` and `data_pending_recovery: true`, the new application code has already been atomically committed, while cross-volume user data publication did not complete within the same transaction. **Never manually delete the `.app-data` directory** — rebooting the device or remounting the storage volume lets the installer automatically recover pending data from `app-transaction.bin`.
- If polling `GET /api/package?upload=<id>` returns HTTP `404` (`error: "result_expired"`), the upload entry has aged out of the 8-item ring buffer or the device rebooted; run `epd_dev.py device-info` or call `GET /api/apps?id=<id>` directly to verify the installed version.

## 3. Diagnostic & Bug Report Checklist

When filing a bug report or requesting support, attach the following items (with zero plaintext secrets):
1. The sanitized diagnostic report generated by `python tools/epd_dev.py diag --host 192.168.169.1 --user admin --output diag.json` (or with `--port COM9`);
2. The single-line `epd_boot:` serial startup banner;
3. For Dynamic App issues, the output of `tools/check_community_sap.py` along with minimal reproduction steps;
4. For crashes or hangs, the symbolicated backtrace obtained via [Crash Forensics & Symbolication](dynamic-app-debugging.md).

## Related Documentation

- [Daily Debugging & Build Variants](development-debugging.md)
- [Device Web Portal HTTP API](../reference/portal-api.md)
- [Crash Forensics & Symbolication](dynamic-app-debugging.md)
- [App Recovery Mode & Fault Isolation](recovery.md)
- [Frequently Asked Questions (FAQ)](faq.md)
