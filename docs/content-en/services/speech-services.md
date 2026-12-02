---
title: "Speech Services"
description: "Integrate system zero-code voice input, online automatic speech recognition (ASR), and streaming text-to-speech (TTS) sessions with capability probes, terminal event draining, and audio arbitration."
---

# Speech Services

Header: `#include "platform/epd_speech.h"` (source: [src/platform/epd_speech.h](../../../src/platform/epd_speech.h)).

The platform centrally manages speech provider accounts (Tencent Real-Time ASR V2 / Streaming TTS, Alibaba Fun-ASR / CosyVoice, and Doubao Speech Synthesis 2.0), credential storage, microphone capture, and audio output arbitration. Dynamic Apps (`.sap`, ABI v2) can reuse the system voice input panel with zero code, or actively open ASR / TTS sessions through `epd_speech.h`.

::: tip Minimal Runnable Template
Run `python tools/epd_dev.py init myai --template ai --dir "C:/work/myai"` to inspect a complete `epd_speech_capability` → `start` → `append` → `finish` → `poll` → `stop` TTS integration example (source: [docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c)).
:::

## 1. Configuring Speech Provider Accounts

1. Enter provider credentials on the device under **Settings → AI & Speech Services → Speech Services** (also reachable via **General & Time**) or in the [Device Web Portal](../getting-started/device-management.md) under **Settings → Speech Services** (alternatively, populate an account file based on [speech-services.example.json](../../public/speech-services.example.json) and import it from the TF Card Volume (`/sdcard`); note: Doubao supports TTS only, leave Alibaba Bailian `workspace` as `""` unless using a custom Beijing workspace, and Tencent requires AppID / SecretId / SecretKey).
2. Select default providers independently for voice input (ASR) and text-to-speech (TTS). Switching defaults affects new sessions only, whereas disabling or deleting an account immediately aborts any in-flight session using that account.

## 2. System Voice Input (Zero-Code `lv_textarea` Integration)

Standard `lv_textarea` widgets on a page are tracked automatically by the system: when the user taps the navigation-bar microphone icon or the voice key on the platform keyboard, the system pops up the voice input panel, displays live recognition drafts, inserts each finalized segment directly at the cursor, and fires `LV_EVENT_VALUE_CHANGED` (without auto-submitting messages).

| Activation Prerequisites | Panel Controls | Auto-Cancel Triggers |
| --- | --- | --- |
| The text area belongs to the active page, is visible and editable, is not in password mode, has no character whitelist restriction, uses `EPD_KEYBOARD_TEXT` with `voice = true`, and has no uncommitted Pinyin pre-edit | **Stop**: End recording and await final transcript;<br>**×**: Cancel and discard draft;<br>**Keyboard**: Finish recognition and return to keyboard | Navigating away from the page, Screen Lock, TF card removal, destruction of the text area, or reaching the **10-minute** single-session recording limit |

Custom text editors that need to reuse draft revision tracking and input binding logic can integrate the in-tree component `modules/common/input/speech_input.h`.

## 3. Active ASR / TTS Sessions from Dynamic Apps

Starting a speech session requires passing the application's registered Managed Background Service `owner` (`epd_service_t *`):

### 1. Probe Capability & Busy State First (`epd_speech_capability`)

```c
#define LOG_TAG "ttsdemo"
#include <rtdbg.h>
#include <stdio.h>
#include "platform/epd_speech.h"

static bool start_tts(epd_service_t *owner, const char *text, size_t len,
                      epd_speech_session_t *out_session)
{
    epd_speech_capability_t cap = {0};
    if (epd_speech_capability(EPD_SPEECH_TTS, &cap) != EPD_SPEECH_OK ||
        !cap.configured || cap.busy) {
        LOG_W("TTS unavailable (configured=%d busy=%d)", cap.configured, cap.busy);
        return false;
    }

    epd_speech_request_t req = {
        .struct_size = sizeof(req),
        .version = EPD_SPEECH_VERSION,
        .language = EPD_SPEECH_ZH_EN,
        .background = false,
    };
    snprintf(req.title, sizeof(req.title), "%s", "TTS Demo");

    epd_speech_session_t session = 0;
    epd_speech_error_t err = epd_speech_start(owner, EPD_SPEECH_TTS, &req, &session);
    if (err != EPD_SPEECH_OK) {
        LOG_W("epd_speech_start failed: %s", epd_speech_error_name(err));
        return false;
    }

    int accepted = epd_speech_append(owner, session, text, len);
    if (accepted == (int)len && epd_speech_finish(owner, session) == EPD_SPEECH_OK) {
        *out_session = session;
        return true;
    }

    epd_speech_stop(owner, session);
    /* Note: after stop(), the caller must still keep polling epd_speech_poll() until EPD_SPEECH_EVENT_TERMINAL is consumed */
    return false;
}
```

