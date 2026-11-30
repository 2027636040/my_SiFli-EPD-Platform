---
title: "系统架构总览"
---

# 系统架构总览

SiFli EPD Platform 是面向 SiFli SF32LB57 墨水屏设备构建的嵌入式应用平台。系统以**异构多核分工**、**动态应用隔离**、**记账式内存治理**和**墨水屏低延迟刷新快路径**为核心，在不重新烧录固件的前提下支持第三方与内置功能以 `.sap` 安装包独立交付。

- **主控与多核**：SF32LB57GYD7N6（HCPU 主核 + ACPU 计算协处理核 + LCPU 低功耗无线核）
- **软件底座**：SiFli SDK 2.5.x、RT-Thread、LVGL 9、lwIP、LittleFS、CherryUSB
- **显示面板**：684 × 1216 电子墨水屏（支持竖屏默认视图与动态横屏旋转）
- **动态应用 ABI**：ABI v2，主固件 `main.elf` 共导出 1,570 个运行期符号（含 `app_runtime_exports.c` 486 项零代码膨胀增量运行库导出与 439 个公开头文件平台 API）

::: tip 相关术语
不熟悉的专有术语和缩写可随时查阅[术语与缩写](../reference/glossary.md)。
:::

## 系统分层

![SiFli EPD Platform 系统分层与异构协作](../../public/assets/system-architecture.svg)

| 层级 | 主要职责 | 核心源码目录 |
| --- | --- | --- |
| 动态应用层 | 以 `.sap` 包形式独立安装、升级和卸载的业务应用（书架、笔记、日历、内容看板、天气、AI 对话、音乐、图库、单词等） | `modules/<app_id>/` |
| 应用公共组件 | 应用侧复用的 HTTP 客户端、Markdown 解析、公共图片与阅读视图源码组件 | `modules/common/` |
| 系统界面与运行时 | 桌面启动器、状态栏、控制/通知中心、全局输入法、动态应用装载与 Stage B 预检安装器、刷新与电源协调 | `src/ui/` |
| 平台服务与治理 | 存储卷服务、统一网络仲裁、Web Portal 控制面、音频混音、AI/语音服务、记账内存与冷状态检查点 | `src/services/`、`src/platform/` |
| 计算组件层 | 文档转换（v6）、字体栅格化（v3）、分页排版（v6）、图像/SVG 解码（v1）、阅读索引校验（v1）与 HCPU 本地 L8 页面合成（协议 `RR_VERSION=5` / 组件注册 v4） | `components/compute_*`、`modules/books/compute/`、`modules/common/reader/`、`project/compute-components.json` |
| 板级适配与 SDK | E0470A03 屏驱与波形表、FT5446 触摸、AIC8800D40-N Wi-Fi、蓝牙协议栈、LittleFS/FAT 与 CherryUSB | `boards/`、`src/boards/`、`SiFli-SDK/` |

## 多核职责划分

平台按延迟敏感度与计算特征将工作分配到三个处理核：

| 核心 | 职责定位 | 典型工作 |
| --- | --- | --- |
| **HCPU**（主处理器） | 交互、存储 I/O、服务治理、本地页面光栅化 | UI 线程处理触摸/按键与 LVGL 页面；工作线程执行存储/网络/Portal 与 HCPU 本地 `epd/reader-render` L8/A8 合成；显示线程执行 L8 旁路直写与刷屏驱动 |
| **ACPU**（计算协处理器） | 重型解析、排版与解压缩计算 | `epd/reader-document`（v6，EPUB/MOBI/Markdown/TXT 解压解析）、`epd/reader-font`（v3，TrueType 测量与 A8 字形栅格化）、`epd/reader-layout`（v6，章节分页排版）、`epd/reader-image-svg`（v1，PNG/JPEG/SVG 解码）、`epd/reading-data`（v1，索引与缓存元数据校验） |
| **LCPU**（无线低功耗核） | 蓝牙协议栈与低功耗调度 | 由 SiFli SDK 统一托管蓝牙扫描、连接、音频链路与睡眠协同 |

::: info 阅读渲染为什么回归 HCPU 本地执行？
早期架构将全部阅读阶段都放在 ACPU。实际分析表明，单页文本合成需要数十次小字形绘制，若每次跨核执行都会产生 50 次以上的 IPC 与缓存同步开销。现行架构在 HCPU 上直接本地执行纯 L8 版 `epd/reader-render`（协议 `RR_VERSION=5` / 组件注册 v4，4 个行级热点函数 `render_mono_row` / `render_l8_a8_row` / `render_gray4_row` / `render_row` 标注 `-O2`），将单页光栅化时间从约 250–550 ms 降至约 15–25 ms，同时将文档解析、字体栅格化、分页排版与图像/SVG 解码继续保留在 ACPU，兼顾低延迟翻页与主核响应性。详见 [ADR-006](decisions/006-hcpu-render-and-epd-fastpath.md)。
:::

