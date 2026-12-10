---
title: "固件编译与首次烧录"
description: "面向平台固件开发者：在 Windows 准备 SiFli-SDK 环境、编译含示例应用的完整固件并通过 UART 完成首次烧录与验收。"
---

# 固件编译与首次烧录

本教程面向需要从源码编译主固件、定制板级驱动或预装出厂镜像的**固件与平台开发者**。当前默认目标板为 `sf32lb57-epd-gyd7n6_hcpu`（SF32LB57 主控、684×1216 墨水屏、16 MiB Flash、16 MiB PSRAM 与 TF 卡）。

::: tip 只想开发动态应用？
如果手头设备已有配套固件，建议直接使用无需编固件的 [应用开发快速开始](quick-start.md)。
:::

## 一、准备开发环境

1. 安装 **Git** 与 **[uv](https://docs.astral.sh/uv/getting-started/installation/)**（用于管理 SDK 指定的 Python 环境与依赖）：

```powershell
winget install --id=astral-sh.uv -e
```

2. 重新打开 PowerShell，确认 `git --version` 与 `uv --version` 可用；克隆仓库并进入根目录（包含 `src/`、`project/`、`modules/`、`SiFli-SDK/`）：

```powershell
git clone https://github.com/OpenSiFli/SiFli-EPD-Platform.git
Set-Location SiFli-EPD-Platform
git submodule update --init --recursive
```

3. 首次安装 SDK 工具链、激活当前终端环境并准备项目组件：

```powershell
& .\SiFli-SDK\install.ps1
. .\SiFli-SDK\export.ps1
python tools/prepare_build.py
```

- 每次打开新的 PowerShell 终端均须重新运行 `. .\SiFli-SDK\export.ps1`。
- 若 PowerShell 禁止执行脚本，可先在当前窗口运行 `Set-ExecutionPolicy -Scope Process Bypass`。
- `prepare_build.py` 会核对固定 SDK 提交、通过 `uv` 安装字体压缩依赖 `zopfli`、构建本地 TF 卡 Conan 软件包并安装 `project/sf-pkg.yaml` 声明的组件；成功后打印 `Build dependencies prepared.`。

4. 验证激活结果：

```powershell
Get-Command python,scons,arm-none-eabi-gcc,sftool
$env:SIFLI_SDK
```

## 二、编译带预装应用的首次固件

从仓库根目录运行：

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards PREINSTALL=store STORAGE_IMAGE=1 -j8
```

- `PREINSTALL=store` 会同步编译应用商店（`app-packages/store.sap`）并将其预装到内部文件系统镜像 `fs_root.bin`（如需一次性预装全部 8 个官方应用，可传 `PREINSTALL=books,weather,ai_demo,calendr,gallery,music,notes,store`）。
- `STORAGE_IMAGE=1` 将 `fs_root.bin` 加入本次下载清单，**烧录后会覆盖设备内部文件系统**（TF 卡内容不受影响）。后续仅更新固件而保留用户数据时，请省略 `STORAGE_IMAGE=1`。
- 若需在开发期间使用交互式串口控制台（运行态空闲采用 `IDLE` 保持 UART RX 在线，并开启 `EPD_DEBUG_CONSOLE` 门控的平台 MSH 调试命令），请在命令中追加 `TEST_DEBUG=1`；各变体区别见 [构建配置与分区表](../build/build-configuration.md#二构建变体矩阵)。

输出产物位于 `project/build_sf32lb57-epd-gyd7n6_hcpu/`，其中前 128 KiB（`ftab` 与 `bootloader`）为 SDK 保留引导区，其余分区由 [ptab.json](../../../project/sf32lb57-epd-gyd7n6_hcpu/ptab.json) 从偏移 `0x00020000` 起定义：

| 镜像文件 | Flash 起始地址 | 用途 |
| --- | --- | --- |
| `ftab/ftab.bin` | `0x12000000` | 启动镜像表（SDK 保留前 64 KiB） |
| `bootloader/bootloader.bin` | `0x12010000` | 二级引导程序（SDK 保留次 64 KiB） |
| `main.bin/ER_IROM1.bin` | `0x12020000` | HCPU 主固件代码（3,808 KiB） |
| `main.bin/ER_IROM2.bin` | `0x123D8000` | 固件内置公共资源（6,520 KiB，含 Wi-Fi 模组固件与默认系统字体） |
| `acpu/acpu.bin` | `0x12A36000` | ACPU 配套计算固件（920 KiB） |
| `epd_waveform.bin` | `0x12B20000` | 预构建面板波形二进制（256 KiB，随仓库提供于 `src/boards/epd_e0470a03_57x/waveform/`） |
| `fs_root.bin` | `0x12B60000` | 4.375 MiB 内部 LittleFS 文件系统（带 `STORAGE_IMAGE=1` 时烧录） |
| `dfu/dfu.bin` | `0x12FC0000` | TF 卡裸机 DFU 升级程序（256 KiB） |

::: info 配套烧录与保留区
- `ER_IROM1.bin` 与 `ER_IROM2.bin` 必须取自同一次构建。
- `0x12B1C000` 起的 16 KiB 为 BLE 配对保存区（`ble_store`），普通串口下载不擦写该区域。
:::

## 三、通过串口烧录

1. 连接开发板 UART1 通道至电脑，在 Windows 设备管理器“端口（COM 和 LPT）”中记下新增的 COM 编号（例如 `COM9`）。
2. 关闭占用该 COM 口的串口终端软件，执行下载脚本：

```powershell
& .\project\build_sf32lb57-epd-gyd7n6_hcpu\uart_download.bat
```

3. 看到 `please input the serial port num:` 提示时输入纯数字端口号（如 `9`）回车；若下载工具长时间停在等待连接阶段，短按板上复位键重新握手。

## 四、首次运行验收

烧录完成后复位开发板，打开串口日志查看器（参数 `1000000 8N1`，推荐使用不触发 DTR/RTS 复位的 CLI）：

```powershell
python tools/epd_dev.py logs --port COM9 --filter epd_boot --timeout 15
```

验收清单：
1. **核对启动横幅**：串口输出单行身份日志：
   ```text
   epd_boot: target=sf32lb57-epd-gyd7n6_hcpu variant=release abi=2 build_id=<hash> boot_session=<hex8>
   ```
   （若使用了默认 `release` 变体，设备在运行态普通空闲时会进入 `LIGHT` 睡眠并屏蔽 UART RX 中断；如需在串口持续交互输入 MSH 命令，请使用 `TEST_DEBUG=1` 变体。）
2. **核对桌面与预装应用**：墨水屏显示主桌面，找到 **应用商店**（英文界面为 **App Store**）点击进入，确认页面渲染与左上角返回按钮正常工作。
3. **核对 TF 卡应用机制**：插入 TF 卡后，系统在解锁桌面提示确认加载卡内应用，确认后 TF 应用入口才会显示在桌面。

## 下一步

- [设备连接与网页管理](device-management.md)：配置 Wi-Fi / 热点与 Web Portal 账户，实现无线传文件与 `epd_dev.py push`。
- [固件与应用构建指南](../build/building.md)：学习预装完整八应用、生成便携 `epd-app-sdk` 与打包 TF 卡 DFU 更新包。
- [应用开发快速开始](quick-start.md)：开始构建你的第一个动态应用。
