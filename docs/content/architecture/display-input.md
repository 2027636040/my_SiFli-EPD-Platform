---
title: "显示快路径、输入与调度"
---

# 显示快路径、输入与调度

电子墨水屏的物理成像延迟（数百毫秒至秒级）远高于普通 LCD，若完全沿用通用 GUI 框架的整帧合成与无条件波形提交机制，就会在翻页与输入时产生明显的拖慢感和功耗浪费。平台围绕 E0470A03 面板和 LVGL 9 建立了端到端的**显示快路径、波形调度与输入协同架构**。

## 六种刷新模式与自定义波形

刷新协调器（`src/ui/platform/epd_refresh.c`）与面板策略层（`epd_policy.c`）抽象出 **6 种**活动 `EpdDrawMode` 模式（以及零值 `INVALID`），由应用按场景选择或交由系统自动仲裁：

| 模式枚举 | 底层波形与物理特性 | 适用场景 |
| --- | --- | --- |
| `EPD_DRAW_MODE_AUTO` | 自动在局刷（GL16）与累计全刷（GC16）之间切换 | 绝大多数普通页面交互与菜单操作 |
| `EPD_DRAW_MODE_FULL` | 全屏 16 灰阶清空重绘（`WAVE_MODE_FULL` / GC16），彻底消除残影 | 切书、大图预览、累计局刷达阈值、锁屏/关机墙纸、去极化保护 |
| `EPD_DRAW_MODE_PARTIAL` | 16 灰阶快速局部刷新（`WAVE_MODE_PARTIAL` / GL16） | 正文常规翻页、列表切换与状态栏局部更新 |
| `EPD_DRAW_MODE_INPUT` | 厂商单色 DU 波形（mode `1`） | 键盘打字回显、文本输入焦点更新及低温（`< 10 °C`）回退 |
| `EPD_DRAW_MODE_FAST` | 内置零直流双极短脉冲 `EPD_WAVE_DU_FAST`（mode `17`） | **连续快速 L8 阅读翻页连发阶段**（`< 10 °C` 自动回退厂商 DU mode `1`） |
| `EPD_DRAW_MODE_A2` | 内置零直流超快 `EPD_WAVE_A2_ULTRA`（mode `18`） | **滑块拖动与 30–42 Hz 交互动画**（配合 85.4 Hz Ring-LUT 流水线） |

内置快速波形根据 SoC TSEN 芯片温度实时补偿驱动时长（`< 10 °C` 回退厂商 DU；`< 18 °C` 脉宽 ×1.35；`≥ 36 °C` 脉宽 ×0.85）。除内置板级波形分区（`wave_table`）外，平台支持应用按屏幕加载自定义局部波形（`epd_app_lut_load()`，魔数 `EL57`，1..64 相位，驱动码 `0/1/2` 且未变跃迁与末相位必须保持 `0`）。

## 端到端低延迟刷新快路径

平台显示帧缓冲采用**原生 `LV_COLOR_FORMAT_L8`（`CONFIG_LV_COLOR_DEPTH_8=y`）**，常规界面经 **EPIC Render-List 条带流式渲染**（`DRV_EPIC_NEW_API` / `epd_rl_band_cb`）直接输出 L8 条带，不再经过 RGB565 中间帧缓冲或 256 项 ARGB8888 调色板转换。针对高频阅读翻页与交互动画，平台在 `epd_refresh.c` 与 E0470A03 屏驱之间串联了五项协同优化：

