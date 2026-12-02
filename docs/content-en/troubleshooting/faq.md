---
title: "Frequently Asked Questions (FAQ)"
description: "High-frequency developer Q&A covering build setup, standalone epd-app-sdk workflows, Dynamic App APIs, storage permissions, localization, upgrades, and crash debugging."
---

# Frequently Asked Questions (FAQ)

## 1. Environment & Build

### Q1: Do I need to clone the full platform repository and compile main firmware just to build a Dynamic App?

**No.** Download the paired Portable App SDK (`epd-app-sdk-<board>.zip`), which bundles public headers, `firmware/exports.json`, build/packaging scripts, and 4 starter templates. Activate the matching `SiFli-SDK/export.ps1`, and you can scaffold, compile, validate, and push `.sap` Dynamic Apps from any directory on your machine (including paths containing spaces). See [App Development Quick Start](../getting-started/quick-start.md).

### Q2: Why does running `scons -C project` in-tree fail to find board `sf32lb57-epd-gyd7n6_hcpu`?

Pass the project board search path using either option:
- Add `--board_search_path=../boards` to the `scons` command line; or
- Set `$env:SIFLI_SDK_BOARD_SEARCH_PATH = (Resolve-Path .\boards).Path` in your PowerShell session.

### Q3: What do `Unexported module imports` and `Platform-private module imports` mean when building a `.sap`?

- **`Unexported module imports`**: Your code references a symbol that target firmware does not export via `RTM_EXPORT` (caught at build time by `check_app_imports.py`; if bypassed, on-device Stage B Streaming Preflight rejects installation with `reason_code: "missing_import"` plus `missing_symbol`). Check [Exported Symbols & Header Index](../reference/api-index.md) or `firmware/exports.json` and switch to a supported public API. Platform maintainers adding new exports should follow [Extending Platform APIs & Exports](../contributing/platform-development.md).
- **`Platform-private module imports`**: To prevent Dynamic Apps from tampering with per-module Accounted Memory attribution or corrupting trusted settlement scopes, the platform blocks 32 internal primitives (`PRIVATE_MEMORY_IMPORTS`, such as `epd_memory_credit_*`, `epd_memory_*_trusted`, and `rt_memheap_owner_transfer*`). Importing any of them fails at build time with `Platform-private module imports` and is likewise rejected on-device during Stage B Streaming Preflight with `reason_code: "missing_import"` naming the offending `missing_symbol`. Use public APIs instead: `epd_app_alloc(..., EPD_APP_PSRAM)`, `epd_activity_work_*`, `epd_operation_*`, or `epd_checkpoint_*`.

### Q4: Why do serial commands like `svc`, `recovery`, or `epd_stats` fail or ignore input on default release firmware?

Two reasons:
1. Default `release` firmware uses `LIGHT` sleep during normal runtime idle, masking UART RX interrupts while idle;
2. All 32 platform MSH debug commands under `src/` (28 enabled by `DEBUG_CONSOLE=1`, 29 by `TEST_DEBUG=1`, plus 3 more with `INPUT_TEST=1`) are gated behind `EPD_DEBUG_CONSOLE` and omitted from both default `release` and `RELEASE_SLIM=1`.

Build firmware with `TEST_DEBUG=1` when interactive serial debugging is required. Without reflashing firmware, use `python tools/epd_dev.py device-info` or `diag` to inspect device state over the Device Web Portal. See [Daily Debugging & Build Variants](development-debugging.md).

---

## 2. App Development & APIs

### Q5: Why does my exported background service never start?

Check all four requirements:
1. `app.json` declares `"background": true`;
2. `exports.map` exports all three symbols: `app_main`, `epd_app_info`, and `epd_app_background`;
3. `epd_app_background.stack_size` is within **`2048`–`32768`** bytes;
4. `epd_app_background.priority` is within **`20`–`RT_THREAD_PRIORITY_MAX - 1`** (e.g., `24`; setting `10` causes the service manager to reject startup immediately with `-RT_EINVAL`!).

### Q6: How should I log messages? Why does `LOG_I("myapp", "hello")` fail to compile?

RT-Thread `ulog` does not take a module tag as the first function argument — define `LOG_TAG` at the top of each `.c` file before including `<rtdbg.h>`:

```c
#define LOG_TAG "myapp"
#define LOG_LVL LOG_LVL_INFO
#include <rtdbg.h>

LOG_I("started count=%d", count);
```

