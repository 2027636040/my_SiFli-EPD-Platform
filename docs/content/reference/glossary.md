---
title: "术语与缩写"
description: "SiFli-EPD-Platform 设备使用、硬件核心、构建变体、动态应用与存储体系的标准术语表。"
---

# 术语与缩写

## 设备与存储术语

| 术语 | 含义 |
| --- | --- |
| 墨水屏、EPD | 通过电泳刷新改变画面、断电或静止时可长期保持显示的电子纸屏幕。完整刷新称为“全刷”，用于彻底清除残影；局部刷新用于日常低闪烁交互。 |
| 前光 | 从屏幕前方均匀照亮显示面的冷暖可调背光。环境光充足时关闭前光仍可清晰阅读。 |
| 内部存储（Flash） | 设备内置的 LittleFS 文件系统（总容量 **4.375 MiB**，`0x00460000`），路径以 `/flash/` 开头，存放系统配置、预装或安装到 Flash 的动态应用及数据。 |
| TF 卡（SD） | 可移除 microSD 存储卡（FAT 文件系统），路径以 `/sdcard/` 开头。受管应用、数据与缓存统一位于 `/sdcard/.epd/`，书籍、笔记、音乐等普通用户文件位于其外。 |
| TF 卡会话（Session） | 每次有效挂载分配的单调递增会话编号。拔卡、换卡或交给 USB 读卡器会立即使旧会话失效，防止滞后 I/O 误写到新卡。 |
| 读卡器交接 | 将 TF 卡访问权在设备文件系统与电脑 USB 大容量存储（CherryUSB）之间切换的过程。电脑接管期间设备暂停访问 TF 卡，仅安装在内部 Flash、单根后台服务且导出 `epd_app_release_tf()` 确认释放 TF 句柄的应用可继续运行。 |
| 屏幕睡眠 / 前台待机 / 系统休眠 | 屏幕睡眠指无操作后进入锁屏；前台待机（`EPD_FOREGROUND_STANDBY`）指已解锁且显式关闭触摸屏、空闲 ≥ 400 ms、无无线（Wi-Fi 与 BT PAN 均关闭）/前光 0%/无弹窗与休眠锁时进入有界 `DEEP` 低功耗（最长 500 ms 节拍，面板 PMIC 切入冷休眠，由实体按键或定时唤醒）；系统休眠（`POWER_ASLEEP`）指显示休眠封面/墙纸并关闭外设进入 `PM_SLEEP_MODE_DEEP`（所有构建变体均为 `DEEP`；`LIGHT`/`IDLE` 为运行态普通空闲策略）。 |
| 系统字体槽位 | 固件预留的 5.875 MiB（`0x005e0000`）Flash 全局字体槽位；用户选择并重启后经 DFU 写入，供系统界面与全部应用共享，安装后不再依赖 TF 卡。 |
| 休眠封面（`sleep_cover`） | 应用在 `app.json` 声明 `"sleep_cover": true` 并调用 `epd_app_publish_cover_*` 预发布的休眠画面；休眠时由系统直接展示，无需加载应用 `.so`。 |
| 桌面小工具（`widgets` / `epd_widget_store`） | 应用在 `app.json` 声明的桌面信息卡片（`2x1`/`2x2`/`4x1`/`4x2`，6 种模板）；快照（`.wdat`）与可选 L8 画布（`.wl8`，≤ 32 KiB）持久化在 `/flash/system/widgets/`，桌面渲染无需常驻加载 `.so`。 |
| 桌面布局备份（`home_layout.bin`） | 保存在 `/flash/system/home_layout.bin` 的桌面网格、文件夹、小工具与底部 Dock 排布记录（`HML2` v2 + CRC32），可通过 Portal `/api/layout/backup` 与 `/api/layout/restore` 导出或恢复。 |
| WLAN / Wi-Fi / SoftAP | 设备既可作为站点连接路由器（WLAN），也可开启热点（SoftAP，默认 IP `192.168.169.1`）供浏览器和 `epd_dev.py` 直连管理。 |
| PAN | 蓝牙个人区域网络（Personal Area Network）。用于接入手机共享网络；连接蓝牙耳机不代表已建立 PAN。 |

## 硬件核心与异构计算术语

