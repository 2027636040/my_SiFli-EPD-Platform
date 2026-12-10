---
title: "Platform API Overview & Export Rules"
description: "Module-by-module guide to all public headers, runtime symbol export scope, and rules for blocked private symbols."
---

# Platform API Overview & Export Rules

Dynamic Apps (`.sap`, ABI v2) execute as ARM32 shared ELF modules (`<id>.so`) and invoke public firmware capabilities through the RT-Thread dynamic module symbol table (`RTM_EXPORT`), without compiling platform implementations into the application package. For the complete, zero-drift symbol-by-symbol listing, see the auto-generated [Exported Symbols & Header Index](api-index.md).

::: tip Symbol Verification Mechanism
- **Standalone Portable App SDK (`epd-app-sdk`)**: Validates imported symbols at build time against `firmware/exports.json`, without requiring access to `main.elf`.
- **In-tree repository development**: `tools/check_app_imports.py` accepts either `exports.json` or `main.elf` directly.
- **On-device installation**: Before stopping an existing version of an app, the installer runs Stage B Streaming Preflight over ELF32 modules; missing imports or imports of blocked private symbols are rejected with `missing_import` + `missing_symbol`.
:::

## Public Header Map

The `include/` directory of the standalone Portable App SDK (`epd-app-sdk`) preserves the exact subpath layout of the platform repository source tree, so applications can `#include` headers directly using the paths below:

| Domain | Public Headers | Documentation |
| --- | --- | --- |
| Pages, Controls, Widgets, Refresh & Input | `platform/epd_app.h`, `platform/epd_widget.h`, `platform/epd_ui_scale.h`, `platform/epd_input.h`, `platform/epd_keyboard.h`, `platform/epd_render_profile.h` | [UI Controls & Refresh API](api-ui-controls.md), [UI, Input & System Integration](../development/touch-ui.md) |
| Fonts, Images & Media Assets | `platform/epd_app_font.h`, `platform/epd_reader_font.h`, `platform/app_image.h`, `platform/epd_image.h`, `services/reading_font.h` | [Images, Icons & Reading Fonts](../development/application-resources.md) |
| Memory, Resource Admission & Managed Operations | `platform/epd_memory.h`, `platform/epd_memory_manager.h`, `platform/app_memory_pressure.h`, `platform/epd_activity_work.h`, `platform/epd_operation.h`, `platform/epd_operation_runtime.h`, `platform/epd_resource.h`, `platform/epd_resource_runtime.h`, `platform/epd_cold_state.h`, `platform/epd_cold_runtime.h`, `platform/epd_cold_budget.h` | [App Memory & Resource Admission](../development/application-memory.md), [Managed Asynchronous Operations & Cold State](../development/managed-operations.md) |
| Background Services, Package Management & Retention | `services/app_service.h`, `services/app_background.h`, `platform/epd_pkg_service.h` | [App Lifecycle & Background Services](../development/application-lifecycle.md) |
| Storage & File Operations | `services/storage.h`, `services/storage_file.h` | [Storage & File API](api-storage.md), [App Storage & Persistence](../development/application-storage.md) |
| Network, Bluetooth, AI, Speech & Audio | `services/net/network.h`, `platform/epd_bt_hid.h`, `platform/epd_ai.h`, `platform/epd_speech.h`, `platform/epd_record.h`, `platform/epd_pcm_output.h`, `platform/epd_tls_config.h` | [Network Status & Event API](api-network.md), [AI Services](../services/ai-services.md), [Speech Services](../services/speech-services.md) |
| Notifications, Media, Sound, Frontlight, Screen Lock & Settings | `platform/epd_system.h`, `platform/epd_sound.h`, `platform/epd_lock.h`, `platform/epd_locale.h`, `platform/epd_i18n.h`, `services/frontlight.h`, `ui_settings.h`, `services/system_time.h` | [UI, Input & System Integration](../development/touch-ui.md), [Multilingual Localization](../development/multilingual.md) |
| File Picker, Date Picker & Calendar | `platform/epd_file_picker.h`, `platform/epd_date_picker.h`, `platform/epd_calendar.h`, `platform/epd_reminder.h` | [Exported Symbols & Header Index](api-index.md) |
| Content Handoff & Private Libraries | `platform/app_content.h`, `platform/epd_app_library.h` | [File Type Associations & Content Handoff](../development/content-handlers.md) |
| Heterogeneous Compute Protocol | `platform/epd_compute.h`, `epd_compute_pipe.h`, `epd_compute_protocol.h` | [Reading Engine & Heterogeneous Compute](../architecture/reading-architecture.md) |

In addition, `modules/common/` provides helper libraries compiled directly into applications as **source components** (rather than exported via firmware `RTM_EXPORT`), including the synchronous and streaming HTTPS clients (see [HTTPS Client API](api-http.md)), Markdown parser, image decoders, voice input helper, and reader view components (see [Common Source Components](../development/common-components.md)).

## Runtime Library Export Scope

