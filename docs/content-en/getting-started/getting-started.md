---
title: "Firmware Build & Initial Flash"
description: "For platform firmware developers: set up the SiFli-SDK environment on Windows, build a complete firmware image with a preinstalled demo app, and perform initial UART flashing and verification."
---

# Firmware Build & Initial Flash

This guide is written for **firmware and platform developers** who need to build the main firmware from source, customize board-level drivers, or assemble factory preinstalled images. The default target board is `sf32lb57-epd-gyd7n6_hcpu` (SF32LB57 SoC, 684×1216 E-Ink display, 16 MiB Flash, 16 MiB PSRAM, and TF card slot).

::: tip Only developing Dynamic Apps?
If your device already runs compatible platform firmware, skip building firmware and go straight to [App Development Quick Start](quick-start.md).
:::

## 1. Environment Setup

1. Install **Git** and **[uv](https://docs.astral.sh/uv/getting-started/installation/)** (used to manage the Python environment and dependencies pinned by the SDK):

```powershell
winget install --id=astral-sh.uv -e
```

2. Open a fresh PowerShell window and confirm `git --version` and `uv --version` work; clone the repository and change into its root directory (containing `src/`, `project/`, `modules/`, and `SiFli-SDK/`):

```powershell
git clone https://github.com/OpenSiFli/SiFli-EPD-Platform.git
Set-Location SiFli-EPD-Platform
git submodule update --init --recursive
```

3. Run the one-time SDK toolchain installer, activate the current terminal environment, and prepare project build dependencies:

```powershell
& .\SiFli-SDK\install.ps1
. .\SiFli-SDK\export.ps1
python tools/prepare_build.py
```

- You must re-run `. .\SiFli-SDK\export.ps1` in every new PowerShell terminal session.
- If PowerShell blocks script execution, run `Set-ExecutionPolicy -Scope Process Bypass` in the current window first.
- `prepare_build.py` verifies the pinned SDK commit, installs the font compression dependency `zopfli` via `uv`, builds the local TF card Conan package, and installs the components declared in `project/sf-pkg.yaml`; it prints `Build dependencies prepared.` on success.

4. Verify that all build tools are active:

```powershell
Get-Command python,scons,arm-none-eabi-gcc,sftool
$env:SIFLI_SDK
```

## 2. Build the Initial Firmware with a Preinstalled App

Run from the repository root:

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards PREINSTALL=store STORAGE_IMAGE=1 -j8
```

- `PREINSTALL=store` compiles App Store (`app-packages/store.sap`) alongside the firmware and preinstalls it into the internal filesystem image `fs_root.bin` (for the full eight-app factory preinstall, pass `PREINSTALL=books,weather,ai_demo,calendr,gallery,music,notes,store`).
- `STORAGE_IMAGE=1` adds `fs_root.bin` to the flash download manifest, which **overwrites the device's internal filesystem upon flashing** (TF card contents are unaffected). Omit `STORAGE_IMAGE=1` on subsequent firmware updates when you want to preserve on-device user data.
- If you want an interactive UART console during development (keeping UART RX online via `IDLE` sleep during normal runtime idle and enabling `EPD_DEBUG_CONSOLE`-gated platform MSH debug commands), append `TEST_DEBUG=1` to the command; see [Build Configuration & Partition Table](../build/build-configuration.md#2-build-variant-matrix) for variant differences.

Build artifacts are generated under `project/build_sf32lb57-epd-gyd7n6_hcpu/`. The first 128 KiB (`ftab` and `bootloader`) is reserved by the SDK for boot stages, and the remaining partitions are defined in [ptab.json](../../../project/sf32lb57-epd-gyd7n6_hcpu/ptab.json) starting at offset `0x00020000`:

| Image File | Flash Start Address | Purpose |
| --- | --- | --- |
| `ftab/ftab.bin` | `0x12000000` | Flash boot table (first 64 KiB reserved by SDK) |
| `bootloader/bootloader.bin` | `0x12010000` | Second-stage bootloader (second 64 KiB reserved by SDK) |
| `main.bin/ER_IROM1.bin` | `0x12020000` | `HCPU` main firmware code (`3,808 KiB`) |
| `main.bin/ER_IROM2.bin` | `0x123D8000` | Built-in shared firmware assets (`6,520 KiB`, including Wi-Fi module firmware and default system fonts) |
| `acpu/acpu.bin` | `0x12A36000` | `ACPU` companion compute firmware (`920 KiB`) |
| `epd_waveform.bin` | `0x12B20000` | Prebuilt panel waveform binary (`256 KiB`, tracked in-repo under `src/boards/epd_e0470a03_57x/waveform/`) |
| `fs_root.bin` | `0x12B60000` | `4.375 MiB` Internal Flash Volume LittleFS image (flashed when `STORAGE_IMAGE=1` is set) |
| `dfu/dfu.bin` | `0x12FC0000` | Bare-metal TF card DFU updater (`256 KiB`) |

::: info Paired Flashing & Reserved Regions
- `ER_IROM1.bin` and `ER_IROM2.bin` must always come from the exact same build.
- The 16 KiB region starting at `0x12B1C000` is the BLE bonding store (`ble_store`); standard UART flashing does not erase this region.
:::

## 3. Flash Over UART

1. Connect the board's UART1 port to your computer and note the newly added COM port number under "Ports (COM & LPT)" in Windows Device Manager (for example, `COM9`).
2. Close any serial terminal holding that COM port and launch the download script:

```powershell
& .\project\build_sf32lb57-epd-gyd7n6_hcpu\uart_download.bat
```

3. When prompted with `please input the serial port num:`, enter only the numeric port digits (such as `9`) and press Enter; if the downloader stays stuck waiting to connect, briefly press the hardware reset button on the board to re-initiate handshake.

## 4. First-Boot Verification

After flashing completes, reset the board and open the UART log viewer (`1000000 8N1`; use the DTR/RTS-safe CLI below so opening the port does not reset the board):

```powershell
python tools/epd_dev.py logs --port COM9 --filter epd_boot --timeout 15
```

Verification checklist:
1. **Verify the boot banner**: Confirm that UART outputs the single-line boot identity log:
   ```text
   epd_boot: target=sf32lb57-epd-gyd7n6_hcpu variant=release abi=2 build_id=<hash> boot_session=<hex8>
   ```
   (With the default `release` variant, the device enters `LIGHT` sleep during ordinary runtime idle and masks UART RX interrupts; to enter MSH commands interactively over UART at any time, build with `TEST_DEBUG=1`.)
2. **Verify the home screen and preinstalled app**: Confirm the E-Ink screen renders the main home screen, locate **App Store** (**应用商店** in Chinese UI) and tap to open it, and verify page rendering and the top-left back button.
3. **Verify TF card app loading**: Insert a TF card and confirm that the unlocked home screen prompts for confirmation before loading apps on the card, and that TF card app icons appear on the home screen only after confirmation.

## Next Steps

- [Device Connectivity & Web Portal](device-management.md): Configure Wi-Fi / SoftAP and Device Web Portal accounts for wireless file transfer and `epd_dev.py push`.
- [Firmware & App Build Guide](../build/building.md): Preinstall the full official app suite, generate a portable `epd-app-sdk`, and package TF card DFU update archives.
- [App Development Quick Start](quick-start.md): Build and ship your first Dynamic App.
