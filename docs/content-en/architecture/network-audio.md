---
title: "Networking, Portal & Audio"
---

# Networking, Portal & Audio

Connectivity arbitration, the LAN management control plane, and the audio pipeline together form the platform's external interaction service layer. By encapsulating link selection, authentication, TLS verification, and audio mixing inside platform services, Dynamic Apps never need to manipulate lwIP netifs, Bluetooth protocol stacks, or hardware audio codecs directly.

## Unified Network Service, WLAN Management & TLS

The platform supports both Wi-Fi (AIC8800D40-N STA and SoftAP hotspot modes) and Bluetooth network tethering (BT PAN), with `src/services/net/network.c` publishing unified connectivity snapshots and state-change events upward:

- **Default Uplink Arbitration**: Whenever WLAN (`w0`) is connected with a valid uplink (including default gateway), the system routes traffic over WLAN first; it falls back automatically to BT PAN (`b0`) only when WLAN is unavailable and PAN is connected. SoftAP (`w1`, `192.168.169.1/24`) is dedicated exclusively to local Device Web Portal access and does not perform NAT forwarding.
- **Platform-Internal WLAN Management (`src/services/net/wlan_service.h`)**: Reserved strictly for internal firmware callers (never exported to Dynamic Apps), providing band selection (`wlan_service_set_band`), radio state queries (`wlan_service_radio_state` / `wlan_service_radio_status`), hotspot lifecycle control (`wlan_service_hotspot_start/start_ex/start_security/stop/deauth/clients`), and STA+AP concurrency management (`wlan_service_concurrent_start/stop`), while cutting Wi-Fi module power via `bsp_wifi_power.h` during Wallpaper System Sleep.
- **Decoupled Bluetooth Audio & BT PAN**: Standard Bluetooth pairing and audio links (such as streaming music to Bluetooth headphones) are managed independently of BT PAN network tethering—connecting a Bluetooth audio sink never requires a PAN handshake.
- **TLS Security Boundary**: mbedTLS integrates via `src/platform/epd_tls_config.h` and `epd_tls_time.c` with system wall-clock time, the PSRAM allocator, and SF32LB57 `HCPU` hardware AES/SHA accelerators, while `modules/common/http/epd_http_core.c` enforces X.509 certificate chain verification and SNI hostname matching against the platform's built-in root CA bundle.
- **Separation of Link Readiness & Service Reachability**: The network service reports only whether an underlying IP bearer is ready; AI, Weather, Speech, and SNTP time-sync services each remain responsible for remote endpoint reachability checks, credential validation, and domain-level error recovery.

For Dynamic App integration details, see [Network Service & Event Subscription](../services/wifi.md) and [Network Status & Event API](../reference/api-network.md).

## Device Web Portal Control Plane

