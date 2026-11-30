---
title: "ADR-008：固件构建变体与裁剪策略"
---

# ADR-008：固件构建变体与裁剪策略

## 状态

已采纳

## 背景

在 3712 KiB HCPU Flash 与低功耗续航约束下，不同使用角色对固件有着不同诉求：

- **终端发布与功耗验收**：要求运行态普通空闲进入 `PM_SLEEP_MODE_LIGHT`（系统休眠进入 `PM_SLEEP_MODE_DEEP`），并裁剪非必要平台调试命令以控制体积与攻击面；
- **现场联调**：需要保持与同提交正式版一致的睡眠策略与 `build_id`，同时开启平台串口诊断命令；
- **自动化串口回归**：要求运行态普通空闲保持 `PM_SLEEP_MODE_IDLE` 使 UART RX 持续在线接收测试指令，否则 `LIGHT` 模式会丢弃串口唤醒首字节；
- **紧缩型量产/小分区场景**：希望进一步裁剪 FinSH、断言与 LVGL 调试日志占用的 Flash 空间，同时保持动态应用（`.sap`）的二进制兼容。

如果仅靠手改 `proj.conf` 或维护多套分叉分支，很容易引入配置漂移与 `.sap` 符号不兼容问题。

## 决策

在 `project/SConstruct` 与 `project/proj_release_slim.conf` 中建立统一的 **4 变体构建矩阵**，并通过结构化启动横幅 `epd_boot:` 自我标识：

| 构建变体 | SCons 参数 | 运行空闲 / 系统休眠策略 | 串口 MSH 与日志策略 | 适用场景 |
| --- | --- | --- | --- | --- |
| `release`（默认） | 无 | 空闲 `LIGHT` / 休眠 `DEEP` | 保留基础串口输出；经 `EPD_DEBUG_CONSOLE` 门控移除 `src/` 下 32 条平台 MSH 调试命令（注：板级 `touch_probe` 与无线 `wlan_sdio` 仍仅受 `RT_USING_FINSH` 门控） | 标准发布固件、功耗验收 |
| `release-console` | `DEBUG_CONSOLE=1` | 空闲 `LIGHT` / 休眠 `DEEP` | 定义 `EPD_DEBUG_CONSOLE`，开启 28 条平台调试命令（`epd_touch_test` 另需 `TEST_DEBUG=1`；`ui_pointer`、`mem_topology`、`mem_blocks` 另需 `INPUT_TEST=1`）；与同提交 `release` 共享同一 `build_id` | 保持发布版睡眠行为的现场诊断 |
| `debug` | `TEST_DEBUG=1` | 空闲 `IDLE`（保 UART RX）/ 休眠 `DEEP` | 开启 `EPD_DEBUG_CONSOLE`、`epd_touch_test`（共 29 条）与完整调试日志（加 `INPUT_TEST=1` 后再启用 `ui_pointer`、`mem_topology`、`mem_blocks`，合计 32 条） | 日常固件开发、串口硬件自动化回归（`tests/hardware/run.py`） |
| `release-slim` | `RELEASE_SLIM=1` | 空闲 `LIGHT` / 休眠 `DEEP` | 叠加 `proj_release_slim.conf`：裁剪 FinSH/MSH/RYM、断言、LVGL 日志（`CONFIG_LV_USE_LOG` 关闭）与 memtrace；**保留 `rt_kprintf`、最小 ULOG（保障 `ulog_output` `.sap` 兼容）及 `CONFIG_BT_FINSH`** | Flash 体积精简发布 |

### 关键工程约束

1. **统一 `EPD_DEBUG_CONSOLE` 门控**：分布于 `src/` 下 23 个源文件中的 32 条平台调试 MSH 命令受 `EPD_DEBUG_CONSOLE` 及特性宏门控（常规命令使用 `#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)`，其中 `epd_touch_test` 另加 `TEST_DEBUG=1`，`ui_pointer`、`mem_topology`、`mem_blocks` 另加 `INPUT_TEST=1`）。
2. **维持 `.sap` 符号兼容**：`RELEASE_SLIM=1` 保留 `ulog_output` 等动态应用公共导出符号（仅关闭 `CONFIG_LV_USE_LOG` 导致可选的 `lv_log_add` 不可用），确保常规 `.sap` 包可在 4 种变体间共用。
3. **统一启动识别横幅**：所有变体在启动早期均由 `system_info.c` 输出单行结构化日志：
   ```text
   epd_boot: target=<board> variant=<variant> abi=2 build_id=<hash> boot_session=<id>
   ```
   使串口测试脚本与 `epd_dev.py logs` / `diag --port ... --reboot` 可直接识别当前运行变体与构建标识（注意 `variant` 仅由串口横幅输出，不在 HTTP `/api/info` 中返回）。

## 理由

- **单一源码树覆盖全生命周期**：同一份代码只需切换命令行参数即可在开发、联调、回归与精简发布之间切换，消除分支维护成本。
- **把“功耗真实性”与“串口调试便利性”显式解耦**：开发与 CI 用 `TEST_DEBUG=1` 稳定跑串口用例，功耗验收用默认 `release`，现场诊断用 `DEBUG_CONSOLE=1`，避免拿调试版测功耗或拿裁剪版跑串口自动化。

## 后果

### 正面影响

- 32 条 `src/` 平台调试命令默认从正式固件编译期移除；
- `release-slim` 在保持常规动态应用兼容的前提下有效释放 HCPU Flash 空间；
- 串口工具与测试套件可准确识别当前固件变体。

### 负面影响与应对

- **四种变体共用默认输出目录**：切换变体构建前应先归档已有产物，或使用 `tools/build_release.py` 规范化输出目录。
- **新增调试命令必须遵守门控规范**：已纳入[扩展平台能力与导出规范](../../content/contributing/platform-development.md)与代码审查清单。

## 替代方案

- **只保留 Debug 和 Release 两种模式**：无法同时满足“保持运行态 `LIGHT` 空闲但需串口查问题”及“进一步裁剪 Flash”这两类高频需求，故扩展为 4 变体矩阵。

## 相关文档

- [构建配置与分区表](../../content/build/build-configuration.md)
- [日常调试与构建变体](../../content/troubleshooting/development-debugging.md)
- [扩展平台能力与导出规范](../../content/contributing/platform-development.md)
