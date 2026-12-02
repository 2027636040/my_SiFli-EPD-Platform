---
title: "Development Best Practices"
description: "Production engineering checklist for SiFli-EPD-Platform Dynamic Apps: Accounted Memory safety, E-Ink refresh throttling, thread model, storage reliability, internationalization, and pre-release verification."
---

# Development Best Practices

This checklist distills the essential engineering practices required to polish a Dynamic App (`.sap`, ABI v2) from prototype to production quality—preventing memory leaks, broken layouts, rejected installations, and abnormal sleep behavior upfront.

## 1. Memory Management Principles

1. **Strictly Separate SRAM from PSRAM**: HCPU on-chip SRAM is only **445.75 KiB**, whereas PSRAM provides **13.5 MiB**. Allocate all business data structures, image buffers, parsed text, and large arrays exclusively via Accounted Memory (`epd_app_alloc(size, EPD_APP_PSRAM)`), and never call unaccounted raw heap allocators or `rt_malloc()` that contend for scarce SRAM.
2. **Grow Allocations Safely & Prevent Leaks**:
   - When calling `epd_app_realloc(ptr, new_size, EPD_APP_PSRAM)`, store the return value in a temporary pointer first and overwrite the original pointer only after reallocation succeeds;
   - Every `epd_app_alloc()` must be paired with `epd_app_free()` during `GUI_APP_MSG_ONSTOP` or task teardown;
   - Always call `epd_http_response_clear()`, `epd_ai_result_clear()`, `epd_speech_event_release()`, and `epd_app_font_glyph_release()` on **both success and failure paths**.
3. **Request Resource Admission Before Heavy Computation**: Before running custom decoders or allocating large caches, declare peak physical memory via `epd_activity_work_queue()` (non-blocking queue) or `epd_activity_work_open()` (synchronous worker thread) and allocate only after Resource Admission succeeds—preventing system-wide OOM contention with the e-book reader or gallery (see [Application Memory & Resource Admission](application-memory.md)).
4. **Never Call Private Platform Symbols**: Never bypass public APIs to invoke the 32 internal accounting settlement and trusted-context primitives (both the build check and Stage B Streaming Preflight block such packages with `missing_import`).

## 2. E-Ink Interaction & Refresh Principles

1. **Avoid High-Frequency Animations & Redundant Full Refreshes**: Do not run high-frame-rate animations or frame-by-frame progress bars on an E-Ink panel. Route all text updates through `epd_app_text()` (which includes built-in change detection), and coalesce background UI pushes with `epd_service_ui_request(service, delay_ms)` (for example, throttling streaming AI output to `150`–`250 ms`).
2. **Never Block or Busy-Wait on the UI Thread**: Never perform large file I/O, network requests, or `while (!epd_app_refresh_done()) rt_thread_mdelay(10);` inside UI callbacks; advance work asynchronously via a Managed Background Service or `lv_timer_t` instead.
3. **Adapt Every Coordinate to UI Scaling**: Scale spacing and coordinates with `epd_ui_px()`, size tappable hit targets with `epd_ui_touch()`, query safe drawing bounds with `epd_ui_content_area()`, subscribe to `EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY` via `epd_app_ui_listen()`, and compare `epd_ui_scale_revision()` / `epd_locale_revision()` inside the callback to relayout on change.
4. **Hold Page Images On Demand**: Call `epd_app_image_set()` in `GUI_APP_MSG_ONRESUME` and release decoded buffers via `epd_app_image_release()` in `GUI_APP_MSG_ONPAUSE` / `ONSTOP` to minimize background memory residency.

## 3. Threading & Managed Background Service Principles

1. **Use Managed Background Services Exclusively**: Host background threads through `epd_app_background`. Never call `rt_thread_create()` directly, which leaves orphan threads that cannot be reclaimed upon app uninstallation or TF card removal.
2. **Verify Thread Parameters & Timeout Units**:
   - Keep `.priority` within `20`–`RT_THREAD_PRIORITY_MAX - 1` (`24` recommended) and `.stack_size` within `2048`–`32768`;
   - Pass RT-Thread **ticks** to `epd_service_wait(service, ticks)` (using `RT_TICK_PER_SECOND` or `rt_tick_from_millisecond()`).
