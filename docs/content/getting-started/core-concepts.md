---
title: "平台核心概念"
description: "在编写代码前快速建立对 SiFli-EPD-Platform 多核异构分工（HCPU/ACPU/LCPU）、动态应用 ABI v2、双卷存储、记账内存、受管后台与多语言机制的准确认知。"
---

# 平台核心概念

本页提炼开发墨水屏动态应用最核心的 6 个平台心智模型，帮助你避开嵌入式与动态加载场景下最常见的设计误区。

## 一、三核分工与阅读快路径

SF32LB57 整机包含 **HCPU、ACPU、LCPU** 三个处理核（其中动态应用与阅读引擎的计算协作主要围绕 **HCPU + ACPU** 展开，LCPU 由 SDK 托管蓝牙协议栈；详见 [系统架构总览](../architecture/architecture.md)）：

| 核心 | 内存资源 | 承担职责 |
| --- | --- | --- |
| **HCPU** | 445.75 KiB SRAM + 13.5 MiB PSRAM | RT-Thread 主系统、LVGL 9 界面、动态应用、常驻平台服务、**本地阅读页光栅合成（L8/A8 快路径）**、墨水屏刷新调度与驱动。 |
| **ACPU** | 64 KiB SRAM + 2.5 MiB PSRAM | 通过统一计算协议（`OPEN / STEP / CLOSE`）异步执行文档解压与解析、字体字形生成、章节分页排版、图像解码与已接入音频算法。 |
| **LCPU** | 由 SiFli SDK 托管 | 蓝牙协议栈（BLE、蓝牙音频输出与 PAN 网络共享）。 |

动态应用全部运行在 **HCPU** 上，通过平台导出接口调用内置 ACPU 计算与系统服务，无需也不能在 `.sap` 包内携带 ACPU 固件。

## 二、动态应用与 `.sap` 安装包（ABI v2）

动态应用以原生 ARM32 共享 ELF（`<id>.so`）封装为 `.sap` 安装包分发：

```text
myapp.sap（小端无压缩归档，格式版本 1）
├── app.json          # 记录 0：应用清单（abi=2、id、version、data_version、target、build_id、files_sha256、load_bytes）
├── files.sha256      # 记录 1：其余全部载荷文件的 SHA-256 排序索引
├── myapp.so          # 主模块 ELF（导出 app_main、epd_app_info 及可选 epd_app_background）
├── icon.ezip         # 可选：由 assets/icon.png 转换生成的设备图标
├── codecs/<lib>.so   # 可选：按需加载的私有库
└── res/...           # 可选：应用私有只读资源（如模板、词库、图片）
```

- `i18n/strings.json` 在编译阶段生成 C 翻译表并直接链接进 `<id>.so`，**不会**原样打入 `.sap`。
- 安装器在停止旧版本应用之前会先完成解包暂存、SHA-256 校验、`target` 匹配检查与 **Stage B 流式 ELF32 符号预检**，校验通过后才原子切换正式目录。
- 通过 `epd-app-sdk` 的 `firmware/exports.json`，应用可以在完全不依赖主固件 `main.elf` 的前提下完成离线编译与符号核验。

## 三、双存储卷与受管目录布局

平台维护内部 Flash LittleFS（`/flash`，总容量 **4.375 MiB**，`0x00460000`）与可移除 TF 卡 FAT（`/sdcard`）两个存储卷：

```text
/flash/
├── config/           # WLAN、AI 与语音等平台服务配置
├── system/           # 平台设置、桌面布局、恢复开关、小工具与休眠封面缓存、Flash 卷安装事务日志（app-transaction.bin）
├── fonts/            # 安装到内部存储的字体文件
├── apps/<id>/        # 已安装到 Flash 的动态应用解压目录（不是 .sap 文件）
├── data/<id>/        # 应用持久化业务数据（卸载后保留）
└── cache/<id>/       # 可重建缓存（卸载或更新时清理）

/sdcard/
├── .epd/
│   ├── app-transaction.bin # TF 卡卷安装事务日志
│   ├── fonts/        # 安装或暂存到 TF 卡的字体文件
│   ├── apps/<id>/    # 已安装到 TF 卡的受管动态应用目录
│   ├── data/<id>/    # TF 卡应用业务数据
│   └── cache/<id>/   # TF 卡应用缓存
└── ...               # 普通用户文件（书籍、图片、音乐、Notes 笔记目录、.sap 安装包等）
```

> 注：TF 卡 DFU 升级请求与状态记录写入原始 Flash `dfu` 分区末尾 8 KiB 保留扇区（`0x12FFE000`），不存放在 `/flash/` 文件系统中。

