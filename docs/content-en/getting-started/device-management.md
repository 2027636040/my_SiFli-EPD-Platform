---
title: "Device Connectivity & Web Portal"
description: "Enable the Device Web Portal over LAN Wi-Fi or SoftAP, create management accounts, and push apps, manage files, or collect diagnostics via the web UI or tools/epd_dev.py CLI."
---

# Device Connectivity & Web Portal

The built-in Device Web Portal provides browser-based file management, `.sap` app installation, font import, AI/speech service configuration, and device status inspection. At the same time, the developer CLI `tools/epd_dev.py` reuses the exact same Portal HTTP protocol and account authentication for cable-free one-command package pushes and diagnostic exports.

::: tip End-User Daily Operations vs. Developer Management
For everyday on-device operations such as power controls, Screen Lock gestures, display settings, and frontlight presets, see [Device User Guide](../user/user-guide.md); this page focuses on **network connectivity, Portal accounts, browser management, and CLI workflows**.
:::

## 1. Establish Network Connectivity

Both connection modes share the same Device Web Portal service and account store:

| Mode | How to Enable | Access URL | Notes |
| --- | --- | --- | --- |
| **LAN Wi-Fi** | Connect to a router under **Settings → Wireless & Connectivity → WLAN**; view the IP address or scan the QR code under **Wireless Transfer → Web Portal** | `http://<device-lan-ip>/` | Router-assigned IP (may change across reconnects); allows the device to access internet AI, speech, and weather services simultaneously. |
| **Device Hotspot (SoftAP)** | Turn on the hotspot under **Wireless Transfer** and connect your computer to the SSID and password shown on screen | `http://192.168.169.1/` | Ideal when no router is available; provides local browser and CLI access only and does not route internet traffic. |

## 2. Create & Manage Portal Accounts

Before using the Device Web Portal for the first time, complete one-time account initialization on the device:

1. On the device, open **Wireless Transfer → Web Account Management**, tap **Enable Initial Account Setup**, and note the one-time setup code shown on screen (valid for 5 minutes).
2. Open the device URL in your browser, fill in the username, password, password confirmation, and one-time setup code, then submit:
   - Username: 3–32 ASCII letters, digits, `_`, `.`, or `-`;
   - Password: 8–64 UTF-8 bytes.
3. Afterward, you can add accounts (up to 5 total), change passwords, or delete accounts from the on-device Web Account Management screen; saved passwords are never echoed back. Deleting an account immediately invalidates all of its active login sessions.

## 3. Developer CLI Workflow (`tools/epd_dev.py`)

Once a Portal account is set up, you can run your entire debug and deployment loop directly from the terminal without picking files in a browser or toggling USB card-reader mode (see [Device Portal HTTP API](../reference/portal-api.md) for the underlying HTTP specification):

```powershell
# 1. Query target board, ABI, build_id, free Flash/TF space, and all installed apps
python tools/epd_dev.py device-info --host 192.168.169.1 --user admin

# 2. Push and install .sap (preflights target/version/free space and streams Stage B preflight and install progress)
python tools/epd_dev.py push "C:/work/myapp/output/myapp.sap" `
  --host 192.168.169.1 `
  --volume sd `
  --user admin

# 3. Export a structured sanitized diagnostic JSON (filters sensitive JSON keys such as password/token/csrf/cookie/api_key; free-form text and raw UART logs are preserved verbatim, so review before public sharing)
python tools/epd_dev.py diag --host 192.168.169.1 --user admin --output diag.json
```

::: info Concurrency During App Installation
While the device is actively installing or uninstalling an app, the Portal returns HTTP `409` on `/api/info`, `/api/apps`, and file endpoints to prioritize installation progress polling; normal queries resume automatically as soon as the task finishes.
:::

## 4. Browser Management Features

### File & `.sap` App Management

- **Files page**: Browse TF Card Volume directories with drag-and-drop upload, folder creation, single-file or batch download, and batch deletion (unavailable when no TF card is mounted or while USB TF Card Reader mode is active).
- **Settings → App Installation**: Upload a `.sap` package and choose between the Internal Flash Volume and the TF Card Volume. After upload reaches 100%, the device still performs SHA-256 verification, Stage B Streaming Preflight (ELF32 symbol check), and atomic directory publication—the final task status is authoritative. On failure, inspect the returned reason message and cross-check the [Installer Error Code Dictionary](../troubleshooting/troubleshooting.md#2-installer-error-code-dictionary-reason_code).

### Fonts, Home Layout & Platform Services

- **Settings → Reading Fonts**: Upload static TrueType fonts (`.ttf`, up to 32 MiB per file) to the TF Card Volume (recommended) or Internal Flash Volume, and manage imported fonts. Uploaded fonts can be selected right away as reading fonts in Bookshelf, or installed as the global system font through System Settings.
- **Settings → Home Layout**: Export and restore the device's free-grid home layout, folders, widgets, and bottom Dock arrangement (`home_layout.bin`; magic bytes, format version, and CRC32 are strictly validated before restoration).
- **Settings → Platform AI / Speech Services**: Centrally configure providers, endpoints, API keys, models, default services, and per-app authorization. Credentials are managed exclusively by the platform so third-party Dynamic Apps never store API keys; see [AI Services](../services/ai-services.md) and [Speech Services](../services/speech-services.md).

## 5. USB TF Card Reader & Card Session Handoff

When transferring large batches of books, music tracks, or backup archives, enable USB mass-storage mode on the device under **Settings → Wireless & Connectivity → USB → TF Card Reader**:

1. Before exposing the card over USB, the platform safely stops tasks and open file handles using the TF Card Volume, then hands the card over to the host computer while keeping the Internal Flash Volume active for the device (ordinary Dynamic Apps are stopped and unloaded by default; only apps installed on Internal Flash with a single-root background service that export `bool epd_app_release_tf(epd_service_t *, uint32_t)` and confirm releasing all TF handles—such as Music—can stay running).
2. After copying finishes on your computer, **safely eject the removable drive on the host first**, then turn off the TF Card Reader toggle on the device.
3. The device remounts the TF card; confirm the prompt to load apps on the card, and TF card app icons become available on the home screen again.

Both physical card removal and USB card-reader handoffs increment `storage_card_session()`; see [App Storage & Persistence](../development/application-storage.md) for app-level session validation rules.

## Related Documentation

- [Device Portal HTTP API](../reference/portal-api.md)
- [App Development Quick Start](quick-start.md)
- [Daily Debugging & Build Variants](../troubleshooting/development-debugging.md)
- [Device User Guide](../user/user-guide.md)
