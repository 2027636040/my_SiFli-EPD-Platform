---
title: "常见问题（FAQ）"
description: "涵盖开发环境、独立 epd-app-sdk 构建、动态应用 API、存储权限、多语言、版本升级与调试排障的高频开发者问答。"
---

# 常见问题（FAQ）

## 一、环境与构建

### Q1：开发动态应用必须克隆整个平台源码仓库并编译主固件吗？

**不需要。** 推荐直接下载与设备固件配套的便携式 `epd-app-sdk-<board>.zip`（已内置公开头文件、`firmware/exports.json`、构建工具与 4 套模板），仅需激活匹配的 `SiFli-SDK/export.ps1` 即可在电脑任意目录（含空格路径）开发、编译、校验并推送 `.sap`。详见 [应用开发快速开始](../getting-started/quick-start.md)。

### Q2：仓内运行 `scons -C project` 报错找不到开发板 `sf32lb57-epd-gyd7n6_hcpu`？

需要指定项目板级搜索路径，方式二选一：
- 在命令行添加 `--board_search_path=../boards`；
- 或在终端设置环境变量 `$env:SIFLI_SDK_BOARD_SEARCH_PATH = (Resolve-Path .\boards).Path`。

### Q3：编译 `.sap` 时提示 `Unexported module imports` 或 `Platform-private module imports`？

- **`Unexported module imports`**：代码调用了目标固件未通过 `RTM_EXPORT` 导出的符号（构建期由 `check_app_imports.py` 拦截；若绕过构建直接安装，设备端 Stage B 预检会以 `reason_code: "missing_import"` + `missing_symbol` 拒绝）。请查阅 [导出符号与头文件索引](../reference/api-index.md) 或 `firmware/exports.json` 改用已公开符号；若是平台维护者需新增公开导出，见 [扩展平台能力与导出规范](../contributing/platform-development.md)。
- **`Platform-private module imports`**：为防止动态应用篡改模块级内存记账归属或破坏受信任结算上下文，平台禁止导入 32 个内部原语（`PRIVATE_MEMORY_IMPORTS`，如 `epd_memory_credit_*`、`epd_memory_*_trusted`、`rt_memheap_owner_transfer*`）。一旦导入，构建期报 `Platform-private module imports`，设备端 Stage B 预检同样返回 `reason_code: "missing_import"` 并指出违规的 `missing_symbol`。请改用公开接口 `epd_app_alloc(..., EPD_APP_PSRAM)`、`epd_activity_work_*`、`epd_operation_*` 或 `epd_checkpoint_*`。

### Q4：为什么在默认发布版固件里串口敲 `svc`、`recovery`、`epd_stats` 提示找不到命令或输入无反应？

两方面原因：
1. 默认 `release` 固件运行态普通空闲采用 `LIGHT` 睡眠，空闲时会屏蔽 UART RX 中断；
2. `src/` 下 32 条平台调试 MSH 命令（28 条用于 `DEBUG_CONSOLE=1`，29 条用于 `TEST_DEBUG=1`，另 3 条额外需 `INPUT_TEST=1`）均受 `EPD_DEBUG_CONSOLE` 门控，默认 `release` 与 `RELEASE_SLIM=1` 均不编入。

需要串口交互调试时请使用 `TEST_DEBUG=1` 构建固件；在不重刷固件的前提下，优先使用 `python tools/epd_dev.py device-info` / `diag` 通过网络 Portal 查询设备状态。详见 [日常调试与构建变体](development-debugging.md)。

---

## 二、应用开发与 API

### Q5：为什么后台服务导出后始终不启动？

按以下四点逐项核对：
1. `app.json` 中已声明 `"background": true`；
2. `exports.map` 中同时导出了 `app_main`、`epd_app_info` 与 `epd_app_background`；
3. `epd_app_background.stack_size` 在 **`2048`～`32768`** 字节范围内；
4. `epd_app_background.priority` 在 **`20`～`RT_THREAD_PRIORITY_MAX - 1`** 范围内（例如 `24`；写成 `10` 会被服务管理器以 `-RT_EINVAL` 直接拒绝！）。

### Q6：如何正确打印日志？为什么 `LOG_I("myapp", "hello")` 编译报错？

RT-Thread `ulog` 不把模块名作为第一个函数参数，而是通过文件顶部宏定义 `LOG_TAG`：

```c
#define LOG_TAG "myapp"
#define LOG_LVL LOG_LVL_INFO
#include <rtdbg.h>

LOG_I("started count=%d", count);
```

