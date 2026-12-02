---
title: "HTTPS Client API"
description: "HTTPS client API reference for epd_http.h (synchronous buffered) and epd_http_stream.h (synchronous chunked streaming) in modules/common/http."
---

# HTTPS Client API

The platform HTTPS client is provided as a **common source component** under [modules/common/http](../../../modules/common/http) (rather than exported through the firmware `RTM_EXPORT` symbol table) and exposes two headers:

- `#include "epd_http.h"` (source: [epd_http.h](../../../modules/common/http/epd_http.h)): **Synchronous buffered HTTPS** interface for small-to-medium response payloads.
- `#include "epd_http_stream.h"` (source: [epd_http_stream.h](../../../modules/common/http/epd_http_stream.h)): **Synchronous streaming HTTPS** interface for SSE, AI token streaming, or large response bodies.

::: warning Build Integration Prerequisites
In-tree Dynamic Apps pull in the common HTTP component via `SConscript` (always isolate object files with `variant_dir` and `duplicate=0` to avoid polluting shared source directories):
```python
objects += SConscript(os.path.join(cwd, '..', 'common', 'http', 'SConscript'),
                      variant_dir=os.path.join(cwd, 'output', 'http'),
                      duplicate=0)
```
The standalone Portable App SDK (`epd-app-sdk`) does not currently bundle `modules/common/http` sources; to use this component in a standalone SDK project, copy `modules/common/http/` into your application project directory and compile it alongside your app. All HTTPS requests must run on a **background worker thread** and are strictly forbidden on the UI thread.
:::

## Transport-Layer Hard Constraints