### Q7: Why is my control flow inverted after calling `storage_record_save()` or `epd_service_sleep_acquire()`?

APIs such as `storage_record_save()`, `storage_record_load()`, `storage_file_commit()`, `storage_file_replace()`, and `epd_service_sleep_acquire()` return **`bool`** (`true` on success, `false` on failure) — **never** compare them against `RT_EOK` (`0`)! Correct usage:

```c
/* Example boolean return checks */
if (!storage_record_save(path, MAGIC, 1u, &cfg, sizeof(cfg))) {
    LOG_E("save failed");
}
if (epd_service_sleep_acquire(service)) {
    /* Run background write or sync work protected from system sleep */
    epd_service_sleep_release(service);
}
```

### Q8: Why does writing an app data file fail on the first run?

`storage_app_path()` **only formats path strings and never creates directories automatically**, and its 5th parameter `relative` **must not be `NULL`** (pass `""` to obtain the root directory path). Before writing for the first time, call `storage_mkdirs()` to create target directories and verify volume readiness (when querying TF card capacity via `storage_info(STORAGE_SD, &info)`, check `info.mounted` first).

### Q9: How do I support system font scaling and Chinese/English locale switching?

1. Scale dimensions with `epd_ui_px()`, size touch targets with `epd_ui_touch()`, and obtain usable screen bounds via `epd_ui_content_area()`;
2. Store all UI strings in `i18n/strings.json` (using the two-level `locales` and `strings` schema with locale codes such as `zh_cn` / `en_us`), and look up strings on the UI thread via `epd_get_str(key)` (never call `epd_get_str()` from background worker threads);
3. Register `epd_app_ui_listen(screen, EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY, on_ui_event, page)` and compare `epd_ui_scale_revision()` / `epd_locale_revision()` inside the callback to relayout dynamically.

### Q10: How do I make HTTPS requests from a Dynamic App?

Use the shared source component `modules/common/http` (`epd_http_perform()` from `#include "epd_http.h"` for synchronous requests, or `epd_http_stream_perform()` from `#include "epd_http_stream.h"` for streaming responses) from a managed background worker thread. If you only need LLM chat/completion or speech capabilities, prefer the platform's managed APIs `platform/epd_ai.h` and `platform/epd_speech.h` (which use device-managed credentials so the app stores no API key; see `docs/examples/ai_summary/`).

---

## 3. Installation, Upgrades & Troubleshooting

### Q11: Why shouldn't I arbitrarily bump `data_version` when shipping an app update?

During an in-place update, the device installer requires `version` to be strictly greater than the installed version, and whenever the installed app's `data_version` is non-zero, the new package's `data_version` **must match the installed `data_version`**, otherwise installation is rejected with `reason_code: "data_incompatible"`. Keep `data_version` stable and version your own file headers internally for smooth forward migration.

### Q12: When should I use App Recovery Mode vs. TF-Card Firmware Update (DFU)?

- Faulty Dynamic App causes boot crashes or blocks opening Home → use [App Recovery Mode & Fault Isolation](recovery.md) (skips Dynamic App loading so you can uninstall the offending `.sap`);
- Upgrading platform firmware → open **"Settings → Firmware Update"** on the device to select a DFU bundle on the TF Card Volume (packaged with `tools/package_dfu.py`), or flash from a PC via `sftool`.

### Q13: Why can't I run `addr2line` directly on `main.elf` when a Dynamic App crashes?

Dynamic App `<id>.so` modules are relocated into PSRAM at runtime. You must walk `rt_object_container[RT_Object_Info_Module]` in GDB to compute `load_bias = exec_mem_space - vstart_addr`, then load symbols via `add-symbol-file <app>.so.nostrip -o <load_bias>` to resolve source lines. See [Crash Forensics & Symbolication](dynamic-app-debugging.md) for the complete walkthrough.

### Q14: What should I do if installing a large app onto Flash fails with `flash_full`?

The Internal Flash Volume (`4.375 MiB` LittleFS total) must simultaneously hold both the uploaded `.sap` archive and the `.app-install` staging directory during installation. Install large apps (or apps bundling heavy media assets) onto the TF Card Volume using `--volume sd`, or select the TF card target in the Portal's App Install view.

## Related Documentation

- [App Development Quick Start](../getting-started/quick-start.md)
- [Troubleshooting & Installer Error Codes](troubleshooting.md)
- [Platform API Overview & Export Rules](../reference/api-reference.md)
