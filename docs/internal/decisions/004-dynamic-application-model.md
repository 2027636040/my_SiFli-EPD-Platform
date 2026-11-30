---
title: "ADR-004：动态应用模型"
---

# ADR-004：动态应用模型

## 状态

已采纳（部分修订：便携式 App SDK、运行库导出表与 Stage B 安装预检见 [ADR-007](007-portable-sdk-and-stage-b-preflight.md)）

## 背景

墨水屏设备的使用场景高度分化（阅读、笔记、日程、看板、音乐、天气、AI 对话、外语学习等）。如果把所有功能都静态编译进 3712 KiB 的 HCPU 主固件分区，会带来三个结构性瓶颈：

1. **Flash 容量不可持续**：每新增一个重型功能就挤压主固件与内置资源空间；
2. **迭代耦合度高**：修改单个应用都需要重新编译并整机烧录固件；
3. **第三方生态难以形成**：社区开发者被迫维护整套固件分支，无法独立分发与安装应用。

## 决策

采用**基于 RT-Thread `dlmodule` 的动态应用模型**，将平台基础能力与业务应用彻底解耦：

1. **安装包格式（`.sap`）**：每个应用独立打包为 `.sap` 二进制包，内含应用清单 `app.json`、ARM32 ELF 共享模块（`<id>.so`）、图标与多语言 `i18n/strings.json` 及资产文件，并附带 SHA-256 完整性清单。
2. **标准入口与导出契约**：动态应用通过 `exports.map` 显式导出：
   - `app_main`（前台应用启动入口）
   - `epd_app_info`（应用只读元信息结构）
   - `epd_app_background`（仅当 `app.json` 声明 `"background": true` 时必需）
3. **统一应用清单（`app.json`）**：声明 1–7 位小写字母/数字/下划线的唯一 `id`、名称、`version`、`data_version`、`"abi": 2`、后台能力、文件类型关联（`file_extensions` / `file_volume`）及锁屏封面/桌面小组件能力（`sleep_cover` / `widgets`）等字段；打包工具自动写入配套板型 `target` 与完整构建溯源哈希 `build_id`。
4. **受控平台导出接口**：应用不直接链接固件私有符号，只能调用固件通过 `RTM_EXPORT` 公开的平台 C API（`epd_app.h`、`storage.h`、`network.h`、`epd_memory.h` 等）与运行库导出符号（含 `app_runtime_exports.c` 486 项增量自动导出，完整清单见 [导出符号与头文件索引](../../content/reference/api-index.md)）；32 个平台内部记账结算与受信任上下文原语（`PRIVATE_MEMORY_IMPORTS`）被构建工具与安装器双重拦截，未记账的 libc `malloc`/`free` 则不纳入固件导出表。
5. **灵活安装位置与预装叠加**：`.sap` 支持通过 Web Portal、`epd_dev.py push` 或设备文件管理器安装到 `/flash` 或 `/sdcard`，也支持在固件构建期经 `PREINSTALL=... STORAGE_IMAGE=1` 预装进 `fs_root.bin`。

## 理由

- **按需装载节省 RAM 与 Flash**：未运行的应用不占用 HCPU PSRAM，应用代码可存放在容量充裕的 TF 卡上。
- **平台与应用解耦演进**：安装器按 `abi == 2`、`target` 匹配与 Stage B 符号解析判定兼容性，不要求 `build_id` 逐字一致，因此保持公开 ABI 稳定的固件内部修复无需强迫全部应用重编。
- **安全边界清晰**：通过记账内存分配、受管后台线程、引用计数卸载和恢复模式兜底，将单应用故障控制在可控范围内。

## 后果

### 正面影响

- 社区与官方应用共用同一套打包、校验、安装与生命周期机制；
- 开发者借助便携式 `epd-app-sdk` 无需拉取固件仓库即可在数分钟内迭代真机应用；
- 升级或卸载单个应用不影响其他应用与系统设置。

### 负面影响与应对

- **缺乏硬件 MMU 进程隔离**：Cortex-M33 无进程级地址空间隔离，严重野指针仍可能触发硬故障。应对措施包括：构建期与安装期双阶段符号核验、强制记账内存边界、`.so.nostrip` + `load_bias` 崩溃符号还原工具，以及开机恢复模式隔离坏包。
- **跨 ABI 升级需要同步生态**：大版本破坏性变更通过递增 `abi` 版本号显式隔离，避免静默崩溃。

## 替代方案

1. **全静态编译**：零动态链接开销，但无法扩展第三方生态且很快触及 3712 KiB HCPU Flash 上限，故未采纳。
2. **脚本语言 / 字节码虚拟机（如 Lua / MicroPython / QuickJS）**：隔离性更好，但运行时常驻内存与解析开销在 445.75 KiB SRAM + 13.5 MiB PSRAM 环境下会显著挤压阅读缓存和 UI 帧率，且难以直接高效对接 LVGL 9 与大文件流式处理，故未作为主应用模型采纳。

## 相关文档

- [应用运行时与安装事务](../../content/architecture/application-runtime.md)
- [应用清单（app.json）](../../content/reference/app-manifest.md)
- [SAP 安装包格式与预检](../../content/reference/sap-format.md)
- [ADR-007：便携式 App SDK 与 Stage B 预检](007-portable-sdk-and-stage-b-preflight.md)