## 硬件分区与内存基线

当前目标板 `sf32lb57-epd-gyd7n6_hcpu` 的存储与内存分区定义于 `project/sf32lb57-epd-gyd7n6_hcpu/ptab.json`。

### RAM 与 PSRAM 分区

| 区域 | 基址与大小 | 用途 |
| --- | --- | --- |
| **HCPU SRAM**（`HCPU_RAM_DATA`） | `0x20000000` / 445.75 KiB（`0x6F700`） | 内核对象、线程栈、控制块及硬件 DMA 约束缓冲 |
| **ACPU SRAM**（`ACPU_RAM_DATA`） | `0x2006F700` / 64 KiB（`0x10000`） | ACPU 固件运行数据与低延迟状态 |
| **HCPU PSRAM**（`PSRAM_DATA`） | `0x60000000` / 13.5 MiB（`0xD80000`） | LVGL 内存池、动态应用代码/堆、阅读缓存、网络与音频缓冲 |
| **ACPU PSRAM**（`ACPU_PSRAM`） | `0x60D80000` / 2.5 MiB（`0x280000`） | ACPU 计算组件私有工作区、文档/字体/SVG 解码堆 |
| **DFU 执行复用区**（`DFU_EXEC`） | `0x60000000` / 256 KiB（`0x40000`） | 仅在进入 TF 卡 DFU 升级阶段时复用 PSRAM 起始段 |

### 16 MiB Flash 分区

| 分区 | 起始地址 | 容量上限 | 说明 |
| --- | --- | --- | --- |
| HCPU 主程序（`main:1`） | `0x12020000` | 3712 KiB | 主核固件代码与导出符号表 |
| 内置只读资源（`main:2`） | `0x123C0000` | 6552 KiB | 图标、内置字体（FTZ）、网页与提示音 |
| ACPU 计算固件（`acpu`） | `0x12A26000` | 984 KiB | 协处理器计算组件镜像 |
| 蓝牙持久数据（`ble_store`） | `0x12B1C000` | 16 KiB | 配对与链路配置 KVDB |
| 墨水屏波形表（`wave_table`） | `0x12B20000` | 256 KiB | E0470A03 配套驱动波形 |
| 内部文件系统（`fs_root`） | `0x12B60000` | 4.375 MiB | `/flash` LittleFS 卷，保存系统设置、应用与内部数据 |
| TF 卡 DFU 引导（`dfu`） | `0x12FC0000` | 256 KiB | 离线升级加载器与持久化状态扇区 |

## 核心架构支柱

### 1. 动态应用生态与便携式 App SDK

- **独立交付与零源码耦合**：外部开发者使用 `epd-app-sdk-<board>.zip` 与 `epd_dev.py` 即可在 5 分钟内完成模板初始化、离线符号校验、交叉编译和 HTTP 推送，无需拉取完整固件源码或 SiFli-SDK。
- **构建溯源 `build_id` 与跨版本兼容**：`tools/app_profile.py` 对包含 `platform_commit`、`sdk_commit`、编译器与参数、`rtconfig.h`/`cconfig.h`、56 个公开 `.h` 及计算组件接口的完整 profile 计算 SHA-256（同一提交下的 `release` 与 `DEBUG_CONSOLE=1` 共享同一 `build_id`）。固件升级后存量 `.sap` 的兼容性由 `abi == 2`、`target` 匹配与 Stage B 符号校验共同保障，不要求 `build_id` 逐字一致。
- **Stage B 流式安装预检**：安装器在停用旧版应用之前即完成 `target` 核对、`.sap` SHA-256 完整性校验、ELF32 重定位符号解析（含弱符号检查与 32 个平台内部记账结算/受信任上下文原语拦截）及必需入口检查，失败时旧版本不受中断。

详见[应用运行时与安装事务](application-runtime.md)与 [ADR-007](decisions/007-portable-sdk-and-stage-b-preflight.md)。

### 2. 记账内存治理与冷状态恢复

- 平台提供统一记账分配器（`epd_memory_manager`），按 `APP / PAGE / TASK / SERVICE / CLEANUP / SHARED / CREDIT` 作用域追踪 SRAM 与 PSRAM 占用，并坚持 **PSRAM 不向 SRAM 回退** 的单向隔离原则。
- `epd_resource` 通过分层准入余量（非关键预取预留 1 MiB 平台安全水位）与后台服务压力回收机制保护前台应用。
- 平台底层 `epd_cold_state` 维护最多 16 个有界 4 KiB 持久化槽位，并通过 `epd_checkpoint_*`（`epd_cold_runtime.h`）向动态应用暴露标准化检查点读写接口，支持在模块彻底卸载或内存回收后无损恢复关键断点。