The main firmware `main.elf` `RTMSymTab` exports core platform interfaces, RT-Thread / SiFli-SDK exports, and zero-code-bloat incremental runtime symbols in [app_runtime_exports.c](../../../src/ui/platform/app_runtime_exports.c) (automatically maintained by [gen_platform_exports.py](../../../tools/gen_platform_exports.py); live export totals and full symbol listings are auto-generated in the [Exported Symbols & Header Index](api-index.md)). **The authoritative list of all symbols available to Dynamic Apps is defined in the companion `epd-app-sdk/firmware/exports.json`**:

| Category | Actual Firmware Export Scope | Usage Constraints & Unexported Items |
| --- | --- | --- |
| **LVGL v9 Public Widgets & Drawing** | Core widget and allocation entry points exported by `epd_app.c` (including `lv_malloc` / `lv_malloc_zeroed` / `lv_realloc` / `lv_free` routed through platform Accounted Memory hooks) + commonly used public `lv_obj_*` / `lv_label_*` / `lv_button_*` / `lv_style_*` / `lv_draw_*` interfaces incrementally exported in `app_runtime_exports.c` (see [Exported Symbols & Header Index](api-index.md) for the full list) | Must be called on the UI thread only; `*_private` / `*_internal` symbols are never exported; `lv_log_add` is gated by `CONFIG_LV_USE_LOG` and is unavailable in `RELEASE_SLIM=1` firmware builds. |
| **cJSON Read-Only Parsing Interfaces (13 symbols)** | `main.elf` exports only 13 parsing and inspection symbols: `cJSON_ParseWithOpts`, `cJSON_ParseWithLengthOpts`, `cJSON_Delete`, `cJSON_GetObjectItemCaseSensitive`, `cJSON_GetArraySize`, `cJSON_GetArrayItem`, and `cJSON_IsObject` / `Array` / `String` / `Number` / `Bool` / `True` / `False` (4 of which reside in `app_runtime_exports.c`) | **`cJSON_Parse`, `cJSON_Create*`, `cJSON_Add*`, `cJSON_Print*`, `cJSON_HasObjectItem`, and `cJSON_InitHooks` are NOT exported**. If you need to construct or serialize JSON, compile lightweight serialization logic or cJSON source code directly into your app. |
| **libc / POSIX / Math Library** | `strnlen`, `strcasecmp`, POSIX file I/O (`open`/`read`/`write`/`close`), selected stdio (`fopen`/`fgets`/`fwrite`/`fclose`), `gmtime_r`, and 22 interfaces in `app_runtime_exports.c` (see [Exported Symbols & Header Index](api-index.md) for the full list) | **`fread`, `strtok_r`, `strtoll`, `sin`, `cos`, `round`, and unaccounted `malloc`/`free` are NOT exported**. For file reads, use POSIX `open`/`read`/`close` or `fopen`/`fgets`/`fclose`; for large application buffers, consistently use `epd_app_alloc(..., EPD_APP_PSRAM)` and `epd_app_free()`. |

## Module Entry Points & Blocked Private Symbols

### Required Exported Symbols (`exports.map`)

The main module `<id>.so` must export the following global symbols via `exports.map`:

- `app_main`: Application page entry point (signature `int app_main(intent_t intent)`).
- `epd_app_info`: Metadata structure generated by `EPD_APP_DEFINE("<id>")` (`abi = 2`).
- `epd_app_background`: Required when `app.json` declares `"background": true`.
- `module_init` and `module_cleanup`: Required when using `i18n/strings.json` and `epd_get_str()` (otherwise the module string table will not be initialized).

### Blocked Private Symbols

