---
title: "平台接口总览与导出规则"
description: "按模块速览全部公开头文件、运行库导出符号范围与禁止导入的私有符号规则。"
---

# 平台接口总览与导出规则

动态应用以 ARM32 共享 ELF（`<id>.so`）形式运行，通过 RT-Thread 动态模块符号表（`RTM_EXPORT`）调用固件提供的公开能力，无需把平台实现编入应用包。完整、零漂移的逐符号清单见自动生成的 [导出符号与头文件索引](api-index.md)。

::: tip 符号核验机制
- **独立 `epd-app-sdk`**：构建时使用 `firmware/exports.json` 校验导入符号，无需持有 `main.elf`。
- **仓内开发**：`tools/check_app_imports.py` 支持直接传入 `exports.json` 或 `main.elf`。
- **设备端安装**：安装器在停止旧应用前执行 Stage B 流式 ELF32 预检，缺少符号或导入私有符号会以 `missing_import` + `missing_symbol` 拒绝安装。
:::

## 公开头文件地图

独立 `epd-app-sdk` 的 `include/` 目录与平台仓库源码保持相同的子路径结构，应用可直接按下列路径 `#include`：

| 功能域 | 公开头文件 | 对应文档 |
| --- | --- | --- |
| 页面、控件、小工具、刷新与输入 | `platform/epd_app.h`、`platform/epd_widget.h`、`platform/epd_ui_scale.h`、`platform/epd_input.h`、`platform/epd_keyboard.h`、`platform/epd_render_profile.h` | [界面控件与刷新 API](api-ui-controls.md)、[界面、输入与系统集成](../development/touch-ui.md) |
| 字体、图像与媒体资源 | `platform/epd_app_font.h`、`platform/epd_reader_font.h`、`platform/app_image.h`、`platform/epd_image.h`、`services/reading_font.h` | [图像、图标与阅读字体](../development/application-resources.md) |
| 内存、资源准入与受管操作 | `platform/epd_memory.h`、`platform/epd_memory_manager.h`、`platform/app_memory_pressure.h`、`platform/epd_activity_work.h`、`platform/epd_operation.h`、`platform/epd_operation_runtime.h`、`platform/epd_resource.h`、`platform/epd_resource_runtime.h`、`platform/epd_cold_state.h`、`platform/epd_cold_runtime.h`、`platform/epd_cold_budget.h` | [应用内存与资源准入](../development/application-memory.md)、[受管异步操作与冷状态](../development/managed-operations.md) |
| 后台服务、包管理与留存策略 | `services/app_service.h`、`services/app_background.h`、`platform/epd_pkg_service.h` | [应用生命周期与后台服务](../development/application-lifecycle.md) |
| 存储与文件操作 | `services/storage.h`、`services/storage_file.h` | [存储与文件 API](api-storage.md)、[应用存储与持久化](../development/application-storage.md) |
| 网络、蓝牙、AI、语音与音频 | `services/net/network.h`、`platform/epd_bt_hid.h`、`platform/epd_ai.h`、`platform/epd_speech.h`、`platform/epd_record.h`、`platform/epd_pcm_output.h`、`platform/epd_tls_config.h` | [网络状态与事件 API](api-network.md)、[AI 服务](../services/ai-services.md)、[语音服务](../services/speech-services.md) |
| 通知、媒体、声音、前光、锁屏与设置 | `platform/epd_system.h`、`platform/epd_sound.h`、`platform/epd_lock.h`、`platform/epd_locale.h`、`platform/epd_i18n.h`、`services/frontlight.h`、`ui_settings.h`、`services/system_time.h` | [界面、输入与系统集成](../development/touch-ui.md)、[多语言本地化](../development/multilingual.md) |
| 文件选择、日期与日历 | `platform/epd_file_picker.h`、`platform/epd_date_picker.h`、`platform/epd_calendar.h`、`platform/epd_reminder.h` | [导出符号与头文件索引](api-index.md) |
| 内容交接与私有库 | `platform/app_content.h`、`platform/epd_app_library.h` | [文件类型关联与内容交接](../development/content-handlers.md) |
| 异构计算协议 | `platform/epd_compute.h`、`epd_compute_pipe.h`、`epd_compute_protocol.h` | [阅读引擎与异构计算](../architecture/reading-architecture.md) |

此外，`modules/common/` 提供以**源码组件**形式编译进应用的辅助库（不通过固件 `RTM_EXPORT` 导出），包括同步/流式 HTTPS 客户端（见 [HTTPS 客户端 API](api-http.md)）、Markdown 解析、图像解码、语音输入助手与阅读视图组件（见 [公共源码组件](../development/common-components.md)）。

## 运行库导出范围