```text
HCPU 本地渲染产出 L8 阅读帧 (15–25 ms)
        │
        ├──[常规 UI / 存在悬浮窗遮挡]──► LVGL 原生 L8 + EPIC Render-List 条带流式绘制
        │
        └──[未遮挡且面积 ≥ 200,000 px]──► ① L8 阅读器旁路 (try_prepare_l8_bypass)
                                                跳过 LVGL/EPIC 渲染，空闲直写 mixed[] 或异步备帧
                                                        │
                                                        ▼
                                          ② 连翻判定与波形选择
                                             • 1150 ms 内连续翻页 → 切入内置零直流 DU_FAST (EPD_DRAW_MODE_FAST)
                                             • 静止满 1150 ms → 触发 16 灰阶自动锐化定帧 (Crisp Settle)
                                                        │
                                                        ▼
                                          ③ 无损首尾 HOLD 帧裁剪 (epd_active_phase_range)
                                             扫描 mixed[] 活跃 (old<<4|new) 灰阶跃迁，
                                             裁剪无激励前导及冗余尾部 HOLD 相位（严格保留 1 帧尾部 0 V 放电相）
                                                        │
                                                        ▼
                                          ④ 两级 HV + VCOM 保活与 TPS65185 热待机
                                             • fast_burst (DU_FAST/A2/INPUT)：VCOM 保活 150 ms + HV 轨保活 1250 ms
                                             • 普通局刷：HV 轨保活 250 ms
                                             • 锐化定帧 / 全刷 / 锁屏：立即释放 (0 ms) → TPS65185 STANDBY_HOT (~150 µA)
                                             • 前台待机 / 系统休眠：epd_panel_sleep() → COLD_SLEEP (~10 µA)
```

### 1. 原生 L8 渲染与 L8 阅读器旁路直写

在 `LV_EVENT_RENDER_START` 钩子中，`try_prepare_l8_bypass()` 检查当前刷新区域是否被单个完整、无透明度叠加、面积达到 **200,000 像素及以上** 的 L8 阅读器图像覆盖。满足条件时完全绕过 LVGL/EPIC 条带绘制，空闲态经 `epd_display_direct_l8_*` 直接合并进驱动 `mixed[]` 状态缓冲（在途扫描重叠期走 `epd_display_prepare_l8_*` 异步预备）；当阅读界面弹出菜单、批注气泡或状态栏下拉遮挡正文时，系统无缝切回原生 L8 + EPIC Render-List 条带路径，确保任意 UI 叠加都渲染准确。

### 2. 快速连翻 `DU_FAST` 与自动 16 灰阶锐化

用户连续快速点击或按键翻页时，若在 **1150 ms** 窗口内再次触发 L8 翻页，刷新协调器将帧标记为 `CHANGE_FAST` 并切入 `EPD_DRAW_MODE_FAST`（内置零直流短脉冲 `EPD_WAVE_DU_FAST`，低温 `< 10 °C` 自动回退厂商 DU）以换取最低翻页延迟，同时重置 **1150 ms** 空闲定时器。一旦用户停在目标页开始阅读，定时器到期后系统自动补发一次 16 灰阶清晰刷新，使字体边缘平滑、插图灰阶完整还原。

### 3. 85.4 Hz Ring-LUT / 42 Hz 零直流动画管线与去极化保护

针对滑块拖动、控制中心展开、锁屏滑动解锁等高频交互，屏驱（`epd_e0470a03.c`）实现了像素级 **85.4 Hz 子帧时钟 Ring-LUT 流式管线**（每子帧约 12 ms，`PIPE_EPOCHS = 120`）：

- **应用与滑块统一接入**：应用通过 `epd_app_animation_begin(screen)` / `epd_app_animation_end(screen)` 声明短时交互动画区间，原生滑块拖动（`lv_slider`）同样自动接入该管线；框架将 LVGL 刷新节拍由 100 ms 提升至 22 ms，以严格零直流双极参数（`epd_display_pipe_begin(12, 14, 2)`，即 `12B / 2B+14W`）驱动 30–42 Hz 流畅局部更新（不可用时回退 `A2_ULTRA`），并在结束时自动执行零闪 `GL16_FAST` 清晰抛光与 16 灰阶定格。
- **切页/解锁非阻塞热轨快停（`epd_refresh_abort_animation` / `epd_display_pipe_abort`）**：当动画期间需要立即切离当前屏幕（例如锁屏 85% 滑动解锁完成）时，调用快速中止接口在当前约 12 ms 子帧结束后立刻停止管线、跳过冗余抛光并保持 HV/VCOM 热轨，让目标界面零等待直接开始渲染。
- **836 块 L1 哈希脏检测**：以图块哈希跳过未变化区域的 PSRAM 写入，显著降低总线带宽。
- **快擦抛光与去极化预算**：驱动维护 `fast_erased_mask`（`apply_fast_polish`）并在累计达到 **30 帧**快速二值刷新（`EPD_DEPOL_THRESHOLD_DEFAULT = 30`）后自动触发一次 GC16 全刷去极化，保护墨水屏长期显示均匀性。

