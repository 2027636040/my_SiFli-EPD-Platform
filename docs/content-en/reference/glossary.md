---
title: "Glossary & Abbreviations"
description: "Standard terminology for device operation, heterogeneous hardware cores, firmware build variants, Dynamic Apps, and storage on SiFli-EPD-Platform."
---

# Glossary & Abbreviations

## Device & Storage Terms

| Term | Meaning |
| --- | --- |
| E-Ink Display / EPD | Electrophoretic e-paper display that updates images by moving charged pigment capsules and retains its image indefinitely with zero power when static or powered off. A complete waveform pass ("full refresh") clears ghosting thoroughly; partial refresh enables low-flicker everyday interaction. |
| Frontlight | Adjustable cool/warm illumination projected evenly across the front surface of the panel. In sufficient ambient light, the screen remains crisp and readable with the frontlight turned completely off. |
| Internal Flash Volume (`Flash`) | Built-in LittleFS filesystem (**4.375 MiB** total capacity, `0x00460000`) rooted at `/flash/`, storing system configuration along with Dynamic Apps and app data preinstalled or installed onto Flash. |
| TF Card Volume (`SD`) | Removable microSD storage card (FAT filesystem) rooted at `/sdcard/`. Managed apps, data, and caches reside under `/sdcard/.epd/`, while ordinary user files such as books, notes, and music live outside `.epd/`. |
| TF Card Session | Monotonically increasing session ID assigned on each valid card mount. Removing or swapping the card, or handing it over to USB card reader mode, immediately invalidates prior sessions so late in-flight I/O can never corrupt a newly inserted card. |
| USB Card Reader Handoff | Switching TF card ownership between the on-device filesystem and host USB Mass Storage (CherryUSB). While the computer owns the card, local TF card access pauses; only single-root Managed Background Services installed on the Internal Flash Volume that export `epd_app_release_tf()` to confirm zero open TF handles continue running. |
| Screen Lock / Foreground Standby / Wallpaper System Sleep | **Screen Lock** engages the lockscreen after inactivity; **Foreground Standby** (`EPD_FOREGROUND_STANDBY`) enters bounded `DEEP` low-power mode (up to 500 ms cadence with the panel PMIC placed into cold sleep, waking on physical keys or timers) when unlocked with touch explicitly disabled, idle ≥ 400 ms, radios off (both Wi-Fi and BT PAN off), frontlight at 0%, and no modal popups or Sleep Locks held; **Wallpaper System Sleep** (`POWER_ASLEEP`) displays the sleep cover or wallpaper, shuts down peripherals, and enters `PM_SLEEP_MODE_DEEP` (`DEEP` across all build variants, whereas `LIGHT`/`IDLE` are active-runtime idle policies). |
| System Font Slot | Reserved 5.875 MiB (`0x005e0000`) global Flash font slot in firmware; written via DFU upon user selection and reboot, shared across the system UI and all apps without further dependence on the TF card. |
| Sleep Cover (`sleep_cover`) | Sleep screen pre-published by an app declaring `"sleep_cover": true` in `app.json` via `epd_app_publish_cover_*`; rendered directly by the system during Wallpaper System Sleep without loading the app's `.so`. |
| Home Screen Widgets (`widgets` / `epd_widget_store`) | Home-screen information cards (`2x1`/`2x2`/`4x1`/`4x2` across 6 templates) declared in `app.json`; snapshots (`.wdat`) and optional L8 canvases (`.wl8`, ≤ 32 KiB) persist under `/flash/system/widgets/`, allowing home-screen rendering without keeping `.so` modules resident. |
| Home Layout Backup (`home_layout.bin`) | Persisted home-screen grid, folder, widget, and bottom Dock layout record (`HML2` v2 + CRC32) at `/flash/system/home_layout.bin`, exportable and restorable via Device Web Portal endpoints `/api/layout/backup` and `/api/layout/restore`. |
| WLAN / Wi-Fi / SoftAP | The device can connect to a router as a Wi-Fi station (WLAN) or host its own hotspot (SoftAP, default IP `192.168.169.1`) for direct browser and `epd_dev.py` management. |
| PAN | Bluetooth Personal Area Network, used to share internet connectivity from a tethered phone; connecting Bluetooth headphones alone does not establish a PAN link. |

## Hardware Cores & Heterogeneous Compute Terms

