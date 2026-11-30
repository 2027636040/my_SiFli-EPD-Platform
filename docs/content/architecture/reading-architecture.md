---
title: "阅读引擎与异构计算"
---

# 阅读引擎与异构计算

阅读引擎是平台上计算负载最高、内存约束最严苛的子系统。平台将**重型解析与字形栅格化**卸载到 ACPU，同时把**页面像素合成**保留在 HCPU 本地执行，在保证交互不卡顿的前提下消除高频跨核 IPC 开销。

## 计算组件分工

平台通过 `project/compute-components.json` 声明全部计算组件，统一遵循“HCPU 拥有文件与 UI，ACPU 执行有界计算”的原则：

| 组件 ID | 协议版本 | 执行核心 | 核心职责 | 内存预算上限 |
| --- | --- | --- | --- | --- |
| `epd/reader-document` | v6 | ACPU | 解压并解析 EPUB、MOBI、Markdown、TXT 与独立 XHTML，流式输出正文、目录、锚点与 Gray4 图像 | 每会话 ≤ 1 MiB（含 48 KiB 协作栈） |
| `epd/reader-font` | v3 | ACPU | 按需读取 TTF/TTC（含 FTZ1 压缩内置字体），执行字偶距测量与 A8 字形栅格化 | 每会话 ≤ 704 KiB（含 16 KiB 协作栈） |
| `epd/reader-layout` | v6 | ACPU | 结合视口尺寸、字号、行距与样式执行章节分页与行布局计算 | 归属 ACPU 计算会话预算 |
| `epd/reader-image-svg` | v1 | ACPU | 为文档组件提供 PNG、基线/渐进 JPEG 与 SVG（ThorVG）回调解码及 OOM 异常恢复 | 归属文档会话 1 MiB 硬配额 |
| `epd/reading-data` | v1 | ACPU | 执行增量 FNV-1a 校验、排版索引（v2）与文档缓存元数据帧（v3 `dc4-`）校验 | 有界会话状态 |
| `epd/reader-render` | `RR_VERSION=5`（组件注册 v4） | **HCPU 本地**（SF32LB57 固件） | 在 HCPU 本地完成纯 L8 帧初始化、A8 文本混合（4 个行级热点函数启用 `-O2`）、Gray4 图像直贴/有理数 DDA 缩放与矩形绘制 | 零 ACPU 状态；HCPU 仅分配小型客户端上下文 |

::: info 本地执行与远端回退边界
- `epd/reader-document`、`epd/reader-font`、`epd/reader-layout` 与 `epd/reader-image-svg` 均为 **ACPU 专用组件**，不提供 HCPU 本地正文解析/排版/字体栅格化回退，避免主核出现长时间阻塞或双份代码膨胀。作为特例，书架批量扫描 EPUB 封面与书名元数据提供了 HCPU 硬件加速快路径（`modules/books/document/document_cover_fast.inc`，利用 miniz + SF32LB57X 硬件 JPEGD / TJpgDec + 硬件 EPIC L8 缩放），遇不支持格式或超限时无损回退至 ACPU `METADATA_ONLY` 路径。
- `epd/reader-render`（纯 L8 目标格式，内核协议 `RR_VERSION=5` / 组件注册 v4）在 `SOC_SF32LB57X && !BUILD_DLMODULE` 固件路径上直接编译 `render_kernel.c`（整文件 `-Oz`，4 个热点函数 `render_mono_row` / `render_l8_a8_row` / `render_gray4_row` / `render_row` 标注 `-O2`）并在 HCPU 本地执行，单页合成耗时从跨核约 250–550 ms 缩短至约 15–25 ms；组件协议仍保留标准 `epd_reader_render_*` 客户端与远端测试验证路径。
:::

## 阅读流水线

从打开书籍到物理屏显经历六个协同阶段，每一阶段均可被新翻页或退出操作主动取消：

```text
1. 打开与定位 (HCPU)
   读取书籍签名、书签与持久化源锚点 {spine, source_offset, unit, skip_utf8}
        │
        ▼
2. 文档转换 (ACPU: epd/reader-document v6)
   按需拉取文件块 (PIPE_READ) → 解析目标章节 (BODY_ONLY/SELECT_CHAPTER) →
   流式输出 TEXT / PARAGRAPH / SOURCE_ANCHOR / IMAGE_DATA (Gray4)
        │
        ▼
3. 字体测量与字形生成 (ACPU: epd/reader-font v3)
   内置 FTZ 经 CBUS→SBUS 零搬运直读；外置字体经 4 KiB 块缓存按需供数 →
   批量返回度量与 A8 灰度字形
        │
        ▼
4. 分页与版式计算 (ACPU: epd/reader-layout v6 + HCPU 排版缓存)
   结合当前视口（竖屏 684×1216 或横屏 1216×684）、字号、行距与段落样式在 ACPU 计算页面布局
        │
        ▼
5. 页面光栅化合成 (HCPU 本地: epd/reader-render, RR_VERSION=5 / 注册 v4)
   直接调用本地纯 L8 像素内核（4 个行级热点函数为 -O2），按行混合文本、底色、下划线与 Gray4 插图；
   支持暗色模式标志 (RR_INIT_BLACK / RR_A8_WHITE_INK)、虚线与单色阈值 (RR_A8_MONO)；
   RR_FINISH 时刷清 D-Cache 供显示管线读取
        │
        ▼
6. 零复制显示提交 (HCPU: LVGL + epd_refresh)
   无遮挡大尺寸 L8 帧经 L8 旁路直接并入墨水屏驱动 mixed[] 缓冲；
   存在悬浮菜单/弹窗时自动回退到原生 L8 + EPIC Render-List 分带常规路径
```