3. **Respond Promptly to Stop Signals**: Register `epd_service_on_stop()`, check `epd_service_cancelled(service)` continuously in worker loops, and cancel in-flight requests, release Sleep Locks, and return well within the 35-second stop timeout window.
4. **Enforce Strict UI Thread Isolation**: Background threads must never touch LVGL widgets **and must never call `epd_get_str()` to read localization tables**; workers should write enum status codes or raw data copies only, leaving translation and rendering strictly to the UI thread.

## 4. Storage & Network Reliability Principles

1. **Check `bool` Return Values Properly**: `storage_record_save/load()`, `storage_file_commit/replace()`, `storage_mkdirs()`, and `epd_service_sleep_acquire()` all return **`bool`** (`true` on success)—never compare them against `RT_EOK`.
2. **Create Directories Before Writing & Use Atomic Persistence APIs**: Resolve the install volume directory root first via `storage_app_path(..., "")` (never pass `NULL`) and call `storage_mkdirs()`; use `storage_record_save()` for fixed-layout structs, `storage_file_replace()` / `storage_file_replace_session()` for whole-file updates, and call `storage_file_recover()` before opening raw files directly with POSIX `open` / `fopen`.
3. **Validate Card Sessions on Every TF Card Access**: Before reading or writing the TF Card Volume (`/sdcard`), capture `uint32_t session = storage_card_session();`, verify `storage_session_valid(STORAGE_SD, session)` on every chunked operation, and abort immediately if the session becomes invalid.
4. **Integrate AI & Speech Services with Zero Secrets**: Always use platform-managed `epd_ai.h` and `epd_speech.h`; never hardcode or log API keys, passwords, or authorization headers in application code, assets, or logs.
5. **Enforce Limits & Cancellation Callbacks on HTTPS Requests**: Always configure sensible `timeout_ms`, `body_limit`, and `cancelled` callbacks on `epd_http_request_t`, and independently verify `resp.status` and call `epd_http_response_clear()` after `epd_http_perform()` returns.

## 5. Internationalization & Logging Conventions

- **Standard JSON String Tables**: `i18n/strings.json` must be valid JSON (`//` comments are strictly forbidden) following the `{"locales": [...], "strings": {...}}` schema, with identical format placeholder ordering and types across every locale.
- **Compliant `ulog` Usage**: Define `#define LOG_TAG "myapp"` at the top of each source file, write log calls as `LOG_I("value=%d", v);` (never pass a tag string as the first argument to `LOG_I`), and disable high-frequency debug logging prior to release.

## 6. Pre-Release Self-Check Checklist

| Check Item | Verification Command / Method |
| --- | --- |
| Manifest, i18n, and imported symbols | `python tools/epd_dev.py check --dir <app-dir>` |
| Clean full build & zero IDE warnings | `python tools/epd_dev.py build --dir <app-dir> --compile-commands` |
| Zero-toolchain offline package validation | `python tools/check_community_sap.py <app.sap> --exports firmware/exports.json --target sf32lb57-epd-gyd7n6_hcpu` |
| UI scaling & Chinese/English switching | Switch UI scale and Chinese/English locales on hardware and verify zero overlap or garbled text |
| Uninstall / in-place upgrade & TF hotplug | Increment `version` (keeping `data_version` unchanged), push the update, and verify data preservation and clean old-version exit |
| Debug symbol archival | Archive `output/<id>.so.nostrip` alongside the released `.sap` package |

## Related Documentation

- [Verified Code Patterns](code-examples.md)
- [Application Lifecycle & Background Services](application-lifecycle.md)
- [Troubleshooting & Install Error Code Reference](../troubleshooting/troubleshooting.md)
- [Contributing Guide](../contributing/contributing.md)
