---
title: "电源状态机与恢复"
---

# 电源状态机与恢复

墨水屏具备断电图像保持特性，系统在用户阅读停顿期间大部分时间处于空闲态。平台电源子系统（`src/ui/platform/epd_power.c`、`src/boards/board_pm.c`、`src/platform/epd_compute_pm.c`）围绕**分层低功耗策略**、**显式电源约束（休眠锁）**和**确定性休眠/关机屏障**构建，兼顾低功耗待机与可预测的交互唤醒。

## 电源层级与状态划分

平台严格区分五个不同深度的运行状态，避免把“防误触锁屏”与“整机进入深睡”混为一谈：

| 状态 | CPU / PM 睡眠策略 | 交互与外设状态 | 触发条件与唤醒方式 |
| --- | --- | --- | --- |
| **活动态（Active）** | 运行态普通空闲策略 `normal_policy`（≥ 2 ms）：发布版为 `PM_SLEEP_MODE_LIGHT`，`TEST_DEBUG=1` 为 `PM_SLEEP_MODE_IDLE`；高压轨保活期间持 `IDLE` 约束 | 触摸、按键、网络、显示和后台任务正常运行 | 触摸/按键操作、页面绘制、活跃音频/USB/网络任务 |
| **前台待机（`EPD_FOREGROUND_STANDBY`）** | 切换至 `sleep_policy = PM_SLEEP_MODE_DEEP`（进入阈值 ≥ 30 ms，有界 Tickless 等待上限 500 ms） | 屏幕已解锁且保持显示当前页面；仅当**触摸屏已显式关闭断电（`bsp_touch_disabled() == true`）**、Wi-Fi 关闭（`PA08 == PIN_LOW`）、BT PAN 关闭、前光 0%、显示空闲、无弹窗/控制中心/导航切换/安装或存储交接、无休眠锁且空闲 ≥ 400 ms 时允许进入；同时调用 `epd_panel_sleep()` 将 TPS65185 切入冷休眠（~10 µA）并在空闲时自动停泊 TF 卡 SDMMC2 时钟 | 因触摸中断引脚 `PA02` 非 AON 唤醒源，**触摸无法唤醒前台待机**；由实体按键（`KEY1` / `PA34`）或 ≤ 500 ms 有界定时唤醒（兼顾周期性采样 TF 插拔与 USB 接入） |
| **锁屏（Locked）** | 视约束采用 `normal_policy` 或进入休眠流程 | 进入锁屏时触发一次清晰全刷（`epd_refresh_request_full()`）；屏蔽普通触摸导航，非交互后台刷新节流至 60 s（`EPD_REFRESH_LOCK_INTERVAL_MS`），随后挂起前光，展示锁屏覆盖层或动态锁屏内容 | 锁屏超时或短按电源键；按电源键或底部 42 Hz 水平滑块拖至 ≥ 85% 解锁（通过 `epd_refresh_abort_animation()` 热轨交接返回） |
| **系统休眠（`POWER_ASLEEP`）** | `sleep_policy = PM_SLEEP_MODE_DEEP`（≥ 30 ms，**所有构建变体含 `TEST_DEBUG=1` 均一致**） | 挂起无线与后台外设、显示休眠封面/墙纸并执行干净全刷、停泊存储与面板 PMIC 进入深度休眠 | 满足休眠超时且全部休眠锁释放后进入；实体按键唤醒并按序恢复 |
| **关机（Shutdown）** | 断电（PMU Hibernate） | 保存应用状态、全刷关机墙纸、挂起外设、MPI2 NOR Flash 进深掉电并切断供电 | 长按电源键 3 秒（电源菜单）、系统关机请求或调试命令 `sys_poweroff`（注：电池过放由硬件保护/欠压关断处理，固件侧当前未启用自动低电软件关机） |

::: info 构建变体与睡眠策略的关系
- `LIGHT`（默认 `release` / `DEBUG_CONSOLE=1` / `RELEASE_SLIM=1`）与 `IDLE`（`TEST_DEBUG=1`）仅区别于**运行态普通空闲策略（`normal_policy`）**：`TEST_DEBUG=1` 借 `IDLE` 保持串口 UART RX 持续在线接收自动化测试指令，因此不用于功耗验收。
- 进入**系统休眠（`POWER_ASLEEP`）**时，所有构建变体均统一注册 `sleep_policy = PM_SLEEP_MODE_DEEP`。详见[日常调试与构建变体](../troubleshooting/development-debugging.md)。
:::

## 电源约束与休眠锁仲裁

各子系统与动态应用通过统一的电源约束计数向状态机声明“当前不可进入休眠”：

