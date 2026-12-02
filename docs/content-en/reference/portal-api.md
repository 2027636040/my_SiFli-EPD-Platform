---
title: "Device Portal HTTP API"
description: "HTTP protocol reference for authentication, device snapshots, app queries, .sap package upload/installation, and diagnostics served by the on-device Web Portal to both the browser UI and tools/epd_dev.py."
---

# Device Portal HTTP API

When connected to a LAN WLAN or running its built-in SoftAP hotspot (default address `http://192.168.169.1`), the device hosts the built-in Device Web Portal HTTP service (source: [portal_http.c](../../../src/services/portal/portal_http.c), [portal_package.c](../../../src/services/portal/portal_package.c)). The `push`, `device-info`, and `diag` subcommands of `tools/epd_dev.py` reuse the exact same authentication and endpoint protocol.

## Authentication, Sessions & Same-Origin Protection

- **Site-wide boundary checks**: Every request validates the `Host` header and verifies that the client IP belongs to the same subnet, rejecting cross-subnet access or forged host headers.
- **Login & setup exemptions**: Static assets, `GET /api/auth/status`, `POST /api/auth/setup`, and `POST /api/session` do not require a session Cookie (when unauthenticated they also waive `X-CSRF-Token` while still enforcing a same-origin `Origin` header; however, if the request already carries a valid `epd_session` Cookie, repeating `/api/session` or `/api/auth/setup` must also include `X-CSRF-Token`). All other `/api/*` requests must carry the `epd_session` Cookie issued at login, and all non-`GET` requests must additionally carry both a same-origin `Origin` header and `X-CSRF-Token`.
- **Session & rate-limit rules**:
  - Cookie attributes: `epd_session=<64-hex>; Path=/; HttpOnly; SameSite=Strict`;
  - Idle timeout of 30 minutes (`1800 s`), absolute timeout of 8 hours (`28800 s`), up to 16 concurrent active sessions;
  - `POST /api/auth/setup` expects `{"username", "password", "code"}`, where `code` is the 8-digit one-time setup code generated on the device screen (valid for 5 minutes);
  - Login and setup endpoints are rate-limited (5 requests/minute per IP, 10 requests/minute globally), returning HTTP `429` with a `Retry-After` header when exceeded.

### `POST /api/session`

Request headers: `Content-Type: application/json`, `Origin: http://<host>`

```json
{
  "username": "admin",
  "password": "your-portal-password"
}
```

Returns HTTP `200` on success, sets the session Cookie via `Set-Cookie: epd_session=...`, and returns a `csrf` token in the JSON response body for subsequent `POST`/`PUT`/`DELETE` requests to pass in `X-CSRF-Token`.

## Device Snapshot & App Queries

::: info Concurrency Mutual Exclusion
While the device is executing an app installation or uninstallation job (`app_installer_busy()`), `/api/info`, `/api/apps`, `/api/files`, `/api/file`, and `/api/folders` return HTTP **`409 Conflict`** so the single worker thread prioritizes `/api/package` status polling.
:::

### `GET /api/info`

Returns device identity, build metadata, hardware capabilities, dual-volume storage capacities, Wi-Fi state, and memory summary (`variant` is emitted only in the UART `epd_boot:` banner and is not returned by `/api/info`):

```json
{
  "name": "SiFli-EPD",
  "model": "sf32lb57-epd-gyd7n6",
  "target": "sf32lb57-epd-gyd7n6_hcpu",
  "build_id": "a1b2c3d4...",
  "abi": 2,
  "boot_session": "7f3a19c2",
  "sdk": "2.5",
  "version": "0.5.4-a1b2c3",
  "build_date": "2026-11-28",
  "mac": "AA:BB:CC:DD:EE:FF",
  "bluetooth": "AA:BB:CC:DD:EE:FE",
  "uptime": 42,
  "capabilities": ["wifi", "bt", "ai", "speech", "acpu_compute"],
  "display": { "width": 684, "height": 1216, "grays": 16 },
  "battery": { "percent": 86, "charging": false },
  "wifi": { "ssid": "Office-WiFi" },
  "storage": { "mounted": true, "total": 31914983424, "used": 104857600, "free": 31810125824, "busy": false },
  "volumes": {
    "flash": { "mounted": true, "total": 4587520, "used": 2105344, "free": 2482176, "busy": false },
    "sd": { "mounted": true, "total": 31914983424, "used": 104857600, "free": 31810125824, "busy": false }
  },
  "memory": [
    { "total": 456448, "available": 142336 },
    { "total": 14155776, "available": 8650752 }
  ],
  "addresses": ["192.168.169.1"]
}
```

