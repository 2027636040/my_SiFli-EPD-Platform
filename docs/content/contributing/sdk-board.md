---
title: "SDK 配套与板级适配"
description: "SiFli-SDK 子模块版本同步机制、字体与软件混音配套能力、项目板级目录与硬件引脚定义说明。"
---

# SDK 配套与板级适配

SiFli-EPD-Platform 基于 **SiFli SDK v2.5** 构建，将 SDK 作为 Git 子模块固定在 `SiFli-SDK/`，并通过独立的项目板级目录（`boards/sf32lb57-epd-gyd7n6/`）维护墨水屏硬件与外设配置。

## 一、SDK 子模块版本与同步机制

- 平台通过 `.gitmodules` 指向配套 SDK 仓库的 `EPD` 分支，但**实际构建版本由主仓库锁定的子模块提交号决定**（当前固定提交：`b27a6e122926187587a0fa88e3cbee27bbcbb2d6`）。
- 同步主仓库代码后，始终按主仓库记录检出对应提交（不要使用 `--remote` 擅自拉取未验证的最新提交）：

```powershell
git pull --ff-only
git submodule update --init --recursive
. .\SiFli-SDK\export.ps1
python tools/prepare_build.py
```

`tools/prepare_build.py` 会在准备依赖前强制校验 `SiFli-SDK/` 的 `HEAD` 是否与主仓库记录一致，避免因 SDK 漂移引入难以定位的链接或运行时异常。

## 二、SDK 配套能力与平台边界

配套 `EPD` 分支在官方 `release/v2.5` 基础上集成并协同了以下关键能力：

| 能力模块 | SDK 层职责 | 平台层职责 |
| --- | --- | --- |
| **无线驱动（AIC8800D40-N）** | 提供 WLAN 驱动库、模组固件与扫描缓存修复。 | 由 `src/services/net/` 统一管理连接策略、SoftAP、PAN 仲裁与低功耗唤醒。 |
| **TinyTTF 字体引擎** | 保持原有公开接口兼容，增强文件读取/定位/分配失败错误传播，清理失效尺寸缓存并防止未完成字形入缓存。 | `components/compute_reader_font/` 在平台侧自行限定静态 TrueType（`glyf`）格式、字形复杂度与 704 KiB 内存预算（不支持 CFF 轮廓）。 |
| **软件混音（`SOFTWARE_TX_MIX_ENABLE`）** | 开启软件混音后支持多路音频合成与增益/饱和修正；关闭时与上游路径一致。 | 目标板 `proj.conf` 默认开启 `CONFIG_SOFTWARE_TX_MIX_ENABLE=y`，实现音乐播放与触摸提示音混音；蓝牙 A2DP 播放下的分类音量适配需结合目标固件实测验证。 |
| **E0470A03 墨水屏底层与堆诊断** | 提供底层屏驱时序框架与内存堆分配失败诊断。 | `src/boards/epd_e0470a03_57x/` 负责波形文件管理、L8 旁路合并、85.4 Hz Ring-LUT / 42 Hz 零直流动画管线与热轨快停、动态 HV/VCOM 电源轨保活与首尾 HOLD 帧裁剪。 |
| **TLS 安全与硬件密码加速** | `mbedtls_228` 接入 SF32LB57 硬件 TRNG（`HAL_RNG`）、AES、SHA1/SHA256 加速与 `-O2` GCM，内置 18 个常见根 CA 证书（含 DigiCert、GeoTrust、COMODO、Certum 等）。 | 由 `src/platform/epd_tls_config.c` 与 `modules/common/http/` 复用平台时间校验与证书验证，无需应用打包根证书。 |

## 三、板级目录与硬件连接规范

项目构建目标为 `sf32lb57-epd-gyd7n6_hcpu`，板级定义位于 [boards/sf32lb57-epd-gyd7n6](../../../boards/sf32lb57-epd-gyd7n6)，通过 SCons `--board_search_path=../boards`（或 `$env:SIFLI_SDK_BOARD_SEARCH_PATH`）加载。

| 硬件子系统 | 当前板卡配置（PCB V1.1） |
| --- | --- |
| **主控与内存** | SF32LB57GYD7N6；16 MiB Flash、16 MiB PSRAM（HCPU 13.5 MiB / ACPU 2.5 MiB）、HCPU 445.75 KiB SRAM / ACPU 64 KiB SRAM。 |
| **墨水屏与电源** | E0470A03 面板（684×1216，16 灰阶），电源管理芯片 TPS65185 通过 I²C 读取 PG 就绪状态。 |
| **电池与电量计** | 505060 锂电池（2000 mAh，4.20 V 充电截止 / 3.40 V 放电截止），由 `src/boards/battery/battery_table_505060.c` 提供 101 点充放电查表曲线（0.1 mV 精度）；`battery_epd.c` 在 USB 接入、充电芯片截止且电压 ≥ 4100 mV 时执行硬件满电 100% 校准。 |
| **触摸屏（FT5446）** | I²C2 时钟 `PA04`、数据 `PA03`、中断 `PA02`、复位 `PA01`、供电控制 `PA05`（`CTP_3.3V`）。 |
| **TF 卡槽（SDMMC2）** | `PA51` 检测插卡，`PA52` 高电平控制 3.3 V 卡槽供电；固件在探测与插卡时上电，空槽或卸载释放完成后断电。 |
| **无线与 USB** | AIC8800D40-N Wi-Fi、LCPU 蓝牙（音频/PAN）、CherryUSB 原生 USB TF 卡读卡器、UART1（1000000 8N1）烧录与日志。 |
| **音频** | 扬声器功放（GPIO 54 使能 NS4150B）、PDM 麦克风、蓝牙音频输出。 |

## 四、向新板卡移植检查项

如果计划将平台移植到其他 SF32LB57 板型，请按顺序核对以下清单：
1. 在 `boards/<new_board>/` 下建立独立的引脚、外设与 `board.conf` 配置，在 `project/<new_board>/` 下建立配套 `ptab.json`、`custom_mem_map.h`、`link.lds`、`proj.conf` 与 `compute.json`，并同步更新 `project/SConstruct` 中的板型校验白名单。
2. 调整 `src/boards/` 中的屏驱分辨率、波形文件与电源时序，并确认 `wave_table` 分区足以容纳新波形。
3. 核对默认 `release`、`DEBUG_CONSOLE=1`、`TEST_DEBUG=1` 与 `RELEASE_SLIM=1` 四种构建变体均可成功编译且不超分区上限。
4. 同步登记 `tools/build_release.py`（`BOARD_WAVEFORMS`）与 `tools/package_dfu.py`（`BOARD`），再运行 `python tools/build_release.py` 核验分区边界并生成对应的 `epd-app-sdk-<new_board>.zip`（新板卡应用将携带新的 `target` 标识，自动防止与旧板 `.sap` 混装）。

## 相关文档

- [构建配置与分区表](../build/build-configuration.md)
- [扩展平台能力与导出规范](platform-development.md)
- [固件与应用构建指南](../build/building.md)