### 4. 两级 HV + VCOM 保活与 TPS65185 热/冷待机

墨水屏每次重新升压（VGH/VGL/VCOM）都需要数十毫秒稳定时间。刷新层与驱动配合使用两级动态保活（`epd_display_set_rail_keepalive_ms()` 与 `epd_display_set_vcom_keepalive_ms()`）：

- **快速连发（`DU_FAST` / `A2` / `INPUT`）**：VCOM 保持 **150 ms**（实现热 VCOM 零等待续刷），HV 高压轨保持 **1250 ms**（覆盖连续翻页与锐化定帧窗口）；
- **常规局部刷新**：HV 高压轨保持 **250 ms**（覆盖连击与二次微调）；
- **锐化定帧、全刷或进入锁屏/休眠**：保活设为 **0 ms**（刷新完毕即泄放 HV）。

HV 轨保活期间显示子系统持有 `PM_SLEEP_MODE_IDLE` 约束；泄放后 TPS65185 默认停留在 **`STANDBY_HOT`（约 150 µA）**，保持 `WAKEUP` 为高以保留 PMIC 寄存器配置免去 I²C 重初始化；进入前台待机或系统深度休眠时由 `epd_panel_sleep()` 拉低 `WAKEUP` 切入 **`COLD_SLEEP`（约 10 µA）**，下次唤醒后执行完整冷重启供电序列。

### 5. 无损首尾 HOLD 帧裁剪

提交物理刷新前，`epd_active_phase_range()` 遍历本次 `mixed[]` 中真正发生变化的 `(old << 4 | new)` 灰阶组合，**同时裁剪波形头部和尾部的冗余 HOLD（无电压激励）相位**，并严格在尾部保留 **1 帧强制 0 V 电容放电 HOLD 相位**（`end = last + 2`）。该优化严格**无损**——不改变任何像素的实际驱动电压波形，仅消除空白等待。

## 渲染三阶段与并发边界

一次屏幕更新明确划分为三个可观测阶段，应用和电源管理按阶段同步而非靠固定延时猜测：

1. **像素计算完成**：应用或本地 `epd/reader-render` 完成 `RR_FINISH` 并刷清 D-Cache。
2. **帧提交完成**：UI 线程提交至 LVGL，触发绘制与 `mixed[]` 合成。
3. **物理刷新完成**：面板波形相位驱动完毕并发出刷新完成通知；休眠、关机墙纸与横屏切换均以物理刷新完成作为同步屏障。

## 显示旋转与输入协同

### 动态横屏支持

面板物理分辨率为 684 × 1216。应用可通过 `epd_app_reader_landscape(lv_obj_t *screen, bool enabled)` 请求启用 `LV_DISPLAY_ROTATION_270` 横屏模式（逻辑视口变为 1216 × 684）。旋转由显示层和触摸坐标映射统一联动，应用退出横屏页面时框架自动恢复默认竖屏。

### 触摸、实体按键与线程模型

- **单一 UI 线程**：所有 LVGL 对象创建、样式修改、事件回调与刷新请求都必须在主 UI 线程执行；后台线程必须通过受管服务的 `ui_process`（配合 `epd_service_ui_request()`）投递结果。
- **输入设备协同**：FT5446 电容触摸与实体按键（翻页键、电源键）经统一输入层分发；进入内置锁屏时自动触发干净全刷，锁屏期间屏蔽普通导航，仅保留底部 42 Hz 水平滑动解锁（向右拖至 ≥ 85% 触发解锁并经 `epd_refresh_abort_animation()` 热轨快停交接，未达阈值 160 ms 弹性回弹）与实体按键唤醒。
- **全局输入法**：系统键盘由框架统一托管，输入法弹起期间自动切换 `INPUT` 模式以保证按键反馈跟手，同时协调底层页面避免误触发全刷。

## 相关文档

- [界面、输入与系统集成](../development/touch-ui.md)
- [界面控件与刷新 API](../reference/api-ui-controls.md)
- [阅读引擎与异构计算](reading-architecture.md)
- [ADR-006：HCPU 本地光栅化与刷新快路径](decisions/006-hcpu-render-and-epd-fastpath.md)