### 2. Single-Consumer Event Polling & Terminal Draining (Mandatory Contract)

Each `owner` must have only a single consumer (such as `ui_process` or a dedicated worker thread) polling `epd_speech_poll()` in a loop, and **every event retrieved must be paired with `epd_speech_event_release(&ev)`**:

::: danger Must Consume `EPD_SPEECH_EVENT_TERMINAL`
The speech core (`speech_core.c`) reclaims the global session slot **only** after the terminal event has been retrieved via `epd_speech_poll()` (`terminal_taken == true`) or the owning Managed Background Service stops. **Even after explicitly calling `epd_speech_stop()`—including error-recovery paths after `epd_speech_append()` or `epd_speech_finish()` fails—you must continue polling until `EPD_SPEECH_EVENT_TERMINAL` is consumed and released.** Stopping polling early leaves `epd_speech_capability()` reporting `cap.busy == true` system-wide until your application service stops. See the `tts_draining` pattern in [docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c) for the canonical implementation.
:::

```c
epd_speech_event_t ev;
while (epd_speech_poll(owner, &ev) == EPD_SPEECH_OK) {
    if (ev.kind == EPD_SPEECH_EVENT_TERMINAL) {
        if (ev.snapshot.error != EPD_SPEECH_OK) {
            LOG_W("speech ended with %s", epd_speech_error_name(ev.snapshot.error));
        }
        /* Global session slot is now reclaimable; clear local active / draining flags */
    }
    epd_speech_event_release(&ev);
}
```

### 3. Key Interface Behavior & Limits

| Interface / Constraint | Behavior |
| --- | --- |
| `epd_speech_append()` | Copies a complete UTF-8 prefix and returns the byte count accepted; the TTS text queue has a `16 KiB` total budget and a **`12 KiB`** backpressure high-water mark, returning `0` when backpressured or paused—retain the remaining bytes and resume writing upon receiving `EPD_SPEECH_EVENT_WRITABLE` (emitted once the queue drains to `≤ 8 KiB`) without blocking; negative return values are error codes. |
| `epd_speech_pause/resume/stop/cancel()` | All control operations are asynchronous. `pause` / `resume` **support TTS only** (calling them on ASR returns `EPD_SPEECH_UNSUPPORTED`); `pause` closes audio output while retaining in-memory PCM buffers (not persisted across reboot/shutdown). `stop` (`epd_speech_cancel()` is its alias) frees all buffers and invalidates the session handle permanently, **but you must still consume the terminal event via `epd_speech_poll()`** to clear global busy state. |
| `epd_speech_snapshot()` | Copies a session state snapshot (`submitted_samples` counts source samples fed into the output pipeline, not hardware speaker playback frames). |
| `EPD_SPEECH_ASR` | Recognition drafts overwrite in place keyed by `session` / `sentence` / `revision`—never append intermediate revisions repeatedly; single-session duration is capped at 10 minutes, finishing cleanly on timeout without auto-starting a new billed session. For offline audio file recording and deferred transcription, see `platform/epd_record.h`. |
| Concurrency & Budgets | At most 1 active ASR session and 1 active TTS session globally, with **recording prioritized over synthesis**; TTS enforces a 512-character per-clause ceiling, a `16 KiB` total text budget, and dual PCM slots totaling `4 MiB`. Speech sessions automatically manage Sleep Locks and coordinate pause/resume with music playback via media leases. |

For board-level microphone capture pipeline details (PDM1 `16 kHz` mono extraction) and audio mixing architecture, see [Network, Portal & Audio](../architecture/network-audio.md).

## Related Documentation

- [AI Summary & TTS Example (`aisum`)](../../examples/ai_summary/README.md)
- [AI Services](ai-services.md)
- [Touch UI, Input & System Integration](../development/touch-ui.md)
