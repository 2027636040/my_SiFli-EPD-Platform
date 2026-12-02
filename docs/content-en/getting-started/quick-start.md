---
title: "App Development Quick Start"
description: "Initialize, build, verify symbols, and push a Dynamic App to a live device in 5 minutes using the portable epd-app-sdk and tools/epd_dev.py."
---

# App Development Quick Start

This tutorial is designed for **Dynamic App developers**. With the standalone Portable App SDK archive `epd-app-sdk-<board>.zip` and the unified CLI `tools/epd_dev.py`, you can scaffold, compile, validate, and install apps onto a physical device from any directory on your computer (including paths with spaces) without cloning the full platform repository or rebuilding the main firmware.

::: tip Need to modify low-level drivers or build the main firmware?
If your goal is to compile or flash the platform firmware or port to custom hardware, head to [Firmware Build & Initial Flash](getting-started.md).
:::

## Prerequisites

1. A SiFli SF32LB57 E-Ink device flashed with matching ABI v2 firmware, with a Device Web Portal account enabled over Wi-Fi or the device hotspot (default `192.168.169.1`; see [Device Connectivity & Web Portal](device-management.md)).
2. A matching native Windows `SiFli-SDK` toolchain installed and activated in your current shell (for installation steps, see [Firmware Build & Initial Flash — 1. Environment Setup](getting-started.md#1-environment-setup); `sdk-manifest.json` in the extracted SDK root records the exact `sdk_commit` and `compiler` version for verification):

```powershell
$SdkRoot = "C:/SiFli-SDK"
. "$SdkRoot/export.ps1"
Get-Command python,scons,arm-none-eabi-gcc,arm-none-eabi-nm
```

3. Prepare the Portable App SDK archive `epd-app-sdk-sf32lb57-epd-gyd7n6_hcpu.zip` paired with your device firmware:
   - **Tagged firmware releases (recommended for external developers)**: Download the `epd-app-sdk-sf32lb57-epd-gyd7n6_hcpu.zip` matching your device `target` and `build_id` from [GitHub Releases](https://github.com/OpenSiFli/SiFli-EPD-Platform/releases) (or from the release bundle supplied alongside your device firmware), extract it anywhere, and verify `sdk-manifest.json`;
   - **Pre-release branches or local firmware builds**: Before a tagged GitHub Release is published (or when developing against a locally built firmware), **activate the toolchain above first**, confirm the HCPU firmware artifacts exist (building HCPU firmware in `project/` first if needed), and generate the sanitized SDK archive from the repository root (see [Release Bundling & SDK Pairing](../build/release.md)), or run the exact same `epd_dev.py` commands directly from the repository root:

```powershell
# Confirm paired HCPU firmware artifacts exist; if False, build HCPU firmware in project/ first per Firmware Build & Initial Flash
Test-Path project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf, project/build_sf32lb57-epd-gyd7n6_hcpu/app-profile.json

python tools/build_app_sdk.py `
  --firmware project/build_sf32lb57-epd-gyd7n6_hcpu `
  --output-zip outputs/epd-app-sdk-sf32lb57-epd-gyd7n6_hcpu.zip
```

## Step 1: Initialize an App Project from a Template

Run `epd_dev.py init` inside the extracted `epd-app-sdk` directory (or the platform repository root). Four official templates are available:

| `--template` | Included Capabilities | Best Suited For |
| --- | --- | --- |
| `hello` (default) | UI scaling, tap counter, subpage back navigation, multilingual strings, and Cold-State Checkpoint recovery | First project, lightweight interactive apps |
| `cfgdemo` | Managed async operations and `storage_record` persistence | Configuration and structured record I/O apps |
| `managed` | Shared images, managed async tasks, dynamic quota expansion, and cancellation settlement | Compute-heavy async and media apps |
| `ai` | Streaming AI summary using device-managed credentials (the app stores no API key), Content Board digest publishing, and TTS read-aloud | AI and speech integration apps |

Create an app with ID `myapp` (IDs must be 1–7 lowercase ASCII letters, digits, or underscores, and must not use the reserved names `all` / `none` / `Main` / `settings` / `files` / `portal`):

```powershell
python tools/epd_dev.py init myapp --template hello --name "My App" --dir "C:/work/my app"
```

The command copies the template sources, rewrites `app.json` and identifiers such as `EPD_APP_DEFINE("myapp")` consistently, and prints a structured JSON summary.

## Step 2: Run Static Checks, Build, and Package `.sap`

Run `epd_dev.py build` to complete three stages in a single pass: statically validate `app.json` / `i18n` / `exports.map`, compile `<id>.so` and verify every imported symbol against the paired firmware export list, and package the `.sap` archive (append `--compile-commands` to generate a complete compilation database for VS Code / clangd code navigation):

```powershell
python tools/epd_dev.py build --dir "C:/work/my app" --compile-commands
```

Upon completion, the build produces:
- `C:/work/my app/output/myapp.sap`: The standard Dynamic App package ready to install on the device;
- `C:/work/my app/output/myapp.so` and `myapp.so.nostrip`: The stripped shared module and the unstripped symbol binary for offline crash symbolication;
- `C:/work/my app/compile_commands.json` (written to the project root): Contains all mirrored platform and `SiFli-SDK` header search paths and compiler defines for IDE code intelligence.

To perform secondary offline verification in an environment without an ARM toolchain (such as community CI), run the command matching your working directory:

```powershell
# Option A: Inside an extracted standalone epd-app-sdk (uses bundled firmware/exports.json, zero toolchain required)
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports firmware/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu

# Option B: Inside the platform repository root (export JSON from main.elf on a build host first, then validate)
$ExportsJson = "outputs/exports.json"
python tools/check_app_imports.py export `
  --firmware project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf `
  --profile project/build_sf32lb57-epd-gyd7n6_hcpu/app-profile.json `
  --output $ExportsJson
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports $ExportsJson `
  --target sf32lb57-epd-gyd7n6_hcpu
```

## Step 3: Push and Install to the Device in One Command

Connect your computer to the same Wi-Fi network as the device, or join the hotspot hosted by the device (default address `192.168.169.1`), and run:

```powershell
python tools/epd_dev.py push "C:/work/my app/output/myapp.sap" `
  --host 192.168.169.1 `
  --volume sd `
  --user admin
```

- After you enter the Device Web Portal password interactively, the tool preflights the device `target`, free space on the target volume, and any installed version, then uploads the `.sap` and polls on-device Stage B Streaming Preflight (ELF32 symbol verification) and installation progress in real time.
- Pass `--volume flash` to install to the Internal Flash Volume (total Flash LittleFS capacity is `4.375 MiB`; prefer `--volume sd` for larger apps).
- If installation fails, the CLI prints structured `reason_code` and `missing_symbol` diagnostics that map directly to the [Installer Error Code Dictionary](../troubleshooting/troubleshooting.md#2-installer-error-code-dictionary-reason_code).

## Step 4: Verify on the Device and Inspect Logs

1. If you installed the app to the TF Card Volume, confirm loading TF card apps on the device on initial card insertion or handoff, then tap **My App** on the home screen to launch it.
2. Tap the **Count a tap** button to verify tap counting and display refresh, and tap **Open detail page** to verify subpage transitions and the top-left back button.
3. To stream UART logs without accidentally resetting the board, or to query installed app versions on the device:

```powershell
# Inspect the current target board, ABI, build_id, and installed app list on the device
python tools/epd_dev.py device-info --host 192.168.169.1 --user admin

# Stream UART logs safely (without toggling DTR/RTS)
python tools/epd_dev.py logs --port COM9
```

## Next Steps

- [Your First Dynamic App](../development/first-application.md): Dissect `app.json`, page message callbacks, UI scaling, and Cold-State Checkpoints line by line.
- [Core Platform Concepts](core-concepts.md): Understand `HCPU`/`ACPU` division of labor, storage volumes, and managed lifecycles.
- [Platform API Overview & Export Rules](../reference/api-reference.md): Browse public headers and the [Exported Symbols & Header Index](../reference/api-index.md).
- [Examples & Template Source Index](/en/guides/examples/): Study `ai_summary`, `managed_app`, and 10+ official Dynamic App codebases.
