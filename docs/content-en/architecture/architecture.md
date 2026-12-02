---
title: "System Architecture Overview"
---

# System Architecture Overview

SiFli EPD Platform is an embedded application platform purpose-built for SiFli SF32LB57 E-Ink devices. Centered around a **Multi-Core Heterogeneous Architecture**, **Dynamic App isolation**, **Accounted Memory governance**, and a low-latency **E-Ink Refresh Fast Path**, the platform enables both third-party and built-in capabilities to ship independently as `.sap` packages without reflashing the base firmware.

- **SoC & Multi-Core**: SF32LB57GYD7N6 (`HCPU` main application core + `ACPU` compute coprocessor core + `LCPU` low-power wireless core)
- **Software Foundation**: SiFli SDK 2.5.x, RT-Thread, LVGL 9, lwIP, LittleFS, CherryUSB
- **Display Panel**: 684 × 1216 E-Ink panel (portrait default view with dynamic landscape rotation)
- **Dynamic App ABI**: ABI v2, with the main firmware `main.elf` exporting public platform header APIs, RT-Thread/SDK primitives, and zero-bloat incremental runtime library symbols in `app_runtime_exports.c` via `RTMSymTab` (live counts and full symbol tables are single-sourced in the [Exported Symbols & Header Index](../reference/api-index.md))

::: tip Related Terminology
Unfamiliar with platform-specific terms or acronyms? Refer to [Glossary & Abbreviations](../reference/glossary.md) at any time.
:::

## System Layering

[![SiFli EPD Platform System Layering and Heterogeneous Collaboration](../../public/assets/system-architecture-en.svg)](../../public/assets/system-architecture-en.svg)

*Tip: On compact mobile screens, swipe horizontally inside the diagram box or pinch-to-zoom directly on the article page; on desktop and tablet browsers, you can also [open the full-size vector SVG in a new tab](../../public/assets/system-architecture-en.svg).*

| Layer | Primary Responsibilities | Core Source Directories |
| --- | --- | --- |
| Dynamic App Layer | Business applications independently installed, upgraded, and uninstalled as `.sap` packages (Bookshelf, Notes, Calendar, Content Board, Weather, AI Chat, Music, Gallery, Vocabulary, etc.) | `modules/<app_id>/` |
| Shared App Components | Source-level HTTP client, Markdown parser, shared image widgets, and reader view components reused on the app side | `modules/common/` |
| System UI & Runtime | Home launcher, status bar, Control/Notification Center, global IME, Dynamic App loader and Stage B Streaming Preflight installer, refresh and power coordination | `src/ui/` |
| Platform Services & Governance | Storage volume service, unified network arbitration, Device Web Portal control plane, audio mixing, AI/speech services, Accounted Memory, and Cold-State Checkpoints | `src/services/`, `src/platform/` |
| Compute Component Layer | Document conversion (v6), font rasterization (v3), chapter pagination (v6), image/SVG decoding (v1), reading index verification (v1), and HCPU-local L8 page composition (protocol `RR_VERSION=5` / component registration v4) | `components/compute_*`, `modules/books/compute/`, `modules/common/reader/`, `project/compute-components.json` |
| Board Support & SDK | E0470A03 panel driver and waveform tables, FT5446 touch controller, AIC8800D40-N Wi-Fi, Bluetooth protocol stack, LittleFS/FAT, and CherryUSB | `boards/`, `src/boards/`, `SiFli-SDK/` |

## Multi-Core Division of Labor

The platform assigns workloads across three processor cores according to latency sensitivity and compute profile:

| Core | Role | Typical Workloads |
| --- | --- | --- |
| **HCPU** (Main Application Processor) | User interaction, storage I/O, service governance, local page rasterization | UI thread handles touch/key input and LVGL screens; worker threads execute storage/network/Portal tasks and HCPU-local `epd/reader-render` L8/A8 composition; display thread drives L8 Direct Bypass writes and panel refresh waveforms |
| **ACPU** (Compute Coprocessor) | Heavyweight parsing, pagination, and decompression compute | `epd/reader-document` (v6, EPUB/MOBI/Markdown/TXT decompression and parsing), `epd/reader-font` (v3, TrueType metrics and A8 glyph rasterization), `epd/reader-layout` (v6, chapter pagination and line layout), `epd/reader-image-svg` (v1, PNG/JPEG/SVG decoding), `epd/reading-data` (v1, index and cache metadata verification) |
| **LCPU** (Low-Power Wireless Core) | Bluetooth protocol stack and low-power radio scheduling | Managed uniformly by SiFli SDK for Bluetooth scanning, link management, audio transport, and sleep coordination |

::: info Why Did Reader Rendering Move Back to HCPU-Local Execution?
An earlier architecture placed every reading stage on `ACPU`. Production profiling revealed that composing a single page of text requires dozens of small glyph blits; executing each step across cores incurred 50+ IPC round-trips and cache-coherency synchronization penalties per page. The current architecture executes the pure-L8 `epd/reader-render` component directly on `HCPU` (protocol `RR_VERSION=5` / component registration v4, with the 4 row-level hot functions `render_mono_row`, `render_l8_a8_row`, `render_gray4_row`, and `render_row` compiled at `-O2`), reducing single-page rasterization latency from ~250–550 ms to ~15–25 ms while keeping document parsing, font rasterization, chapter pagination, and image/SVG decoding on `ACPU`—achieving both low-latency page turns and main-core responsiveness.
:::

