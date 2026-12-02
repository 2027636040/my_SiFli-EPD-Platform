---
title: "Firmware & App Build Guide"
description: "Build main platform firmware with SCons, compile Dynamic Apps and preinstalled filesystem images, package standalone epd-app-sdk bundles, create TF-card DFU updates, and import backups."
---

# Firmware & App Build Guide

This guide covers full platform firmware compilation, in-tree Dynamic App builds, standalone Portable App SDK (`epd-app-sdk`) generation, factory preinstalled filesystem image creation, and TF-card DFU update packaging. Run all in-tree commands from PowerShell in the `SiFli-EPD-Platform` root directory; the default target board is `sf32lb57-epd-gyd7n6_hcpu` (board directory: [boards/sf32lb57-epd-gyd7n6](../../../boards/sf32lb57-epd-gyd7n6)).

## Prerequisites & Environment Setup

| Task | Required Tools | Entry Point |
| --- | --- | --- |
| Build firmware & Dynamic Apps | SiFli-SDK bundled Python, SCons, Arm GNU Toolchain (Node.js is not needed when using existing PNG icons) | Repository root `scons` or `tools/epd_dev.py` |
| Validate `.sap` packages offline | Python 3 only (zero toolchain — no ARM GCC required) | `tools/check_community_sap.py` |
| Regenerate platform icons from SVG | Node.js 22.x, npm, and `sharp@0.34.4` | See [Images, Icons & Reader Fonts](../development/application-resources.md) |

