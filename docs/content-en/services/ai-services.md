---
title: "AI Services"
description: "Integrate platform-managed AI services (platform/epd_ai.h) using device-managed credentials (no API key stored in the app): explicit user authorization, request budget preflight, streaming callbacks, web search, structured outputs, and tool calling."
---

# AI Services

Header: `#include "platform/epd_ai.h"` (source: [src/platform/epd_ai.h](../../../src/platform/epd_ai.h)).

The platform centrally manages AI provider endpoints, API keys, wire-protocol encoding (Responses / Chat Completions / Messages), TLS network transport, and per-application user authorization. Dynamic Apps (`.sap`, ABI v2) store zero secrets and focus purely on prompts, conversation history, streaming presentation, and application logic.

::: tip Minimal Runnable Template
Run `python tools/epd_dev.py init myai --template ai --dir "C:/work/myai"` to scaffold a complete **AI streaming summary + Content Board (`board`) summary publishing + TTS read-aloud** project (source: [docs/examples/ai_summary](../../examples/ai_summary/README.md)), or inspect the full multi-turn chat application in [modules/ai_demo](../../../modules/ai_demo).
:::

## 1. Initial On-Device Configuration & Authorization

1. Ensure the device is online and the system clock is accurate (clock skew causes HTTPS certificate validation to fail).
2. Open **Settings → Platform AI** in the [Device Web Portal](../getting-started/device-management.md) (or **Settings → AI & Speech Services → AI Services** on the device) to add a provider name, protocol, HTTPS endpoint, API key, and model ID, enable the corresponding model capabilities (text, streaming, tools, JSON/Schema, web search), save, and mark it as default.
3. Grant access to your application under **App Access Authorization**, or call `epd_ai_select_service(service)` from your application UI to prompt the user to authorize and select a model on the spot.

## 2. End-to-End Application Call Flow

### 1. UI Thread: Explicit Authorization & Sanitized Profile Discovery

- Call `epd_ai_select_service(owner)` to open the system authorization and model-picker sheet (alternatively, use `epd_ai_authorize_service()` / `epd_ai_authorization_poll()` to poll authorization status asynchronously).
- Call `epd_ai_profile_list(owner, profiles, EPD_AI_MAX_PROFILES, &count)` or `epd_ai_profile_get()` to read sanitized provider profiles (never exposing API keys), recording the user-selected `profiles[i].id` (passed as `req.profile_id`), `profiles[i].models[j].id` (passed as `req.model`), and `profiles[i].identity_revision`.

### 2. Managed Worker Thread: Request Budget Preflight & Streaming Execution

Both `epd_ai_request_measure()` and `epd_ai_perform()` **must be called from the worker thread owned by the Managed Background Service `owner`** (the platform validates caller thread identity):