## Hardware Partitions & Memory Baseline

The storage and memory map for the target board `sf32lb57-epd-gyd7n6_hcpu` is defined in `project/sf32lb57-epd-gyd7n6_hcpu/ptab.json`.

### RAM & PSRAM Partitions

| Region | Base Address & Size | Purpose |
| --- | --- | --- |
| **HCPU SRAM** (`HCPU_RAM_DATA`) | `0x20000000` / 445.75 KiB (`0x6F700`) | Kernel objects, thread stacks, control blocks, and hardware DMA-constrained buffers |
| **ACPU SRAM** (`ACPU_RAM_DATA`) | `0x2006F700` / 64 KiB (`0x10000`) | ACPU firmware runtime data and low-latency state |
| **HCPU PSRAM** (`PSRAM_DATA`) | `0x60000000` / 13.5 MiB (`0xD80000`) | LVGL memory pool, Dynamic App code/heap, reading caches, network and audio buffers |
| **ACPU PSRAM** (`ACPU_PSRAM`) | `0x60D80000` / 2.5 MiB (`0x280000`) | ACPU compute component private workspaces and document/font/SVG decode heaps |
| **DFU Execution Overlay** (`DFU_EXEC`) | `0x60000000` / 256 KiB (`0x40000`) | Reuses the leading segment of PSRAM exclusively during the TF card DFU upgrade stage |

### 16 MiB Flash Partitions

| Partition | Start Address | Capacity Limit | Description |
| --- | --- | --- | --- |
| HCPU Main Firmware (`main:1`) | `0x12020000` | 3712 KiB | Main-core firmware code and exported symbol table |
| Built-in Read-Only Assets (`main:2`) | `0x123C0000` | 6552 KiB | Icons, built-in fonts (FTZ), web assets, and notification tones |
| ACPU Compute Firmware (`acpu`) | `0x12A26000` | 984 KiB | Coprocessor compute component image |
| Bluetooth Persistent Store (`ble_store`) | `0x12B1C000` | 16 KiB | Pairing bonds and link configuration KVDB |
| E-Ink Waveform Table (`wave_table`) | `0x12B20000` | 256 KiB | E0470A03 companion drive waveforms |
| Internal Filesystem (`fs_root`) | `0x12B60000` | 4.375 MiB | `/flash` Internal Flash Volume (LittleFS), storing system settings, apps, and internal data |
| TF Card DFU Bootloader (`dfu`) | `0x12FC0000` | 256 KiB | Offline upgrade loader and persistent state sectors |

## Core Architectural Pillars

### 1. Dynamic App Ecosystem & Portable App SDK

- **Independent Delivery with Zero Source Coupling**: External developers can initialize templates, run offline symbol verification, cross-compile, and push packages over HTTP within 5 minutes using `epd-app-sdk-<board>.zip` and `epd_dev.py`, without cloning the full firmware repository or SiFli-SDK.
- **Build Provenance `build_id` & Cross-Version Compatibility**: `tools/app_profile.py` computes a SHA-256 digest over the complete profile spanning `platform_commit`, `sdk_commit`, compiler toolchain and flags, `rtconfig.h`/`cconfig.h`, 56 public `.h` headers, and compute component interfaces (`release` and `DEBUG_CONSOLE=1` built from the same commit share an identical `build_id`). Across firmware upgrades, compatibility for existing `.sap` packages is guaranteed jointly by `abi == 2`, `target` matching, and Stage B symbol verification—exact `build_id` equality is not required.
- **Stage B Streaming Preflight**: Before stopping an existing installed app, the installer completes `target` verification, `.sap` SHA-256 integrity checks, ELF32 relocation symbol resolution (including weak-symbol checks and blocking 32 platform-internal accounting settlement and trusted-context primitives), and required entry-point verification. If preflight fails, the previously installed version remains completely uninterrupted.

See [App Runtime & Install Transactions](application-runtime.md) for details.

### 2. Accounted Memory Governance & Cold-State Recovery

- The platform provides a unified Accounted Memory allocator (`epd_memory_manager`) that tracks SRAM and PSRAM usage across `APP / PAGE / TASK / SERVICE / CLEANUP / SHARED / CREDIT` Memory Scopes, strictly enforcing a one-way **no PSRAM-to-SRAM fallback** isolation rule.
- `epd_resource` protects foreground apps through tiered Resource Admission headroom (reserving a 1 MiB platform safety margin for non-critical prefetching) and deterministic background service pressure reclamation.
- Beneath the runtime, Resident Cold State (`epd_cold_state`) maintains up to 16 bounded 4 KiB (`16×4 KiB`) persistent slots and exposes standardized Cold-State Checkpoint read/write APIs (`epd_checkpoint_*` in `epd_cold_runtime.h`) to Dynamic Apps, enabling lossless state restoration even after full module unloading or memory reclamation.

