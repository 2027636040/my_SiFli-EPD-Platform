---
title: "ADR-001：双核架构与任务分工"
---

# ADR-001：双核架构与任务分工

## 状态

已采纳（部分修订：页面像素合成的执行核心已由 [ADR-006](006-hcpu-render-and-epd-fastpath.md) 调整为 HCPU 本地执行）

## 背景

SiFli SF32LB57 集成了主处理器 HCPU、计算协处理器 ACPU 以及无线低功耗核 LCPU。墨水屏阅读与多应用场景存在以下固有矛盾：

1. **计算密集**：EPUB/MOBI 解压与 HTML 解析、TrueType 字体测量与 A8 字形栅格化、PNG/JPEG/SVG 图像解码高度消耗 CPU 时间；
2. **交互敏感**：触摸点击、按键翻页、前光调节和输入法回显要求主核即时响应，不能被数百毫秒的解析任务阻塞；
3. **内存受限**：整机 PSRAM 总计 16 MiB，若不隔离大文档解析堆与主核 UI/应用堆，极端文件极易耗尽界面内存。

若采用单核方案，文档解压与复杂字体栅格化将直接拖慢 UI 线程与输入调度，难以在保持流畅交互的同时后台预排相邻章节。

## 决策

采用异构多核分工架构，并建立统一的计算组件框架（`src/platform/epd_compute.h`）：

| 核心 | 职责定位 | 典型任务 |
| --- | --- | --- |
| **HCPU** | 交互、存储 I/O、服务治理、显示驱动与轻量高频率合成 | 触摸/按键输入、LVGL 9 界面、LittleFS/FAT 读写、网络与 Portal、音频播放、应用运行时，以及修订后的本地纯 L8 页面像素合成（`epd/reader-render`，`RR_VERSION=5` / 注册 v4）与 EPUB 封面元数据硬件加速快路径（`document_cover_fast.inc`） |
| **ACPU** | 重型解析、排版与图像/字体计算 | 文档解压解析（`epd/reader-document` v6）、阅读字体测量与字形栅格化（`epd/reader-font` v3）、章节分页排版（`epd/reader-layout` v6）、PNG/JPEG/SVG 解码（`epd/reader-image-svg` v1）、阅读索引与元数据校验（`epd/reading-data`） |
| **LCPU** | 蓝牙协议栈与无线低功耗 | 由 SiFli SDK 托管蓝牙连接、蓝牙音频及低功耗调度 |

### 跨核协作原则

1. **统一会话协议**：ACPU 计算组件通过 `compute.json` 声明，使用 `OPEN → STEP → CLOSE` 生命周期与共享缓冲协作。
2. **单核拥有 I/O 与 UI**：文件句柄、存储锁和 LVGL 对象始终由 HCPU 持有；ACPU 缺数据时挂起协作 fiber，经 `EPD_PIPE_READ` 向 HCPU 请求字节块并在供数后原地续跑。
3. **按板型裁剪可选组件**：重型音频前处理组件（例如 Anyka 3A）默认在当前目标板策略中关闭，将 ACPU 2.5 MiB PSRAM 优先保障给阅读文档、字体与图像解码。

::: info 演进修订（ADR-006）
初版决策曾将 `epd/reader-render` 页面像素合成一并部署到 ACPU。实测表明，每页数十至上百个字形的跨核提交会引入 50 次以上 IPC 与缓存同步开销，使单页光栅化耗时高达 250–550 ms。经 [ADR-006](006-hcpu-render-and-epd-fastpath.md) 评估后，页面像素合成已迁回 HCPU 本地执行（纯 L8 内核 `RR_VERSION=5` / 组件注册 v4，4 个行级热点函数 `render_mono_row` / `render_l8_a8_row` / `render_gray4_row` / `render_row` 标注 `-O2`，耗时降至约 15–25 ms），书架 EPUB 封面提取也补充了 HCPU 硬件 JPEGD/EPIC 快路径（不支持时回退 ACPU）；文档正文转换、字体栅格化、分页排版与图像/SVG 解码继续留在 ACPU，从而在“重计算卸载”与“低 IPC 延迟”之间达到最佳平衡。
:::

## 理由

- **流水并行与响应性**：HCPU 在响应触摸、执行轻量 L8 渲染和刷屏的同时，ACPU 可在后台持续解压下一章节或栅格化缺字，互不阻塞。
- **内存与故障隔离**：ACPU 拥有独立的 2.5 MiB PSRAM 分区与每组件硬配额（文档 ≤ 1 MiB、字体 ≤ 704 KiB），复杂 SVG 或畸形书籍触发 OOM 时仅终止本次计算会话，不会摧毁 HCPU 桌面与应用运行态。
- **电源与版本解耦**：`epd_compute_pm.c` 统一协调休眠前停稳 ACPU 会话与唤醒后恢复；各组件带显式协议版本号，支持协议演进校验。

## 后果

### 正面影响

- 主核 UI 响应稳定，阅读翻页流水线可高效并行预备邻近页面；
- 文档/字体/SVG 算法内存峰值被严格隔离在 ACPU 硬配额内。

### 负面影响与应对

- **跨核调试复杂度上升**：通过统一阶段计时日志（`book_document_timing_t`、`epd_font_step_wire_t`）及主机模拟回归套件降低定位成本；
- **缓冲所有权要求严格**：明确要求显式 `CLOSE` / `shutdown` 成功后方可释放借用的共享缓冲，防止野指针写坏内存。

## 替代方案

1. **全单核协作调度**：实现简单、无 IPC 开销，但文档解压、SVG 解析和字体栅格化会严重阻塞交互，未充分利用芯片 ACPU 算力，故未采纳。
2. **双核各自直连文件系统**：减少供数 IPC，但 LittleFS/FAT 不支持双核并发挂载且缓存一致性与拔卡撤离过于复杂，故未采纳。

## 相关文档

- [阅读引擎与异构计算](../../content/architecture/reading-architecture.md)
- [ADR-002：内存分区策略](002-memory-partitioning.md)
- [ADR-006：HCPU 本地光栅化与刷新快路径](006-hcpu-render-and-epd-fastpath.md)
