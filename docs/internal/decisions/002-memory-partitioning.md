---
title: "ADR-002：内存分区策略"
---

# ADR-002：内存分区策略

## 状态

已采纳（部分修订：页面合成不再占用 ACPU 工作区，见 [ADR-006](006-hcpu-render-and-epd-fastpath.md)；记账治理与冷状态补充见 [ADR-009](009-memory-accounting-and-cold-state.md)）

## 背景

SF32LB57GYD7N6 平台具备 16 MiB PSRAM、片上高速 SRAM 与 16 MiB NOR Flash，需要同时支撑 HCPU 界面/动态应用/阅读缓存与 ACPU 协处理计算。如果两核共用同一动态堆，跨核锁与缓存一致性维护会显著拉高延迟并模糊内存所有权；而静态分区比例若规划失衡，又容易导致某一侧频繁 OOM。

## 决策

采用**静态物理分区 + 单向分配纪律 + 分组件硬预算**策略，分区基址与上限固化在 `project/sf32lb57-epd-gyd7n6_hcpu/ptab.json`：

| 区域 | 物理映射与容量 | 核心归属与用途 |
| --- | --- | --- |
| **HCPU SRAM**（`HCPU_RAM_DATA`） | `0x20000000`，**445.75 KiB**（`0x6F700`） | RT-Thread 内核、线程栈、互斥锁、硬件 DMA 约束缓冲 |
| **ACPU SRAM**（`ACPU_RAM_DATA`） | `0x2006F700`，**64 KiB**（`0x10000`） | ACPU 运行时数据与低延迟调度结构 |
| **HCPU PSRAM**（`PSRAM_DATA`） | `0x60000000`，**13.5 MiB**（`0xD80000`） | LVGL 对象池、动态应用模块、阅读缓存、网络/音频缓冲、跨核共享缓冲 |
| **ACPU PSRAM**（`ACPU_PSRAM`） | `0x60D80000`，**2.5 MiB**（`0x280000`） | 文档转换、字体栅格化、图像/SVG 解码及阅读数据校验私有堆 |
| **DFU 执行区**（`DFU_EXEC`） | `0x60000000`，**256 KiB**（`0x40000`） | 离线 TF 卡 DFU 升级期间复用 `psram1` 起始区域，常态运行不独占 |

### 关键分配纪律

1. **PSRAM 不回退 SRAM**：`epd_app_alloc(..., EPD_APP_PSRAM)` 失败时返回 `NULL`，严禁静默降级至 445.75 KiB HCPU SRAM。
2. **共享缓冲由 HCPU 拥有**：32 字节对齐的跨核共享缓冲均分配在 HCPU PSRAM，ACPU 仅在活跃会话内借用。
3. **阅读与组件按需预算**：
   - HCPU 阅读缓存按需上限：排版 2 MiB、Gray4 图像 2 MiB、L8 页面帧 6 MiB（受 1 MiB 平台安全余量约束）；
   - ACPU 组件硬上限：文档转换（含图像/SVG）≤ 1 MiB、字体会话 ≤ 704 KiB；
   - `epd/reader-render` 现行在 HCPU 本地执行，ACPU 端零常驻工作区（即便在远端协议模式下其会话状态也仅 144 字节，编译期硬上限 256 字节）。

## 理由

### 13.5 MiB : 2.5 MiB 切分依据

- **HCPU 是持久化状态与缓存中心**：同时承载 LVGL 内存池、多个已加载动态应用（如前台书架 + 后台音乐/日历提醒）、阅读多层缓存及网络 TLS/HTTP 缓冲，高峰期常规占用在 10–12 MiB 区间。
- **ACPU 是有界流式计算核**：文档解析与字体栅格化均采用流式分块与有界 LRU 缓存，单会话峰值受硬配额封顶（1 MiB 文档 + 704 KiB 字体 ≈ 1.7 MiB），2.5 MiB 可为多组件并发与 allocator 碎片留出充足余量。
- **避免跨核共享堆开销**：静态分区使两核内存分配器完全独立，无跨核互斥锁，故障和泄漏界限一目了然。

### 典型复杂 EPUB 场景峰值分布

| 核心 | 区域 | 典型占用项 | 估算规模 |
| --- | --- | --- | --- |
| HCPU | PSRAM | LVGL 界面与系统框架（板级覆盖 LVGL 私有堆 1408 KiB、公共图片/通用 PSRAM 池 10.617 MiB） | ~1.4–2.0 MiB |
| HCPU | PSRAM | 阅读缓存（排版 + Gray4 图像 + L8 页面帧） | ~7.0–8.5 MiB |
| HCPU | PSRAM | 动态应用模块、音频/网络与共享缓冲 | ~2.0–2.5 MiB |
| ACPU | PSRAM | `epd/reader-document` + `reader-image-svg` | ≤ 1.0 MiB |
| ACPU | PSRAM | `epd/reader-font` 会话（外置 TTF 含 256 KiB 输入缓存 / 内置 FTZ1 含 512 KiB 解压块缓存） | ≤ 0.7 MiB |
| ACPU | PSRAM | `epd/reading-data` 与调度器余量 | ~0.8 MiB 余量 |

## 后果

### 正面影响

- 所有权清晰、分配路径无跨核锁、峰值可量化审计；
- ACPU 复杂文档或大图 OOM 不会波及 HCPU 界面稳定。

### 负面影响与应对

- **无法在 ACPU 空闲时把 2.5 MiB 借给 HCPU**：通过 HCPU 侧的记账内存治理、1 MiB 平台安全余量、后台服务压力回收与冷状态检查点化解（详见 [ADR-009](009-memory-accounting-and-cold-state.md)）。
- **新增 ACPU 算法必须提前核算预算**：所有新计算组件须在设计阶段声明硬配额并通过主机配额回归验证。

## 替代方案

- **统一跨核共享堆**：理论上可动态借用空闲核内存，但需要跨核锁、高频 D-Cache 同步且增加崩溃扩散风险，权衡后未采纳。

## 相关文档

- [内存治理与存储体系](../../content/architecture/memory-storage.md)
- [构建配置与分区表](../../content/build/build-configuration.md)
- [ADR-006：HCPU 本地光栅化与刷新快路径](006-hcpu-render-and-epd-fastpath.md)
- [ADR-009：记账内存治理与冷状态检查点](009-memory-accounting-and-cold-state.md)