See [Memory Governance & Storage System](memory-storage.md) for details.

### 3. E-Ink Refresh Fast Path

Built atop a native 8-bit grayscale (`LV_COLOR_FORMAT_L8`) LVGL rendering pipeline, the platform introduces four key optimizations tailored to E-Ink physics:

1. **L8 Direct Bypass for Reader Frames**: Unoccluded large-area L8 reader frames (≥ 200,000 pixels / `≥200k px`) merge directly into the display driver's `mixed[]` framebuffer, bypassing conventional LVGL/EPIC composition redraws; when menus or popups occlude the page, the pipeline automatically falls back to native L8 + EPIC Render-List band rendering.
2. **Continuous Page-Turn `DU_FAST` + Automatic 16-Grayscale Crisp Settle**: Consecutive L8 page turns within 1150 ms switch to ultra-fast monochrome `DU_FAST` (`EPD_DRAW_MODE_FAST`, falling back to `INPUT_DU` at low temperatures `< 10°C`), then automatically issue a crisp 16-grayscale settle refresh after 1150 ms of inactivity; sliders and continuous animations route through `EPD_DRAW_MODE_A2` (`A2_ULTRA`) and the 85.4 Hz Ring-LUT Animation pipeline.
3. **Two-Tier Dynamic Power Keep-Alive (HV/VCOM Keep-Alive + TPS65185 Hot Standby)**: During rapid page-turn bursts, high-voltage rails are held dynamically (1250 ms / 250 ms / 0 ms) alongside a 150 ms VCOM keep-alive, working in concert with TPS65185 hot standby (~150 µA) to avoid repeated cold-start panel power-up delays.
4. **Lossless Leading & Trailing HOLD Phase Trimming**: Prior to submitting physical waveforms, the driver scans active grayscale transitions and trims both leading all-HOLD phases and redundant trailing HOLD phases (preserving only 1 mandatory trailing 0 V discharge HOLD phase).

See [Display Fast Path, Input & Scheduling](display-input.md) for details.

### 4. Firmware Build Variant Matrix

From a single codebase, the project supports 4 build variants, all emitting a structured `epd_boot:` boot banner for automated testing and field diagnostics:

| Build Variant | Build Flag | Typical Use Case |
| --- | --- | --- |
| `release` (default) | No extra flags | Production release; runtime normal idle uses `LIGHT` sleep (Wallpaper System Sleep uniformly uses `DEEP`), and `EPD_DEBUG_CONSOLE` gating strips all 32 platform MSH debug commands under `src/` (note: board-level `touch_probe` and wireless `wlan_sdio` are gated solely by `RT_USING_FINSH`) |
| `release-console` | `DEBUG_CONSOLE=1` | Preserves the runtime `LIGHT` idle policy and shares the exact `build_id` of a same-commit `release` build, while enabling 28 platform MSH debug commands (note: `epd_touch_test` requires `TEST_DEBUG=1`; `ui_pointer`, `mem_topology`, and `mem_blocks` require `INPUT_TEST=1`) |
| `debug` | `TEST_DEBUG=1` | Development and Automated Serial Testing; runtime normal idle uses `IDLE` sleep to keep UART RX online (Wallpaper System Sleep remains `DEEP`), enabling 29 debug commands and verbose logging (32 commands in total when combined with `INPUT_TEST=1`) |
| `release-slim` | `RELEASE_SLIM=1` | Flash-optimized production build; strips FinSH/MSH/RYM, assertions, and LVGL logging while retaining minimal ULOG (preserving `ulog_output` symbol compatibility) and `CONFIG_BT_FINSH` |

See [Build Configuration & Partition Table](../build/build-configuration.md) for details.

## Further Reading

**Subsystem Architecture**:
- [Reading Engine & Heterogeneous Compute](reading-architecture.md): Document conversion, font rasterization, pagination, and the HCPU-local composition pipeline
- [App Runtime & Install Transactions](application-runtime.md): Module loading, Stage B Streaming Preflight, Atomic Publish Transactions, and cross-volume recovery
- [Memory Governance & Storage System](memory-storage.md): SRAM/PSRAM budgets, Memory Scope accounting, Cold-State Checkpoints, and dual-volume media isolation
- [Display Fast Path, Input & Scheduling](display-input.md): 6 refresh modes, 85.4 Hz Ring-LUT Animation pipeline, L8 Direct Bypass, rapid page-turn crisp settle, HV/VCOM Keep-Alive, and landscape rotation
- [Power State Machine & Resume](power-architecture.md): Screen Lock, Foreground Standby, idle & deep sleep, and shutdown wallpaper fallback
- [Networking, Portal & Audio](network-audio.md): WLAN/PAN arbitration, Device Web Portal HTTP control plane, and software audio mixing

**Build & Interfaces**:
- [Build Configuration & Partition Table](../build/build-configuration.md): Build variants, partition layout, and release pairing
- [Platform API Overview & Export Rules](../reference/api-reference.md): Public C APIs and runtime library export boundaries
