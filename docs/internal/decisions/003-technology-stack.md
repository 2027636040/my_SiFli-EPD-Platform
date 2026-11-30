---
title: "ADR-003：技术栈选型"
---

# ADR-003：技术栈选型

## 状态

已采纳（2026 年随 SiFli SDK 2.5.x 与 LVGL 9 持续维护）

## 背景

在 SF32LB57（445.75 KiB HCPU SRAM、16 MiB PSRAM、16 MiB Flash）嵌入式硬件上构建支持独立安装应用、多格式阅读、Wi-Fi/蓝牙联网和音频混音的墨水屏平台，需要一套在资源效率、硬件适配度、动态加载能力与开发者生态之间高度匹配的技术栈。

## 决策

| 技术层 | 选定组件 | 选型定位 |
| --- | --- | --- |
| 芯片基础平台 | **SiFli SDK 2.5.x**（EPD 分支固定提交） | 集成 SF32LB57 外设驱动、E0470A03 屏驱、EPIC 硬件加速、无线/蓝牙协议栈与 LVGL 9 / CherryUSB |
| 实时操作系统 | **RT-Thread** | 线程调度、软件定时器、DFS 虚拟文件系统、PM 低功耗框架与 `dlmodule` 动态模块机制 |
| 图形与 UI 框架 | **LVGL 9**（SDK 集成） | 完整控件体系、矢量/图像解码扩展、L8 与 EPIC 硬件绘图适配、屏幕旋转支持 |
| 文件系统 | **LittleFS**（`/flash`）+ **FAT32**（`/sdcard`） | 内部存储掉电安全与磨损均衡 + 外置 TF 卡跨平台主机互通 |
| USB 协议栈 | **CherryUSB**（SDK 集成） | 提供 USB MSC（TF 卡读卡器）设备端功能 |
| 网络与数据 | **lwIP** + **mbedTLS** + **cJSON** | 轻量 TCP/IP 协议栈、HTTPS/TLS 传输、配置文件与 Portal API 序列化 |
| 字体与音频 | **TinyTTF**（系统 UI）+ **`epd/reader-font`**（阅读正文）+ **SDK 软件混音** | 清晰划分系统字体与阅读字体的兼容边界；开启 `CONFIG_SOFTWARE_TX_MIX_ENABLE=y` 支持多路混音 |

## 关键技术权衡与边界说明

### 1. RT-Thread 与 `dlmodule`

相比 FreeRTOS 或 Zephyr，RT-Thread 原生集成在 SiFli SDK 2.5.x 中，并提供成熟的 `RTM_EXPORT` 符号表与 ARM32 ELF `dlmodule` 加载器，使平台能够以最小侵入构建 `.sap` 动态应用生态。

### 2. LVGL 9 与墨水屏适配

LVGL 9 通过 SDK 统一集成并支持原生 EPIC 硬件 2D 加速。平台在其渲染管线之上叠加了 `epd_refresh.c` 刷新协调、L8 旁路直写和动态横屏（`LV_DISPLAY_ROTATION_270`），既保留了现代化 UI 开发体验，又避免了通用 GUI 框架的冗余整帧刷新。

### 3. 系统字体与阅读字体的格式边界

- **SDK TinyTTF（上游接口保持兼容）**：保留上游原有公开接口以及 TTF/CFF 兼容能力。
- **平台阅读字体组件（`components/compute_reader_font`）**：出于 ACPU 704 KiB 有界堆与确定性轮廓预算考量，在独立组件编译期显式启用 `STBTT_GLYF_ONLY` 与轮廓点数上限，仅支持 `glyf` 轮廓的静态 TrueType（TTF/TTC 及内置 FTZ1 压缩包），对 CFF 轮廓明确返回 `CRF_UNSUPPORTED_FONT`。两者职责隔离、互不干扰。

### 4. 软件混音配置

板级配置 `project/sf32lb57-epd-gyd7n6_hcpu/proj.conf` 启用 `CONFIG_SOFTWARE_TX_MIX_ENABLE=y`，借助 SDK 音频管线在发送端完成多路混音，允许音乐后台播放与前台触摸/通知提示音和平共存。

### 5. 双文件系统互补

- **LittleFS（`/flash`，4.375 MiB）**：针对 NOR Flash 设计，提供写时复制掉电保护与磨损均衡，承载系统配置、预装核心应用和持久化元数据。
- **FAT32（`/sdcard`）**：直接被 Windows / macOS / Linux 识别，配合 CherryUSB 读卡器模式让用户零驱动拷贝电子书、字体、音乐与 `.sap` 包。

## 后果

### 正面影响

- 与芯片原厂 SDK 高度同源，外设驱动、低功耗电源管理与 EPIC 加速开箱即用；
- 面向外部应用开发者仅暴露标准 C99 + LVGL 9 + 平台头文件的清晰接口面，无需理解底层 RT-Thread 内部细节。

### 负面影响与应对

- **对固定 SDK 子模块提交存在配套依赖**：通过 `.gitmodules` 锁定提交并由 `tools/prepare_build.py` 自动校验，确保多机构建一致；
- **Flash 与 SRAM 空间需要持续守卫**：通过 [ADR-008](008-firmware-build-profiles.md) 的多构建变体与组件 `-Oz` 裁剪控制固件体积。

## 替代方案

- **嵌入式 Linux + Qt/WebKit**：开发生态更重，但需要更大 RAM/Flash、秒级冷启动且待机功耗远高于 RTOS，与低功耗长待机墨水屏定位冲突。
- **纯裸机/自研微内核**：缺乏成熟文件系统、网络、蓝牙与动态模块加载基础设施，维护成本过高。

## 相关文档

- [系统架构总览](../../content/architecture/architecture.md)
- [SDK 配套与板级适配](../../content/contributing/sdk-board.md)
- [阅读字体组件](../../../components/compute_reader_font/README.md)
- [ADR-008：固件构建变体与裁剪策略](008-firmware-build-profiles.md)
