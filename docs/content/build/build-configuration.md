---
title: "构建配置与分区表"
description: "Kconfig 配置叠加顺序、4 种固件构建变体（含 RELEASE_SLIM）、ptab.json 存储与内存分区表，以及 app-profile 构建溯源说明。"
---

# 构建配置与分区表

平台基于 SiFli SDK 的 SCons 与 Kconfig 管理编译选项，由 `ptab.json` 统一约束 Flash、PSRAM 与 SRAM 分区，并通过 `tools/app_profile.py` 向动态应用同步构建与目标板配置。

## 一、Kconfig 合并顺序

构建时由 SDK `ResolveBoardConfig` 依次叠加下列配置，后项覆盖前项（最终值受 Kconfig 依赖约束），结果输出到 `build_<board>/.config` 与 `rtconfig.h`：

| 顺序 | 配置文件 | 职责 |
| --- | --- | --- |
| 1 | `boards/sf32lb57-epd-gyd7n6/hcpu/board.conf` | 板级外设、引脚驱动与硬件基础能力 |
| 2 | `project/proj.conf` | 平台通用功能选项 |
| 3 | `project/<chip>/proj.conf`（存在时） | 芯片系列级配置差异 |
| 4 | `project/sf32lb57-epd-gyd7n6_hcpu/proj.conf` | 目标板级完整平台配置（含 `CONFIG_SOFTWARE_TX_MIX_ENABLE=y` 等） |
| 5 | `project/proj_release_slim.conf`（仅 `RELEASE_SLIM=1` 时自动叠加） | 生产精简覆盖：关闭 FinSH/MSH、RYM、完整断言、LVGL 日志与断言、memtrace 及 ISR/浮点/线程名 ULOG 扩展 |

持久配置修改应提交到上述 `.conf` 或 `project/Kconfig.proj` 源文件，不要直接手改构建目录中的 `rtconfig.h`。

## 二、构建变体矩阵

[project/SConstruct](../../../project/SConstruct) 提供清晰的构建变体与辅助开关：

| 命令行开关 | 编译宏与覆盖配置 | `epd_boot` 变体名 | 运行态空闲策略（系统休眠均 `DEEP`） | `src/` 平台 MSH 命令 | 说明 |
| --- | --- | --- | --- | --- | --- |
| （无） | 默认配置 | `release` | `PM_SLEEP_MODE_LIGHT` | 不编入 | 标准发布版，保留 RT-Thread 基础 FinSH（含板级 `touch_probe` 与 `wlan_sdio`）及单行 `epd_boot:` 横幅。 |
| `DEBUG_CONSOLE=1` | `EPD_DEBUG_CONSOLE=1` | `release-console` | `PM_SLEEP_MODE_LIGHT` | 编入 28 条 | 与同提交 `release` 共享相同 `build_id`，用于接近发布态的问题排查。 |
| `TEST_DEBUG=1` | `EPD_TEST_DEBUG` + `EPD_DEBUG_CONSOLE=1` | `debug` | `PM_SLEEP_MODE_IDLE` | 编入 29 条（含 `epd_touch_test`） | 与同提交 `release` 共享相同 `build_id`；运行态空闲保持 UART RX 在线，适合串口交互与自动化硬件回归。 |
| `RELEASE_SLIM=1` | `EPD_RELEASE_SLIM=1` + `proj_release_slim.conf` | `release-slim` | `PM_SLEEP_MODE_LIGHT` | 完全移除 FinSH/MSH | 与 `TEST_DEBUG=1`/`DEBUG_CONSOLE=1` **互斥**；保留 `rt_kprintf`、`ulog_output`（保障 `.sap` 符号兼容）与蓝牙协议栈；关闭 `CONFIG_LV_USE_LOG`（`lv_log_add` 不可用）。 |
| `APP_RECOVERY=1` | `APP_RECOVERY=1` | 按主变体 | 按主变体 | 按主变体 | 强制进入应用恢复模式并禁止加载动态应用，用于卸载导致开机崩溃的 `.sap`。 |
| `INPUT_TEST=1` | `EPD_INPUT_TEST_ENABLED=1` | 按主变体 | 按主变体 | 搭配 `DEBUG_CONSOLE=1` / `TEST_DEBUG=1` 时额外启用 `ui_pointer`、`mem_topology`、`mem_blocks`（共 31 / 32 条） | 启用虚拟触控注入、阅读时序探针（`epd_reader_timing_wait_page`）与内存拓扑诊断命令（上述 3 条 MSH 命令仍受 `EPD_DEBUG_CONSOLE` 门控）。 |

## 三、物理分区表（`ptab.json`）

