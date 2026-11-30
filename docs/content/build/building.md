---
title: "固件与应用构建指南"
description: "涵盖仓内 SCons 主固件构建、动态应用与预装镜像生成、便携式 epd-app-sdk 产出、TF 卡 DFU 打包与备份导入。"
---

# 固件与应用构建指南

本页覆盖平台固件全量编译、仓内动态应用编译、独立 `epd-app-sdk` 产出、出厂预装镜像生成与 TF 卡 DFU 更新打包。所有仓内命令均在 `SiFli-EPD-Platform` 根目录的 PowerShell 中执行，默认板型为 `sf32lb57-epd-gyd7n6_hcpu`（板级目录 [boards/sf32lb57-epd-gyd7n6](../../../boards/sf32lb57-epd-gyd7n6)）。

## 工具要求与准备环境

| 任务 | 所需工具 | 入口 |
| --- | --- | --- |
| 编译固件与动态应用 | SiFli-SDK 配套 Python、SCons、Arm GNU 工具链（使用已有 PNG 无需 Node.js） | 仓库根目录 `scons` 或 `tools/epd_dev.py` |
| 离线校验 `.sap` 安装包 | 仅需 Python 3（零工具链，无需 ARM GCC） | `tools/check_community_sap.py` |
| 从 SVG 重新生成平台图标 | Node.js 22.x、npm 与 `sharp@0.34.4` | 见 [图像、图标与阅读字体](../development/application-resources.md) |

