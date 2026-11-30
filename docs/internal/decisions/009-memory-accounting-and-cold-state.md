---
title: "ADR-009：记账内存治理与冷状态检查点"
---

# ADR-009：记账内存治理与冷状态检查点

## 状态

已采纳（扩展 [ADR-002](002-memory-partitioning.md)）

## 背景

在无硬件 MMU 的 Cortex-M33 MCU 平台上同时运行多个动态应用和多层阅读缓存，如果沿用传统嵌入式“谁都可以直接 `malloc`”的自由堆模型，会出现三类难以排查的系统性故障：

1. **归属不清的泄漏与挤兑**：某个后台应用或异常退出页面悄悄吃光 PSRAM 后，导致无辜的前台应用崩溃，却难以定位责任模块。
2. **预取吞噬关键余量**：阅读器后台预排或列表预加载若耗尽最后几百 KiB PSRAM，用户弹出全局输入法、系统设置或通知面板时就会分配失败。
3. **被回收后体验断裂**：当平台因内存压力卸载某个后台服务时，如果应用缺乏轻量的标准化持久化断点机制，用户再次返回时将丢失当前上下文或被迫自行编写脆弱的临时文件代码。

## 决策

在静态物理分区（ADR-002）之上建立三层软件治理机制：

### 1. 强制作用域记账分配（`epd_memory_manager`）

- 平台通过 `RT_USING_MEMHEAP_OWNER` 钩子将 `rt_malloc` / `lv_malloc` 与 `epd_app_alloc()` 统一纳入记账归属，同时**不导出未记账的标准 libc `malloc` / `free`**，并在构建期与设备端 Stage B 预检共同拦截 32 个平台内部记账结算与受信任上下文原语（`PRIVATE_MEMORY_IMPORTS`，如 `epd_memory_credit_*`、`epd_memory_*_trusted`、`rt_memheap_owner_transfer*`）。
- 应用大块业务内存统一通过 `epd_app_alloc(..., EPD_APP_PSRAM)` 分配，由 `epd_memory_manager` 按 `APP / PAGE / TASK / SERVICE / CLEANUP / SHARED / CREDIT` 7 类作用域实时归集每个模块在 SRAM 与 PSRAM 中的占用与峰值，页面退出或模块卸载时即可精准核查是否泄漏。

### 2. 资源准入余量与后台压力回收（`epd_resource` + `app_memory_pressure`）

- 引入分级准入控制：在 `src/platform/epd_memory_sdk.c` 中，对 `EPD_RESOURCE_NEARBY`、`EPD_RESOURCE_OPTIONAL` 等非交互预取与缓存扩展强制保留 **1 MiB 平台安全余量**；重型任务执行前可通过 `epd_resource` 显式申请活动额度（`CREDIT`）。
- 当关键分配面临压力时，压力协调器按确定性优先级挑选已声明可回收的后台服务，触发 `flush()` 后有序停止并卸载模块（整轮内存压力回收超时上限 `APP_MEMORY_PRESSURE_TIMEOUT_MS = 5000 ms`），始终保护前台应用与音乐播放等受保护常驻服务。

### 3. 有界持久化冷状态检查点（`epd_cold_state` 与 `epd_checkpoint_*`）

- 平台常驻底层通过 `epd_cold_state`（常驻固件私有后端，不直接导出给动态应用）维护最多 **16 个槽位**、单槽上限 **4096 字节** 的有界持久化存储，内置完整性校验与版本字段；面向动态应用的公开接口为 `epd_cold_runtime.h` 提供的 `epd_checkpoint_*`（单槽可用载荷上限 **4084 字节**，其余 12 字节为检查点头）。
- 动态应用在 GUI 线程通过 `epd_checkpoint_register()`（或带并发编辑合并语义的 `epd_checkpoint_register_edits()`）注册 `capture` / `restore` / `detach` 回调，在发布业务状态变更前调用 `epd_checkpoint_changed()` 并声明 `EPD_APP_BG_STATE` 策略；当应用实例因内存压力淘汰或模块关闭时，平台自动调用 `capture()` 将最小可恢复上下文落盘，再次拉起时经 `restore()` 从冷状态槽无损恢复进度。

## 理由

- **把“无 MMU 环境的稳定性”转化为可审计的工程契约**：虽然硬件无法在页表层强杀进程，但通过符号黑名单 + 作用域记账 + 1 MiB 准入余量，把绝大部分内存失控问题转化为可提前拒绝、可优雅降级、可精准溯源的受控事件。
- **让后台服务“敢被回收”**：有了 `epd_cold_state` / `epd_checkpoint_*`，后台服务不再需要死守数 MiB PSRAM 来维持用户体验，显著提高了 13.5 MiB HCPU PSRAM 的多任务复用率。

## 后果

### 正面影响

- 前台交互、输入法和系统弹窗始终受到 1 MiB 安全余量与压力回收保护；
- 动态应用的内存泄漏可在测试和 `epd_dev.py diag` 中按作用域精准归责；
- 后台应用在低内存卸载后仍能提供连贯的恢复体验，且 16 × 4 KiB 的硬上限保护内部 LittleFS 免遭过度擦写。

### 负面影响与应对

- **开发者需适配平台分配接口而非裸 `malloc`**：在独立 `epd-app-sdk` 模板（`managed`、`ai`）与文档中提供开箱即用的记账内存、受管操作和冷状态示例，降低迁移成本。
- **记账总量达标不等于无碎片**：文档与最佳实践明确引导大块数据使用流式分块与有界缓存。

## 替代方案

- **放开标准 `malloc` 并在崩溃后整机重启**：实现成本最低，但在多应用与重度阅读场景下极易频繁宕机且无法追责，不符合产品级稳定性目标，故未采纳。

## 相关文档

- [内存治理与存储体系](../../content/architecture/memory-storage.md)
- [应用内存与资源准入](../../content/development/application-memory.md)
- [受管异步操作与冷状态](../../content/development/managed-operations.md)
- [ADR-002：内存分区策略](002-memory-partitioning.md)
