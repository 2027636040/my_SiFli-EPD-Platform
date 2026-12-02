---
title: "Core Platform Concepts"
description: "Build an accurate mental model of SiFli-EPD-Platform's Multi-Core Heterogeneous Architecture (HCPU/ACPU/LCPU), Dynamic App ABI v2, dual storage volumes, Accounted Memory, Managed Background Services, and multilingual UI before writing code."
---

# Core Platform Concepts

This page distills the 6 core architectural mental models behind E-Ink Dynamic App development on SiFli-EPD-Platform, helping you avoid the most common design pitfalls in embedded and dynamically loaded environments.

## 1. Multi-Core Heterogeneous Architecture & Reader Fast Path

The SF32LB57 SoC integrates three processing cores—**`HCPU`, `ACPU`, and `LCPU`**—in a Multi-Core Heterogeneous Architecture (compute collaboration for Dynamic Apps and the reading engine centers on **`HCPU` + `ACPU`**, while `LCPU` runs the SDK-managed Bluetooth stack; see [System Architecture Overview](../architecture/architecture.md)):

| Core | Memory Resources | Responsibilities |
| --- | --- | --- |
| **`HCPU`** | `445.75 KiB` SRAM + `13.5 MiB` PSRAM | RT-Thread primary OS, LVGL 9 UI, Dynamic Apps, resident platform services, **local reader page raster compositing (`L8`/`A8` fast path)**, and E-Ink refresh scheduling and panel driver. |
| **`ACPU`** | `64 KiB` SRAM + `2.5 MiB` PSRAM | Executes asynchronous document decompression and parsing, font glyph rasterization, chapter pagination and layout, image decoding, and integrated audio algorithms through a unified compute protocol (`OPEN / STEP / CLOSE`). |
| **`LCPU`** | Managed by SiFli SDK | Bluetooth protocol stack (BLE, Bluetooth audio output, and PAN network tethering). |

All Dynamic Apps execute on **`HCPU`** and invoke built-in `ACPU` compute pipelines and system services through exported platform APIs—apps neither need nor are permitted to bundle `ACPU` firmware inside a `.sap` package.

## 2. Dynamic Apps & `.sap` Packages (ABI v2)

Dynamic Apps are compiled as native ARM32 shared ELF modules (`<id>.so`) and distributed inside `.sap` packages:

```text
myapp.sap (little-endian uncompressed archive, format version 1)
├── app.json          # Record 0: App manifest (abi=2, id, version, data_version, target, build_id, files_sha256, load_bytes)
├── files.sha256      # Record 1: Sorted SHA-256 index covering every remaining payload file
├── myapp.so          # Primary ELF module (exports app_main, epd_app_info, and optional epd_app_background)
├── icon.ezip         # Optional: Device icon converted from assets/icon.png
├── codecs/<lib>.so   # Optional: On-demand private companion libraries
└── res/...           # Optional: Private read-only app assets (templates, dictionaries, images)
```

- `i18n/strings.json` is compiled into a C translation table at build time and linked directly into `<id>.so`; it is **not** packed verbatim into `.sap`.
- Before stopping an already-installed version of an app, the installer completes staging extraction, SHA-256 verification, `target` compatibility checks, and **Stage B Streaming Preflight** (streaming ELF32 symbol verification), atomically swapping the live directory only after every check passes.
- Using `firmware/exports.json` inside `epd-app-sdk`, apps can be compiled and symbol-verified offline with zero dependency on the main firmware's `main.elf`.

## 3. Dual Storage Volumes & Managed Directory Layout

The platform maintains two storage volumes: the Internal Flash Volume (`/flash`, LittleFS, total capacity **`4.375 MiB`**, size `0x00460000`) and the removable TF Card Volume (`/sdcard`, FAT):

```text
/flash/
├── config/           # Platform service configs (WLAN, AI, Speech, etc.)
├── system/           # System settings, home layout, recovery flag, widget & sleep cover caches, Flash install transaction log (app-transaction.bin)
├── fonts/            # Font files installed onto internal storage
├── apps/<id>/        # Extracted directory of a Dynamic App installed on Flash (not raw .sap archives)
├── data/<id>/        # Persistent app business data (retained across uninstall)
└── cache/<id>/       # Rebuildable app cache (purged on uninstall or update)

/sdcard/
├── .epd/
│   ├── app-transaction.bin # TF Card Volume install transaction log
│   ├── fonts/        # Font files installed or staged on the TF card
│   ├── apps/<id>/    # Managed Dynamic App directory installed on the TF card
│   ├── data/<id>/    # Persistent business data for TF card apps
│   └── cache/<id>/   # Rebuildable cache for TF card apps
└── ...               # Regular user files (books, images, music, Notes directory, .sap packages, etc.)
```

