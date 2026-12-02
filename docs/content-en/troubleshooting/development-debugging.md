---
title: "Daily Debugging & Build Variants"
description: "Select the matching firmware build variant, verify the epd_boot startup banner, capture structured sanitized diagnostic bundles with epd_dev.py logs/diag, and troubleshoot daily build and runtime issues."
---

# Daily Debugging & Build Variants

Before investigating an issue, confirm both the **firmware build variant** running on the device and the lifecycle stage where the failure occurs (build, installation, boot, or runtime). Different build variants expose different serial wake policies and MSH debug command sets.

## 1. Firmware Build Variants & Debugging Capabilities

The platform supports four primary firmware build configurations (see [Build Configuration & Partition Table](../build/build-configuration.md) for full details):

| Build Variant | Build Flag | `variant` in `epd_boot` | Runtime Idle Policy & Serial RX (System Sleep Always Uses `DEEP`) | Platform MSH Debug Commands (`src/`) | Intended Use Case |
| --- | --- | --- | --- | --- | --- |
| Default Release | None | `release` | `LIGHT` (masks UART RX interrupts when idle) | **Not compiled in** (retains base RT-Thread commands plus `touch_probe`/`wlan_sdio`) | Daily operation, power consumption acceptance |
| Debug Console | `DEBUG_CONSOLE=1` | `release-console` | `LIGHT` (shares the same `build_id` as `release` from the same commit) | **28 compiled in** (`epd_touch_test` additionally requires `TEST_DEBUG=1`; `ui_pointer`, `mem_topology`, and `mem_blocks` additionally require `INPUT_TEST=1`; interactive only while the device is awake) | Reproducing near-release behavior and inspecting runtime statistics |
| Serial Regression | `TEST_DEBUG=1` | `debug` | `IDLE` (**keeps UART RX continuously online**) | **29 compiled in** (32 when combined with `INPUT_TEST=1`) | Automated serial regression tests, continuous interactive debugging |
| Slim Release | `RELEASE_SLIM=1` | `release-slim` | `LIGHT` | **Strips FinSH/MSH, assertions, and LVGL logs** | Flash-footprint-optimized production releases |

::: warning Why does typing `svc` or `recovery` over serial report command not found?
All 32 platform-specific MSH commands under `src/` (`svc`, `recovery`, `epd_pm_stats`, `epd_stats`, `epd_l8_stats`, `ui_state`, `ui_perf`, `epd_log`, `nav_app`, `mem_state`, `sys_font`, `sap_install`, `sys_sleep`, `sys_poweroff`, etc. — of which 3 additionally require `INPUT_TEST=1` and 1 additionally requires `TEST_DEBUG=1`) are gated behind `EPD_DEBUG_CONSOLE`. **Neither the default `release` firmware nor `RELEASE_SLIM=1` compiles in these commands**; build firmware with `TEST_DEBUG=1` or `DEBUG_CONSOLE=1` whenever interactive MSH diagnostics are needed.
:::

## 2. Step 1: Verify the Single-Line `epd_boot:` Startup Banner

Every build variant (including `RELEASE_SLIM=1`) prints a one-way single-line boot identity banner to UART1 (`1000000 8N1`) once system initialization completes:

```text
epd_boot: target=sf32lb57-epd-gyd7n6_hcpu variant=release abi=2 build_id=a1b2c3d4... boot_session=7f3a19c2
```

From this single line you can immediately verify:
- Whether `target` and `abi` match `app.json` inside your `.sap` Dynamic App package;
- Whether `variant` matches your current debugging expectations;
- Whether `build_id` matches the Portable App SDK (`epd-app-sdk`) or firmware tree used to compile your `.sap`;
- `boot_session`, which maps 1:1 to the value returned by Device Web Portal `GET /api/info` so you can tell whether an unexpected reboot occurred.

## 3. Recommended Tooling: `epd_dev.py` Logs, Device Info & Sanitized Diagnostics

### 1. Safely Tail Serial Logs (Without Triggering Reset)

Standard serial terminal apps often toggle DTR/RTS lines when opening a COM port, inadvertently resetting the board. Use `epd_dev.py logs` instead (which explicitly holds DTR/RTS inactive):

```powershell
# Stream all serial logs in real time (press Ctrl+C to exit)
python tools/epd_dev.py logs --port COM9

# Filter lines by keyword (e.g., inspect only boot banners or app logs)
python tools/epd_dev.py logs --port COM9 --filter epd_boot --timeout 15
```

### 2. Query Device Snapshots & Installed Apps Over the Network

Even on default `release` or `RELEASE_SLIM=1` firmware (without an interactive serial console), you can query full runtime status over the device SoftAP hotspot (default `192.168.169.1`) or LAN IP:

```powershell
python tools/epd_dev.py device-info --host 192.168.169.1 --user admin
```

This command calls Device Web Portal `GET /api/info` and `GET /api/apps`, printing the target board, ABI, `build_id`, free capacity on both storage volumes (Internal Flash Volume and TF Card Volume), and the version and host volume of every installed Dynamic App.

### 3. Export a Structured Sanitized Diagnostic Bundle

When reporting issues to maintainers or the community, use `epd_dev.py diag` to export a structured sanitized diagnostic bundle in JSON format. `sanitize_diag()` recursively filters sensitive keys in structured JSON (`password`, `secret`, `token`, `csrf`, `cookie`, `authorization`, `api_key`, `psk`, `credential`, etc.); **free-form strings and raw serial logs are preserved verbatim, so always review the report manually before sharing publicly to confirm that serial logs did not print private information**:

