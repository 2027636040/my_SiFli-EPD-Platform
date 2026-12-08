---
title: "AI 服务"
description: "零密钥接入平台托管 AI 服务（platform/epd_ai.h）：显式授权、请求预算预检、流式回调、联网搜索、结构化输出与工具调用。"
---

# AI 服务

头文件：`#include "platform/epd_ai.h"`（源码：[src/platform/epd_ai.h](../../../src/platform/epd_ai.h)）。

平台统一托管 AI 服务商端点、API 密钥、协议编码（Responses / Chat Completions / Messages）、TLS 网络请求与应用级授权；动态应用无需保存任何密钥，只需专注于提示词、会话历史、流式展示与业务动作。

::: tip 最小可运行模板
可以直接通过 `python tools/epd_dev.py init myai --template ai --dir "C:/work/myai"` 创建完整的 **AI 流式摘要 + 平台摘要发布 + TTS 朗读** 示例（源码见 [docs/examples/ai_summary](../../examples/ai_summary/README.md)），也可参考完整聊天应用 [modules/ai_demo](../../../modules/ai_demo)。
:::

## 一、设备端首次配置与授权

1. 确保设备已连网且系统时间准确（时间偏差会导致 HTTPS 证书校验失败）。
2. 通过 [设备网页](../getting-started/device-management.md) 的 **“设置 → 平台 AI”**（或设备端 **“设置 → AI 与语音服务 → AI 服务”**）添加服务商名称、协议、HTTPS 端点、API 密钥与模型 ID，勾选对应模型能力（如文本、流式、工具、JSON/Schema、联网搜索），保存并设为默认项。
3. 在 **“应用访问授权”** 中为你的应用勾选授权，或在应用界面中通过 `epd_ai_select_service(service)` 引导用户当场完成授权。

## 二、应用端完整调用流程

### 1. UI 线程：显式授权与查询脱敏配置

- 调用 `epd_ai_select_service(owner)` 打开系统授权与模型选择页（也可使用 `epd_ai_authorize_service()` / `epd_ai_authorization_poll()` 异步查询授权状态）。
- 调用 `epd_ai_profile_list(owner, profiles, EPD_AI_MAX_PROFILES, &count)` 或 `epd_ai_profile_get()` 读取脱敏服务列表（不含 API 密钥），记录用户选定的 `profiles[i].id`（请求时填入 `req.profile_id`）、`profiles[i].models[j].id`（请求时填入 `req.model`）与 `profiles[i].identity_revision`。

### 2. 受管工作线程：请求预算预检与流式调用

`epd_ai_request_measure()` 与 `epd_ai_perform()` **必须在受管服务 `owner` 对应的工作线程中调用**（平台校验线程身份）：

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
        return false; /* 返回 false 请求取消本次流式生成 */
    }
    if (event->kind == EPD_AI_EVENT_TEXT && event->text && event->text_size) {
        /* 仅复制有限文本到加锁状态，并通过 epd_service_ui_request(s->service, 150u) 节流刷新 UI */
        /* 严禁在此回调访问 LVGL、调用 epd_get_str() 或嵌套发起请求 */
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
        .text = "用两句话概括本文要点。",
        .text_size = strlen("用两句话概括本文要点。"),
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

    /* 1. 使用真实编码器预检请求大小，避免超限才发包 */
    size_t encoded_bytes = 0;
    epd_ai_error_t err = epd_ai_request_measure(owner, &req, 0u, &encoded_bytes);
    if (err != EPD_AI_OK) {
        LOG_W("AI measure failed: %s", epd_ai_error_name(err));
        epd_service_sleep_release(owner);
        return;
    }

    /* 2. 执行流式请求（在 epd_service_on_stop 回调中调用 epd_ai_cancel(&s->cancel)） */
    epd_ai_result_t result = { .struct_size = sizeof(result), .version = EPD_AI_VERSION };
    epd_ai_cancel_init(&s->cancel);
    err = epd_ai_perform(owner, &req, &s->cancel, on_ai_stream, s, &result);
    if (err != EPD_AI_OK) {
        LOG_W("AI perform failed: %s (http=%d stage=%s)",
              epd_ai_error_name(err), result.http_status,
              result.stage[0] ? result.stage : "none");
    }

    /* 3. 成功与失败路径均必须释放结果资源 */
    epd_ai_result_clear(&result);
    epd_service_sleep_release(owner);
}
```

## 三、联网搜索、结构化输出与工具调用

- **联网搜索**：要求模型同时声明 `EPD_AI_CAP_WEB_SEARCH` 与 `EPD_AI_CAP_NATIVE`，且仅支持 `EPD_AI_RESPONSES` 与 `EPD_AI_MESSAGES` 协议；请求中将 `web_search`（`uint64_t` 标志）设为非零即可开启。回调中的 `EPD_AI_EVENT_SEARCH_START` / `EPD_AI_EVENT_SEARCH_DONE` 仅上报搜索状态（不含文本载荷），`EPD_AI_EVENT_SEARCH_ERROR` 上报搜索错误码，而**检索来源引用会格式化为 Markdown 链接经 `EPD_AI_EVENT_TEXT` 推送并并入 `result.text`**。
- **结构化输出**：
  - `EPD_AI_FORMAT_JSON`：用于通用 JSON 对象输出，此时 **`schema_name` 与 `schema_json` 必须为 `NULL`**（否则返回 `EPD_AI_INVALID`），且 `EPD_AI_MESSAGES` 协议不支持该模式（返回 `EPD_AI_UNSUPPORTED`）；
  - `EPD_AI_FORMAT_SCHEMA`：严格模式，**必须**同时提供 `schema_name`（≤ 64 字符标识符）与 `schema_json`。业务代码仍须校验返回 JSON 合法性。
- **原生历史续接与工具执行**：
  - 仅在 `err == EPD_AI_OK && result.complete && result.replayable` 时保存 `result.native` 供下一轮以 `EPD_AI_NATIVE_ASSISTANT` 回传，残缺响应不可写入原生历史；
  - 平台不自动执行工具、不自动重试 POST；工具参数须等待 `epd_ai_perform()` 完整返回后由应用校验权限、用 `epd_ai_request_measure()` 确认下一轮请求预算后再执行并以 `EPD_AI_TOOL_RESULT` + `call_id` 回传。

## 四、平台容量上限

| 限额项 | 上限 |
| --- | --- |
| 服务配置 / 每服务模型数 | 最多 8 个服务、每服务最多 8 个模型 |
| 编码后请求体积 | 128 KiB |
| 返回正文体积 | 64 KiB |
| 单个流式事件或非流式响应 | 512 KiB |
| 原生助手记录 | 256 KiB |
| 单项工具参数 / 工具数量 | 16 KiB / 最多 8 个工具 |
| AI 服务共享内存预算 | 1,536 KiB |

## 相关文档

- [AI 摘要与语音朗读示例（`aisum`）](../../examples/ai_summary/README.md)
- [语音服务](speech-services.md)
- [应用生命周期与后台服务](../development/application-lifecycle.md)
