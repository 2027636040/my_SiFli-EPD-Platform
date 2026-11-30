---
title: "版本发布与配套打包"
description: "使用 tools/build_release.py 一键生成带写后校验与保数据配置的固件发布包及配套 epd-app-sdk，并用 check_community_sap.py 执行离线验包。"
---

# 版本发布与配套打包

一次完整的平台发布同时交付**设备固件包**与**配套便携应用开发包（`epd-app-sdk`）**，确保外部应用开发者基于完全一致的 `target`、`build_id` 与 `exports.json` 构建可稳定安装的 `.sap` 包。

## 一、编译出厂固件与预装八应用

在已激活 SDK 环境的平台源码根目录执行（默认发布版；如需极限裁剪 Flash 可追加 `RELEASE_SLIM=1`）：

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards `
  PREINSTALL=books,weather,ai_demo,board,calendr,gallery,music,notes `
  STORAGE_IMAGE=1 -j8
```

- 预装组合涵盖书架、天气、AI 对话、内容看板、日历、图库、音乐与笔记，总占用必须落在 4.375 MiB LittleFS 预算内。
- 如需同步交付其他可选应用（如 `words`、`hello`），在 `APPS=` 中补充并留存对应 `app-packages/<id>.sap` 与 `modules/<id>/output/<id>.so.nostrip`。

## 二、一键生成发布交付物（`tools/build_release.py`）

完成上述固件构建后，运行 [tools/build_release.py](../../../tools/build_release.py) 自动校验全部分区镜像大小并打包两个配套 ZIP：

```powershell
python tools/build_release.py `
  --firmware project/build_sf32lb57-epd-gyd7n6_hcpu `
  --output outputs/release-v0.5.4
```

输出目录自动生成以下标准交付物：

| 产物 | 内容与用途 |
| --- | --- |
| `epd-firmware-<board>.zip` | 自包含固件交付包：校验必需核心镜像及全部 `ptab.json` 上限后的分区镜像（含按板型自动归集并统一重写为正斜杠 `/` 相对路径的 `waveform/epd_waveform.bin`）、强制 `verify: true` 的 `sftool_param.json`（全量出厂烧录，仅在 `sftool_param.json` 实际引用时打包 `fs_root.bin`）、剔除 `fs_root.bin` 的 **`sftool_param_preserve_data.json`**（保留用户数据升级）、`app-profile.json`、`epd_app_profile.h` 与 `release-manifest.json`（含 `has_factory_fs_image` 标记）。 |
| `epd-app-sdk-<board>.zip` | 面向外部应用开发者的便携 SDK（由 `tools/build_app_sdk.py` 生成）：含 `firmware/`（`exports.json`、`app-profile.json`、`rtconfig.h`、`cconfig.h`、`ptab.h`、`custom_mem_map.h`、`rtua.py`、`epd_app_profile.h`）、`include/` 镜像头文件、`tools/`（含 `epd_dev.py` 与 `check_community_sap.py`）、`templates/{hello,cfgdemo,managed,ai}`、`docs/{api-index.json,app.schema.json,AGENTS.md}` 与 `sdk-manifest.json`。 |
| `release-manifest.json` | 顶层发布清单：记录 `board`、`build_id`、`platform_commit`、`sdk_commit`、全部镜像的地址/字节数/上限/SHA-256，以及两个 ZIP 的 SHA-256。 |

::: tip 单独产出便携 SDK
若仅需重新生成便携应用 SDK，可直接运行：
```powershell
python tools/build_app_sdk.py --firmware project/build_sf32lb57-epd-gyd7n6_hcpu --output-zip outputs/epd-app-sdk.zip
```
:::

## 三、批量校验待分发的 `.sap` 应用包

发布或接收社区提交的 `.sap` 安装包前，使用零工具链校验器对照本次发布的 `exports.json` 逐一验包：

```powershell
# 1. 若未单独解压 SDK，可先提取 exports.json
python tools/check_app_imports.py export `
  --firmware project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf `
  --profile project/build_sf32lb57-epd-gyd7n6_hcpu/app-profile.json `
  --output outputs/exports.json

# 2. 对每个待发布 .sap 执行零工具链完整核验
python tools/check_community_sap.py project/build_sf32lb57-epd-gyd7n6_hcpu/app-packages/books.sap `
  --exports outputs/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu
```

如需为批量发布的多个官方/第三方应用生成带完整性校验的应用分发目录（`app-catalogue.json`），也可运行 `python tools/release_catalog.py`。

## 四、离线符号归档与发布检查表

调试符号不包含在面向终端用户的 `epd-firmware-<board>.zip` 中，维护者须随版本号另行归档：
- 固件 `main.elf` 与映射文件；
- 每个交付应用的 `<id>.so.nostrip`（及私有库 `.so.nostrip`）。

| 阶段 | 检查项 | 验收标准 |
| --- | --- | --- |
| 源码与版本 | 核对 `release-manifest.json` 中的 `platform_commit` 与 `sdk_commit` | 源码树干净且对应提交可追溯。 |
| 回归测试 | 运行 `python tests/run.py full`（及 Ubuntu CI `linux-asan`）与 `python tests/hardware/desktop_smoke.py --port COM9` | 主机回归与 V1.1 单 USB-C 基线报告绿灯完整。 |
| 交付自包含 | 将 `epd-firmware-<board>.zip` 与 `epd-app-sdk-<board>.zip` 解压到全新目录测试 | `sftool` 配置均不依赖构建机绝对路径；`epd_dev.py init` + `build` 在独立目录通过。 |
| 隐私与安全 | 检查预装镜像 `fs_root.bin` 与示例配置 | 无个人账号、Wi-Fi 密码、AI/语音 API Key 或测试临时文件。 |
| 变体抽检 | 核对目标发布变体（`release` 或 `RELEASE_SLIM=1`）串口 `epd_boot:` 横幅 | `target`、`variant`、`abi=2`、`build_id` 与清单完全一致。 |

## 相关文档

- [固件与应用构建指南](building.md)
- [构建配置与分区表](build-configuration.md)
- [ADR-007：便携式 App SDK 与 Stage B 预检](../architecture/decisions/007-portable-sdk-and-stage-b-preflight.md)
- [ADR-008：固件构建变体与裁剪策略](../architecture/decisions/008-firmware-build-profiles.md)
