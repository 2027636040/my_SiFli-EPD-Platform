---
title: "Build Configuration & Partition Table"
description: "Kconfig overlay precedence, the 4 firmware build variants (including RELEASE_SLIM), ptab.json Flash/PSRAM/SRAM memory layouts, and app-profile build provenance."
---

# Build Configuration & Partition Table

The platform manages compile-time configuration through SiFli-SDK's SCons and Kconfig system, enforces Flash, PSRAM, and SRAM partition boundaries from `ptab.json`, and propagates build and target-board metadata to Dynamic Apps via `tools/app_profile.py`.

## 1. Kconfig Merge Order

During a build, SiFli-SDK's `ResolveBoardConfig` overlays the following configuration files in order, where later entries override earlier ones (subject to Kconfig dependency resolution), emitting `build_<board>/.config` and `rtconfig.h`:

| Order | Configuration File | Responsibility |
| --- | --- | --- |
| 1 | `boards/sf32lb57-epd-gyd7n6/hcpu/board.conf` | Board-level peripherals, pin drivers, and foundational hardware capabilities |
| 2 | `project/proj.conf` | Shared cross-board platform feature defaults |
| 3 | `project/<chip>/proj.conf` (when present) | Chip-series-specific configuration overrides |
| 4 | `project/sf32lb57-epd-gyd7n6_hcpu/proj.conf` | Complete target-board platform configuration (including `CONFIG_SOFTWARE_TX_MIX_ENABLE=y`, etc.) |
| 5 | `project/proj_release_slim.conf` (auto-overlaid only when `RELEASE_SLIM=1`) | Production slimming overrides: disables FinSH/MSH, RYM, verbose assertions, LVGL logs and assertions, memtrace, and ISR/float/thread-name ULOG extensions |

Commit persistent configuration changes to the `.conf` files above or `project/Kconfig.proj` — never hand-edit generated `rtconfig.h` inside the build directory.

## 2. Build Variant Matrix

[project/SConstruct](../../../project/SConstruct) defines a structured set of build variants and auxiliary flags:

| Command-Line Flag | Preprocessor Macros & Overlaid Config | `epd_boot` Variant Name | Runtime Idle Policy (System Sleep Always Uses `DEEP`) | Platform MSH Commands (`src/`) | Description |
| --- | --- | --- | --- | --- | --- |
| *(none)* | Default configuration | `release` | `PM_SLEEP_MODE_LIGHT` | Not compiled in | Standard release build; retains base RT-Thread FinSH (including board-level `touch_probe` and `wlan_sdio`) and the single-line `epd_boot:` banner. |
| `DEBUG_CONSOLE=1` | `EPD_DEBUG_CONSOLE=1` | `release-console` | `PM_SLEEP_MODE_LIGHT` | 28 compiled in | Shares the exact same `build_id` as `release` from the same commit; designed for investigating near-release issues. |
| `TEST_DEBUG=1` | `EPD_TEST_DEBUG` + `EPD_DEBUG_CONSOLE=1` | `debug` | `PM_SLEEP_MODE_IDLE` | 29 compiled in (adds `epd_touch_test`) | Shares the exact same `build_id` as `release` from the same commit; keeps UART RX continuously online during runtime idle for interactive serial sessions and automated hardware regression. |
| `RELEASE_SLIM=1` | `EPD_RELEASE_SLIM=1` + `proj_release_slim.conf` | `release-slim` | `PM_SLEEP_MODE_LIGHT` | FinSH/MSH completely removed | **Mutually exclusive** with `TEST_DEBUG=1` and `DEBUG_CONSOLE=1`; retains `rt_kprintf`, `ulog_output` (preserving `.sap` ABI v2 symbol compatibility), and the Bluetooth stack; disables `CONFIG_LV_USE_LOG` (`lv_log_add` unavailable). |
| `APP_RECOVERY=1` | `APP_RECOVERY=1` | Inherits primary variant | Inherits primary variant | Inherits primary variant | Forces entry into App Recovery Mode and blocks all Dynamic App loading so faulty `.sap` packages causing boot crashes can be uninstalled. |
| `INPUT_TEST=1` | `EPD_INPUT_TEST_ENABLED=1` | Inherits primary variant | Inherits primary variant | Adds `ui_pointer`, `mem_topology`, and `mem_blocks` when paired with `DEBUG_CONSOLE=1` / `TEST_DEBUG=1` (31 / 32 commands total) | Enables virtual touch injection, reader timing probes (`epd_reader_timing_wait_page`), and memory topology diagnostic commands (those 3 MSH commands remain gated behind `EPD_DEBUG_CONSOLE`). |

## 3. Physical Partition Table (`ptab.json`)