The 32 internal platform memory-accounting settlement and trusted-context primitives — Blocked Private Memory Primitives (`PRIVATE_MEMORY_IMPORTS`), such as `epd_memory_init`, `epd_memory_credit_*`, `epd_memory_*_trusted`, `epd_activity_work_*_trusted`, `rt_thread_mem_context_set`, and `rt_memheap_owner_transfer*` — are strictly prohibited from being imported by Dynamic Apps. For the complete blocklist, see [Exported Symbols & Header Index](api-index.md#blocked-private-memory-symbols-32) and the `private_blocked` field in `epd-app-sdk/firmware/exports.json`.

## Core Subsystem Interface Highlights

### Pages, Scaling, Widgets, Sleep Covers & Input

- All widget creation, header, immersive mode, landscape reading (`epd_app_reader_landscape`), custom partial-refresh LUT (`epd_app_lut_load`), 42 Hz interactive animation (`epd_app_animation_begin/end/ready`), toast (`epd_app_toast`), first-frame deferral (`epd_app_defer_first_frame`), and refresh query APIs in `epd_app.h` must be called on the UI thread.
- **Sleep Covers & Home Screen Widgets (Zero-Resident-`.so` Display)**: Apps declaring `"sleep_cover": true` can publish or clear sleep covers via `epd_app_publish_cover_file()` / `epd_app_publish_cover_l8()` / `epd_app_publish_cover_poster()` / `epd_app_clear_cover()` (plus `epd_app_set_lock_wallpaper()` for the Screen Lock wallpaper); apps declaring `"widgets"` can call `epd_widget_publish()`, `epd_widget_publish_canvas()`, and `epd_widget_clear()` through `platform/epd_widget.h` (automatically included by `epd_app.h`).
- `epd_app_text()` and `epd_app_status_text()` internally duplicate text strings for dirty-state comparison; if either returns `false`, do not advance your application state revision — leave it dirty to retry on the next pass.
- `epd_app_page_start_failed(error)` notifies the navigation layer during `GUI_APP_MSG_ONSTART` initialization failures so the page is safely reclaimed without tearing down a resident Managed Background Service.

### Background Services & Summaries

- `epd_app_background` can configure `run` alone (managed worker thread), `ui_process` alone (bounded UI step callback), or both; when `run` is enabled, `stack_size` must be within `2048`–`32768` bytes and `priority` must be within `20`–`RT_THREAD_PRIORITY_MAX - 1`.
- `epd_service_wait(service, ticks)` takes RT-Thread **ticks** (e.g., `RT_TICK_PER_SECOND` or `rt_tick_from_millisecond(ms)`) and returns a bitmask of `EPD_SERVICE_WAKE` / `EPD_SERVICE_NETWORK` / `EPD_SERVICE_STOP`.
- `epd_service_sleep_acquire(service)` acquires a Sleep Lock and returns `bool` (`true` on success); if acquisition fails, do not accept new work, and pair every successful acquisition with `epd_service_sleep_release(service)` once all cleanup finishes.
- `epd_service_on_stop(service, cb, ctx)` registers a stop callback to immediately cancel in-flight AI, HTTP, or heterogeneous compute requests upon module unload or Wallpaper System Sleep.
- `epd_service_publish_summary(service, text)` publishes a copy of the app's summary text to the platform summary store.

### Notifications, Media, Sound & System Settings

- `platform/epd_system.h`: `epd_notification_publish(service, value)` retains at most one visible notification per app; an event ID manually dismissed by the user will not be shown again, so new events must use a new ID. `epd_media_publish()` / `epd_media_poll()` manage media sessions and playback control commands.
- `platform/epd_sound.h`: `epd_sound_read()` reads a volume and mute snapshot (returns `bool`); `epd_sound_set_volume()` / `epd_sound_set_muted()` take effect immediately and persist asynchronously — if persistence fails, the in-memory preference is preserved and retried on subsequent writes; `epd_sound_notify()` and `epd_sound_touch()` request audio cues from the resident audio service.
- `ui_settings.h`: `ui_settings_value()` returns a borrowed string pointer — copy it if long-term storage is needed; `ui_settings_index(UI_SETTING_FONT)` returns the stable ID of the active reading font.
- `services/system_time.h`: Provides UTC epoch seconds, fixed minute-offset time zones (`-720` to `840`), calendar conversion, and localized time formatting, writing all outputs into caller-owned structures.
- `platform/epd_lock.h`: Provides `epd_lock_selected()`, `epd_lock_select()`, `epd_lock_active()`, and `epd_lock_unlock()` for Screen Lock integration; unlock requests execute asynchronously, so callers must not assume the lockscreen page is already destroyed immediately after returning.

### Image Hardware Acceleration, JPEG Decoding & Private Libraries

- `platform/epd_image.h`:
  - `epd_image_jpeg_layout()` and `epd_image_jpeg_decode()`: Synchronously decode baseline YCbCr 4:2:0 JPEGs on worker threads (input buffer must be 32-byte aligned and padded up to a 32-byte boundary; scratch and output buffers must be 64-byte aligned);
  - `epd_image_epic_gray_transform()`: Hardware EPIC grayscale crop and scale (takes L8 input and outputs either L8 or packed 4bpp grayscale with optional Floyd-Steinberg dithering; `dst` must be 32-byte aligned with `dst_capacity >= RT_ALIGN(dst_h * dst_stride_bytes, 32)`, automatically falling back to the software path when hardware is busy or buffers are unaligned);
  - `epd_image_ezip_lz4_decompress()`: Hardware EZIP LZ4 decompression (SF32LB57X 2 KiB sliding window; `input` must be 4-byte aligned with `uint32_t lz4_len` in the first 4 bytes, and `output` must be 32-byte aligned with capacity rounded up to a 32-byte multiple).
  - SVG decoding is provided internally on `ACPU` by component `epd/reader-image-svg` under the Multi-Core Heterogeneous Architecture (`HCPU` / `ACPU` / `LCPU`); `epd_svg` runtime symbols are not exported to `HCPU` Dynamic Apps.
- `platform/epd_app_library.h`: `epd_app_library_open()` / `symbol()` / `close()` load private app libraries `codecs/<name>.so` on the UI thread; before calling `close()`, ensure all worker threads have ceased executing code or accessing data from the library.

## Related Documentation

- [Exported Symbols & Header Index](api-index.md)
- [UI Controls & Refresh API](api-ui-controls.md)
- [Storage & File API](api-storage.md)
- [Network Status & Event API](api-network.md)
- [HTTPS Client API](api-http.md)
- [Extending Platform Capabilities & Export Guidelines](../contributing/platform-development.md)