当前目标板 [project/sf32lb57-epd-gyd7n6_hcpu/ptab.json](../../../project/sf32lb57-epd-gyd7n6_hcpu/ptab.json) 从偏移 `0x00020000` 起定义业务分区，前 128 KiB（`ftab` 与 `bootloader`）为 SDK 保留引导区：

### Flash（`flash2`，基址 `0x12000000`，总计 16 MiB）

| 分区名 | 偏移 | 起始地址 | 上限大小 | 标签 / 用途 |
| --- | --- | --- | --- | --- |
| `ftab` / `bootloader` | `0x000000` / `0x010000` | `0x12000000` / `0x12010000` | 各 64 KiB | SDK 保留启动表与二级引导程序 |
| `main:1` | `0x00020000` | `0x12020000` | `0x3A0000`（3,712 KiB） | `HCPU_FLASH_CODE` 主固件代码 |
| `main:2` | `0x003C0000` | `0x123C0000` | `0x666000`（6,552 KiB） | `BUILTIN_RESOURCE` 固件内置资源 |
| `acpu` | `0x00A26000` | `0x12A26000` | `0x0F6000`（984 KiB） | `DFU_ACPU_FLASH` ACPU 计算固件 |
| `ble_store` | `0x00B1C000` | `0x12B1C000` | `0x004000`（16 KiB） | `KVDB_BLE_REGION` 蓝牙配对保存区 |
| `wave_table` | `0x00B20000` | `0x12B20000` | `0x040000`（256 KiB） | `CUSTOM_EPD_WAVE_TABLE` 预构建面板波形二进制 |
| `fs_root` | `0x00B60000` | `0x12B60000` | `0x460000`（4,480 KiB / 4.375 MiB） | `FS_REGION` 内部 LittleFS 文件系统 |
| `dfu` | `0x00FC0000` | `0x12FC0000` | `0x040000`（256 KiB） | `DFU_LOADER` TF 卡裸机升级程序 |

### PSRAM（`psram1`，基址 `0x60000000`，总计 16 MiB）

| 偏移 | 上限大小 | 标签 / 用途 |
| --- | --- | --- |
| `0x00000000` | `0x00D80000`（13.5 MiB） | `PSRAM_DATA` HCPU 应用堆、模块代码与图像缓冲 |
| `0x00D80000` | `0x00280000`（2.5 MiB） | `ACPU_PSRAM` ACPU 计算堆与共享交换区 |
| `0x00000000` | `0x00040000`（256 KiB） | `DFU_EXEC` 仅裸机 DFU 模式下复用的执行区 |

### 片内 SRAM（`hpsys_ram`，基址 `0x20000000`）

| 偏移 | 上限大小 | 标签 / 用途 |
| --- | --- | --- |
| `0x00000000` | `0x0006F700`（**445.75 KiB**） | `HCPU_RAM_DATA` HCPU 静态数据、中断栈与核心堆 |
| `0x0006F700` | `0x00010000`（**64 KiB**） | `ACPU_RAM_DATA` ACPU 片内 RAM |

## 四、双核计算配置与 `app-profile` 构建溯源

- 启用 `EPD_COMPUTE_ACPU` 时，主构建通过 `AddChildProj` 自动编译 `project/acpu/`，并读取 `project/compute-components.json` 与 `project/sf32lb57-epd-gyd7n6_hcpu/compute.json` 生成组件准入与注册表。
- [tools/app_profile.py](../../../tools/app_profile.py) 在固件构建时输出 `app-profile.json` 与 `epd_app_profile.h`（定义 `EPD_APP_BUILD_ID` 与 `EPD_APP_TARGET`）：
  - `build_id` 对完整 profile JSON 计算 SHA-256，输入包括 `platform_commit`、`sdk_commit`、`sdk_changes`、`sdk_submodules`、编译器版本、`module_cflags`/`ldflags`、`rtconfig.h`/`cconfig.h`、**56 个公开 `.h` 头文件**（`public_interface_files()`）及计算组件接口（同一 Git 提交下 `release`、`DEBUG_CONSOLE=1` 与 `TEST_DEBUG=1` 共享同一 `build_id`，新提交会更新 `build_id`）。
  - 固件升级后存量 `.sap` 安装包的兼容判定依赖 `abi == 2`、`target` 匹配与 Stage B 符号预检，不要求 `build_id` 逐字一致。
  - 动态应用继承 `rtconfig.h`、`cconfig.h`、`rtua.py`、`app-profile.json` 与 `exports.json`（或 `main.elf`），实现独立构建与严格符号对齐。

## 相关文档

- [固件与应用构建指南](building.md)
- [版本发布与配套打包](release.md)
- [日常调试与构建变体](../troubleshooting/development-debugging.md)
- [ADR-008：固件构建变体与裁剪策略](../architecture/decisions/008-firmware-build-profiles.md)