详见[内存治理与存储体系](memory-storage.md)与 [ADR-009](decisions/009-memory-accounting-and-cold-state.md)。

### 3. 墨水屏低延迟刷新快路径

平台在原生 8 位灰度（`LV_COLOR_FORMAT_L8`）LVGL 渲染管线之上针对电子墨水屏引入多项关键优化：

1. **L8 阅读器旁路直写**：未遮挡的大面积阅读 L8 帧（≥ 200,000 像素）直接并入驱动 `mixed[]` 帧缓冲，绕过常规 LVGL/EPIC 合成重绘；存在菜单/弹窗遮挡时自动回退至原生 L8 + EPIC Render-List 分带渲染。
2. **连续翻页 `DU_FAST` + 自动 16 灰阶锐化**：1150 ms 内的连续 L8 翻页切换单色极速 `DU_FAST`（`EPD_DRAW_MODE_FAST`，低温 `< 10°C` 时回退 `INPUT_DU`），静止 1150 ms 后自动补做 16 灰阶清晰稳定刷新；滑块/连续动画则走 `EPD_DRAW_MODE_A2`（`A2_ULTRA`）与 85.4 Hz Ring-LUT 流水线。
3. **两级动态供电保活（HV + VCOM + TPS65185 热待机）**：快速连翻期间动态保持高压轨（1250 ms / 250 ms / 0 ms）并启用 150 ms VCOM 保活，配合 TPS65185 热待机（~150 µA）避免重复冷启动面板供电。
4. **首尾无损 HOLD 帧跳过**：在提交物理波形前扫描实际灰阶跃迁，同时裁剪前导全 HOLD 相位与尾部冗余 HOLD 相位（仅保留 1 拍必要的 0 V 放电 HOLD 相位）。

详见[显示快路径、输入与调度](display-input.md)与 [ADR-006](decisions/006-hcpu-render-and-epd-fastpath.md)。

### 4. 固件构建变体矩阵

项目通过同一套工程支持 4 种构建变体，统一输出 `epd_boot:` 结构化启动横幅以便自动化测试与现场诊断：

| 构建变体 | 编译开关 | 典型用途 |
| --- | --- | --- |
| `release`（默认） | 无额外参数 | 正式发布版；运行态普通空闲采用 `LIGHT` 睡眠（系统休眠统一 `DEEP`），经 `EPD_DEBUG_CONSOLE` 门控移除 `src/` 下 32 条平台 MSH 调试命令（注：板级 `touch_probe` 与无线 `wlan_sdio` 仅受 `RT_USING_FINSH` 门控） |
| `release-console` | `DEBUG_CONSOLE=1` | 保持运行态 `LIGHT` 空闲策略及与同提交 `release` 一致的 `build_id`，开启 28 条平台 MSH 调试命令（另 `epd_touch_test` 需 `TEST_DEBUG=1`；`ui_pointer`、`mem_topology`、`mem_blocks` 需 `INPUT_TEST=1`） |
| `debug` | `TEST_DEBUG=1` | 开发与串口自动化测试；运行态普通空闲采用 `IDLE` 睡眠保持 UART RX 在线（系统休眠仍为 `DEEP`），开启 29 条调试命令与日志（加 `INPUT_TEST=1` 后合计 32 条） |
| `release-slim` | `RELEASE_SLIM=1` | Flash 精简发布版；移除 FinSH/MSH/RYM、断言与 LVGL 日志，保留最小 ULOG（保障 `ulog_output` 符号兼容）及 `CONFIG_BT_FINSH` |

详见[构建配置与分区表](../build/build-configuration.md)与 [ADR-008](decisions/008-firmware-build-profiles.md)。

## 深入阅读

**子系统设计**：
- [阅读引擎与异构计算](reading-architecture.md)：文档转换、字体栅格化、排版与 HCPU 本地合成流水线
- [应用运行时与安装事务](application-runtime.md)：模块装载、Stage B 预检、原子提交与跨卷恢复
- [内存治理与存储体系](memory-storage.md)：SRAM/PSRAM 预算、作用域记账、冷状态与双卷介质隔离
- [显示快路径、输入与调度](display-input.md)：6 种刷新模式、85.4 Hz Ring-LUT 动画管线、L8 旁路、连翻锐化、HV/VCOM 保活与横屏旋转
- [电源状态机与恢复](power-architecture.md)：锁屏、前台待机、空闲与深度休眠及关机墙纸兜底
- [网络、Portal 与音频](network-audio.md)：WLAN/PAN 仲裁、Web Portal HTTP 控制面与软件混音

**决策与协议**：
- [架构决策记录索引](decisions/README.md)：ADR-001 至 ADR-009 的背景、权衡与演进脉络
- [构建配置与分区表](../build/build-configuration.md)：构建变体、分区布局与发布配套
- [平台接口总览与导出规则](../reference/api-reference.md)：公开 C API 与运行库导出边界
