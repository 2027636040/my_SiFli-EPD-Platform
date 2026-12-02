---
title: "公共源码组件"
description: "了解仓库内可复用的 Markdown、阅读器、HTTPS 源码组件，以及跨核计算与 PCM 音频输出的固件导出接口。"
---

# 公共源码组件

平台公共能力按交付形态分为两类：
1. **源码组件（`modules/common/`）**：通过应用 `SConscript` 编译进应用自身的 `.so`，随应用一起更新（`http`、`markdown`、`input` 与仅头文件助手自包含，可复制到独立 `epd-app-sdk` 工程内编译；`reader` 直接依赖仓内 `modules/books/` 与 `components/` 源码，面向平台仓内构建）；
2. **固件导出接口（`src/platform/`）**：由固件直接通过 `RTM_EXPORT` 提供，动态应用无需编入实现。

| 能力 | 交付形态 | 头文件入口 |
| --- | --- | --- |
| HTTPS 同步 / 流式客户端 | 源码组件（`modules/common/http`） | `epd_http.h` / `epd_http_stream.h`（见 [HTTPS 网络请求](http-client.md)） |
| Markdown 解析器 | 源码组件（`modules/common/markdown`） | `modules/common/markdown/markdown.h` |
| PNG / JPEG 光栅解码与预算 | 源码组件（`modules/common/image`，含 `epd/tjpgd` v1 接入） | `modules/common/image/raster.h`、`raster_budget.h` |
| 语音听写输入状态合并助手 | 源码组件（`modules/common/input`） | `modules/common/input/speech_input.h` |
| 阅读器通用视图 | 仓内源码组件（`modules/common/reader`） | `modules/common/reader/reader.h` |
| 受管工作清理与低内存重试助手 | 仅头文件工具（`modules/common/`） | `app_work.h`、`app_cleanup.h`、`memory_retry.h` |
| 跨核计算客户端 | 固件导出 | `platform/epd_compute.h` |
| PCM 音频输出 | 固件导出（5 个基础函数） | `platform/epd_pcm_output.h` |

## 一、Markdown 解析组件（`modules/common/markdown`）

在应用 `SConscript` 中将 `os.path.join(cwd, '..', 'common', 'markdown')` 加入 `CPPPATH`，并使用独立 `variant_dir` 引入源码（避免跨应用污染对象目录）：

```python
CPPPATH += [os.path.join(cwd, '..', 'common', 'markdown')]
objects += SConscript(
    os.path.join(cwd, '..', 'common', 'markdown', 'SConscript'),
    variant_dir=os.path.join(cwd, 'output', 'markdown'),
    duplicate=0,
)
```

`md_document_parse()` 将 UTF-8 Markdown 文本解析为结构化块节点与行内样式（不直接创建 LVGL 控件），输入上限 64 KiB、默认内存上限 2 MiB（可通过 `md_limits_t` 收紧）：

```c
#include "markdown.h"
#include "platform/epd_memory.h"

static void *md_alloc(void *ctx, size_t bytes) { (void)ctx; return epd_app_alloc(bytes, EPD_APP_PSRAM); }
static void  md_free(void *ctx, void *ptr)     { (void)ctx; epd_app_free(ptr); }

static bool parse_markdown(const char *text, size_t len)
{
    const md_allocator_t alloc = { NULL, md_alloc, md_free };
    md_doc_t doc = {0};
    md_status_t st = md_document_parse(text, len, &alloc, NULL, &doc);
    if (st == MD_OK) {
        /* 消费 doc.nodes、doc.runs 与 doc.text（按偏移+长度切片，非逐项 '\0' 结尾） */
    }
    md_document_free(&doc);
    return st == MD_OK;
}
```

流式场景下末尾不完整的 UTF-8 字符由 `input_consumed` 指示，拼接下块输入时保留未消费字节。

## 二、应用阅读组件（`modules/common/reader`）

`modules/common/reader/SConscript` 打包了阅读视图、字体管理、文档来源与渲染协调代码（接入范例见 `modules/books/SConscript`）：