| 术语 | 含义 |
| --- | --- |
| HCPU | 主处理核（445.75 KiB SRAM + 13.5 MiB PSRAM），运行 RT-Thread、LVGL 9、动态应用、常驻平台服务、本地阅读页光栅合成与墨水屏刷新驱动。 |
| ACPU | 协处理核（64 KiB SRAM + 2.5 MiB PSRAM），通过统一计算调度协议（`OPEN / STEP / CLOSE / RESET`）执行文档解析、字体字形生成、章节分页、图像解码与阅读索引校验。 |
| LCPU | 低功耗协处理核，由 SiFli SDK 托管蓝牙协议栈（BLE 与经典蓝牙音频/PAN）。 |
| L8 旁路（L8 Bypass） | 无遮挡阅读画面跳过 LVGL/EPIC 条带合成、由屏驱直接合并到墨水屏 `mixed[]` 帧缓冲的快速刷新路径。 |
| `DU_FAST` / `A2_ULTRA` 与锐化（Crisp Settle） | 连续快速翻页时切入内置零直流极速单色波形 `DU_FAST`（`EPD_DRAW_MODE_FAST`），滑动条/动画使用 `A2_ULTRA`（`EPD_DRAW_MODE_A2` + 85.4 Hz Ring-LUT 管线）；翻页停顿后自动补发一次 16 灰阶清晰度恢复刷新。 |
| HV / VCOM Keepalive | 连续刷新期间短暂保持墨水屏高压电源轨（1250 / 250 / 0 ms）与快连翻 150 ms VCOM 热保持，结合 TPS65185 热待机（`STANDBY_HOT`）缩短连续翻页延迟的机制。 |

## 应用生态、工具与构建术语

| 术语 | 含义 |
| --- | --- |
| 动态应用、`.sap` | 可独立安装、更新与卸载的原生应用包（SiFli Application Package，格式版本 1），内含清单 `app.json`、校验清单 `files.sha256`、`<id>.so` 及资源。 |
| ABI（当前为 `2`） | 固件与动态应用之间的二进制接口约定。主模块须通过 `EPD_APP_DEFINE(id)` 声明 `EPD_APP_ABI = 2`。 |
| `epd-app-sdk` | 由 `tools/build_app_sdk.py` 生成的独立便携应用开发包（含公开头文件、`firmware/exports.json`、构建脚本、模板与 Schema），使应用开发者无需克隆完整固件仓。 |
| `epd_dev.py` | 平台统一开发者 CLI，覆盖 `init`、`check`、`build`、`push`、`device-info`、`logs`、`diag` 全流程。 |
| `exports.json` | 从固件 `main.elf` 提取的轻量级 RTM 导出符号表与私有符号黑名单 JSON，用于离线符号核验。 |
| Stage B 预检 | 设备安装器在停止旧版本应用之前，对暂存区 `.so` 执行的低内存流式 ARM ELF32 导入符号（含 `STB_WEAK`）与必需入口检查。 |
| `.so` / `.so.nostrip` | `.so` 为剥离调试信息后打入 `.sap` 的共享模块；`.so.nostrip` 保留完整 DWARF 调试符号，用于离线 GDB 崩溃栈还原。 |
| `epd_boot:` 横幅 | 固件每次启动时单向输出到串口的一行身份日志（含 `target`、`variant`、`abi`、`build_id`、`boot_session`），在 `RELEASE_SLIM=1` 下同样保留。 |
| 固件构建变体 | 包括默认 `release`（运行态空闲 `LIGHT`、不编入 `src/` 下全部 32 条平台 MSH 调试命令）、`DEBUG_CONSOLE=1`（`release-console`）、`TEST_DEBUG=1`（`debug`，运行态空闲 `IDLE` 保串口唤醒）与 `RELEASE_SLIM=1`（`release-slim`，裁剪 FinSH/断言/LVGL 日志）。 |
| `svc` | 仅在开启 `DEBUG_CONSOLE=1` 或 `TEST_DEBUG=1` 时编译进固件的 MSH 服务调试命令入口。 |
| 受管后台服务 | 通过导出 `epd_app_background` 接入平台服务管理器的后台任务，统一受休眠锁、网络唤醒、停止协议与模块引用计数协调。 |
| 记账内存与冷状态检查点 | 平台按 7 类作用域（`APP / PAGE / TASK / SERVICE / CLEANUP / SHARED / CREDIT`）追踪动态应用 PSRAM 占用，并允许应用通过 `epd_checkpoint_*` 将关键状态持久化到受限 Flash 槽位（16 × 4 KiB）以实现重启/回收恢复。 |

## 相关文档

- [平台接口总览与导出规则](api-reference.md)
- [系统架构总览](../architecture/architecture.md)
- [日常调试与构建变体](../troubleshooting/development-debugging.md)
