---
title: "ADR-007：便携式 App SDK 与 Stage B 预检"
---

# ADR-007：便携式 App SDK 与 Stage B 预检

## 状态

已采纳（扩展 [ADR-004](004-dynamic-application-model.md)）

## 背景

在早期工作流中，开发动态应用面临四项阻碍外部生态扩展的问题：

1. **环境门槛过高**：开发者必须克隆整个固件主仓库及庞大的 `SiFli-SDK` 子模块，并从头编译整机固件以获取 `main.elf` 与 `app-profile.json`。
2. **兼容性过于脆弱**：旧版 `build_id` 对实现文件或内部变化过于敏感，固件做内部 Bug 修复就可能导致已分发 `.sap` 被判定不配套。
3. **运行库符号覆盖不全或重复封装**：动态应用若需调用 LVGL 9、cJSON 或标准库数学/字符串函数，缺乏统一导出清单容易引发链接失败或盲目手写包装层导致 Flash 膨胀。
4. **坏包破坏现有应用**：若只校验 `.sap` 文件哈希而不检查 `.so` 的 ELF 重定位符号，缺失符号或非法导入私有内存符号的坏包会先停掉并覆盖旧版本，直到启动时才失败。

## 决策

建立面向外部开发者的**四位一体工具链与运行时安全网**：

### 1. 便携式 App SDK（`epd-app-sdk-<board>.zip`）与统一 CLI（`epd_dev.py`）

- 由 `tools/build_app_sdk.py`（并集成进 `tools/build_release.py` 发布流水线）生成与固件版本严格配套的独立压缩包，内置 `firmware/exports.json`、完整公开 `include/` 头文件、构建/校验/推送工具链（`tools/`）、4 个官方模板（`hello`、`cfgdemo`、`managed`、`ai`）以及面向 IDE 与 AI 助手的 `docs/{api-index.json,app.schema.json,AGENTS.md}`。
- 统一提供 `tools/epd_dev.py` 作为标准开发入口，覆盖 `init`、`check`、`build --compile-commands`、`push`、`device-info`、`logs` 与 `diag`。
- 同时提供纯 Python 零工具链离线核验工具 `tools/check_community_sap.py`，便于社区提交与 CI 自动审计第三方 `.sap` 包。

### 2. 零代码膨胀运行库导出表

- 通过 `tools/gen_platform_exports.py` 生成并维护 `src/ui/platform/app_runtime_exports.c`，使用 `RTM_EXPORT` 直接将主固件中已有的 **486 个** LVGL v9、cJSON、libc、POSIX 与 libm 函数地址注册到动态符号表，无包装桩代码膨胀。

### 3. 构建溯源 `build_id` 与板型隔离（`target`）

- `tools/app_profile.py` 对包含 `platform_commit`、`sdk_commit`、编译器与参数、`rtconfig.h`/`cconfig.h`、56 个公开 `.h` 及计算组件接口的完整 profile 计算 `build_id`（同一提交下的 `release` 与 `DEBUG_CONSOLE=1` 共享同一 `build_id`）；`tools/package_app.py` 打包时自动注入 `"target"`（如 `sf32lb57-epd-gyd7n6_hcpu`）。
- 固件端安装校验严格比对 `EPD_APP_TARGET` 与 `EPD_APP_ABI`（`2`）并执行 Stage B 符号解析，而不要求 `build_id` 逐字一致，因此保持公开 ABI 稳定的内部实现迭代不会阻断存量应用安装。

### 4. 设备端 Stage B 流式 ELF32 安装预检与结构化反馈

- 安装器（`app_package.c` / `app_installer.c` / `app_sap.c`）在**停用旧版应用之前**，以流式低内存方式解析 `.so` 的 `SHT_DYNSYM`（检查 `app_main`、`epd_app_info` 及按需 `epd_app_background`）与 `SHT_REL` 重定位项（包含 `STB_WEAK` 弱符号），拦截 32 个 `PRIVATE_MEMORY_IMPORTS` 并逐项对照固件 RTM 表解析。
- Web Portal（`/api/info`、`/api/apps`、`PUT /api/package`、`GET /api/package`）返回包含 `upload`、`reason_code`、`missing_symbol`、`code_committed` 与 `data_pending_recovery` 的结构化 JSON，失败时可直接定位缺失符号名且旧应用保持原运行状态。

## 理由

- **显著降低外部上手门槛**：外部开发者只需解压与设备固件配套的 `epd-app-sdk` 与 ARM GCC 即可进入“编码 → 校验 → 推送”闭环。
- **左移 + 兜底双重防线**：构建期（`epd_dev.py check`）、社区审计（`check_community_sap.py`）和设备端 Stage B 预检共享同一套符号规则与 32 项私有原语黑名单，将绝大部分符号不兼容问题拦截在发布与安装之前。

## 后果

### 正面影响

- 外部开发者与平台固件仓库彻底解耦，同时保证头文件、导出表与机器可读产物（SDK 内置 `api-index.json`、`app.schema.json`、`AGENTS.md` 以及文档站点自动生成的 `llms.txt`）单一事实来源；
- 升级失败不中断旧版应用，错误码可被 CLI、Web UI 和自动化测试直接消费。

### 负面影响与应对

- **发布流程必须保证固件包与 App SDK 同步产出**：通过 `tools/build_release.py` 强制同批次打包固件与配套 `epd-app-sdk-<board>.zip` 并在输出清单校验 `ptab.json` 范围，杜绝版本错配。

## 替代方案

- **仅依赖构建期检查，不做设备端 ELF32 预检**：无法防御用户手动拷贝旧版、跨板型或篡改的 `.sap` 包到 TF 卡安装，存在覆盖坏包风险，故未采纳。

## 相关文档

- [应用开发快速开始](../../content/getting-started/quick-start.md)
- [应用运行时与安装事务](../../content/architecture/application-runtime.md)
- [SAP 安装包格式与预检](../../content/reference/sap-format.md)
- [设备 Portal HTTP API](../../content/reference/portal-api.md)
- [版本发布与配套打包](../../content/build/release.md)