主固件 `main.elf` 的 `RTMSymTab` 通过 `RTM_EXPORT` 导出平台核心接口、RT-Thread / SiFli-SDK 导出，以及由 [gen_platform_exports.py](../../../tools/gen_platform_exports.py) 自动维护的 [app_runtime_exports.c](../../../src/ui/platform/app_runtime_exports.c) 零代码膨胀增量导出（实时导出总数与符号明细统一由 [导出符号与头文件索引](api-index.md) 自动生成）。**动态应用实际可用的完整导出清单以配套 `epd-app-sdk/firmware/exports.json` 为准**：

| 类别 | 固件实际导出范围 | 使用约束与未导出项 |
| --- | --- | --- |
| **LVGL v9 公开控件与绘图** | `epd_app.c` 导出的核心控件/分配入口（含受平台记账钩子接管的 `lv_malloc` / `lv_malloc_zeroed` / `lv_realloc` / `lv_free`）+ `app_runtime_exports.c` 增量导出的常用 `lv_obj_*` / `lv_label_*` / `lv_button_*` / `lv_style_*` / `lv_draw_*` 等公开接口（完整列表见 [导出符号与头文件索引](api-index.md)） | 仅限 UI 线程调用；不导出 `*_private` / `*_internal`；`lv_log_add` 受 `CONFIG_LV_USE_LOG` 门控，在 `RELEASE_SLIM=1` 固件中不可用。 |
| **cJSON 只读解析接口（13 项）** | `main.elf` 仅导出 13 个解析/读取符号：`cJSON_ParseWithOpts`、`cJSON_ParseWithLengthOpts`、`cJSON_Delete`、`cJSON_GetObjectItemCaseSensitive`、`cJSON_GetArraySize`、`cJSON_GetArrayItem`、`cJSON_IsObject` / `Array` / `String` / `Number` / `Bool` / `True` / `False`（其中 4 项位于 `app_runtime_exports.c`） | **`cJSON_Parse`、`cJSON_Create*`、`cJSON_Add*`、`cJSON_Print*`、`cJSON_HasObjectItem`、`cJSON_InitHooks` 均未导出**。如需构造/序列化 JSON，请在应用内自行编入轻量序列化代码或 cJSON 源码。 |
| **libc / POSIX / 数学库** | `strnlen`、`strcasecmp`、POSIX 文件 I/O（`open`/`read`/`write`/`close`）、部分 stdio（`fopen`/`fgets`/`fwrite`/`fclose`）、`gmtime_r` 及 `app_runtime_exports.c` 中的 22 项接口（完整列表见 [导出符号与头文件索引](api-index.md)） | **`fread`、`strtok_r`、`strtoll`、`sin`、`cos`、`round` 与未记账 `malloc`/`free` 均未导出**。文件读取请用 POSIX `open`/`read`/`close` 或 `fopen`/`fgets`/`fclose`；大块业务内存请统一使用 `epd_app_alloc(..., EPD_APP_PSRAM)` 与 `epd_app_free()`。 |

## 模块入口与私有符号禁区

### 必需导出符号（`exports.map`）

主模块 `<id>.so` 必须通过 `exports.map` 导出下列全局符号：

- `app_main`：应用页面入口（签名 `int app_main(intent_t intent)`）。
- `epd_app_info`：由 `EPD_APP_DEFINE("<id>")` 生成的元信息结构体（`abi = 2`）。
- `epd_app_background`：当 `app.json` 声明 `"background": true` 时必需。
- `module_init` 与 `module_cleanup`：使用 `i18n/strings.json` 与 `epd_get_str()` 时必需（否则模块语言表不会被初始化）。

### 禁止导入的私有符号