首次搭建见 [固件编译与首次烧录](../getting-started/getting-started.md#一准备开发环境)。每次打开新终端需激活环境；SDK、Python 依赖或 SD 卡组件变更后重新执行 `prepare_build.py`：

```powershell
git submodule update --init --recursive
. .\SiFli-SDK\export.ps1
python tools/prepare_build.py
```

## 一、构建平台固件

基础命令（默认 `release` 变体，不含平台调试 MSH 命令）：

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards -j8
```

常用构建变体（完整参数说明见 [构建配置与分区表](build-configuration.md#二构建变体矩阵)）：

```powershell
# 调试控制台版（启用 28 条平台 MSH 调试命令，保持运行态 LIGHT 策略与同提交 release 相同 build_id）
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards DEBUG_CONSOLE=1 -j8

# 串口回归版（运行态 IDLE 保持 UART RX 在线 + 启用 29 条平台 MSH 调试命令）
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards TEST_DEBUG=1 -j8

# 精简发布版（叠加 proj_release_slim.conf 裁剪 FinSH/断言/LVGL 日志，与上述两者互斥）
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards RELEASE_SLIM=1 -j8
```

产物位于 `project/build_sf32lb57-epd-gyd7n6_hcpu/`，包含 HCPU 固件（`main.elf`、`main.bin/ER_IROM1.bin`、`ER_IROM2.bin`）、ACPU 固件（`acpu/acpu.bin`）、启动镜像（`ftab/ftab.bin`、`bootloader/bootloader.bin`、`dfu/dfu.bin`）、文件系统镜像（`fs_root.bin`）、`app-profile.json`、`epd_app_profile.h` 与下载脚本。

## 二、构建动态应用（两种路径）

### 路径 A：使用 `epd_dev.py`（支持仓内与独立 `epd-app-sdk`）

推荐第三方应用与外部工程统一使用 [tools/epd_dev.py](../../../tools/epd_dev.py)，支持任意目录（含空格路径）、一键编译、导入校验、图标转 EZIP、打包 `.sap` 与生成 IDE `compile_commands.json`：

```powershell
# 创建工程
python tools/epd_dev.py init myapp --template hello --dir "C:/work/my app"

# 编译、校验符号、打包并生成 clangd 编译数据库
python tools/epd_dev.py build --dir "C:/work/my app" --compile-commands

# 离线零工具链二次验包（传入 exports.json 无需 ARM GCC；仓内有工具链时也可传 main.elf）
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports path/to/epd-app-sdk/firmware/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu

# 通过设备 Portal 无线推送安装
python tools/epd_dev.py push "C:/work/my app/output/myapp.sap" --host 192.168.169.1 --volume sd --user admin
```

如需为外部开发者打包独立便携 `epd-app-sdk`（内置公开头文件、`firmware/exports.json`、模板与 Schema）：

```powershell
python tools/build_app_sdk.py --firmware project/build_sf32lb57-epd-gyd7n6_hcpu
```

### 路径 B：仓内批量构建官方应用（`scons -C modules`）

完成一次主固件构建后，可批量构建 `modules/` 下的动态应用，产物输出至 `project/build_<board>/app-packages/<id>.sap`：

```powershell
scons -C modules APPS=hello -j8
scons -C modules APPS=weather,books,notes -j8
scons -C modules APPS=all FIRMWARE=build_sf32lb57-epd-gyd7n6_hcpu -j8
```

也可在编译主固件时一并构建指定应用：

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards APPS=weather,books -j8
```

| 参数 | 说明 |
| --- | --- |
| `APPS` | 逗号分隔的应用 ID；`all` 选择 `tools/native_apps.py` 中 `select_apps()` 定义的 9 个应用，省略或 `none` 不编应用。 |
| `FIRMWARE` | 配套固件目录名（相对 `project/`）或绝对路径；默认 `build_sf32lb57-epd-gyd7n6_hcpu`。 |
| `WORDS_DICTIONARY` | 可选的 WDB 词库路径（相对或绝对路径，需在同目录提供配套 `<file>.wdb.json` 报告；省略时自动解压仓内预置 `modules/words/assets/dictionary/library.wdb.gz`）。 |

### 应用集合对照

| 应用 | ID | `APPS=all` / `PREINSTALL=all` | 八应用发布预装 |
| --- | --- | --- | --- |
| 书架 | `books` | 包含 | 包含 |
| 天气 | `weather` | 包含 | 包含 |
| AI 对话 | `ai_demo` | 包含 | 包含 |
| 内容看板 | `board` | 包含 | 包含 |
| 日历 | `calendr` | 包含 | 包含 |
| 图库 | `gallery` | 包含 | 包含 |
| 音乐 | `music` | 包含 | 包含 |
| 笔记 | `notes` | 需显式指定 | 包含 |
| 单词 | `words` | 包含 | 不包含 |
| 触摸示例 | `hello` | 包含 | 不包含 |
| 网络示例 / 配置示例 | `netdemo`、`cfgdemo` | 需显式指定 | 不包含 |

## 三、构建预装文件系统镜像与备份导入

### 预装应用进 `fs_root.bin`

```powershell
# 构建并将指定应用写入 fs_root.bin，同时加入本次下载清单
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards `
  PREINSTALL=books,weather,ai_demo,board,calendr,gallery,music,notes STORAGE_IMAGE=1 -j8
```

- `PREINSTALL` 会自动构建对应应用并装入 4.375 MiB LittleFS 镜像；如同时指定 `APPS`，构建二者并集但仅预装 `PREINSTALL`。
- **注意**：`STORAGE_IMAGE=1` 烧录后会覆盖设备内部文件系统（TF 卡不受影响）。普通固件升级请省略 `STORAGE_IMAGE=1`。
- Windows 下制镜工具使用系统 ANSI 编码处理文件名，预置文件名请使用纯 ASCII 字符（文件内容可含中文 UTF-8）。

### 导入已有文件系统备份（`STORAGE_IMPORT`）

备份目录结构需包含 `migration.json`（`format: 1`，记录 `flash/` 全部文件与 16 KiB `ble.bin` 的 SHA-256）、`ble.bin` 与 `flash/`：

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards `
  STORAGE_IMPORT=C:/epd-backup PREINSTALL=weather -j8
```

`tools/lfs_image.py` 校验摘要并按当前分区表重建 `fs_root.bin`，同时将 `fs_root.bin` 和 `ble.bin` 加入下载清单（备份中已有同 ID 应用时预装不会覆盖）。

## 四、打包 TF 卡 DFU 更新包

通过设备端 **“设置 → 固件更新”** 进行免电脑升级时，使用 `tools/package_dfu.py` 打包同一次构建的指定镜像：

```powershell
# 打包 HCPU 主固件与内置资源
python tools/package_dfu.py --main --resources -o epd-update.zip

# 一次性打包主固件、内置资源、ACPU 与面板波形
python tools/package_dfu.py --all -o epd-update-full.zip
```

支持选项：`--main`、`--resources`、`--acpu`、`--waveform`、`--all`。将生成的 ZIP 复制到 TF 卡，在设备端确认更新后将自动重启完成擦写。若从无 DFU 的旧分区布局首次迁移，需先通过串口一起烧录新 `ftab`、`bootloader`、`main`、`acpu`、`dfu` 并擦除 `0x12FFE000` 起 8 KiB 初始化 DFU 持久化扇区。

## 五、主机与真机回归测试

```powershell
# 查看全部已登记主机套件与风险映射（tests/suites.json）
python tests/run.py --list

# 仅运行当前改动涉及的主机套件（秒级~1 分钟）
python tests/run.py --changed

# 主机快速 / 完整回归（需要 Visual Studio 2022 C++ 工具与 CMake；Linux ASan 套件自动探测 WSL 或在 Ubuntu CI 执行）
python tests/run.py quick --jobs 2
python tests/run.py full --jobs 2

# V1.1 单 USB-C 一键刷机校验 + epd_boot 核对 + 冒烟与性能基线对比（需先编好 TEST_DEBUG=1 固件）
python tests/hardware/desktop_smoke.py --port COM9
```

## 相关文档

- [构建配置与分区表](build-configuration.md)
- [版本发布与配套打包](release.md)
- [应用开发快速开始](../getting-started/quick-start.md)
- [崩溃取证与符号还原](../troubleshooting/dynamic-app-debugging.md)