**关键规则**：
- 永远通过 `storage_app_path(buf, sizeof(buf), "<id>", STORAGE_APP_DATA, ...)` 获取实际安装卷上的目录（获取区域根目录时第 5 参数传 `""`，不可传 `NULL`），不要硬编码 `/flash/data/...` 或 `/sdcard/.epd/...`。
- `storage_app_path()` **不创建目录**，首次写入前调用 `storage_mkdirs()`。
- Flash 总容量仅 **4.375 MiB**，体量较大或携带资源的应用应安装到 TF 卡；读写 TF 卡的后台任务必须结合 `storage_card_session()` 校验卡会话有效性，响应拔卡与 USB 读卡器交接。

## 四、记账内存与资源治理

片内 HCPU SRAM 仅 **445.75 KiB**（主要用于系统栈、RTOS 内核与热点结构），而 HCPU PSRAM 有 **13.5 MiB**。平台通过记账式内存管理器按 `APP / PAGE / TASK / SERVICE` 作用域追踪动态应用的内存占用：

- **分配原则**：大块业务缓冲与数据结构一律使用 `epd_app_alloc(size, EPD_APP_PSRAM)` 并在 `GUI_APP_MSG_ONSTOP` 或任务结束时 `epd_app_free()`；自定义工作线程栈使用 `epd_thread_create_psram()`。
- **后台回收与持久化边界**：
  - 后台服务默认受保护，仅在调用 `epd_service_set_reclaimable(service, true)` 后才允许平台在低内存压力下主动回收。
  - `epd_background_t.flush` 是关机或存储交接前的 UI 线程落盘屏障；跨模块关闭的轻量状态恢复请使用 `epd_checkpoint_register()` / `epd_checkpoint_changed()` 冷状态检查点（详见 [受管异步操作与冷状态](../development/managed-operations.md)）。

## 五、页面与受管后台服务模型

动态应用的前台页面与后台服务共享同一套模块引用计数：

- **前台页面**：由 `app_main(intent_t intent)` 注册消息处理器，依次经历 `GUI_APP_MSG_ONSTART` → `ONRESUME` → `ONPAUSE` → `ONSTOP`。所有 LVGL 控件操作**必须在 UI 线程执行**。
- **受管后台服务**：在 `app.json` 声明 `"background": true` 并直接导出 `epd_app_background`（C 文件作用域须直接初始化结构体，不可赋值为另一个 `const` 变量）：

```c
#include "services/app_service.h"

static void my_worker(epd_service_t *service)
{
    while (!epd_service_cancelled(service)) {
        /* epd_service_wait 的超时单位是 RT-Thread ticks，而非毫秒 */
        uint32_t events = epd_service_wait(service, RT_TICK_PER_SECOND);
        if (events & EPD_SERVICE_STOP) {
            break;
        }
        if (events & EPD_SERVICE_WAKE) {
            if (epd_service_sleep_acquire(service)) {
                /* 执行后台工作 */
                epd_service_sleep_release(service);
            }
            epd_service_ui_request(service, 100u);
        }
    }
}

const epd_background_t epd_app_background = {
    .run = my_worker,
    .stack_size = 8192u, /* 2048 ~ 32768 字节 */
    .priority = 24u,     /* 20 ~ RT_THREAD_PRIORITY_MAX - 1 */
    .network = true,
};
```

## 六、多语言与动态界面缩放

- 应用文本定义在 `i18n/strings.json` 中，包含顶层 `locales` 与 `strings` 两个字段，语言代码遵循 `zh_cn`、`en_us` 格式：

```json
{
  "locales": ["zh_cn", "en_us"],
  "strings": {
    "demo_title": {
      "zh_cn": "示例应用",
      "en_us": "Demo App"
    }
  }
}
```

- 编译时工具链会生成 `epd_strings.h`，在 **UI 线程**通过 `epd_get_str(demo_title)` 获取当前语言文本（格式化文本使用生成的 `EPD_FMT_<key>()` 宏；禁止在后台线程调用 `epd_get_str()`）。
- 界面像素与触控尺寸统一通过 `epd_ui_px()` 与 `epd_ui_touch()` 缩放，并通过 `epd_app_ui_listen()` 监听 `EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY`（回调内比对 `epd_ui_scale_revision()` / `epd_locale_revision()`）实现无重启切换。

## 相关文档

- [应用开发快速开始](quick-start.md)
- [系统架构总览](../architecture/architecture.md)
- [应用生命周期与后台服务](../development/application-lifecycle.md)
- [术语与缩写](../reference/glossary.md)
