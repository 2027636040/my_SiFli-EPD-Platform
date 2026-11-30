---
title: "语音服务"
description: "接入系统自动语音输入、在线语音识别（ASR）与流式文字朗读（TTS）会话接口，掌握能力探针、事件消费与音频仲裁边界。"
---

# 语音服务

头文件：`#include "platform/epd_speech.h"`（源码：[src/platform/epd_speech.h](../../../src/platform/epd_speech.h)）。

平台统一管理语音服务商账号（腾讯实时识别 V2 / 流式合成、阿里 Fun-ASR / CosyVoice、豆包语音合成 2.0）、凭证存储、麦克风采集与音频输出仲裁。动态应用既可零代码复用系统语音输入面板，也可通过 `epd_speech.h` 主动发起 ASR / TTS 会话。

::: tip 最小可运行模板
使用 `python tools/epd_dev.py init myai --template ai --dir "C:/work/myai"` 可直接查看完整的 `epd_speech_capability` → `start` → `append` → `finish` → `poll` → `stop` TTS 接入示例（源码：[docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c)）。
:::

## 一、配置语音账号

1. 在设备端 **“设置 → AI 与语音服务 → 语音服务”**（亦可在“通用与时间”中进入）或 [设备网页](../getting-started/device-management.md) 的 **“设置 → 语音服务”** 中填写服务商凭据（或参考 [speech-services.example.json](../../public/speech-services.example.json) 填入账号后从 TF 卡导入；注：豆包仅支持 TTS，阿里百炼 `workspace` 不使用自定义北京工作区时请留空 `""`，腾讯需 AppID / SecretId / SecretKey）。
2. 分别为语音输入（ASR）与文字朗读（TTS）选定默认服务商。变更仅影响新会话，禁用或删除账号会立即中止该账号的在途会话。

## 二、系统语音输入（普通 `lv_textarea` 零代码接入）

页面中的标准 `lv_textarea` 会被系统自动追踪：用户点击导航条麦克风或平台键盘语音键时，系统弹出语音面板并实时展示识别草稿，将每段确定文字（final）直接插入光标处并触发 `LV_EVENT_VALUE_CHANGED`（不自动发送消息）。

| 启用前提 | 面板按键 | 自动取消触发条件 |
| --- | --- | --- |
| 输入框属于当前页、可见可编辑、非密码模式、无字符白名单限制、键盘 `EPD_KEYBOARD_TEXT` 且 `voice = true`、无未提交拼音 | **停止**：结束录音等待终稿；<br>**×**：取消并丢弃草稿；<br>**键盘**：结束识别切回键盘 | 切换页面、锁屏、TF 卡拔出、输入框被销毁，或达到单次 **10 分钟** 录音上限 |

自定义编辑器如需复用草稿修订与输入绑定逻辑，可参考仓内组件 `modules/common/input/speech_input.h`。

## 三、动态应用主动调用 ASR / TTS 会话

发起语音会话需要传入应用已注册的受管后台服务 `owner`（`epd_service_t *`）：

### 1. 先检查能力与忙闲（`epd_speech_capability`）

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
    snprintf(req.title, sizeof(req.title), "%s", "朗读示例");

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
    /* 注意：stop() 后调用方仍须继续轮询 epd_speech_poll() 直至消费 EPD_SPEECH_EVENT_TERMINAL */
    return false;
}
```

### 2. 单消费者轮询事件与终态排空（强制契约）

每个 `owner` 仅由单一消费者（如 `ui_process` 或专属工作线程）循环调用 `epd_speech_poll()`，处理后**必须配对调用 `epd_speech_event_release(&ev)`**：

::: danger 必须消费 `EPD_SPEECH_EVENT_TERMINAL`
语音核心（`speech_core.c`）仅在收到终态事件并被调用方通过 `epd_speech_poll()` 取走（`terminal_taken == true`）或所属后台服务停止时才回收全局会话槽位。**即使在主动调用 `epd_speech_stop()`，或 `epd_speech_append()` / `epd_speech_finish()` 失败后调用 `epd_speech_stop()` 的路径中，也必须保持轮询直至消费并释放 `EPD_SPEECH_EVENT_TERMINAL`**；若提前停止轮询，全机 `epd_speech_capability()` 将持续返回 `cap.busy == true` 直至应用服务停止。完整排空模式参考 [docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c) 的 `tts_draining` 实现。
:::

```c
epd_speech_event_t ev;
while (epd_speech_poll(owner, &ev) == EPD_SPEECH_OK) {
    if (ev.kind == EPD_SPEECH_EVENT_TERMINAL) {
        if (ev.snapshot.error != EPD_SPEECH_OK) {
            LOG_W("speech ended with %s", epd_speech_error_name(ev.snapshot.error));
        }
        /* 会话槽位已可回收，清理本地 active / draining 标记 */
    }
    epd_speech_event_release(&ev);
}
```

### 3. 关键接口行为与限制

| 接口 / 约束 | 行为说明 |
| --- | --- |
| `epd_speech_append()` | 复制完整 UTF-8 前缀并返回已接受字节数；TTS 文本队列总预算 16 KiB、反压水线 **12 KiB**，达到反压或处于暂停态时返回 `0`，应保留剩余文字待收到 `EPD_SPEECH_EVENT_WRITABLE`（队列降至 `≤ 8 KiB`）后再继续写入（切勿阻塞等待）；负数为错误码。 |
| `epd_speech_pause/resume/stop/cancel()` | 均为异步控制。`pause` / `resume` **仅支持 TTS**（对 ASR 调用返回 `EPD_SPEECH_UNSUPPORTED`），`pause` 关闭输出但保留内存 PCM 缓存（不跨重启/关机）；`stop`（`epd_speech_cancel()` 为其别名）释放全部缓存，旧句柄不可恢复，但**仍须通过 `epd_speech_poll()` 消费终态事件**以释放全局忙状态。 |
| `epd_speech_snapshot()` | 复制会话状态快照（`submitted_samples` 为送入输出路径的源采样数，非硬件实际播放计数）。 |
| `EPD_SPEECH_ASR` | 识别草稿按 `session` / `sentence` / `revision` 覆盖更新，切勿重复追加；单次上限 10 分钟，超时正常收尾且不自动续费发起新会话。如需离线录制音频文件并事后转写，另见 `platform/epd_record.h`。 |
| 并发与预算 | ASR 与 TTS 各最多 1 个活跃会话，**录音优先于朗读**；TTS 单分句上限 512 字符、总文本预算 16 KiB、双 PCM 槽共 4 MiB；语音会话自动管理休眠锁并通过媒体租约与音乐会话协调暂停/恢复。 |

板级麦克风采集管线（PDM1 16 kHz 单声道提取）与音频混音架构详见 [网络、Portal 与音频](../architecture/network-audio.md)。

## 相关文档

- [AI 摘要与语音朗读示例（`aisum`）](../../examples/ai_summary/README.md)
- [AI 服务](ai-services.md)
- [界面、输入与系统集成](../development/touch-ui.md)