32 个平台内部内存记账结算与受信任上下文原语（如 `epd_memory_init`、`epd_memory_credit_*`、`epd_memory_*_trusted`、`epd_activity_work_*_trusted`、`rt_thread_mem_context_set`、`rt_memheap_owner_transfer*`）严禁动态应用导入。完整黑名单见 [导出符号与头文件索引](api-index.md#禁止导入的私有内存符号32) 及 `epd-app-sdk/firmware/exports.json` 中的 `private_blocked` 字段。

## 核心子系统接口要点

### 页面、缩放、小工具、封面与输入

- `epd_app.h` 的所有控件、页眉、沉浸模式、横屏阅读（`epd_app_reader_landscape`）、自定义局部波形（`epd_app_lut_load`）、42 Hz 交互动画（`epd_app_animation_begin/end/ready`）、轻提示（`epd_app_toast`）、首帧延迟（`epd_app_defer_first_frame`）与刷新查询接口均须在 UI 线程调用。
- **休眠封面与桌面小工具（零常驻 `.so` 展示）**：声明 `"sleep_cover": true` 的应用可通过 `epd_app_publish_cover_file()` / `epd_app_publish_cover_l8()` / `epd_app_publish_cover_poster()` / `epd_app_clear_cover()` 发布或清除休眠封面（另提供 `epd_app_set_lock_wallpaper()`）；声明 `"widgets"` 的应用可通过 `platform/epd_widget.h`（已由 `epd_app.h` 自动包含）调用 `epd_widget_publish()`、`epd_widget_publish_canvas()` 与 `epd_widget_clear()`。
- `epd_app_text()` 与 `epd_app_status_text()` 内部复制文本用于脏检查；返回 `false` 时不要推进业务版本号，留待下轮重试。
- `epd_app_page_start_failed(error)` 用于在 `GUI_APP_MSG_ONSTART` 初始化失败时通知导航层安全回收页面，而不停掉常驻后台服务。

### 后台服务与摘要

- `epd_app_background` 可单独设置 `run`（受管工作线程）、单独设置 `ui_process`（有界 UI 步进），或同时设置两者；`run` 启用时 `stack_size` 须在 `2048`～`32768` 字节、`priority` 须在 `20`～`RT_THREAD_PRIORITY_MAX - 1`。
- `epd_service_wait(service, ticks)` 接收 RT-Thread **tick**（如 `RT_TICK_PER_SECOND` 或 `rt_tick_from_millisecond(ms)`），返回 `EPD_SERVICE_WAKE` / `EPD_SERVICE_NETWORK` / `EPD_SERVICE_STOP` 位掩码。
- `epd_service_sleep_acquire(service)` 返回 `bool`（`true` 表示加锁成功），申请失败不得继续受理新任务，所有清理结束后配对调用 `epd_service_sleep_release(service)`。
- `epd_service_on_stop(service, cb, ctx)` 可注册停止回调，用于在模块卸载或休眠时立即取消在途 AI/HTTP/计算请求。
- `epd_service_publish_summary(service, text)` 发布应用摘要文本供平台服务查询。

### 通知、媒体、声音与系统设置

- `platform/epd_system.h`：`epd_notification_publish(service, value)` 每应用最多保留一条可见通知，被用户手动清除的事件 ID 不会再次显示，新事件须更换 ID；`epd_media_publish()` / `epd_media_poll()` 管理媒体会话与控制命令。
- `platform/epd_sound.h`：`epd_sound_read()` 读取音量与静音快照（返回 `bool`）；`epd_sound_set_volume()` / `epd_sound_set_muted()` 立即生效并异步持久化，持久化失败会保留当前内存偏好并在后续写入时重试；`epd_sound_notify()` 与 `epd_sound_touch()` 向常驻音频服务请求提示音。
- `ui_settings.h`：`ui_settings_value()` 返回借用字符串，需长期保存时自行拷贝；`ui_settings_index(UI_SETTING_FONT)` 返回当前阅读字体稳定 ID。
- `services/system_time.h`：提供 UTC 秒数、固定分钟偏移时区（`-720`～`840`）、日历转换与多语言时间格式化，全部写入调用方结构体副本。
- `platform/epd_lock.h`：提供 `epd_lock_selected()`、`epd_lock_select()`、`epd_lock_active()`、`epd_lock_unlock()`；解锁请求异步执行，调用后不可立即假定锁屏页已销毁。

### 图像硬件加速、JPEG 解码与私有库

- `platform/epd_image.h`：
  - `epd_image_jpeg_layout()` 与 `epd_image_jpeg_decode()`：工作线程同步解码 baseline YCbCr 4:2:0 JPEG（输入缓冲 32 字节对齐并向上填充至 32 字节边界，工作/输出缓冲 64 字节对齐）；
  - `epd_image_epic_gray_transform()`：硬件 EPIC 灰度裁剪与缩放（输入 L8，支持输出 L8 或带可选 Floyd-Steinberg 抖动的打包 4bpp 灰度；`dst` 须 32 字节对齐且 `dst_capacity >= RT_ALIGN(dst_h * dst_stride_bytes, 32)`，硬件不可用或未对齐时自动回退软件路径）；
  - `epd_image_ezip_lz4_decompress()`：硬件 EZIP LZ4 解压（SF32LB57X 2 KiB 滑窗；`input` 须 4 字节对齐且前 4 字节为 `uint32_t lz4_len`，`output` 须 32 字节对齐且容量向上按 32 字节对齐）。
  - SVG 解码由 ACPU 组件 `epd/reader-image-svg` 内部提供，不向 HCPU 动态应用导出 `epd_svg` 运行时符号。
- `platform/epd_app_library.h`：`epd_app_library_open()` / `symbol()` / `close()` 在 UI 线程加载应用私有库 `codecs/<name>.so`，关闭前须确保所有工作线程停止访问库代码与数据。

## 相关文档

- [导出符号与头文件索引](api-index.md)
- [界面控件与刷新 API](api-ui-controls.md)
- [存储与文件 API](api-storage.md)
- [网络状态与事件 API](api-network.md)
- [HTTPS 客户端 API](api-http.md)
- [扩展平台能力与导出规范](../contributing/platform-development.md)