- **硬件与系统约束**：USB 读卡器挂载中、音频正在播放或录音、墨水屏高压轨保活（持有 `PM_SLEEP_MODE_IDLE`）、ACPU 计算会话未关闭（由 `epd_compute_pm.c` 保护）、正在执行应用安装事务。
- **动态应用休眠锁**：动态应用在执行不可中断的后台网络下载、同步或转写任务时，可通过 `epd_service_sleep_acquire()` / `epd_service_sleep_release()` 配对持有与释放约束。服务停止时运行时会自动回收其遗留的休眠锁，防止单应用泄漏导致整机无法休眠。

## 休眠、恢复与关机屏障

### 进入系统休眠

当进入系统休眠条件全部满足时，`epd_power.c` 状态机按固定阶段屏障推进（同时 `epd_compute_pm.c` 作为 RT-Thread PM 设备 `suspend` 钩子，在 ACPU 传输未停泊时以 `-RT_EBUSY` 否决 `DEEP` 睡眠）：

```text
1. POWER_PREPARING：
   调用 sleep_guard_prepare()，挂起前光、置刷新维护态、暂停 Portal，
   先启动外设挂起（network_time → battery → btpan → wlan），待显示空闲后创建休眠封面/墙纸
   并请求干净全刷（epd_refresh_request_clean_full() 内部自动将 HV 保活设为 0 ms）
2. POWER_DRAWING → POWER_DRAINING：
   等待壁纸物理全刷完成、外设全部挂起、前光输出归零、无按键按下且休眠锁计数归零
3. 停泊存储与面板进入 POWER_ASLEEP：
   调用 storage_set_sleep(true)、sleep_guard_commit()，
   再调用 board_pm_set_system_sleep(true)（休眠触摸、epd_panel_sleep() 切 TPS65185 至 COLD_SLEEP、
   注册 sleep_policy = PM_SLEEP_MODE_DEEP），最后执行 ui_run_active(false)
```

若在准备阶段收到新的唤醒按键或高优先级打断事件，状态机将安全中止入睡流程并原地回滚到活动态，避免状态撕裂。在 `LIGHT` 与 `DEEP` 睡眠切换钩子（`BSP_PowerDownCustom`）中，若 TF 卡空闲且 `DAT0` 为高，平台还会自动停泊 SDMMC2 时钟（`SD_CLKCR_STOP_CLK`）。

### 唤醒恢复序列（`resume_locked()`）

唤醒后按依赖顺序重建运行环境：

1. 调用 `ui_run_active(true)`（`pm_scenario_start(PM_SCENARIO_UI)`）先拉升系统时钟；
2. 调用 `board_pm_set_system_sleep(false)` 恢复 `normal_policy` 与板级硬件/触摸供电；
3. 调用 `storage_set_sleep(false)` 与 `sleep_guard_cancel()` 恢复存储介质与休眠守卫；
4. 调用 `epd_compute_resume_dispatch()` 恢复 ACPU 协处理器与计算调度，再恢复阅读字体服务与无线/电池等外设；
5. 删除休眠壁纸视图，调用 `portal_resume()`、`app_service_resume()`，并恢复前光与前台页面刷新调度。

### 关机编排、`SHUTDOWN_RETRY` 与硬件下电

整机关机由外层 `board_service.c`（`POWER_REQUESTED` → `POWER_SAVE` → `POWER_STOP` → `POWER_FINALIZE`）与内层 `epd_power.c`（`SHUTDOWN_WAIT` → `SHUTDOWN_DRAW` → `SHUTDOWN_DRAIN` → `SHUTDOWN_PERIPHERALS` → `SHUTDOWN_READY`）协同完成：

- **外层状态保存与卸载**：依次触发应用 `flush()` 保存、停止并卸载动态模块，最终在 `POWER_FINALIZE` 关闭前光、TF 卡与触摸供电、等待 MPI DMA 空闲、停止 LCPU、将 MPI2 NOR Flash 置入深掉电（`HAL_FLASH_DEEP_PWRDOWN`）并调用 `HAL_PMU_EnterHibernate()`。
- **墙纸 2000 ms 硬超时兜底**：若关机墙纸提交在 `SHUTDOWN_WALLPAPER_TIMEOUT_MS`（2000 ms）内未能完成，状态机直接转入 `SHUTDOWN_DRAIN` 继续推进关机，避免因显示异常卡死在关机界面。
- **外设挂起失败 `SHUTDOWN_RETRY`**：在 `SHUTDOWN_PERIPHERALS` 阶段若外设挂起失败，状态机进入 `SHUTDOWN_RETRY` 并按 200 ms 间隔重试，待外设停稳或超时处理完成后安全执行最终断电。

## 相关文档

- [电源管理与休眠锁](../services/power-management.md)
- [显示快路径、输入与调度](display-input.md)
- [日常调试与构建变体](../troubleshooting/development-debugging.md)
- [ADR-008：固件构建变体与裁剪策略](decisions/008-firmware-build-profiles.md)
