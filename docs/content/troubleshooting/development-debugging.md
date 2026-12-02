---
title: "日常调试与构建变体"
description: "选择匹配的固件构建变体、读取 epd_boot 启动横幅、使用 epd_dev.py logs/diag 采集脱敏诊断与排查日常构建/运行问题。"
---

# 日常调试与构建变体

排查问题前，请先确认设备运行的**固件构建变体**和问题发生的阶段（构建、安装、启动或运行期）。不同构建变体对串口唤醒与 MSH 调试命令的支持范围不同。

## 一、固件构建变体与调试能力对照

固件支持四种构建配置（详见 [构建配置与分区表](../build/build-configuration.md)）：

| 构建变体 | 编译开关 | `epd_boot` 中的 `variant` | 运行空闲策略与串口 RX（系统休眠均 `DEEP`） | `src/` 平台 MSH 调试命令 | 适用场景 |
| --- | --- | --- | --- | --- | --- |
| 默认发布版 | 无额外开关 | `release` | `LIGHT`（空闲时屏蔽 UART RX 中断） | **不编入**（保留 RT-Thread 基础命令及 `touch_probe`/`wlan_sdio`） | 日常使用、功耗验收 |
| 调试控制台版 | `DEBUG_CONSOLE=1` | `release-console` | `LIGHT`（与同提交 `release` 共享 `build_id`） | **编入 28 条**（`epd_touch_test` 另需 `TEST_DEBUG=1`；`ui_pointer`、`mem_topology`、`mem_blocks` 另需 `INPUT_TEST=1`；须设备唤醒态交互） | 复现接近发布态的问题并查统计 |
| 串口回归版 | `TEST_DEBUG=1` | `debug` | `IDLE`（**持续保持 UART RX 在线**） | **编入 29 条**（加 `INPUT_TEST=1` 为 32 条） | 自动化串口测试、持续交互调试 |
| 精简发布版 | `RELEASE_SLIM=1` | `release-slim` | `LIGHT` | **移除 FinSH/MSH、断言与 LVGL 日志** | Flash 体积精简发布 |

::: warning 为什么串口敲 `svc` 或 `recovery` 提示命令不存在？
`src/` 下的 32 条平台专用 MSH 命令（`svc`、`recovery`、`epd_pm_stats`、`epd_stats`、`epd_l8_stats`、`ui_state`、`ui_perf`、`epd_log`、`nav_app`、`mem_state`、`sys_font`、`sap_install`、`sys_sleep`、`sys_poweroff` 等，其中 3 条额外需 `INPUT_TEST=1`、1 条额外需 `TEST_DEBUG=1`）均受 `EPD_DEBUG_CONSOLE` 门控。**默认发布版与 `RELEASE_SLIM=1` 均不包含这些命令**；需要交互式 MSH 诊断时，请使用 `TEST_DEBUG=1` 或 `DEBUG_CONSOLE=1` 构建固件。
:::

## 二、第一步：核对 `epd_boot:` 单行启动横幅

所有构建变体（包括 `RELEASE_SLIM=1`）在系统初始化完成后都会向 UART1（`1000000 8N1`）单向打印一行启动身份横幅：

```text
epd_boot: target=sf32lb57-epd-gyd7n6_hcpu variant=release abi=2 build_id=a1b2c3d4... boot_session=7f3a19c2
```

通过这一行即可立即核对：
- `target` 与 `abi` 是否与 `.sap` 包的 `app.json` 一致；
- `variant` 是否符合当前调试预期；
- `build_id` 是否与你用来编译 `.sap` 的 `epd-app-sdk` / 固件配套；
- `boot_session` 可与 Portal `GET /api/info` 返回值一一对应，用于判断设备是否发生了意外重启。

## 三、推荐工具：`epd_dev.py` 日志、信息与脱敏诊断

### 1. 安全查看串口日志（不误触发复位）

普通串口终端在打开端口时可能拉动 DTR/RTS 信号导致开发板意外重启。请使用 `epd_dev.py logs`（显式关闭 DTR/RTS）：

```powershell
# 实时查看全部串口日志（Ctrl+C 退出）
python tools/epd_dev.py logs --port COM9

# 按关键字过滤（例如只看启动横幅或应用日志）
python tools/epd_dev.py logs --port COM9 --filter epd_boot --timeout 15
```

### 2. 通过网络查询设备快照与已装应用

即使使用默认 `release` 或 `RELEASE_SLIM=1` 固件（无串口交互控制台），仍可通过设备热点（默认 `192.168.169.1`）或局域网 IP 查询完整状态：

```powershell
python tools/epd_dev.py device-info --host 192.168.169.1 --user admin
```

该命令调用 Portal `GET /api/info` 与 `GET /api/apps`，输出设备目标板、ABI、`build_id`、双存储卷剩余空间与全部已安装应用的版本号和所在卷。

### 3. 一键导出结构化脱敏诊断包

向维护者或社区反馈问题时，可使用 `epd_dev.py diag` 导出 JSON 诊断报告。`sanitize_diag()` 会按敏感键名（`password`、`secret`、`token`、`csrf`、`cookie`、`authorization`、`api_key`、`psk`、`credential` 等）递归剔除结构化 JSON 字段；**普通自由文本与原始串口输出按原样保留，公开发送前仍请人工浏览确认串口日志未打印私有信息**：