Key fields and validation boundaries:
- `target`: **Pre-upload host check**. Before uploading, `epd_dev.py push` compares `/api/info.target` against `app.json.target` inside the `.sap` archive and aborts immediately on mismatch; the on-device installer also re-verifies `target` and rejects mismatches with `reason_code: "wrong_target"`.
- `abi`: **On-device package check** (currently fixed at `2`). `epd_dev.py push` does not block upload on `abi`; after upload, on-device `app_sap.c` validates `abi` and rejects mismatches with `reason_code: "incompatible_abi"`.
- `build_id`: **Firmware build provenance identifier** (used for crash symbolication and SDK pairing); installation compatibility does **not** require literal equality between the package's `build_id` and the device's `build_id`.
- `version` and `volume` (from `GET /api/apps?id=<app_id>`): **Pre-upload host check**. When updating an already-installed app, `epd_dev.py push` verifies that the destination volume matches the installed volume and that `manifest.version` is strictly greater than the installed version.
- `boot_session`: Random 8-character hex identifier generated on each boot, matching the UART `epd_boot:` banner 1:1.
- `uptime`: Reported in **minutes**; `battery.percent` may be `null` when battery telemetry is temporarily unavailable.
- `memory`: When the memory snapshot succeeds, returns a 2-element array (index `0` is SRAM, index `1` is PSRAM, each with `total` / `available`); if snapshot collection fails, the key is omitted rather than returning an empty array `[]`.
- `volumes.flash.free` / `volumes.sd.free`: Used to pre-check whether the destination volume has enough headroom for both the uploaded archive and `.app-install` staging (approximately `2 × sap_bytes + 16 KiB`; total capacity of the Internal Flash Volume is `4,587,520` bytes, i.e., `4.375 MiB`).

### `GET /api/apps` & `GET /api/apps?id=<app_id>`

- **List all apps (`GET /api/apps`)**: Enumerates metadata for installed Dynamic Apps across the Internal Flash Volume and mounted TF Card Volume (up to 32 apps per volume; excludes live runtime state as well as `sleep_cover`/`widgets` declarations):

```json
{
  "apps": [
    {
      "id": "books",
      "name": "Bookshelf",
      "version": 116,
      "data_version": 1,
      "volume": "sd",
      "build_id": "a1b2c3d4...",
      "background": false,
      "settings": false,
      "lockscreen": false
    }
  ]
}
```

- **Query a single app (`GET /api/apps?id=<app_id>`)**: `app_id` must match `^[a-z0-9_]{1,7}$` (otherwise HTTP `400` is returned). Returns `{"installed": true, "id": ..., "name": ..., "version": ..., "data_version": ..., "volume": "flash"|"sd", "build_id": ...}` when installed (omitting `background`/`settings`/`lockscreen`), or `{"installed": false, "id": "<app_id>"}` when not installed.

## `.sap` Upload & Install Polling

### `PUT /api/package?upload=<hex_id>&volume=<0|1>`

- `upload`: Client-generated 32-character hexadecimal upload ID (e.g., `secrets.token_hex(16)`).
- `volume`: `0` for the Internal Flash Volume, `1` for the TF Card Volume.
- Request body: `Content-Type: application/octet-stream` with a mandatory `Content-Length` header (max 1 GiB; missing returns `400`, exceeding limit returns `413`), streaming the raw `.sap` bytes directly.
- Returns HTTP `202` when a new job is accepted, or HTTP `200` on an idempotent replay matching the same `upload`, `volume`, and `Content-Length` (parameter mismatches or another concurrent upload in progress return `409`).

### `GET /api/package?upload=<hex_id>`

Polls installation progress and terminal status (the device maintains **1 active job + 8 retained PSRAM history slots**):

```json
{
  "upload": "9f8e7d6c...",
  "state": "failed",
  "phase": "Verifying",
  "reason_code": "missing_import",
  "missing_symbol": "epd_custom_helper",
  "code_committed": false,
  "data_pending_recovery": false,
  "message": "This firmware is missing an API required by the app.",
  "completed_bytes": 0,
  "total_bytes": 0,
  "uploaded_bytes": 49152,
  "upload_bytes": 49152,
  "cleanup_pending": false,
  "cleanup_failed": false,
  "cleanup_error": "",
  "cleanup_errno": 0,
  "cleanup_path": "",
  "cleanup_volume": 1,
  "cleanup_session": 3
}
```