For first-time setup, see [Firmware Build & First Flash](../getting-started/getting-started.md#1-environment-setup). Activate the SDK environment in every new terminal session, and re-run `prepare_build.py` whenever the SDK submodule, Python dependencies, or SD-card components change:

```powershell
git submodule update --init --recursive
. .\SiFli-SDK\export.ps1
python tools/prepare_build.py
```

## 1. Building Platform Firmware

Standard build command (default `release` variant without platform debug MSH commands):

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards -j8
```

Common build variants (see [Build Configuration & Partition Table](build-configuration.md#2-build-variant-matrix) for the full flag matrix):

```powershell
# Debug Console build (enables 28 platform MSH debug commands while keeping runtime LIGHT sleep and sharing the same build_id as release)
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards DEBUG_CONSOLE=1 -j8

# Serial Regression build (keeps UART RX online via runtime IDLE policy + enables 29 platform MSH debug commands)
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards TEST_DEBUG=1 -j8

# Slim Release build (overlays proj_release_slim.conf to strip FinSH/assertions/LVGL logs; mutually exclusive with the two debug flags above)
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards RELEASE_SLIM=1 -j8
```

Build artifacts are emitted under `project/build_sf32lb57-epd-gyd7n6_hcpu/`, including HCPU firmware (`main.elf`, `main.bin/ER_IROM1.bin`, `ER_IROM2.bin`), ACPU firmware (`acpu/acpu.bin`), boot images (`ftab/ftab.bin`, `bootloader/bootloader.bin`, `dfu/dfu.bin`), the Internal Flash Volume image (`fs_root.bin`), `app-profile.json`, `epd_app_profile.h`, and flashing scripts.

## 2. Building Dynamic Apps (Two Workflows)

### Workflow A: Using `epd_dev.py` (In-Tree & Standalone `epd-app-sdk`)

Third-party and external Dynamic App projects should use [tools/epd_dev.py](../../../tools/epd_dev.py), which supports arbitrary directories (including paths with spaces), one-step compilation, import validation, PNG-to-EZIP icon conversion, `.sap` packaging, and IDE `compile_commands.json` generation:

```powershell
# Scaffold a new app project
python tools/epd_dev.py init myapp --template hello --dir "C:/work/my app"

# Compile, validate imports, package .sap, and generate clangd compile_commands.json
python tools/epd_dev.py build --dir "C:/work/my app" --compile-commands

# Run zero-toolchain offline .sap verification (passing exports.json requires no ARM GCC; main.elf is also accepted in-tree)
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports path/to/epd-app-sdk/firmware/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu

# Push and install wirelessly over the Device Web Portal
python tools/epd_dev.py push "C:/work/my app/output/myapp.sap" --host 192.168.169.1 --volume sd --user admin
```

To generate a standalone Portable App SDK (`epd-app-sdk`) bundle for external developers (including public headers, `firmware/exports.json`, templates, and JSON Schemas):

```powershell
python tools/build_app_sdk.py --firmware project/build_sf32lb57-epd-gyd7n6_hcpu
```

### Workflow B: Batch-Building Official In-Tree Apps (`scons -C modules`)

Once main firmware has been built at least once, you can batch-compile Dynamic Apps under `modules/`, emitting `.sap` packages into `project/build_<board>/app-packages/<id>.sap`:

```powershell
scons -C modules APPS=hello -j8
scons -C modules APPS=weather,books,notes -j8
scons -C modules APPS=all FIRMWARE=build_sf32lb57-epd-gyd7n6_hcpu -j8
```

You can also build specific Dynamic Apps alongside main firmware in a single command:

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards APPS=weather,books -j8
```

| Argument | Description |
| --- | --- |
| `APPS` | Comma-separated app IDs; `all` selects the 9 apps defined by `select_apps()` in `tools/native_apps.py`; omitting `APPS` or passing `none` skips app builds. |
| `FIRMWARE` | Paired firmware build directory name (relative to `project/`) or absolute path; defaults to `build_sf32lb57-epd-gyd7n6_hcpu`. |
| `WORDS_DICTIONARY` | Optional WDB dictionary path (relative or absolute, with a companion `<file>.wdb.json` report in the same folder; when omitted, automatically decompresses `modules/words/assets/dictionary/library.wdb.gz`). |

### Official App Set Matrix

| App | ID | Included in `APPS=all` / `PREINSTALL=all` | Eight-App Factory Preinstall |
| --- | --- | --- | --- |
| Bookshelf | `books` | Yes | Yes |
| Weather | `weather` | Yes | Yes |
| AI Chat | `ai_demo` | Yes | Yes |
| Content Board | `board` | Yes | Yes |
| Calendar | `calendr` | Yes | Yes |
| Gallery | `gallery` | Yes | Yes |
| Music | `music` | Yes | Yes |
| Notes | `notes` | Explicit ID required | Yes |
| Words | `words` | Yes | No |
| Touch Demo | `hello` | Yes | No |
| Network Demo / Config Demo | `netdemo`, `cfgdemo` | Explicit ID required | No |

## 3. Building Preinstalled Filesystem Images & Importing Backups

### Preinstalling Apps into `fs_root.bin`

```powershell
# Compile the specified apps, pack them into fs_root.bin, and add fs_root.bin to the flashing manifest
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards `
  PREINSTALL=books,weather,ai_demo,board,calendr,gallery,music,notes STORAGE_IMAGE=1 -j8
```

- `PREINSTALL` automatically compiles the listed apps and stages them into the `4.375 MiB` LittleFS Internal Flash Volume image; if `APPS` is also passed, the union of both lists is compiled while only `PREINSTALL` apps are embedded into `fs_root.bin`.
- **Important**: Flashing with `STORAGE_IMAGE=1` overwrites the device's Internal Flash Volume (the TF Card Volume `/sdcard` is unaffected). Omit `STORAGE_IMAGE=1` for routine firmware upgrades.
- On Windows, the LittleFS image tool encodes filenames using the system ANSI code page — keep preinstalled filenames pure ASCII (file contents may freely use UTF-8 text).

### Importing an Existing Filesystem Backup (`STORAGE_IMPORT`)

A backup directory must contain `migration.json` (`format: 1`, recording SHA-256 digests for all files under `flash/` plus the 16 KiB `ble.bin`), `ble.bin`, and `flash/`:

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards `
  STORAGE_IMPORT=C:/epd-backup PREINSTALL=weather -j8
```

`tools/lfs_image.py` verifies every SHA-256 digest, rebuilds `fs_root.bin` against the current partition layout, and registers both `fs_root.bin` and `ble.bin` in the flashing manifest (preinstalled apps never overwrite an app with the same ID already present in the imported backup).

## 4. Packaging TF-Card DFU Update Bundles

For PC-free on-device firmware updates via **"Settings → Firmware Update"**, package images from a single firmware build with `tools/package_dfu.py`:

```powershell
# Package HCPU main firmware and built-in resources
python tools/package_dfu.py --main --resources -o epd-update.zip

# Package main firmware, built-in resources, ACPU firmware, and panel waveform in one bundle
python tools/package_dfu.py --all -o epd-update-full.zip
```

Supported flags: `--main`, `--resources`, `--acpu`, `--waveform`, and `--all`. Copy the generated ZIP onto the TF Card Volume (`/sdcard`); once confirmed on-device, the system reboots into the standalone DFU loader to erase and program the selected partitions automatically. When migrating for the first time from a legacy partition layout without DFU support, flash the new `ftab`, `bootloader`, `main`, `acpu`, and `dfu` images together over serial first and erase the 8 KiB persistent DFU state region starting at `0x12FFE000`.

## 5. Host & On-Device Regression Testing

```powershell
# List all registered host test suites and risk mappings (tests/suites.json)
python tests/run.py --list

# Run only host suites affected by current local changes (seconds to ~1 minute)
python tests/run.py --changed

# Run quick or full host regression tiers (requires Visual Studio 2022 C++ tools and CMake; Linux ASan suites auto-detect WSL or run on Ubuntu CI)
python tests/run.py quick --jobs 2
python tests/run.py full --jobs 2

# V1.1 single-USB-C automated flash verification + epd_boot check + desktop smoke & performance baseline comparison (requires TEST_DEBUG=1 firmware built beforehand)
python tests/hardware/desktop_smoke.py --port COM9
```

## Related Documentation

- [Build Configuration & Partition Table](build-configuration.md)
- [Release Bundling & SDK Pairing](release.md)
- [App Development Quick Start](../getting-started/quick-start.md)
- [Crash Forensics & Symbolication](../troubleshooting/dynamic-app-debugging.md)
