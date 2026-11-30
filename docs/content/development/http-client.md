---
title: "HTTPS 网络请求"
description: "在动态应用受管后台线程中集成 modules/common/http 同步及流式 HTTPS 客户端组件，规范处理超时、取消、TLS 校验与响应释放。"
---

# HTTPS 网络请求

`modules/common/http` 提供面向动态应用的同步整包 HTTPS（`epd_http.h`）与流式分块 HTTPS（`epd_http_stream.h`）源码组件，复用平台默认上行网络与 mbedTLS 证书验证。完整结构体与字段定义见 [HTTPS 客户端 API](../reference/api-http.md)。

::: tip 优先判断需求类型
- 若需接入大模型文本对话/工具调用或语音识别/合成，**无需手写 HTTPS 请求**，请直接使用平台零密钥托管接口 [AI 服务](../services/ai-services.md) 与 [语音服务](../services/speech-services.md)。
- 仅在调用自定义第三方 HTTPS API（如天气服务、同步后端）时集成 `modules/common/http`。
:::

## 一、加入应用构建

- **仓内应用（`modules/<id>/`）**：在应用 `SConscript` 的 `Return('objects')` 之前加入（通过 `variant_dir` 与 `duplicate=0` 隔离目标文件，并将 `../common/http` 加入 `CPPPATH`）：
  ```python
  objects += SConscript(os.path.join(cwd, '..', 'common', 'http', 'SConscript'),
                        variant_dir=os.path.join(cwd, 'output', 'http'),
                        duplicate=0)
  ```
- **独立 `epd-app-sdk` 工程**：当前便携 SDK 未内含 `modules/common/http` 源码，请将仓库中的 `modules/common/http/` 复制到应用工程子目录并在 `SConscript` 引入。

目标固件须启用网络与 mbedTLS 支持，符号完整性会在 `epd_dev.py build` 导入校验阶段自动核对。

## 二、在受管工作线程中发起请求

严禁在 UI 线程调用 `epd_http_perform()`。请在受管后台服务的 `run` 线程中先持有休眠锁，再发起请求并把需要展示的字段复制到加锁业务状态后唤醒 UI：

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
        .host = host,           /* 裸域名或 IPv4，不含 https:// 与端口 */
        .path = path,           /* 必须以 '/' 开头 */
        .method = "GET",
        .timeout_ms = 20000u,
        .body_limit = 65536u,   /* 强烈建议始终设置响应上限保护 PSRAM */
        .cancelled = cancelled_cb,
        .user = service,
    };
    epd_http_response_t resp = {0};

    bool transported = epd_http_perform(&req, &resp);
    bool ok = transported && resp.status >= 200 && resp.status < 300 && resp.body != NULL;
    if (ok) {
        /* 在释放前解析 resp.body（长度为 resp.size，末尾保证含 '\0'） */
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

## 三、POST、取消、错误排查与流式模式

- **POST 与自定义请求头**：填充 `method = "POST"`、`body`、`body_size` 与 `headers` / `header_count`（如 `Content-Type`、`Authorization`）；切勿手动传入由传输层托管的 `Host`、`Connection`、`Content-Length`、`Transfer-Encoding` 或不支持的 `Expect`（流式模式下另拒绝非 `identity` 的 `Accept-Encoding`）。
- **取消与路由变化**：`cancelled` 在调用线程中高频回调，应快速读取取消标志返回；默认路由请求在网络切换导致 `generation` 变化时会自动中止在途连接（局域网直连则监控接口地址/链路变化）。注意底层 DNS 解析是同步阻塞的，取消会在 DNS 前后立刻生效但不能中断解析过程。
- **常见失败排查**：
  - `verify_flags != 0`：先核对设备系统日期时间是否准确（时间偏差会导致证书过期校验失败），再核对服务器证书链与主机名。
  - `transported == true` 但 `status == 301/302`：组件不自动跟随重定向，应用须按需读取 `Location` 头并决定是否重发。
- **流式分块消费**：大响应体或 SSE 事件流请使用 `epd_http_stream.h` 的 `epd_http_stream_perform()`，详见 [HTTPS 客户端 API](../reference/api-http.md#二流式接口epd_http_streamh)。

## 相关文档

- [HTTPS 客户端 API](../reference/api-http.md)
- [网络服务与状态订阅](../services/wifi.md)
- [公共源码组件](common-components.md)