- **HTTPS (TLS) only**: `epd_http_core.c` enforces `MBEDTLS_SSL_VERIFY_REQUIRED` certificate-chain validation and SNI hostname verification via mbedTLS (backed by the platform's built-in root CA bundle plus `epd_tls_time` clock validation and PSRAM / hardware crypto configuration from `platform/epd_tls_config.h`); plaintext HTTP is not supported.
- **Supported methods**: `"GET"` (or `NULL`) and `"POST"`.
- **No automatic redirects, no automatic retries, no connection pooling**: Applications must handle 3xx/5xx responses and backoff retries themselves.
- **Managed request headers must not be supplied manually**: `Host`, `Connection`, `Content-Length`, and `Transfer-Encoding` are owned by the transport layer; `Expect` is unsupported, and any header containing CR/LF injection is rejected.
- **Response header size limits**: Up to 4094 bytes per single header/trailer line, and up to 32768 bytes for the combined header block.
- **DNS resolution behavior**: Underlying SDK DNS resolution is synchronous; cancellation and timeouts are checked immediately before and after DNS lookup, but cannot interrupt a blocking DNS query while in progress.

---

## 1. Synchronous Buffered API (`epd_http.h`)

### Data Structures

```c
typedef struct {
    const char *name;
    const char *value;
} epd_http_header_t;

typedef bool (*epd_http_cancelled_fn)(void *user);
typedef bool (*epd_http_header_fn)(void *user, const char *name, const char *value);

typedef struct {
    const char              *host;         /* Bare hostname or IPv4; must not contain scheme, port, or '/' */
    const char              *path;         /* Origin-form path starting with '/' */
    const char              *method;       /* "GET" (or NULL) or "POST" */
    const epd_http_header_t *headers;
    size_t                   header_count;
    const void              *body;
    size_t                   body_size;
    uint32_t                 timeout_ms;   /* 0 = default 30000 ms (total elapsed wall time) */
    size_t                   body_limit;   /* 0 = no policy cap; bounds both wire and decompressed size */
    epd_http_cancelled_fn    cancelled;    /* Aborts the request when returning true */
    void                    *user;         /* Shared context passed to cancelled and on_header */
    epd_http_header_fn       on_header;    /* Optional; aborts the request when returning false */
} epd_http_request_t;

typedef struct {
    int         status;       /* HTTP status code; 0 if failed before receiving the status line */
    char       *body;         /* Guaranteed '\0'-terminated on success, allocated from EPD_APP_PSRAM */
    size_t      size;         /* Payload byte length (excluding the trailing '\0') */
    const char *stage;        /* Static error-stage identifier string */
    int         detail;       /* Underlying TLS/socket code or negative RT-Thread error code */
    uint32_t    verify_flags; /* mbedTLS certificate verification bitmask */
} epd_http_response_t;
```

### Function Signatures

```c
bool epd_http_perform(const epd_http_request_t *request, epd_http_response_t *response);
void epd_http_response_clear(epd_http_response_t *response);
```

- Zero-initialize `response` before calling (`epd_http_response_t resp = {0};`), and **always** call `epd_http_response_clear(&resp)` before reusing or returning to release the PSRAM response body (alternatively, take ownership of `resp.body`, free it yourself with `epd_app_free()`, and set `resp.body = NULL`).
- **Returning `true` only indicates that a complete HTTP response was received** (including 4xx/5xx responses); application logic must still check `resp.status`.
- Automatically decompresses `gzip` responses with CRC and length verification; EOF-delimited response bodies require a clean TLS `close_notify` from the server.

### Synchronous Buffered Example

```c
#define LOG_TAG "httpdemo"
#include <rtdbg.h>
#include "epd_http.h"
#include "services/app_service.h"

static bool is_cancelled(void *user)
{
    return epd_service_cancelled((epd_service_t *)user);
}

bool fetch_json(epd_service_t *service)
{
    static const epd_http_header_t headers[] = {
        { "Accept", "application/json" }
    };
    epd_http_request_t req = {
        .host = "api.example.com",
        .path = "/v1/status",
        .method = "GET",
        .headers = headers,
        .header_count = 1u,
        .timeout_ms = 15000u,
        .body_limit = 65536u,
        .cancelled = is_cancelled,
        .user = service,
    };
    epd_http_response_t resp = {0};

    if (!epd_http_perform(&req, &resp)) {
        LOG_W("HTTPS failed stage=%s detail=%d verify=0x%lx",
              resp.stage ? resp.stage : "unknown", resp.detail,
              (unsigned long)resp.verify_flags);
        epd_http_response_clear(&resp);
        return false;
    }

    bool ok = (resp.status == 200 && resp.body != NULL);
    if (ok) {
        /* Parse resp.body here (resp.size bytes, '\0'-terminated) */
    }
    epd_http_response_clear(&resp);
    return ok;
}
```

---

## 2. Streaming API (`epd_http_stream.h`)

Designed for event streams (such as SSE) or payloads too large to buffer in memory at once. The transport layer forces `Accept-Encoding: identity` and fails compressed responses with `stage = "content-encoding"`; TLS and transport buffers are allocated strictly from PSRAM without falling back to SRAM.

### Key Constants, Enums & Structs

```c
#define EPD_HTTP_STREAM_VERSION          1u
#define EPD_HTTP_STREAM_ERROR_BODY_LIMIT 4096u
#define EPD_HTTP_STREAM_FIRST_BODY_DATA  0x00000001u

typedef enum {
    EPD_HTTP_STREAM_CONTINUE = 0,
    EPD_HTTP_STREAM_COMPLETE,
    EPD_HTTP_STREAM_CANCEL,
    EPD_HTTP_STREAM_ERROR
} epd_http_stream_action_t;

typedef epd_http_stream_action_t (*epd_http_stream_body_fn)(
    void *user, const unsigned char *data, size_t size, bool *valid_data);
```

- Both `epd_http_stream_request_t` and `epd_http_stream_response_t` must populate `struct_size` and `version = EPD_HTTP_STREAM_VERSION`.
- Supports non-default ports (`port`, where `0` defaults to `443`) and 5 granular timeouts: `connect_timeout_ms` (default 30 s), `send_idle_timeout_ms` (default 30 s), `first_data_timeout_ms` (default 90 s), `idle_timeout_ms` (activated once valid protocol data arrives, default 60 s), and `total_timeout_ms` (default 300 s, capped at 900 s).
- `on_sent(user)` fires once after all request headers and body bytes have been transmitted, allowing the caller to free large request payloads immediately.
- `on_body(user, data, size, &valid_data)` runs synchronously on the calling thread and `data` remains valid only during the callback; set `*valid_data = true` once a valid protocol event is parsed to transition from `first_data_timeout_ms` to `idle_timeout_ms`, and return `EPD_HTTP_STREAM_COMPLETE` to actively close the connection. Non-2xx error bodies (`status >= 300`) are also delivered through `on_body` up to 4096 bytes (if exceeded, `response->error_body_truncated = true` and `stage = "http-error-body-limit"` are set while the function still returns `true`).
- `epd_http_stream_response_t` owns no dynamic memory; inspect `status`, `protocol_complete`, `http_complete`, `error_body_truncated`, and `action` independently after the call returns.

```c
bool epd_http_stream_perform(const epd_http_stream_request_t *request,
                             epd_http_stream_response_t *response);
```

## Related Documentation

- [HTTPS Network Requests](../development/http-client.md)
- [Network Status & Event API](api-network.md)
- [AI Services](../services/ai-services.md)
