---
title: "工程结构与开发工作流"
description: "对比独立 epd-app-sdk 与仓内开发双轨工作流，掌握工程目录规范、公开头文件地图、IDE 补全配置、导出符号核验与 ABI 兼容边界。"
---

# 工程结构与开发工作流

动态应用是独立构建、打包、安装与更新的原生 ARM32 模块，与平台固件通过 **ABI v2** 和 `RTM_EXPORT` 导出符号表解耦。

## 一、选择开发工作流

| 维度 | 独立便携 SDK（`epd-app-sdk`，推荐） | 平台全仓开发（`modules/<id>/`） |
| --- | --- | --- |
| 适用人群 | 第三方及社区动态应用开发者 | 平台维护者、需联调固件接口或复用 `modules/common/` 源码组件 |
| 是否需要编译主固件 | **不需要**（自带 `firmware/exports.json` 与头文件） | 需要先构建一次主固件生成 `main.elf` |
| 工程位置限制 | 电脑任意目录，支持含空格路径 | 须位于 `modules/<id>/`（目录名与 `id` 一致） |
| 核心工具链 | `tools/epd_dev.py`（`init` / `check` / `build` / `push` / `logs` / `diag`） | `scons -C modules APPS=<id>` 或 `epd_dev.py` |
| IDE 代码补全 | `epd_dev.py build --compile-commands` 自动生成 `compile_commands.json` | 同样支持 `--compile-commands` |

### 常用 `epd_dev.py` 命令速查

```powershell
# 1. 初始化模板（hello / cfgdemo / managed / ai）
python tools/epd_dev.py init myapp --template hello --dir "C:/work/my app"

# 2. 静态校验 app.json、i18n、exports.map 及已编译 .so 导入符号
python tools/epd_dev.py check --dir "C:/work/my app"

# 3. 编译、转图标、核验导入、打包 .sap 并生成 clangd compile_commands.json
python tools/epd_dev.py build --dir "C:/work/my app" --compile-commands

# 4. 零工具链离线校验（适合 CI 与社区分发）
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports firmware/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu

# 5. 通过设备 Portal 无线安装与查看设备状态
python tools/epd_dev.py push "C:/work/my app/output/myapp.sap" --host 192.168.169.1 --volume sd --user admin
python tools/epd_dev.py device-info --host 192.168.169.1 --user admin
```

### 仓内构建命令（需提前构建主固件）

```powershell
# 1. 先构建一次主固件（注意 --board_search_path）
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards -j8

# 2. 单独编译指定应用（输出至 project/build_<board>/app-packages/<id>.sap）
scons -C modules APPS=hello,notes -j8
```

## 二、标准应用工程结构

| 文件 / 目录 | 必需 | 职责 |
| --- | --- | --- |
| `app.json` | 是 | 应用身份、版本、多语言名称、后台/设置/锁屏/休眠封面（`sleep_cover`）/桌面小工具（`widgets`）/文件关联声明（规范见 [应用清单](../reference/app-manifest.md)）。 |
| `exports.map` | 是 | GNU ld 版本脚本，限定仅导出 `app_main`、`epd_app_info`、可选 `epd_app_background` 及 `module_init`/`module_cleanup`。 |
| `SConstruct` / `SConscript` / `rtconfig.py` | 是 | 构建入口；`epd_dev.py init` 自动生成同时兼容 `EPD_SDK` 与仓内的便携 `SConstruct`。 |
| `i18n/strings.json` | 推荐 | 中英文界面文本源表，编译时生成 `output/i18n/epd_strings.h`（详见 [多语言本地化](multilingual.md)）。 |
| `assets/icon.png` | 推荐 | 入口图标，打包时自动通过 SDK `ezip.exe` 转为 `icon.ezip`；附属 `assets/` 与 `res/` 文件合并打入包内 `res/`。 |
| `*.c` / `*.h` | 是 | 页面 UI、后台服务与业务逻辑。 |

### 应用 ID 规范

- 匹配 `^[a-z0-9_]{1,7}$`（1～7 位小写字母、数字或下划线）。
- 禁止使用保留名：`all`、`none`、`Main`、`settings`、`files`、`portal` 以及内置页面 ID。
- `app.json` 中的 `id`、`EPD_APP_DEFINE("<id>")`、主模块 `<id>.so` 必须完全一致。

## 三、公开头文件与导出符号边界

构建系统会自动将公开头文件目录加入编译器包含路径（仓内来自 `src/` 与 `components/`，便携 SDK 来自 `<sdk>/include/`）：

