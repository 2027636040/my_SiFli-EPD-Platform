---
title: "SiFli-SDK Pinning & Board Bring-Up"
description: "SiFli-SDK submodule commit pinning, TinyTTF and software audio mixing integration, board directory layout, and PCB V1.1 hardware pinout reference."
---

# SiFli-SDK Pinning & Board Bring-Up

SiFli-EPD-Platform is built on **SiFli SDK v2.5**, pinning the SDK as a Git submodule at `SiFli-SDK/` and maintaining e-paper hardware and peripheral definitions inside an isolated project board tree (`boards/sf32lb57-epd-gyd7n6/`).

## 1. SDK Submodule Pinning & Synchronization

- `.gitmodules` tracks the paired SDK repository's `EPD` branch, while **the exact SDK revision used by builds is locked by the superproject's submodule commit SHA** (currently pinned to `b27a6e122926187587a0fa88e3cbee27bbcbb2d6`).
- After pulling updates in the main repository, always check out the exact recorded submodule commit (never pass `--remote` to pull unverified upstream commits):

```powershell
git pull --ff-only
git submodule update --init --recursive
. .\SiFli-SDK\export.ps1
python tools/prepare_build.py
```

`tools/prepare_build.py` strictly verifies that `SiFli-SDK/` `HEAD` matches the commit recorded by the superproject before preparing dependencies, preventing subtle link-time or runtime regressions caused by SDK drift.

## 2. Paired SDK Capabilities & Platform Responsibilities

Built atop upstream `release/v2.5`, the paired `EPD` SDK branch coordinates the following capabilities with the platform layer:

| Capability Domain | SiFli-SDK Layer Responsibility | Platform Layer Responsibility |
| --- | --- | --- |
| **Wireless Driver (`AIC8800D40-N`)** | Provides the WLAN driver library, Wi-Fi module firmware, and scan-cache fixes. | `src/services/net/` manages connection policy, SoftAP, Bluetooth PAN arbitration, and low-power wake coordination. |
| **TinyTTF Font Engine** | Preserves upstream public API compatibility while hardening file read/seek/allocation error propagation, purging stale size caches, and preventing partially rasterized glyphs from entering the cache. | `components/compute_reader_font/` enforces static TrueType (`glyf`) outline validation, glyph complexity bounds, and a strict `704 KiB` memory budget on the platform side (CFF outlines are not supported). |
| **Software Audio Mixing (`SOFTWARE_TX_MIX_ENABLE`)** | Enables multi-stream audio mixing with gain and saturation clamping when enabled; matches upstream single-stream behavior when disabled. | Target board `proj.conf` enables `CONFIG_SOFTWARE_TX_MIX_ENABLE=y` by default to mix music playback with touch feedback tones; per-stream volume scaling over Bluetooth A2DP should be verified on target firmware. |
| **`E0470A03` E-Paper HAL & Heap Diagnostics** | Provides low-level EPD timing scaffolding and memheap allocation-failure diagnostics. | `src/boards/epd_e0470a03_57x/` owns waveform table management, L8 bypass coalescing, the `85.4 Hz` Ring-LUT / `42 Hz` zero-DC animation pipeline with hot-rail fast stop, dynamic HV/VCOM rail keep-alive, and leading/trailing HOLD frame trimming. |
| **TLS Security & Hardware Crypto Acceleration** | `mbedtls_228` integrates SF32LB57 hardware TRNG (`HAL_RNG`), AES, SHA-1/SHA-256 acceleration, `-O2` GCM, and 18 built-in root CA certificates (DigiCert, GeoTrust, COMODO, Certum, etc.). | `src/platform/epd_tls_config.c` and `modules/common/http/` share platform clock checks and X.509 verification so Dynamic Apps do not need to bundle CA roots. |

## 3. Board Directory & Hardware Pinout Reference

The primary build target is `sf32lb57-epd-gyd7n6_hcpu`, defined under [boards/sf32lb57-epd-gyd7n6](../../../boards/sf32lb57-epd-gyd7n6) and discovered via SCons `--board_search_path=../boards` (or `$env:SIFLI_SDK_BOARD_SEARCH_PATH`).

| Hardware Subsystem | Reference Configuration (PCB V1.1) |
| --- | --- |
| **SoC & Memory** | SF32LB57GYD7N6; 16 MiB Flash, 16 MiB PSRAM (HCPU 13.5 MiB / ACPU 2.5 MiB), HCPU 445.75 KiB SRAM / ACPU 64 KiB SRAM. |
| **E-Paper Panel & PMIC** | `E0470A03` display (`684×1216`, 16-level grayscale); `TPS65185` EPD PMIC reporting power-good (`PG`) status over I²C. |
| **Battery & Fuel Gauge** | `505060` Li-Po cell (`2000 mAh`, `4.20 V` charge cutoff / `3.40 V` discharge cutoff) backed by a 101-point charge/discharge lookup curve (`0.1 mV` resolution) in `src/boards/battery/battery_table_505060.c`; `battery_epd.c` performs hardware 100% full-charge calibration when USB is present, the charger signals termination, and cell voltage is `>= 4100 mV`. |
| **Capacitive Touch (`FT5446`)** | I²C2 SCL `PA04`, SDA `PA03`, INT `PA02`, RST `PA01`, rail switch `PA05` (`CTP_3.3V`). |
| **TF Card Slot (`SDMMC2`)** | Card-detect on `PA51`, active-high `3.3 V` slot power switch on `PA52`; firmware powers the rail during probing and active mount sessions, and cuts power when the slot is empty or unmounted. |
| **Wireless, USB & Serial** | `AIC8800D40-N` Wi-Fi, LCPU Bluetooth (A2DP audio / PAN), CherryUSB native USB Mass Storage TF card reader, and `UART1` (`1000000 8N1`) for flashing and logs. |
| **Audio** | Speaker amplifier (`NS4150B` enabled via GPIO 54), PDM digital microphone, and Bluetooth audio output. |

## 4. Porting Checklist for New SF32LB57 Boards

When bringing up the platform on another SF32LB57 board variant, work through the following steps in order:
1. Create board-specific pinmux, peripheral init, and `board.conf` files under `boards/<new_board>/`, add matching `ptab.json`, `custom_mem_map.h`, `link.lds`, `proj.conf`, and `compute.json` under `project/<new_board>/`, and add the board name to the target allowlist in `project/SConstruct`.
2. Adapt panel resolution, waveform binaries, and power-rail sequencing under `src/boards/`, verifying that the `wave_table` partition is large enough for the new waveform binary.
3. Verify that all four build variants — default `release`, `DEBUG_CONSOLE=1`, `TEST_DEBUG=1`, and `RELEASE_SLIM=1` — compile cleanly within every partition ceiling.
4. Register the new board in `tools/build_release.py` (`BOARD_WAVEFORMS`) and `tools/package_dfu.py` (`BOARD`), then run `python tools/build_release.py` to validate partition bounds and emit a paired `epd-app-sdk-<new_board>.zip` (apps compiled with the new SDK carry the new `target` identifier, automatically preventing cross-board `.sap` installation mismatches).

## Related Documentation

- [Build Configuration & Partition Table](../build/build-configuration.md)
- [Extending Platform APIs & Exports](platform-development.md)
- [Firmware & App Build Guide](../build/building.md)