```c
#define LOG_TAG "myai"
#include <rtdbg.h>
#include <string.h>
#include "platform/epd_ai.h"
#include "services/app_service.h"

typedef struct {
    epd_service_t *service;
    epd_ai_cancel_t cancel;
} my_state_t;

static bool on_ai_stream(const epd_ai_event_t *event, void *user)
{
    my_state_t *s = user;
    if (epd_service_cancelled(s->service)) {
        return false; /* Return false to cancel the in-flight streaming generation */
    }
    if (event->kind == EPD_AI_EVENT_TEXT && event->text && event->text_size) {
        /* Copy bounded text into mutex-guarded state and throttle UI refreshes via epd_service_ui_request(s->service, 150u) */
        /* Never touch LVGL, call epd_get_str(), or issue nested AI requests inside this callback */
    }
    return true;
}

static void run_prompt(epd_service_t *owner, my_state_t *s, const char *profile_id, const char *model)
{
    if (!epd_service_sleep_acquire(owner)) {
        return;
    }
    epd_ai_message_t msg = {
        .kind = EPD_AI_USER,
        .text = "Summarize the key points of this article in two sentences.",
        .text_size = strlen("Summarize the key points of this article in two sentences."),
    };
    epd_ai_request_t req = {
        .struct_size = sizeof(req),
        .version = EPD_AI_VERSION,
        .profile_id = profile_id,
        .model = model,
        .messages = &msg,
        .message_count = 1u,
        .max_output_tokens = 256u,
        .stream = true,
        .format = EPD_AI_FORMAT_TEXT,
    };

    /* 1. Preflight the encoded request size with the real wire encoder before transmitting */
    size_t encoded_bytes = 0;
    epd_ai_error_t err = epd_ai_request_measure(owner, &req, 0u, &encoded_bytes);
    if (err != EPD_AI_OK) {
        LOG_W("AI measure failed: %s", epd_ai_error_name(err));
        epd_service_sleep_release(owner);
        return;
    }

    /* 2. Execute the streaming request (call epd_ai_cancel(&s->cancel) from your epd_service_on_stop callback) */
    epd_ai_result_t result = { .struct_size = sizeof(result), .version = EPD_AI_VERSION };
    epd_ai_cancel_init(&s->cancel);
    err = epd_ai_perform(owner, &req, &s->cancel, on_ai_stream, s, &result);
    if (err != EPD_AI_OK) {
        LOG_W("AI perform failed: %s (http=%d stage=%s)",
              epd_ai_error_name(err), result.http_status,
              result.stage[0] ? result.stage : "none");
    }

    /* 3. Always release result buffers on both success and failure paths */
    epd_ai_result_clear(&result);
    epd_service_sleep_release(owner);
}
```

## 3. Web Search, Structured Outputs & Tool Calling

- **Web Search**: Requires the model to declare both `EPD_AI_CAP_WEB_SEARCH` and `EPD_AI_CAP_NATIVE`, and is supported only on the `EPD_AI_RESPONSES` and `EPD_AI_MESSAGES` protocols; set `web_search` (`uint64_t` flags) to a non-zero value in the request to enable it. In the streaming callback, `EPD_AI_EVENT_SEARCH_START` / `EPD_AI_EVENT_SEARCH_DONE` report search lifecycle transitions only (carrying no text payload), `EPD_AI_EVENT_SEARCH_ERROR` reports search error codes, and **retrieved source citations are formatted as Markdown links, delivered via `EPD_AI_EVENT_TEXT`, and merged into `result.text`**.
- **Structured Outputs**:
  - `EPD_AI_FORMAT_JSON`: Generic JSON object mode; **`schema_name` and `schema_json` must both be `NULL`** (otherwise `EPD_AI_INVALID` is returned), and the `EPD_AI_MESSAGES` protocol does not support this mode (returning `EPD_AI_UNSUPPORTED`);
  - `EPD_AI_FORMAT_SCHEMA`: Strict schema mode; **both** `schema_name` (≤ 64-character identifier) and `schema_json` must be supplied. Application code must still validate the returned JSON payload.
- **Native History Replay & Tool Execution**:
  - Persist `result.native` for replay as `EPD_AI_NATIVE_ASSISTANT` on subsequent turns **only** when `err == EPD_AI_OK && result.complete && result.replayable`; never append truncated or incomplete responses to native history;
  - The platform never executes tools automatically and never retries POST requests automatically. Wait until `epd_ai_perform()` returns completely, validate tool permissions and arguments in application code, preflight the next-turn request budget with `epd_ai_request_measure()`, and then execute the tool and return its output via `EPD_AI_TOOL_RESULT` + `call_id`.

## 4. Platform Capacity Limits

| Quota Item | Ceiling |
| --- | --- |
| Provider profiles / models per profile | Up to 8 profiles, up to 8 models per profile |
| Encoded request payload size | 128 KiB |
| Accumulated output text size | 64 KiB |
| Single SSE event or non-streaming response | 512 KiB |
| Native assistant replay record | 256 KiB |
| Per-tool argument size / tool count | 16 KiB / up to 8 tools |
| Shared AI service memory budget | 1,536 KiB |

## Related Documentation

- [AI Summary & TTS Example (`aisum`)](../../examples/ai_summary/README.md)
- [Speech Services](speech-services.md)
- [Application Lifecycle & Background Services](../development/application-lifecycle.md)