### Q7：为什么调用 `storage_record_save()` 或 `epd_service_sleep_acquire()` 后逻辑完全反了？

`storage_record_save()`、`storage_record_load()`、`storage_file_commit()`、`storage_file_replace()`、`epd_service_sleep_acquire()` 等接口均返回 **`bool`**（`true` 为成功，`false` 为失败），**切勿**与 `RT_EOK`（`0`）比较！正确写法：

```c
/* 返回值判读示意片段 */
if (!storage_record_save(path, MAGIC, 1u, &cfg, sizeof(cfg))) {
    LOG_E("save failed");
}
if (epd_service_sleep_acquire(service)) {
    /* 执行需要防休眠保护的后台写入或同步逻辑 */
    epd_service_sleep_release(service);
}
```

### Q8：为什么在应用内写入数据文件返回失败？

`storage_app_path()` **仅负责拼接路径，不会自动创建目录**，且第 5 参数 `relative` **不可为 `NULL`**（获取目录根路径须传入 `""`）。首次写入前必须调用 `storage_mkdirs()` 创建目标目录，并确认目标卷可用（查询容量使用 `storage_info(STORAGE_SD, &info)` 并先判断 `info.mounted`）。

### Q9：如何适配系统字体缩放与中英文切换？

1. 尺寸统一使用 `epd_ui_px()`，按钮/触控热区使用 `epd_ui_touch()`，内容区边界使用 `epd_ui_content_area()`；
2. 界面文字统一维护在 `i18n/strings.json`（含 `locales` 与 `strings` 两层结构，语言代码如 `zh_cn`/`en_us`），在 UI 线程通过 `epd_get_str(key)` 读取（禁止在后台工作线程调用 `epd_get_str()`）；
3. 通过 `epd_app_ui_listen(screen, EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY, on_ui_event, page)` 并在回调内比对 `epd_ui_scale_revision()` / `epd_locale_revision()` 响应动态变化并重排界面。

### Q10：如何在动态应用中发起 HTTPS 请求？

使用仓库公共源码组件 `modules/common/http`（`#include "epd_http.h"` 的同步接口 `epd_http_perform()` 或 `#include "epd_http_stream.h"` 的流式接口 `epd_http_stream_perform()`），并在受管后台工作线程中调用。如果只是接入大模型或语音能力，优先直接调用平台零密钥托管接口 `platform/epd_ai.h` 与 `platform/epd_speech.h`（参考 `docs/examples/ai_summary/`）。

---

## 三、安装、升级与排错

### Q11：升级应用时为什么不能随便修改 `data_version`？

设备安装器要求：原地更新时新包 `version` 必须严格大于旧版，且当已安装应用的 `data_version` 非零时，新包的 `data_version` **必须与旧版一致**，否则安装器拒绝更新并返回 `reason_code: "data_incompatible"`。推荐在保持 `data_version` 稳定的前提下，在应用自身的数据文件头中维护结构版本号实现平滑迁移。

### Q12：如何区分“应用恢复模式”与“TF 卡固件更新（DFU）”？

- 应用导致开机异常或桌面打不开 → 使用 [应用恢复模式与故障隔离](recovery.md)（跳过动态加载并卸载故障 `.sap`）；
- 需要升级平台固件 → 进入设备“设置 → 固件更新”选择 TF 卡上的 DFU 压缩包（由 `tools/package_dfu.py` 生成），或通过电脑 `sftool` 烧录。

### Q13：动态应用崩溃时，为什么不能直接拿 `main.elf` 跑 `addr2line`？

动态应用 `<id>.so` 是在运行期重定位加载到 PSRAM 的。必须通过 GDB 遍历 `rt_object_container[RT_Object_Info_Module]` 取得该模块的 `load_bias = exec_mem_space - vstart_addr`，再使用 `add-symbol-file <app>.so.nostrip -o <load_bias>` 还原源码行号。完整步骤见 [崩溃取证与符号还原](dynamic-app-debugging.md)。

### Q14：大体积应用安装到 Flash 时报 `flash_full` 怎么办？

内部 Flash LittleFS 总容量为 **4.375 MiB**，安装时需同时容纳上传包与 `.app-install` 暂存目录。请将大体积应用（或含大量媒体资源的应用）通过 `--volume sd` 安装到 TF 卡，并在“应用安装”界面选择 TF 卡位置。

## 相关文档

- [应用开发快速开始](../getting-started/quick-start.md)
- [问题排查与安装错误码字典](troubleshooting.md)
- [平台接口总览与导出规则](../reference/api-reference.md)