| 头文件 | 主要能力 |
| --- | --- |
| `platform/epd_app.h` | 页面声明、控件、轻提示、42 Hz 动画、休眠封面、刷新、实体键、缩放（自动包含 `epd_ui_scale.h`、`epd_memory.h`、`epd_widget.h`、`app_background.h`、`epd_operation*.h`、`epd_resource*.h`、`epd_cold_*.h`） |
| `platform/epd_widget.h` | 桌面小工具快照与 L8 画布发布（`epd_widget_publish` / `publish_canvas` / `clear`） |
| `platform/epd_keyboard.h` | 全局中英文拼音与语音输入键盘 |
| `platform/epd_i18n.h` / `platform/epd_locale.h` | `epd_get_str()` 与动态语言版本查询 |
| `platform/epd_app_font.h` / `platform/epd_reader_font.h` / `platform/app_image.h` / `platform/epd_image.h` | 阅读字体、公共 EZIP 图片与硬件 JPEG/EPIC/EZIP 加速 |
| `platform/epd_system.h` / `platform/epd_sound.h` / `platform/epd_lock.h` / `services/frontlight.h` / `ui_settings.h` | 通知、媒体会话、音量提示音、前光控制、动态锁屏与系统设置查询 |
| `platform/epd_file_picker.h` / `platform/epd_date_picker.h` / `platform/epd_calendar.h` / `platform/epd_reminder.h` | 系统文件选择器、日期选择器、日历计算与常驻提醒 |
| `platform/epd_ai.h` / `platform/epd_speech.h` / `platform/epd_record.h` / `platform/epd_pcm_output.h` / `platform/epd_tls_config.h` | 使用设备托管凭据（应用不存 API Key）的受管 AI、在线 ASR/TTS、录音、PCM 输出与 TLS 时间配置 |
| `platform/epd_activity_work.h` / `platform/epd_compute.h` / `platform/epd_render_profile.h` | 大块任务资源准入、跨核计算客户端与渲染耗时采样 |
| `platform/app_content.h` / `platform/epd_app_library.h` | 文件内容交接与私有库 `codecs/<lib>.so` 加载 |
| `services/app_service.h` | 受管后台服务、事件等待、休眠锁与看板摘要发布 |
| `services/storage.h` / `services/storage_file.h` | 存储卷查询、应用路径、原子提交与记录读写 |
| `services/net/network.h` / `services/system_time.h` | 统一网络状态与系统时间格式化 |

### 运行库自动导出与二进制兼容规则

1. **运行库增量导出**：主固件 `main.elf` 的 `RTMSymTab` 汇集了平台核心 API 与 RT-Thread/SDK 导出，其中 [app_runtime_exports.c](../../../src/ui/platform/app_runtime_exports.c) 零代码膨胀增量导出了常用 LVGL v9 控件/绘图 API、只读 cJSON 助手与 libc/POSIX/math 函数（实时导出计数与完整可用列表见 [导出符号与头文件索引](../reference/api-index.md) 与 `epd-app-sdk/firmware/exports.json`）。
2. **`build_id` 溯源与跨版本兼容**：[tools/app_profile.py](../../../tools/app_profile.py) 对包含 `platform_commit`、`sdk_commit`、编译器与参数、`rtconfig.h`/`cconfig.h`、56 个公开 `.h` 及计算组件接口的完整 profile 计算 `build_id`（同提交下的 `release`、`DEBUG_CONSOLE=1` 与 `TEST_DEBUG=1` 共享同一 `build_id`）。固件升级后存量 `.sap` 的兼容性由 `abi == 2`、`target` 核对与 Stage B 符号解析保障，不要求 `build_id` 逐字一致。
3. **三道符号安全防线**：
   - 构建期：`epd_dev.py build` / `tools/check_app_imports.py` 对照 `exports.json`（或 `main.elf`）拦截未导出符号与 32 个平台内部记账结算/受信任上下文原语；
   - 离线/CI 期：`tools/check_community_sap.py` 无需 ARM 工具链即可完成同等校验；
   - 安装期：设备端在停止旧版本应用前执行 `target` 核对与 **Stage B 流式 ELF32 符号预检**（覆盖所有未定义重定位，含 `STB_WEAK`），不匹配直接返回 `wrong_target` 或 `missing_import` + `missing_symbol`。

## 四、安装包、存储与调试符号

- **双存储卷定位**：始终使用 `storage_app_path()`，切勿硬编码 `/flash/` 或 `/sdcard/.epd/`；内部 Flash LittleFS 总容量 4.375 MiB，大体积应用建议安装至 TF 卡（`--volume sd`）。
- **原子更新顺序**：设备安装器先将 `.sap` 解包到 `.app-install`、校验 SHA-256、核对 `target` 与 Stage B 符号，**全部通过后才请求退出旧应用并原子切换目录**；坏包不会中断正在运行的旧版本。
- **保留调试符号**：发布应用时务必随 `.sap` 一同归档 `output/<id>.so.nostrip`，以便使用 [崩溃取证与符号还原](../troubleshooting/dynamic-app-debugging.md) 分析故障。

## 相关文档

- [应用开发快速开始](../getting-started/quick-start.md)
- [应用生命周期与后台服务](application-lifecycle.md)
- [平台接口总览与导出规则](../reference/api-reference.md)
- [示例与模板源码索引](/guides/examples/)
