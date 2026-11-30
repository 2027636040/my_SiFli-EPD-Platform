---
title: "HTTPS 客户端 API"
description: "modules/common/http 中 epd_http.h（整包同步）与 epd_http_stream.h（流式分块）的 HTTPS 客户端接口参考。"
---

# HTTPS 客户端 API

平台的 HTTPS 客户端以**公共源码组件**形式位于 [modules/common/http](../../../modules/common/http)（不是固件 `RTM_EXPORT` 导出表接口），包含两个头文件：

- `#include "epd_http.h"`（源码：[epd_http.h](../../../modules/common/http/epd_http.h)）：面向中小体积响应的**同步整包 HTTPS** 接口。
- `#include "epd_http_stream.h"`（源码：[epd_http_stream.h](../../../modules/common/http/epd_http_stream.h)）：面向 SSE / AI 流式输出或大响应体的**同步流式 HTTPS** 接口。

::: warning 构建集成前提
仓库内动态应用在 `SConscript` 中引入公共组件源码（务必通过 `variant_dir` 与 `duplicate=0` 隔离目标文件，避免污染共享源码目录）：
```python
objects += SConscript(os.path.join(cwd, '..', 'common', 'http', 'SConscript'),
                      variant_dir=os.path.join(cwd, 'output', 'http'),
                      duplicate=0)
```
当前独立 `epd-app-sdk` 未内置 `modules/common/http` 源码；在独立 SDK 工程中如需使用该组件，请将 `modules/common/http/` 复制到应用工程内并随应用一起编译。所有 HTTPS 请求均须在**后台工作线程**执行，禁止在 UI 线程调用。
:::

## 传输层硬约束

- **仅支持 HTTPS（TLS）**：`epd_http_core.c` 基于 mbedTLS 强制执行 `MBEDTLS_SSL_VERIFY_REQUIRED` 证书链校验与 SNI 主机名校验（结合平台内置根证书，以及 `platform/epd_tls_config.h` 提供的 `epd_tls_time` 校时与 PSRAM/硬件加密配置），不支持明文 HTTP。
- **支持的方法**：`"GET"`（或 `NULL`）与 `"POST"`。
- **不自动重定向、不自动重试、无连接池**：应用须自行处理 3xx/5xx 响应与退避重试。
- **托管请求头禁止手工传入**：`Host`、`Connection`、`Content-Length`、`Transfer-Encoding` 由传输层接管；不支持 `Expect`，任何含 CR/LF 注入的头部都会被拒绝。
- **响应头长度限制**：单行响应头/尾上限 4094 字节，合并头块上限 32768 字节。
- **DNS 解析特性**：底层 SDK DNS 解析为同步调用，取消与超时会在 DNS 前后立刻检查，但无法中断解析进行中的阻塞。

---

## 一、整包同步接口（`epd_http.h`）

### 数据结构

```c
typedef struct {
    const char *name;
    const char *value;
} epd_http_header_t;

typedef bool (*epd_http_cancelled_fn)(void *user);
typedef bool (*epd_http_header_fn)(void *user, const char *name, const char *value);

typedef struct {
    const char              *host;         /* 裸域名或 IPv4，禁止含 scheme/端口/斜杠 */
    const char              *path;         /* 以 '/' 开头的 origin-form 路径 */
    const char              *method;       /* "GET"（或 NULL）或 "POST" */
    const epd_http_header_t *headers;
    size_t                   header_count;
    const void              *body;
    size_t                   body_size;
    uint32_t                 timeout_ms;   /* 0 = 默认 30000 ms（总耗时） */
    size_t                   body_limit;   /* 0 = 无策略上限；同时约束线上与解压后大小 */
    epd_http_cancelled_fn    cancelled;    /* 返回 true 时中止请求 */
    void                    *user;         /* cancelled 与 on_header 共享上下文 */
    epd_http_header_fn       on_header;    /* 可选；返回 false 时中止请求 */
} epd_http_request_t;

typedef struct {
    int         status;       /* HTTP 状态码；收到状态行前失败为 0 */
    char       *body;         /* 成功时保证以 '\0' 结尾，分配自 EPD_APP_PSRAM */
    size_t      size;         /* 有效负载字节数（不含结尾 '\0'） */
    const char *stage;        /* 静态错误阶段字符串 */
    int         detail;       /* 底层 TLS/socket 或负 RT 错误码 */
    uint32_t    verify_flags; /* mbedTLS 证书校验位掩码 */
} epd_http_response_t;
```

### 函数签名

```c
bool epd_http_perform(const epd_http_request_t *request, epd_http_response_t *response);
void epd_http_response_clear(epd_http_response_t *response);
```

- 调用前将 `response` 零初始化（`epd_http_response_t resp = {0};`），复用或退出前**必须**调用 `epd_http_response_clear(&resp)` 释放 PSRAM 响应体（也可接管 `resp.body` 后自行 `epd_app_free()` 并置 `NULL`）。
- **返回 `true` 仅表示完整收到了 HTTP 响应**（包括 4xx/5xx），业务代码仍须检查 `resp.status`。
- 自动解码 `gzip` 响应并校验 CRC 与长度；EOF 界定响应体要求服务器正常发送 TLS `close_notify`。

### 整包同步示例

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
        /* 在此解析 resp.body（长度为 resp.size，已带 '\0'） */
    }
    epd_http_response_clear(&resp);
    return ok;
}
```

---

## 二、流式接口（`epd_http_stream.h`）

适用于流式事件（如 SSE）或无法一次性装入响应缓冲的场景。传输层强制发送 `Accept-Encoding: identity`，压缩响应会以 `stage = "content-encoding"` 失败；TLS 与传输缓冲严格分配于 PSRAM，不回退 SRAM。

### 关键常量、枚举与结构体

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

- `epd_http_stream_request_t` 与 `epd_http_stream_response_t` 均须填写 `struct_size` 和 `version = EPD_HTTP_STREAM_VERSION`。
- 支持非默认端口（`port`，`0` 默认 `443`）以及 5 个细分超时：`connect_timeout_ms`（默认 30 s）、`send_idle_timeout_ms`（默认 30 s）、`first_data_timeout_ms`（默认 90 s）、`idle_timeout_ms`（收到有效数据后启用，默认 60 s）、`total_timeout_ms`（默认 300 s，上限 900 s）。
- `on_sent(user)` 在请求头与请求体全部发送完毕后触发一次，调用方可立即释放大型请求体。
- `on_body(user, data, size, &valid_data)` 在调用线程同步执行，`data` 仅在回调期间有效；解析出有效协议事件后将 `*valid_data = true` 以切换至 `idle_timeout_ms`；返回 `EPD_HTTP_STREAM_COMPLETE` 将主动关闭连接。状态码 `>= 300` 的非 2xx 错误体同样送入 `on_body`，上限 4096 字节（超出时置 `response->error_body_truncated = true`、`stage = "http-error-body-limit"`，函数仍返回 `true`）。
- `epd_http_stream_response_t` 不持有动态内存，调用后应独立检查 `status`、`protocol_complete`、`http_complete`、`error_body_truncated` 与 `action`。

```c
bool epd_http_stream_perform(const epd_http_stream_request_t *request,
                             epd_http_stream_response_t *response);
```

## 相关文档

- [HTTPS 网络请求](../development/http-client.md)
- [网络状态与事件 API](api-network.md)
- [AI 服务](../services/ai-services.md)