> Note: TF card DFU update requests and status records are written to the reserved 8 KiB sector at the end of the raw Flash `dfu` partition (`0x12FFE000`), not stored inside the `/flash/` filesystem.

**Key Rules**:
- Always resolve paths on the app's actual installation volume via `storage_app_path(buf, sizeof(buf), "<id>", STORAGE_APP_DATA, ...)` (pass `""` as the 5th argument when querying the region root—never pass `NULL`), and never hardcode `/flash/data/...` or `/sdcard/.epd/...`.
- `storage_app_path()` **does not create directories**; call `storage_mkdirs()` before writing for the first time.
- Total Internal Flash Volume capacity is only **`4.375 MiB`**, so larger or asset-heavy apps should be installed on the TF Card Volume; background tasks accessing the TF card must validate card session continuity with `storage_card_session()` to handle card removal and USB card-reader handoffs cleanly.

## 4. Accounted Memory & Resource Governance

On-chip `HCPU` SRAM is only **`445.75 KiB`** (reserved primarily for system stacks, the RTOS kernel, and hot runtime structures), whereas `HCPU` PSRAM provides **`13.5 MiB`**. The platform tracks Dynamic App memory consumption through an Accounted Memory manager across `APP / PAGE / TASK / SERVICE` scopes:

- **Allocation principle**: Always allocate large buffers and business data structures with `epd_app_alloc(size, EPD_APP_PSRAM)` and release them with `epd_app_free()` in `GUI_APP_MSG_ONSTOP` or upon task completion; create custom worker thread stacks with `epd_thread_create_psram()`.
- **Background reclamation & persistence boundaries**:
  - Managed Background Services are protected by default and only become eligible for proactive low-memory reclamation after calling `epd_service_set_reclaimable(service, true)`.
  - `epd_background_t.flush` serves as a UI-thread persistence barrier prior to shutdown or storage handoff; for lightweight state recovery across module unloads, use Cold-State Checkpoints (`epd_checkpoint_register()` / `epd_checkpoint_changed()`; see [Managed Async Operations & Cold State](../development/managed-operations.md)).

## 5. Page & Managed Background Service Model

A Dynamic App's foreground pages and Managed Background Service share a unified module reference count:

- **Foreground pages**: Registered by `app_main(intent_t intent)` via a message handler that transitions through `GUI_APP_MSG_ONSTART` → `ONRESUME` → `ONPAUSE` → `ONSTOP`. All LVGL widget mutations **must run on the UI thread**.
- **Managed Background Service**: Declare `"background": true` in `app.json` and export `epd_app_background` directly (at C file scope it must be initialized directly as a struct literal, not assigned from another `const` variable):

```c
#include "services/app_service.h"

static void my_worker(epd_service_t *service)
{
    while (!epd_service_cancelled(service)) {
        /* epd_service_wait timeout is in RT-Thread ticks, not milliseconds */
        uint32_t events = epd_service_wait(service, RT_TICK_PER_SECOND);
        if (events & EPD_SERVICE_STOP) {
            break;
        }
        if (events & EPD_SERVICE_WAKE) {
            if (epd_service_sleep_acquire(service)) {
                /* Perform background work under Sleep Lock */
                epd_service_sleep_release(service);
            }
            epd_service_ui_request(service, 100u);
        }
    }
}

const epd_background_t epd_app_background = {
    .run = my_worker,
    .stack_size = 8192u, /* 2048 ~ 32768 bytes */
    .priority = 24u,     /* 20 ~ RT_THREAD_PRIORITY_MAX - 1 */
    .network = true,
};
```

## 6. Multilingual Localization & Dynamic UI Scaling

- App UI copy lives in `i18n/strings.json` with two top-level keys, `locales` and `strings`, using locale codes formatted as `zh_cn` and `en_us`:

```json
{
  "locales": ["zh_cn", "en_us"],
  "strings": {
    "demo_title": {
      "zh_cn": "示例应用",
      "en_us": "Demo App"
    }
  }
}
```

- At build time, the toolchain generates `epd_strings.h`; resolve active locale strings on the **UI thread** with `epd_get_str(demo_title)` (use generated `EPD_FMT_<key>()` macros for formatted strings; never call `epd_get_str()` from background threads).
- Scale pixel dimensions and touch targets uniformly with `epd_ui_px()` and `epd_ui_touch()`, and subscribe to `EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY` via `epd_app_ui_listen()` (comparing `epd_ui_scale_revision()` / `epd_locale_revision()` inside the callback) to support live switching without restarting the app.

## Related Documentation

- [App Development Quick Start](quick-start.md)
- [System Architecture Overview](../architecture/architecture.md)
- [App Lifecycle & Background Services](../development/application-lifecycle.md)
- [Glossary & Abbreviations](../reference/glossary.md)