```powershell
# 1. 默认通过 Portal 采集设备快照与已装应用诊断
python tools/epd_dev.py diag --host 192.168.169.1 --user admin --output diag.json

# 2. 若需附带某次安装任务的 reason_code 与 missing_symbol，粘贴 epd_dev.py push 输出 JSON 中的 upload 字段值
$UploadId = Read-Host "粘贴 epd_dev.py push 输出的 32 位十六进制 upload ID"
python tools/epd_dev.py diag --host 192.168.169.1 --user admin --upload $UploadId --output diag.json

# 3. 同时采集串口状态（加 --reboot 可在 TEST_DEBUG=1 或 DEBUG_CONSOLE=1 唤醒态下重启捕获 epd_boot 横幅；注意 DEBUG_CONSOLE=1 空闲为 LIGHT 睡眠会屏蔽 UART RX）
python tools/epd_dev.py diag --host 192.168.169.1 --user admin --port COM9 --output diag.json
```

## 四、调试控制台命令（`TEST_DEBUG=1` / `DEBUG_CONSOLE=1`）

使用 `TEST_DEBUG=1`（串口随时可输入）或 `DEBUG_CONSOLE=1`（亮屏未休眠时可输入）固件时，可在 UART1（`1000000 8N1`）执行以下命令：

```text
help              # 查看当前固件实际编译的全部命令
list_thread       # 检查线程状态、优先级与栈水位
list_memheap      # 分别检查 SRAM 与 PSRAM 堆使用量
free              # 快速查看内存汇总
df                # 查看 /flash 与 /sdcard 挂载及剩余空间
ifconfig          # 查看网卡接口与 IPv4 地址
ui_state          # 查看当前前台页面、导航栈与渲染状态
epd_stats         # 查看墨水屏刷新次数与模式统计
epd_l8_stats      # 查看阅读器 L8 旁路与连翻锐化统计
epd_wave_tune     # 查看/调优内置 DU_FAST / A2 波形参数（另提供 epd_fast_bench、epd_pipe_bench、hw_accel_bench 压测）
epd_pm_stats      # 查看电源状态与休眠锁持有统计
battery_stats     # 查看电池 IRQ/USB/ADC 采样统计、电压(mv)、电量(pct)与充电状态(chg)
mem_state         # 查看记账式内存作用域与资源预算状态（mem_diag 查看底层堆快照）
svc               # 列出内置服务命令组（sound/pan/font）；svc <app> [args] 转发动态应用命令；svc pan status 查看蓝牙 PAN
sap_recv          # 通过串口 YMODEM 接收 .sap 安装包（需启用 RT_USING_RYM）
sap_install       # 从本地路径安装 .sap（用法：sap_install <path.sap> <flash|sd>）
sys_font          # 系统字体导入、选择与安装管理（sys_font [import|select|install]）
epd_dfu           # 触发或检查 TF 卡 DFU 升级状态
home_qa           # 桌面布局测试助手（home_qa <edit|folder_demo|reset>）
epd_log verbose   # 临时提升日志级别（恢复使用 epd_log normal）
recovery status   # 查看下次启动恢复模式开关
```

::: tip 区分 SRAM 与 PSRAM
`list_memheap` 会列出多个堆。片内 SRAM 总计 445.75 KiB，切勿把 PSRAM 剩余容量误判为 SRAM 可用空间；若发现栈溢或 SRAM 紧张，请将大缓冲与工作线程栈迁至 `EPD_APP_PSRAM` / `epd_thread_create_psram()`。
:::

## 五、分阶段排查清单

### 构建期

| 现象 | 排查方式 |
| --- | --- |
| 找不到 `scons`、`arm-none-eabi-gcc` 或 `SIFLI_SDK` | 在当前 PowerShell 重新执行 `. .\SiFli-SDK\export.ps1` |
| 找不到固件配置（`app-profile.json` / `exports.json`） | 使用 `epd_dev.py build --sdk <sdk目录>` 或在仓内先构建主固件并指定 `FIRMWARE=` |
| `Unexported module imports` | 对照 [导出符号与头文件索引](../reference/api-index.md) 与 `firmware/exports.json`，确认未调用固件未导出函数 |
| `Platform-private module imports` | 移除了不慎调用的私有内存记账符号（见 `exports.json` 的 `private_blocked`） |
| `Missing application entry symbols` | 检查 `exports.map` 与源码是否导出 `app_main`、`epd_app_info`（`background: true` 时含 `epd_app_background`） |

### 安装与运行期

- 安装报错请直接查阅 [问题排查与安装错误码字典](troubleshooting.md#二安装错误码字典reason_code)。
- 发生硬故障、断言或系统无响应时，先保存现场再按 [崩溃取证与符号还原](dynamic-app-debugging.md) 导出 SRAM/PSRAM 与 GDB core。
- 若故障应用阻塞开机桌面，请按 [应用恢复模式与故障隔离](recovery.md) 卸载异常应用。
- 日志中严禁打印 Wi-Fi 密码、Portal 凭据、AI/语音 API Key 或完整 `Authorization` 头。

## 相关文档

- [问题排查与安装错误码字典](troubleshooting.md)
- [崩溃取证与符号还原](dynamic-app-debugging.md)
- [应用恢复模式与故障隔离](recovery.md)
- [设备 Portal HTTP API](../reference/portal-api.md)