The target board's partition table [project/sf32lb57-epd-gyd7n6_hcpu/ptab.json](../../../project/sf32lb57-epd-gyd7n6_hcpu/ptab.json) defines application and platform partitions starting at offset `0x00020000`, while the first 128 KiB (`ftab` and `bootloader`) are reserved by SiFli-SDK for boot:

### Flash (`flash2`, Base `0x12000000`, Total 16 MiB)

| Partition | Offset | Start Address | Max Size | Tag / Purpose |
| --- | --- | --- | --- | --- |
| `ftab` / `bootloader` | `0x000000` / `0x010000` | `0x12000000` / `0x12010000` | 64 KiB each | SDK-reserved flash table and second-stage bootloader |
| `main:1` | `0x00020000` | `0x12020000` | `0x3B8000` (3,808 KiB) | `HCPU_FLASH_CODE` — HCPU main firmware code |
| `main:2` | `0x003D8000` | `0x123D8000` | `0x65E000` (6,520 KiB) | `BUILTIN_RESOURCE` — built-in firmware resources |
| `acpu` | `0x00A36000` | `0x12A36000` | `0x0E6000` (920 KiB) | `DFU_ACPU_FLASH` — ACPU compute firmware |
| `ble_store` | `0x00B1C000` | `0x12B1C000` | `0x004000` (16 KiB) | `KVDB_BLE_REGION` — Bluetooth bonding KVDB store |
| `wave_table` | `0x00B20000` | `0x12B20000` | `0x040000` (256 KiB) | `CUSTOM_EPD_WAVE_TABLE` — prebuilt e-paper waveform binary |
| `fs_root` | `0x00B60000` | `0x12B60000` | `0x460000` (4,480 KiB / 4.375 MiB) | `FS_REGION` — Internal Flash Volume (`4.375 MiB` LittleFS) |
| `dfu` | `0x00FC0000` | `0x12FC0000` | `0x040000` (256 KiB) | `DFU_LOADER` — standalone bare-metal TF-card DFU updater |

### PSRAM (`psram1`, Base `0x60000000`, Total 16 MiB)

| Offset | Max Size | Tag / Purpose |
| --- | --- | --- |
| `0x00000000` | `0x00D80000` (13.5 MiB) | `PSRAM_DATA` — HCPU application heap, relocated `.sap` module code, and image buffers |
| `0x00D80000` | `0x00280000` (2.5 MiB) | `ACPU_PSRAM` — ACPU compute heap and shared IPC exchange region |
| `0x00000000` | `0x00040000` (256 KiB) | `DFU_EXEC` — execution region reused exclusively in standalone bare-metal DFU mode |

### On-Chip SRAM (`hpsys_ram`, Base `0x20000000`)

| Offset | Max Size | Tag / Purpose |
| --- | --- | --- |
| `0x00000000` | `0x0006F700` (**445.75 KiB**) | `HCPU_RAM_DATA` — HCPU static `.data`/`.bss`, interrupt stacks, and core SRAM heap |
| `0x0006F700` | `0x00010000` (**64 KiB**) | `ACPU_RAM_DATA` — ACPU dedicated on-chip RAM |

## 4. Dual-Core Compute Configuration & `app-profile` Build Provenance

- Under the Multi-Core Heterogeneous Architecture (`HCPU` / `ACPU` / `LCPU`), enabling `EPD_COMPUTE_ACPU` causes the main build to compile `project/acpu/` automatically via `AddChildProj`, reading `project/compute-components.json` and `project/sf32lb57-epd-gyd7n6_hcpu/compute.json` to generate compute admission policies and dispatch tables.
- [tools/app_profile.py](../../../tools/app_profile.py) emits `app-profile.json` and `epd_app_profile.h` (defining `EPD_APP_BUILD_ID` and `EPD_APP_TARGET`) during firmware compilation:
  - `build_id` is a SHA-256 digest over the canonical profile JSON, incorporating `platform_commit`, `sdk_commit`, `sdk_changes`, `sdk_submodules`, compiler version, `module_cflags`/`ldflags`, `rtconfig.h`/`cconfig.h`, all public platform `.h` headers (`public_interface_files()`), and compute component descriptors (`release`, `DEBUG_CONSOLE=1`, and `TEST_DEBUG=1` on the same Git commit share an identical `build_id`; any new commit updates `build_id`).
  - Existing `.sap` Dynamic Apps remain installable and runnable across firmware upgrades whenever `abi == 2`, `target` matches, and Stage B Streaming Preflight symbol verification passes — literal `build_id` equality is not required.
  - Dynamic Apps inherit `rtconfig.h`, `cconfig.h`, `rtua.py`, `app-profile.json`, and `exports.json` (or `main.elf`) to guarantee standalone compilation with strict ABI and symbol alignment.

## Related Documentation

- [Firmware & App Build Guide](building.md)
- [Release Bundling & SDK Pairing](release.md)
- [Daily Debugging & Build Variants](../troubleshooting/development-debugging.md)
