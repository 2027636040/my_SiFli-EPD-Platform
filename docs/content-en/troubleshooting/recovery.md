---
title: "App Recovery Mode & Fault Isolation"
description: "Bypass Dynamic App loading via the console recovery flag or APP_RECOVERY=1 recovery firmware to safely uninstall faulty .sap packages when boot crashes block the home screen."
---

# App Recovery Mode & Fault Isolation

App Recovery Mode temporarily disables loading all Dynamic Apps when a faulty package — especially an auto-starting background service — causes repeated boot crashes. The device boots directly into the built-in **"Settings → Apps & Storage → App Uninstall"** screen (subpage titled **"App Management"**) so you can remove the offending app while preserving all user data and system settings intact.

::: info App Recovery Mode vs. Firmware Update (DFU)
- **App Recovery Mode (this page)**: Blocks `.sap` Dynamic App loading without reflashing partitions, used to uninstall a misbehaving Dynamic App.
- **Firmware Update (TF-Card DFU)**: Flashes a new platform firmware bundle from **"Settings → Firmware Update"**; see [Firmware & App Build Guide](../build/building.md#4-packaging-tf-card-dfu-update-bundles).
:::

App Recovery Mode intercepts all dynamic entry points and background service scans prior to `app_module_open()`, ensuring that a faulty module's `module_init`, `app_main`, and `epd_app_background` never execute.

## Method 1: Toggle Recovery via Debug Console (Requires `DEBUG_CONSOLE=1` / `TEST_DEBUG=1`)

::: warning Build Variant Prerequisite
The `recovery` MSH command is gated behind `#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)`. **Default `release` and `RELEASE_SLIM=1` firmware builds do not include this command**; if your device runs a production release build, skip directly to "Method 2: Flash `APP_RECOVERY=1` Recovery Firmware" below.
:::

Over UART1 (`1000000 8N1`) on a device running `TEST_DEBUG=1` or `DEBUG_CONSOLE=1` firmware, run:

```text
recovery status   # Inspect current-boot and next-boot recovery states
recovery on       # Boot into App Recovery Mode on the next restart
recovery off      # Restore normal Dynamic App loading on the next restart
```

Procedure:
1. Run `recovery on`, confirm the flag saved cleanly, and reboot the device manually.
2. On startup, the device opens the built-in Settings app automatically; navigate to **"Settings → Apps & Storage → App Uninstall"** (subpage **"App Management"**) and remove the faulty app.
3. Run `recovery off` over serial and reboot again to restore the normal Home launcher and Dynamic App loading.

### Persistent Flag & Status Fields

- The recovery flag is persisted at `/flash/system/recovery.bin` (CRC32-protected and saved via atomic file replacement), isolated from per-app data directories.
- `recovery status` fields: `current` (mode active for the current boot), `next` (persisted mode for the next boot), `forced=1` (running compile-time forced recovery firmware), and `load_result` (boot-time record load status).
- Recovery mode takes effect only during boot initialization; toggling `on` or `off` at runtime does not forcibly terminate pages or services that are already running. If `/flash/system/recovery.bin` is corrupted or unreadable, firmware fails safe by staying in App Recovery Mode.

## Method 2: Flash `APP_RECOVERY=1` Recovery Firmware (Works on All Variants & Instant Boot Crashes)

If a faulty background app crashes immediately at startup before you can enter serial commands, or if the device runs `release` / `RELEASE_SLIM=1` firmware without the `recovery` MSH command, build and flash a forced recovery firmware image:

1. Activate the SDK in the platform repository root and compile recovery firmware (omit `STORAGE_IMAGE=1`):

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards APP_RECOVERY=1 -j8
```

2. Flash the recovery firmware (**update code partitions only — never flash `fs_root.bin`**, so the Internal Flash Volume filesystem, settings, and app data remain completely untouched).
3. Once the device boots into built-in Settings, uninstall the faulty Dynamic App.
4. Rebuild without `APP_RECOVERY=1` (or reflash the original release firmware using its data-preserving `sftool_param_preserve_data.json` config) and reboot to return to normal operation.

::: tip Watch the Persistent Recovery Flag
`APP_RECOVERY=1` does not overwrite `/flash/system/recovery.bin`. If you previously ran `recovery on` via the debug console, remember to run `recovery off` before or after reflashing standard firmware to clear the persistent flag.
:::

## Related Documentation

- [Crash Forensics & Symbolication](dynamic-app-debugging.md)
- [Daily Debugging & Build Variants](development-debugging.md)
- [Application Runtime & Install Transactions](../architecture/application-runtime.md)