```powershell
# 1. Collect general Device Web Portal snapshot and installed-app diagnostics
python tools/epd_dev.py diag --host 192.168.169.1 --user admin --output diag.json

# 2. Optionally attach a specific install job's reason_code and missing_symbol by pasting the upload field from epd_dev.py push JSON output
$UploadId = Read-Host "Paste the 32-character hex upload ID printed by epd_dev.py push"
python tools/epd_dev.py diag --host 192.168.169.1 --user admin --upload $UploadId --output diag.json

# 3. Capture serial state alongside Portal diagnostics (passing --reboot reboots and captures the epd_boot banner under TEST_DEBUG=1 or awake DEBUG_CONSOLE=1; note that DEBUG_CONSOLE=1 enters LIGHT sleep when idle and masks UART RX)
python tools/epd_dev.py diag --host 192.168.169.1 --user admin --port COM9 --output diag.json
```

## 4. Debug Console Commands (`TEST_DEBUG=1` / `DEBUG_CONSOLE=1`)

When running `TEST_DEBUG=1` (serial RX always active) or `DEBUG_CONSOLE=1` (serial RX active while the screen is awake and not sleeping), you can run the following commands over UART1 (`1000000 8N1`):

```text
help              # List all commands compiled into the running firmware
list_thread       # Inspect thread states, priorities, and stack high-water marks
list_memheap      # Inspect SRAM and PSRAM memheap usage separately
free              # Quick memory summary
df                # Check mount status and free space on /flash and /sdcard
ifconfig          # Inspect network interfaces and IPv4 addresses
ui_state          # Inspect active foreground page, navigation stack, and render state
epd_stats         # Inspect e-paper refresh counts and waveform mode statistics
epd_l8_stats      # Inspect reader L8 bypass and rapid-page-turn sharpening statistics
epd_wave_tune     # Inspect/tune built-in DU_FAST / A2 waveform parameters (plus epd_fast_bench, epd_pipe_bench, hw_accel_bench benchmarks)
epd_pm_stats      # Inspect power states and sleep-lock hold statistics
battery_stats     # Inspect battery IRQ/USB/ADC sampling stats, voltage (mv), percentage (pct), and charge state (chg)
mem_state         # Inspect Accounted Memory scopes and resource budgets (mem_diag inspects underlying heap snapshots)
svc               # List built-in service command groups (sound/pan/font); svc <app> [args] forwards commands to a Dynamic App; svc pan status checks Bluetooth PAN
sap_recv          # Receive a .sap package over serial YMODEM (requires RT_USING_RYM)
sap_install       # Install a .sap from a local path (usage: sap_install <path.sap> <flash|sd>)
sys_font          # System font import, selection, and installation management (sys_font [import|select|install])
epd_dfu           # Trigger or inspect TF-card DFU update status
home_qa           # Home launcher layout QA helper (home_qa <edit|folder_demo|reset>)
epd_log verbose   # Temporarily elevate log verbosity (restore with epd_log normal)
recovery status   # Inspect the next-boot App Recovery Mode flag
```

::: tip Distinguish On-Chip SRAM from PSRAM
`list_memheap` lists multiple heaps. On-chip SRAM for HCPU totals `445.75 KiB` — never mistake free PSRAM capacity for available SRAM headroom. If you encounter stack overflows or tight SRAM usage, relocate large buffers and worker thread stacks to `EPD_APP_PSRAM` / `epd_thread_create_psram()`.
:::

## 5. Stage-by-Stage Troubleshooting Checklist

### Build Phase

| Symptom | Resolution |
| --- | --- |
| Cannot find `scons`, `arm-none-eabi-gcc`, or `SIFLI_SDK` | Re-run `. .\SiFli-SDK\export.ps1` in the current PowerShell session |
| Missing firmware profile (`app-profile.json` / `exports.json`) | Pass `epd_dev.py build --sdk <sdk-dir>`, or build the main firmware in-tree first and specify `FIRMWARE=` |
| `Unexported module imports` | Cross-check [Exported Symbols & Header Index](../reference/api-index.md) and `firmware/exports.json` to ensure no unexported firmware symbols are called |
| `Platform-private module imports` | Remove calls to Blocked Private Memory Primitives (listed under `private_blocked` in `exports.json`) |
| `Missing application entry symbols` | Verify that both `exports.map` and your C sources export `app_main` and `epd_app_info` (plus `epd_app_background` when `background: true`) |

### Install & Runtime Phase

- For installation failures, look up the error code directly in [Troubleshooting & Installer Error Codes](troubleshooting.md#2-installer-error-code-dictionary-reason_code).
- For hard faults, assertion failures, or system hangs, preserve live hardware state before following [Crash Forensics & Symbolication](dynamic-app-debugging.md) to dump SRAM/PSRAM and inspect the GDB core.
- If a faulty Dynamic App prevents reaching the home screen at boot, follow [App Recovery Mode & Fault Isolation](recovery.md) to uninstall the offending package.
- Never print plaintext Wi-Fi passwords, Device Web Portal credentials, AI/speech API keys, or full `Authorization` headers in logs.

## Related Documentation

- [Troubleshooting & Installer Error Codes](troubleshooting.md)
- [Crash Forensics & Symbolication](dynamic-app-debugging.md)
- [App Recovery Mode & Fault Isolation](recovery.md)
- [Device Web Portal HTTP API](../reference/portal-api.md)