| Term | Meaning |
| --- | --- |
| `HCPU` | Main application processor core (445.75 KiB SRAM + 13.5 MiB PSRAM) under the Multi-Core Heterogeneous Architecture (`HCPU` / `ACPU` / `LCPU`), running RT-Thread, LVGL 9, Dynamic Apps, resident platform services, local reading-page raster composition, and the E-Ink display driver. |
| `ACPU` | Compute coprocessor core (64 KiB SRAM + 2.5 MiB PSRAM) executing document parsing, glyph rasterization, chapter pagination, image decoding, and reading-index verification over the unified heterogeneous compute protocol (`OPEN / STEP / CLOSE / RESET`). |
| `LCPU` | Low-power coprocessor core managed by SiFli-SDK to run the Bluetooth controller stack (BLE and Classic Bluetooth audio / PAN). |
| L8 Bypass | Fast refresh path in which unoccluded L8 reading pages bypass LVGL/EPIC strip composition and merge directly into the display driver's `mixed[]` framebuffer. |
| `DU_FAST` / `A2_ULTRA` & Crisp Settle | Rapid consecutive page turns switch into the built-in zero-DC high-speed monochrome waveform `DU_FAST` (`EPD_DRAW_MODE_FAST`), while sliders and interactive animations use `A2_ULTRA` (`EPD_DRAW_MODE_A2` + 85.4 Hz Ring-LUT pipeline); once interaction pauses, the driver automatically schedules a 16-grayscale clarity-restoring settle refresh. |
| HV / VCOM Keepalive | Mechanism that briefly holds the panel high-voltage rails (1250 / 250 / 0 ms) and maintains a 150 ms warm VCOM hold during rapid page turns, combined with TPS65185 hot standby (`STANDBY_HOT`) to eliminate rail ramp-up latency between consecutive turns. |

## App Ecosystem, Tooling & Build Terms

| Term | Meaning |
| --- | --- |
| Dynamic App (`.sap`) | Independently installable, updatable, and removable native application archive (SiFli Application Package, format version 1) bundling `app.json`, `files.sha256`, `<id>.so`, and app assets. |
| ABI (currently `2`) | Binary interface contract between firmware and Dynamic Apps. Main modules must declare `EPD_APP_ABI = 2` via `EPD_APP_DEFINE(id)`. |
| Portable App SDK (`epd-app-sdk`) | Standalone portable application development kit generated by `tools/build_app_sdk.py` (bundling public headers, `firmware/exports.json`, build scripts, templates, and JSON Schema) so app authors can build without cloning the full firmware repository. |
| `epd_dev.py` | Unified developer CLI covering the end-to-end `init`, `check`, `build`, `push`, `device-info`, `logs`, and `diag` workflow. |
| `exports.json` | Lightweight JSON snapshot extracted from firmware `main.elf` containing the `RTM_EXPORT` symbol table and the Blocked Private Memory Primitives (`PRIVATE_MEMORY_IMPORTS`) blocklist for offline symbol verification. |
| Stage B Streaming Preflight | Low-memory streaming ARM ELF32 relocation and symbol check (including `STB_WEAK` imports and required module entry points) performed by the on-device installer on staged `.so` files before stopping the currently running app version. |
| `.so` / `.so.nostrip` | `.so` is the stripped shared ELF module packaged inside `.sap`; `.so.nostrip` retains full DWARF debug symbols for offline GDB crash backtrace symbolication. |
| `epd_boot:` Banner | Single-line identity log emitted unidirectionally over UART on every boot (containing `target`, `variant`, `abi`, `build_id`, and `boot_session`), preserved even in `RELEASE_SLIM=1` builds. |
| Firmware Build Variants | Includes default `release` (runtime idle `LIGHT`, excluding all 32 platform MSH debug commands under `src/`), `DEBUG_CONSOLE=1` (`release-console`), `TEST_DEBUG=1` (`debug`, runtime idle `IDLE` to preserve instant UART wakeup), and `RELEASE_SLIM=1` (`release-slim`, stripping FinSH, assertions, and LVGL logging). |
| `svc` | MSH service debugging command entry point compiled into firmware only when `DEBUG_CONSOLE=1` or `TEST_DEBUG=1` is enabled. |
| Managed Background Service | Background worker and/or UI step task integrated with the platform service manager by exporting `epd_app_background`, coordinated uniformly through Sleep Locks, network wakeups, stop callbacks, and module reference counting. |
| Accounted Memory & Cold-State Checkpoint | Platform subsystem that tracks Dynamic App PSRAM usage across 7 scopes (`APP / PAGE / TASK / SERVICE / CLEANUP / SHARED / CREDIT`) alongside Resource Admission, while letting apps persist critical state into bounded Flash slots (16 × 4 KiB) via `epd_checkpoint_*` for restart and eviction recovery. |

## Related Documentation

- [Platform API Overview & Export Rules](api-reference.md)
- [System Architecture Overview](../architecture/architecture.md)
- [Daily Debugging & Build Variants](../troubleshooting/development-debugging.md)
