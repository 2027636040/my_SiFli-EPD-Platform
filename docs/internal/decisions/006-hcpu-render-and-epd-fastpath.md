---
title: "ADR-006：HCPU 本地光栅化与刷新快路径"
---

# ADR-006：HCPU 本地光栅化与刷新快路径

## 状态

已采纳（修订 [ADR-001](001-dual-core-architecture.md) 与 [ADR-002](002-memory-partitioning.md) 中 `epd/reader-render` 的执行位置）

## 背景

在早期阅读管线实测中，翻页端到端耗时存在两段明显瓶颈：

1. **光栅化跨核 IPC 开销过大**：`epd/reader-render` 运行在 ACPU 时，绘制一页正文往往要提交数十次字形批次与矩形/插图命令，累计触发 50 次以上 IPC 与 D-Cache 同步，导致单页光栅化阶段（`raster_ms`）耗时达到 250–550 ms。
2. **显示提交与驱动启动存在冗余开销**：
   - 已经合成好的整页 L8 灰度帧仍要经 LVGL/EPIC 调色板转换再回写显示缓冲；
   - 用户连续快速翻页时每页都走完整 16 灰阶局刷，且每次刷新后立即断开高压轨（VGH/VGL/VCOM），下一页又要经历完整冷启动供电序列；
   - 波形首尾包含大量对当前页像素灰阶跃迁无激励作用的 HOLD 相位，白白消耗等待时间。

## 决策

在阅读渲染与显示管线上实施两阶段协同优化：

### 1. 将纯 L8 版 `epd/reader-render` 迁回 HCPU 本地执行

- 在 `SOC_SF32LB57X && !BUILD_DLMODULE` 固件构建中，`hcpu_firmware` 直接编入 `render_kernel.c`（整文件 `-Oz`，4 个行级热点函数 `render_mono_row`、`render_l8_a8_row`、`render_gray4_row` 与 `render_row` 标注 `__attribute__((optimize("O2")))`）。
- `render_client.c` 在本地直接执行 `rr_kernel_step()`，将 `epd_reader_render_a8_enqueue()` 改为零拷贝即时绘制，在 `RR_FINISH` 时刷清 D-Cache；排队取消语义通过 `epd_compute_wait_begin_local()` / `epd_compute_wait_finish_local()` 完整保留。
- 渲染内核升级为纯 L8 协议 `RR_VERSION=5`（`compute.json` / `render_wire.h` 保持组件注册版本 `4`，移除不再需要的 RGB565 合成路径），支持暗色与单色标志（`RR_A8_WHITE_INK`、`RR_INIT_BLACK`、`RR_FILL_DOTTED`、`RR_A8_MONO`），配合 `epd_app_reader_landscape()` 支持横屏阅读。
- 重型的 `epd/reader-document`、`epd/reader-font` 与 `epd/reader-image-svg` 继续留在 ACPU，不回迁 HCPU（书架 EPUB 封面元数据提取除外，由 `document_cover_fast.inc` 提供 HCPU 硬件 JPEGD/EPIC 快路径并自动回退 ACPU）。

### 2. 建立原生 L8 与四重墨水屏刷新快路径

1. **原生 L8 渲染 + 阅读器旁路直写（`try_prepare_l8_bypass`）**：LVGL 整机运行于原生 `LV_COLOR_FORMAT_L8`（`CONFIG_LV_COLOR_DEPTH_8=y`），在 `LV_EVENT_RENDER_START` 检测未遮挡的大面积 L8 帧（≥ 200,000 像素）直接并入驱动 `mixed[]` 缓冲；存在菜单/弹窗遮挡时无缝回退至原生 L8 + EPIC Render-List 分带常规路径。
2. **快速连翻 `DU_FAST` + 自动 16 灰阶锐化**：1150 ms 内连续 L8 翻页切换单色极速 `DU_FAST`（`EPD_DRAW_MODE_FAST` / `EPD_WAVE_DU_FAST`，低温 `< 10°C` 时回退 `INPUT_DU`），并设置 1150 ms 空闲定时器，停翻后自动补做 16 灰阶清晰定帧；滑块/连续动画则使用 `EPD_DRAW_MODE_A2`（`A2_ULTRA`）与 85.4 Hz Ring-LUT 流水线。
3. **两级动态供电保活与 TPS65185 热待机**：对 `DU_FAST` / `A2` / `INPUT` 等快刷连发通过 `epd_display_set_rail_keepalive_ms()` 保持高压轨 1250 ms、普通局刷保持 250 ms、锐化定帧/全刷/锁屏设为 0 ms，同时对快刷连发启用 `epd_display_set_vcom_keepalive_ms(150u)` 保持 VCOM 150 ms 并结合 `tps_finish_standby()` 热待机（~150 µA）；保活期间持有 `PM_SLEEP_MODE_IDLE`，超时断电后自动执行干净冷重启。
4. **首尾无损 HOLD 帧跳过**：提交前通过 `epd_active_phase_range()` 扫描 `mixed[]` 活跃 `(old << 4 | new)` 组合，同时裁剪前导全 HOLD 相位与尾部冗余 HOLD 相位（强制保留最后 1 拍 0 V 放电 HOLD 相位）。

## 理由

- **按计算粒度而非教条划分核心**：文档解压、字体栅格化与 SVG 解析属于“单次输入小、计算密集、耗时数十至数百毫秒”的重负载，适合留在 ACPU；而 L8 页面合成属于“高频小图元混合、直接操作 HCPU 共享帧缓冲”的轻量带宽型任务，留在 HCPU 本地消除 50+ 次跨核通信后，`raster_ms` 直接从约 250–550 ms 降至约 15–25 ms。
- **不牺牲画质与兼容性**：连翻结束后自动 16 灰阶锐化保证最终阅读清晰度，首尾 HOLD 跳过（保留 1 拍放电相）严格无损，L8 旁路遇遮挡自动回退原生 L8 EPIC 路径，对外完全透明。

## 后果

### 正面影响

- 单页合成延迟下降约一个数量级（~250–550 ms → ~15–25 ms）；
- 连续翻页响应显著加快，减少重复高压轨冷启动耗时；
- ACPU 释放出更多调度窗口与带宽，专注于文档预解析与字体栅格化。

### 负面影响与应对

- **HCPU 代码区增加少量像素内核代码**：`render_kernel.c` 体积紧凑，换取的翻页体验提升远高于 Flash 增量；
- **高压轨保活期间短暂延迟进入更深睡眠**：将保活时间严格限定在 1250 ms / 250 ms，并在锐化定帧、全刷和锁屏时立即归零，兼顾流畅度与续航。

## 替代方案

- **在 ACPU 上设计更大的整页命令批包**：虽然能减少 IPC 次数，但仍需维护整页大额共享命令缓冲、多次缓存行失效同步及跨核调度往返，延迟和内存占用都不如 HCPU 本地直写。

## 相关文档

- [阅读引擎与异构计算](../../content/architecture/reading-architecture.md)
- [显示快路径、输入与调度](../../content/architecture/display-input.md)
- [页面合成组件](../../../components/compute_reader_render/README.md)
- [ADR-001：双核架构与任务分工](001-dual-core-architecture.md)