| Field | Meaning |
| --- | --- |
| `upload` | The queried upload job ID. |
| `state` | `"pending"` (in progress), `"done"` (committed successfully), or `"failed"` (failed). |
| `phase` | `"uploading"` / `"preparing"` during upload staging; once handed off to the installer, emits localized UI strings via `epd_get_str(...)` (e.g., `"Checking"`, `"Verifying"`, `"Copying"`, `"Cleaning up"`, or `"检查中"`, `"校验中"`, `"复制中"`, `"清理中"` when the device locale is Chinese). **For UI display only — automation scripts and programmatic branching must rely on `state` and `reason_code`.** |
| `reason_code` | Stable ASCII machine-readable reason code; see the [Installer Error Code Dictionary](../troubleshooting/troubleshooting.md#2-installer-error-code-dictionary-reason_code) for the complete list and remediation steps. |
| `missing_symbol` | Exact missing or blocked symbol name (up to 47 bytes) when `reason_code == "missing_import"`. |
| `code_committed` | Boolean indicating whether the new app version's code has already been atomically committed to its live directory. |
| `data_pending_recovery` | Boolean; `true` when `code_committed == true` but final data-directory publication did not finish — the device automatically completes data recovery on the next catalog scan or app launch. |
| `uploaded_bytes` / `upload_bytes` | Bytes received so far and total `.sap` upload size in bytes. |
| `cleanup_*` | Post-install temporary `.sap` file cleanup diagnostics (`cleanup_pending`, `cleanup_failed`, `cleanup_error` with values `""` / `"unlink_failed"` / `"worker_unavailable"` / `"storage_unavailable"` / `"session_changed"`, `cleanup_errno`, `cleanup_path`, `cleanup_volume`, `cleanup_session`). |

#### History Record Expired (HTTP `404`)

If a polled job has aged out past the 8-entry retained history window or the device has rebooted, the endpoint returns HTTP `404` with an explicit JSON payload:

```json
{
  "error": "result_expired",
  "message": "安装记录已过期或不存在，请通过 /api/apps 查询当前已安装版本。"
}
```

Note: `portal_http.c` emits the hardcoded UTF-8 Chinese `message` above regardless of UI locale (meaning *"Install record expired or not found; query currently installed versions via `/api/apps`"*). Clients (including `epd_dev.py push`) must branch strictly on HTTP `404` and `"error": "result_expired"` rather than human-facing `message` text, falling back to `GET /api/apps?id=<app_id>` and comparing `version` to confirm whether installation succeeded.

## Home Layout Backup & Restore Endpoints

### `GET /api/layout/backup`

Exports the persisted home-screen grid, folders, widgets, and Dock layout file `/flash/system/home_layout.bin` (requires an authenticated session Cookie):
- Returns HTTP `200`, `Content-Type: application/octet-stream`, and `Content-Disposition: attachment; filename="home_layout.bin"` on success;
- Returns HTTP `404` (`{"error":"not_found",...}`) if no custom layout has been saved yet, or HTTP `503` if Flash is temporarily unavailable.

### `POST /api/layout/restore`

Uploads a raw binary `home_layout.bin` backup to restore the home-screen layout (requires session Cookie, same-origin `Origin`, and `X-CSRF-Token`):
- Request body is the raw binary layout record (byte length must match the record header + `ui_home_layout_t` exactly, capped at 16 KiB);
- The server strictly validates magic `0x324C4D48` (`"HML2"`), version `2`, byte length, CRC32, and `ui_home_layout_valid()` before atomically replacing `/flash/system/home_layout.bin` and refreshing the home screen;
- Returns HTTP `200` `{"restored": true, "bytes": <N>}` on success, `400` (`invalid_request` / `invalid_layout`) on malformed input, `500` (`storage_error`) on write failure, or `503` when storage is unavailable.

## Other Device Management Endpoints Overview

| Path | Method | Purpose |
| --- | --- | --- |
| `/api/auth/status`, `/api/auth/setup` | `GET` / `POST` | Query Portal account initialization state and configure the administrator password on first use (requires the 8-digit setup code) |
| `/api/session`, `/api/logout` | `GET` / `POST` | Inspect current login session, sign in to obtain Cookie/CSRF token, or sign out |
| `/api/files`, `/api/file`, `/api/folders` | `GET` / `PUT` / `POST` / `DELETE` | Browse TF card directories, upload/download files, delete items, and create folders |
| `/api/fonts/status`, `/api/fonts/catalog` | `GET` | Query font service state, specific job progress (supports `?ticket=<N>`, returning `404 font_job_unavailable` once expired), and installed font catalog |
| `/api/font` | `PUT` | Stream-upload a `.ttf` font (`name=<basename.ttf>&storage=sd\|internal`, defaulting to `sd`, max 32 MiB per file) |
| `/api/fonts/select`, `/api/fonts/delete` | `POST` | Switch the preferred system/reading font or delete an external font (deleting the currently active/preferred font requires `"confirm_active": true`, otherwise returns `409 font_confirmation_required`) |
| `/api/layout/backup`, `/api/layout/restore` | `GET` / `POST` | Export and restore home-screen layout `home_layout.bin` (`HML2` v2 + CRC32 verification) |
| `/api/ai/config`, `/api/ai/config/job` | `GET` / `POST` | Query/update platform-managed AI service configuration and poll async save job status (API keys are never echoed in plaintext) |
| `/api/speech/config`, `/api/speech/config/job` | `GET` / `POST` | Query/update platform-managed speech service configuration and poll async save job status |
| `/api/settings`, `/api/settings/job` | `GET` / `POST` | Read/modify system device settings and poll async apply job status |

## Related Documentation

- [Device Connection & Web Management](../getting-started/device-management.md)
- [Daily Debugging & Build Variants](../troubleshooting/development-debugging.md)
- [Troubleshooting & Installer Error Codes](../troubleshooting/troubleshooting.md)