The firmware embeds a lightweight HTTP Device Web Portal (reachable at default SoftAP address `192.168.169.1` or the device's LAN STA IP), serving simultaneously as the end-user browser management UI and the automated control plane for `epd_dev.py` developer workflows.

### Architecture & Security Boundaries

- **Session Authentication & CSRF Protection**: Both browser clients and the CLI authenticate with login credentials first to establish an expiring, rate-limited session cookie; every mutating request (upload, delete, install, layout restore, settings update) validates the session cookie, same-origin `Origin` header, and `X-CSRF-Token` to block unauthorized cross-site or LAN tampering.
- **Core REST Endpoints**:
  - `GET /api/info`: Returns board `target`, `abi`, `build_id`, `boot_session`, dual storage volume capacities, Wi-Fi state, and memory summary so `epd_dev.py device-info` can verify SDK/firmware pairing (note: build `variant` is emitted exclusively on the serial `epd_boot:` banner).
  - `GET /api/apps`: Lists installed Dynamic Apps (up to 32 per volume) with their target volume, version string, and manifest capability flags (excluding live runtime state).
  - `PUT /api/package` & `GET /api/package` status polling: Streams raw `.sap` bytes to initiate a Stage B Streaming Preflight install transaction. While the installer is busy, `/api/info`, `/api/apps`, `/api/files`, `/api/file`, `/api/folders`, and concurrent `PUT /api/package` requests return `409 Conflict` protection (`GET /api/package` status polling remains available throughout). Upon completion, returns a structured result containing `upload`, `reason_code`, `missing_symbol`, `code_committed`, `data_pending_recovery`, and `cleanup_*`; querying a handle evicted beyond the 8-entry retained history ring explicitly returns `404` with `result_expired`.
  - `GET /api/layout/backup` & `POST /api/layout/restore`: Exports and CRC-verifies restoration of the free-grid home launcher layout file `home_layout.bin` (`HML2` v2 + CRC32).
- **Unified Device Administration**: Beyond `.sap` package installation and launcher layout backup, the Device Web Portal centrally hosts TF Card Volume file management, external font import, system preferences, and AI/speech service credential provisioning (API keys stay inside protected platform storage so Dynamic Apps invoke AI/speech APIs with zero embedded secrets).

See [Device Portal HTTP API](../reference/portal-api.md) for the complete wire specification.

## Audio Architecture, Mixing & Media Leases

The audio subsystem governs speaker playback, Bluetooth audio output (streaming audio over **A2DP**, while **HFP** is used strictly for headset battery/status reporting and does not carry call/SCO voice audio), PDM microphone capture, and media session arbitration:

### Speaker Software Mixing & Speech Media Leases

The target board configuration (`project/sf32lb57-epd-gyd7n6_hcpu/proj.conf`) enables `CONFIG_SOFTWARE_TX_MIX_ENABLE=y` (paired with `MULTI_CLIENTS_AT_WORKING=1`), while strictly distinguishing **non-intrusive UI tone overlay** from **exclusive speech session preemption**:

- **UI & Notification Tone Mixing (Speaker)**: On the built-in speaker output path, while MP3/WAV/FLAC music plays in the background, foreground touch feedback clicks and notification chimes (`AUDIO_TYPE_LOCAL_RING` / `AUDIO_TYPE_NOTIFY`) mix seamlessly in software without interrupting music playback (note: `TWS_MIX_ENABLE` is not enabled, so the Bluetooth A2DP path does not mix system tones).
- **Speech Session Media Leases (TTS / ASR)**: Online TTS read-aloud and ASR voice recognition **never mix over background music**; instead, they acquire a media lease via `epd_media_lease_begin()` / `epd_media_lease_end()`, dispatching `EPD_MEDIA_PAUSE` to pause the active media app gracefully (while suppressing system tones during ASR capture) and automatically resuming music playback once the speech session finishes.
- **Four Volume Channels & Global Mute**: The platform maintains **4 volume channels** (`EPD_SOUND_MASTER` master volume plus master-scaled `MEDIA`, `NOTIFICATION`, and `TOUCH` channels) alongside a **single global mute switch** (`epd_sound_set_muted()`); notification and touch tones can be silenced individually either by selecting `EPD_TONE_NONE` or setting the respective channel volume to `0`. Output sink routing (built-in speaker ↔ Bluetooth A2DP) is handled centrally by the audio service.

### Microphone Capture, Compute Component Boundaries & Managed AI / Speech

- **PDM1 16 kHz Mono Capture**: The board microphone driver (`boards/sf32lb57-epd-gyd7n6/bsp_microphone.c`, `bsp_speech_profile.h`) samples PDM1 at 16 kHz and extracts mono channel `0` (`MIC1`) for online ASR streaming and PCM recording.
- **Audio Compute Component Policy**: On target board `project/sf32lb57-epd-gyd7n6_hcpu/compute.json`, `epd/helix-mp3`, `epd/flac`, and `epd/pcm` (v1) are enabled; `epd/anyka-3a` is **not enabled** (`allow_unvalidated: false`, corresponding to `EPD_SPEECH_USE_ANYKA = 0`), and `epd/opus` is not integrated, preserving `ACPU` compute cycles and its 2.5 MiB PSRAM workspace for e-book document parsing and font rasterization.
- **Managed Online AI & Speech Services**: Credentials for both AI services (`platform/epd_ai.h`) and speech services (`platform/epd_speech.h`, `platform/epd_record.h`) are stored centrally in protected platform configuration. **AI Services** enforce explicit per-app user authorization along with request budget and capability preflight checks; **Speech Services** admit registered managed services via capability and busy-state probes (`epd_speech_capability()`), while the system-wide voice input overlay is integrated directly into the UI shell (`src/ui/ui_voice_input.c`).

## Related Documentation

- [Device Portal HTTP API](../reference/portal-api.md)
- [Network Service & Event Subscription](../services/wifi.md)
- [AI Services](../services/ai-services.md)
- [Speech Services](../services/speech-services.md)
- [HTTPS Client Requests](../development/http-client.md)