1. UI 线程准备 `reader_options_t` 并调用 `epd_reader_open()` 入队；文档 worker 循环调用 `epd_reader_worker_step(service)` 供数与转换。
2. 视图 worker 调度文档/字体/排版计算并合成页面像素；UI 线程通过 `epd_reader_step()` 与 `epd_reader_bind()` 绑定已就绪页面，通过 `epd_reader_turn()` / `epd_reader_seek()` 翻页跳转。
3. 字体或排版设置变化时调用 `epd_reader_settings_changed()` 与 `epd_reader_reflow()`，使用稳定源锚点恢复阅读位置；页面挂起时调用 `epd_reader_suspend(true)`。
4. 退出时取消在途转换、在 worker 中执行 `epd_reader_worker_shutdown()`，确认 worker 退出后再由 UI 线程调用 `epd_reader_close()` 与 `epd_reader_collect()` 关闭并回收会话。

## 三、图像解码与语音输入组件（`modules/common/image` / `input`）

- **`modules/common/image`**：提供统一 PNG/JPEG 光栅解码与内存预算工具（`raster.h`、`raster_budget.h`），内部可协同 `epd/tjpgd`（v1）与硬件 `epd_image_jpeg_decode()`，已用于 `gallery`、`music`、`notes`、`books`（通过 `variant_dir` + `duplicate=0` 引入）。
- **`modules/common/input`**：提供 `speech_input.h`，用于将系统在线 ASR 中间/终态转写结果安全合并到编辑缓冲，详见 [语音服务](../services/speech-services.md)。
- **轻量仅头文件助手**：`app_work.h`（受管清理计数持有）、`app_cleanup.h`（退出清理作用域进入/离开）与 `memory_retry.h`（低内存退避重试）可直接 `#include` 复用。

## 四、跨核计算客户端（`platform/epd_compute.h`）

动态应用只能调用固件已内置的计算组件（外部 `.sap` 仅携带 HCPU `.so`），通过 `epd_compute_query(name, version, &cap)` 检查组件版本与就绪标志，使用 `epd_compute_buffer_alloc()` 分配对齐共享缓冲，并按 `open → step / reset → close` 管理会话。

- 当前目标板 `compute.json` 已启用的可查询 ACPU 服务包括：文档解析（`epd/reader-document` v6）、阅读字体（`epd/reader-font` v3）、章节排版（`epd/reader-layout` v6）、阅读索引校验（`epd/reading-data` v1）、JPEG 解码（`epd/tjpgd` v1）以及音频解码/转换（`epd/helix-mp3`、`epd/flac`、`epd/pcm` v1）；`epd/anyka-3a`（v1）当前未启用。
- `epd/reader-image`（v1）与 `epd/reader-image-svg`（v1）为静态链接进 `epd/reader-document` 的 ACPU 内部库（`"acpu_library": true`），不作为独立端点通过 `epd_compute_query()` 查询。
- 页面光栅合成（`epd/reader-render`，协议内核 `RR_VERSION 5` / 组件注册 v4）在 SF32LB57 上已默认转为 **HCPU 本地 L8 热点行 `-O2` 快路径执行**以消除 50+ 次 IPC 开销，详见 [阅读引擎与异构计算](../architecture/reading-architecture.md)。

## 五、PCM 音频输出（`platform/epd_pcm_output.h`）

面向动态应用导出的 5 个基础接口为：`epd_pcm_output_open()`、`epd_pcm_output_open_channels()`、`epd_pcm_output_write()`、`epd_pcm_output_cached_ms()` 与 `epd_pcm_output_close()`（注：头文件中 `epd_pcm_output_open_controlled()` 等受控变体仅供常驻语音服务内部使用，未向动态模块导出）：

- 在单一供数线程串行调用 `open`（单声道）或 `open_channels`（`1` 单声道或 `2` 交错立体声）/ `write` / `close`，输入为指定采样率的有符号 16 位 PCM。
- `epd_pcm_output_write()` 返回已接受字节数：`0` 表示缓存已满需保留原数据稍后重试，`-1` 表示输出挂起，`-2` 表示参数/状态无效。
- 与系统语音服务共享音频通道时，请配合 [媒体会话](touch-ui.md#六媒体会话platformepd_systemh) 协调暂停与恢复。

## 相关文档

- [HTTPS 网络请求](http-client.md)
- [阅读引擎与异构计算](../architecture/reading-architecture.md)
- [平台接口总览与导出规则](../reference/api-reference.md)
