---
title: "HTTPS Client Requests"
description: "Integrate the modules/common/http synchronous and streaming HTTPS client components in Dynamic App Managed Background Service worker threads, handling timeouts, cancellation, TLS verification, and response cleanup properly."
---

# HTTPS Client Requests

`modules/common/http` provides source-level components for synchronous whole-package HTTPS (`epd_http.h`) and chunked streaming HTTPS (`epd_http_stream.h`) in Dynamic Apps, reusing the platform's default upstream network route and mbedTLS certificate verification. For complete struct and field definitions, see [HTTPS Client API](../reference/api-http.md).

::: tip Evaluate Your Use Case First
- If you need LLM text chat / tool calling or speech recognition / synthesis, **do not write raw HTTPS requests by hand**—use the platform's managed service interfaces (using device-managed credentials so the app stores no API key): [AI Services](../services/ai-services.md) and [Speech Services](../services/speech-services.md).
- Integrate `modules/common/http` only when calling custom third-party HTTPS APIs (such as weather services or custom sync backends).
:::

## 1. Adding to Your App Build

- **In-tree apps (`modules/<id>/`)**: Add the following lines before `Return('objects')` in your app's `SConscript` (isolating object files via `variant_dir` and `duplicate=0` while adding `../common/http` to `CPPPATH`):
  ```python
  objects += SConscript(os.path.join(cwd, '..', 'common', 'http', 'SConscript'),
                        variant_dir=os.path.join(cwd, 'output', 'http'),
                        duplicate=0)
  ```
- **Standalone `epd-app-sdk` projects**: The Portable App SDK (`epd-app-sdk`) does not currently bundle `modules/common/http` sources; copy `modules/common/http/` from the repository into a subdirectory of your app project and include it in your `SConscript`.

The target firmware must have networking and mbedTLS enabled; symbol completeness is verified automatically during the `epd_dev.py build` import verification stage.

## 2. Performing Requests on a Managed Worker Thread

Calling `epd_http_perform()` on the UI thread is strictly prohibited. Always acquire a Sleep Lock inside your Managed Background Service's `run` worker thread first, issue the request, copy any fields needed for display into mutex-protected app state, and then wake the UI:

```c
#define LOG_TAG "myhttp"
#include <rtdbg.h>
#include "epd_http.h"
#include "services/app_service.h"
#include "services/net/network.h"

static bool cancelled_cb(void *user)
{
    return epd_service_cancelled((epd_service_t *)user);
}

static bool fetch_endpoint(epd_service_t *service, const char *host, const char *path)
{
    if (!network_ready() || !epd_service_sleep_acquire(service)) {
        return false;
    }

    epd_http_request_t req = {
        .host = host,           /* Bare hostname or IPv4 address, without https:// or port */
        .path = path,           /* Must start with '/' */
        .method = "GET",
        .timeout_ms = 20000u,
        .body_limit = 65536u,   /* Strongly recommended: always cap response size to protect PSRAM */
        .cancelled = cancelled_cb,
        .user = service,
    };
    epd_http_response_t resp = {0};

    bool transported = epd_http_perform(&req, &resp);
    bool ok = transported && resp.status >= 200 && resp.status < 300 && resp.body != NULL;
    if (ok) {
        /* Parse resp.body before freeing (length is resp.size; guaranteed trailing '\0') */
    } else {
        LOG_W("HTTPS error status=%d stage=%s detail=%d verify=0x%lx",
              resp.status, resp.stage ? resp.stage : "none",
              resp.detail, (unsigned long)resp.verify_flags);
    }

    epd_http_response_clear(&resp);
    epd_service_sleep_release(service);
    return ok;
}
```

## 3. POST Requests, Cancellation, Troubleshooting & Streaming Mode

- **POST & custom request headers**: Populate `method = "POST"`, `body`, `body_size`, and `headers` / `header_count` (such as `Content-Type` and `Authorization`); never manually pass transport-managed headers (`Host`, `Connection`, `Content-Length`, `Transfer-Encoding`) or unsupported `Expect` headers (streaming mode additionally rejects non-`identity` `Accept-Encoding` headers).
- **Cancellation & route changes**: `cancelled` is invoked at high frequency on the calling thread and should read a cancellation flag and return quickly; default-route requests automatically abort in-flight connections if a network switch causes `generation` to change (LAN-direct connections monitor interface address/link changes instead). Note that underlying DNS resolution is synchronous and blocking—cancellation takes effect immediately before or after DNS lookup, but cannot interrupt an active lookup mid-flight.
- **Common failure diagnostics**:
  - `verify_flags != 0`: First verify that the device's system date and time are accurate (clock skew causes certificate expiration checks to fail), then inspect the server's certificate chain and hostname.
  - `transported == true` with `status == 301/302`: The component does not follow redirects automatically; read the `Location` header as needed and decide whether to resend the request.
- **Chunked streaming consumption**: For large response bodies or SSE event streams, use `epd_http_stream_perform()` from `epd_http_stream.h`; see [HTTPS Client API](../reference/api-http.md#2-streaming-api-epd_http_streamh).

## Related Documentation

- [HTTPS Client API](../reference/api-http.md)
- [Network Services & Status Subscription](../services/wifi.md)
- [Shared Source Components](common-components.md)