### 横屏阅读适配

阅读器通过 `epd_app_reader_landscape(lv_obj_t *screen, bool enabled)` 切换横屏显示（`LV_DISPLAY_ROTATION_270`）。切换横屏后，视口尺寸随之变更，分页引擎保留**源文件锚点**而非旧页码，并基于新视口宽度与高度重新排版当前章节，确保阅读位置不漂移。

## 位置持久化与选章恢复

页码会随字号、字体、边距和横竖屏旋转变化，因此平台持久化的核心坐标是**与排版无关的源位置**：

| 书籍格式 | 源坐标单位 | 恢复策略 |
| --- | --- | --- |
| **EPUB / 独立 XHTML** | `BODY_UTF8`（章节规范文本字节偏移） | 按 `spine` 与稳定 `href` 仅解压目标章节（`BODY_ONLY`），支持 `ENTRY_CACHE` 复用包入口元数据；完整目录由独立 `NAV_ONLY` 任务后台补齐 |
| **TXT** | `FILE_BYTE`（原文件字节偏移） | 检测编码（UTF-8 / UTF-16LE / UTF-16BE / GBK），向前回扫最多 64 KiB 寻找段落边界并以 64 KiB 前向切片流式转换 |
| **Markdown / MOBI** | `DOCUMENT_SOURCE_SPOOL` | 优先命中匹配转换版本的本地 spool 缓存记录；缓存失效时由 ACPU 重新转换并在记录发布后精确定位 |

## 多层缓存与准入余量

为兼顾翻页瞬时响应与 13.5 MiB HCPU PSRAM 上限，阅读器采用五层独立预算缓存：

1. **文档转换缓存（Spool 与索引帧 v3）**：磁盘持久化转换结果，使用 `dc4` 帧头与 ACPU `reading-data` 校验，避免重开同一章节重复解压。
2. **排版结果缓存**：记录当前视口与样式下的分页切片（按需分配，预算上限 2 MiB）。
3. **字体度量与外置源块缓存**：HCPU 外置字体源块缓存单源上限 256 KiB、总上限 512 KiB；ACPU 会话保留 LRU 输入与测量缓存。
4. **字形位图与 Gray4 插图缓存**：插图以压缩后的 Gray4 格式在 HCPU 缓存（上限 2 MiB），绘制时直接缩放到 L8 帧。
5. **完成页面帧缓存（L8）**：保存当前页与邻近预排页面帧（上限 6 MiB），L8 单字节像素比 RGB565 节省 50% 内存占用。

**资源准入保护**：阅读器将预排请求按 `epd_resource.h` 分为 `EPD_RESOURCE_INTERACTIVE`（当前交互/显示页）、`EPD_RESOURCE_NEARBY`（相邻页）与 `EPD_RESOURCE_OPTIONAL`（远页与后台预取）。平台内存适配层（`src/platform/epd_memory_sdk.c`）对非交互级别实施统一的 **1 MiB 平台安全余量** 检查——当剩余 PSRAM 低于阈值时自动抑制预取并按距离淘汰远页缓存，确保当前页渲染与前台交互始终成功。

## 统一计算框架与取消语义

HCPU 与 ACPU 之间通过 `src/platform/epd_compute.h` 及 `epd_compute_pipe.h` 协作，所有会话严格遵守以下状态契约：

- **显式准入排队**：通过 `epd_compute_wait_create()` 与 `*_open_wait()` 排队等待计算槽位；本地 `epd/reader-render` 会话同样通过 `epd_compute_wait_begin_local()` / `epd_compute_wait_finish_local()` 响应粘性取消。
- **按需供数（Pipe READ）**：ACPU 缺少文件或字体数据时挂起协作 fiber，向 HCPU 发出 `EPD_PIPE_READ`，HCPU 分段加锁读盘后回传，ACPU 从原调用栈无缝续跑。
- **严格的释放顺序**：调用方必须等待 `CLOSE` / `shutdown` 成功返回后才能释放共享缓冲。若因传输忙导致关闭失败，宿主工作线程必须保留句柄与缓冲并在后续周期持续重试，绝不将仍有远端引用的缓冲区交回内存池。

## 相关文档

- [系统架构总览](architecture.md)
- [显示快路径、输入与调度](display-input.md)
- [内存治理与存储体系](memory-storage.md)
- [ADR-001：双核架构与任务分工](decisions/001-dual-core-architecture.md)
- [ADR-006：HCPU 本地光栅化与刷新快路径](decisions/006-hcpu-render-and-epd-fastpath.md)
- 计算组件详细线协议：[文档转换](../../../modules/books/compute/README.md)、[阅读字体](../../../components/compute_reader_font/README.md)、[阅读图像](../../../components/compute_reader_image/README.md)、[页面合成](../../../components/compute_reader_render/README.md)、[阅读数据](../../../components/compute_reading_data/README.md)
