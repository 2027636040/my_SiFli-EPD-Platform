---
title: "内存治理与存储体系"
---

# 内存治理与存储体系

在 445.75 KiB HCPU SRAM、13.5 MiB HCPU PSRAM 与 4.375 MiB 内部 LittleFS 的硬件边界内，同时支撑墨水屏 UI、多动态应用、大书阅读缓存和网络/音频任务，要求平台对每一份内存与每一块存储介质都实施显式的所有权与生命周期治理。

## 内存拓扑与隔离原则

设备主控侧的 RAM/PSRAM 分区由 `project/sf32lb57-epd-gyd7n6_hcpu/ptab.json` 静态锁定：

| 内存区域 | 地址范围与容量 | 分配归属 | 核心约束 |
| --- | --- | --- | --- |
| **HCPU SRAM**（`HCPU_RAM_DATA`） | `0x20000000`，445.75 KiB（`0x6F700`） | RT-Thread 内核、线程栈、互斥锁、DMA 敏感结构 | 稀缺资源；禁止存放大文本、图片、缓存或网络响应 |
| **ACPU SRAM**（`ACPU_RAM_DATA`） | `0x2006F700`，64 KiB（`0x10000`） | ACPU 内核与计算调度高频状态 | 仅 ACPU 使用 |
| **HCPU PSRAM**（`PSRAM_DATA`） | `0x60000000`，13.5 MiB（`0xD80000`） | LVGL 对象池、动态应用模块代码/数据、阅读缓存、跨核共享缓冲、网络/音频缓冲 | 动态应用大块数据首选；分配失败**绝不回退到 SRAM** |
| **ACPU PSRAM**（`ACPU_PSRAM`） | `0x60D80000`，2.5 MiB（`0x280000`） | ACPU 计算组件私有工作区（文档 ≤ 1 MiB、字体 ≤ 704 KiB） | 与 HCPU 物理隔离，由各计算组件硬配额管控 |

::: warning 单向分配纪律
`epd_app_alloc(..., EPD_APP_PSRAM)` 在 PSRAM 不足时直接返回 `NULL`，绝不悄悄降级到 SRAM。若把几百 KiB 的业务缓冲回退到 445.75 KiB 的 HCPU SRAM，将直接导致内核线程、中断栈或蓝牙/Wi-Fi 控制块分配失败而整机宕机。
:::

## 记账式内存治理（`epd_memory_manager`）

平台通过 `RT_USING_MEMHEAP_OWNER` 钩子将 `rt_malloc` / `lv_malloc` 与 `epd_app_alloc()` 统一纳入归属记账，同时**不导出未记账的标准 libc `malloc`/`free`**，并在构建期与 Stage B 预检中严格拦截 32 个平台内部记账结算与受信任上下文原语（`PRIVATE_MEMORY_IMPORTS`，如 `epd_memory_credit_*`、`epd_memory_*_trusted`、`rt_memheap_owner_transfer*`）。动态应用的大块业务缓冲应通过 `epd_app_alloc(..., EPD_APP_PSRAM)` 分配，由统一记账层（`src/platform/epd_memory.h`、`epd_memory_manager`）跟踪归属与峰值：

### 内存作用域（Scope）

| 作用域 | 典型归属对象 | 释放与审计特性 |
| --- | --- | --- |
| `APP` | 动态应用级常驻配置与状态 | 随模块卸载全部审计归零 |
| `PAGE` | 单页面内业务模型与临时视图缓冲 | 页面 `ONSTOP` 时应完整回收 |
| `TASK` | 后台工作线程与异步操作缓冲 | 随受管操作完成或取消释放 |
| `SERVICE` | 常驻后台服务（如音乐、日历提醒、书架缓存） | 支持压力协调器触发 `flush()` 后有序回收 |
| `CLEANUP` | 延迟清理队列中待远端确认的共享缓冲 | 待 `CLOSE` 成功后立即释放 |
| `SHARED` | 跨核计算共享缓冲（32 字节对齐） | 归属 HCPU，远端仅在活跃会话内借用 |
| `CREDIT` | 显式申请的活动内存额度（`epd_memory_credit_t` / `epd_resource_credit_t`） | 用于重型操作前预先向资源治理层声明峰值需求 |

### 资源准入与压力回收

1. **分级准入与 1 MiB 安全余量**：`epd_resource` 按操作优先级评估剩余空间。在 `src/platform/epd_memory_sdk.c` 中，对 `NEARBY` 与 `OPTIONAL` 等非关键预取任务强制保留 **1 MiB 平台安全余量**，防止后台预取耗尽前台交互或弹窗所需内存。
2. **三级确定性压力回收与按代状态追踪**：当高优先级请求或前台应用面临内存紧张时，压力协调器（`src/platform/app_memory_pressure.c`）暂停新的后台自动加载，并按固定三层顺序回收（整轮回收超时上限 `APP_MEMORY_PRESSURE_TIMEOUT_MS = 5000 ms`）：
   - 第一层：通过 `epd_resource_reclaim()` 回收已注册的可重建资源缓存；
   - 第二层：通过 `app_modules_reclaim()` 淘汰空闲的 `EPD_APP_BG_STATE` 留存应用实例（卸载前自动捕获其检查点）；
   - 第三层：按策略挑选声明 `reclaimable` 且无活跃 `callers`、`reclaim_holds`、`cleanup_holds` 或未完成后台任务的目录后台服务（前台应用及正在播放的音乐等受保护服务不会被强杀），先调用 `flush()` 保存状态，再停止服务并卸载模块。
   - **按代历史表与唤醒**：协调器维护 8 槽有界历史表（`PRESSURE_HISTORY_COUNT = 8`）并导出 `app_memory_pressure_query_generation(generation, &out)`，使并发分配失败的调用方可精准查询所属代数结果而不受新一轮回收或超额拒绝覆盖；每轮回收结束时自动通知 `EPD_SERVICE_UI_FONT` 唤醒因内存挂起的字体请求。
3. **碎片边界意识**：分配失败后平台会在 `epd_memory_sdk.c` 中扫描完整空闲链表核验连续块碎片（与压力准入保持一致）；即便累计释放总量达标，大块连续分配仍可能受堆碎片影响，大尺寸操作应优先采用分块流式处理并在任务前通过受管资源接口申请活动额度。

## 冷状态检查点（`epd_cold_state` 与 `epd_checkpoint_*`）

为了支持应用在内存紧张时安心释放常驻内存、并在用户再次返回时迅速恢复上下文，平台分层提供常驻持久化存储后端与动态应用检查点协议：

- **常驻存储后端（`epd_cold_state`，仅固件内部可用）**：分配 **16 个固定槽位**，单槽上限 **4,096 字节**，带校验头与版本标记，防止无节制写爆内部 Flash。`epd_cold_state_*` 不向动态 `.sap` 模块导出。
- **动态应用协议（`epd_checkpoint_*`，`epd_cold_runtime.h`）**：动态应用注册 `capture` / `restore` / `detach` 回调（有效载荷上限 **4,084 字节**，`4096 - 12` 字节头），修改业务状态前调用 `epd_checkpoint_changed()` 并声明 `EPD_APP_BG_STATE`；当实例被淘汰或模块关闭时，由平台在 GUI 线程经 `app_background_prepare_close()` 自动调用 `capture()` 落盘，下次拉起时再经 `restore()` 无缝续接。

详见[受管异步操作与冷状态](../development/managed-operations.md)与 [ADR-009](decisions/009-memory-accounting-and-cold-state.md)。

## 双存储卷体系与介质隔离

平台提供两个独立的文件系统卷，由 `src/services/storage.c` 与 `storage_file.c` 统一抽象和仲裁：

| 存储卷 | 挂载路径 | 文件系统与容量 | 定位与典型内容 |
| --- | --- | --- | --- |
| **内部存储** | `/flash` | LittleFS，4.375 MiB | 掉电可靠、常驻在线；存放系统设置、核心预装应用、日历/账号等小体积高可靠数据 |
| **外部 TF 卡** | `/sdcard` | FAT32，支持大容量扩展 | 可热插拔与 USB 导出；存放电子书、音乐、图片、笔记附件、外置字体及大容量动态应用 |

### 原子写入、版本签名与会话保护

- **安全提交**：关键配置与索引文件不得直接覆写原文件，应通过 `storage_file` 的临时文件写入 + 原子提交语义落盘，避免意外断电造成半截 JSON 或损坏索引。
- **短锁原则**：后台大文件读写应按块（例如 4 KiB）分段持有存储锁，严禁在纯内存计算或网络等待期间持有存储锁，否则会阻塞前台界面或拔卡响应。
- **内容签名与卡会话分工**：`storage_file_signature()`（32 位 FNV-1a 哈希）与 `storage_path_revision()` 用于检测文件内容变更与缓存失效（弥补 LittleFS 无 `mtime`）；而防止 TF 卡拔出/换卡或切换 USB 读卡器后写入错位介质由 `storage_card_session()`、`storage_session_valid()` 及 `storage_file_replace_session()` / `storage_file_import_session()` 保障。

### 选择性 TF 卡释放与 USB 读卡器模式

开启 USB 读卡器模式后，主机独占访问 TF 卡扇区。平台对动态应用默认执行**全量停服卸载**，仅通过显式 opt-in 的**选择性 TF 释放协议（`bool epd_app_release_tf(epd_service_t *service, uint32_t release_id)`）**保留满足全部条件的 Flash 应用：

1. 默认情况下，**所有动态应用（无论装在 `/sdcard` 还是 `/flash`）**都会先退出页面、停止后台服务并卸载模块，确保彻底释放 TF 卡文件句柄；
2. 仅当动态应用同时满足（a）安装在内部 Flash（`STORAGE_FLASH`）、（b）仅有单个活跃根服务且无辅助服务、（c）导出 `bool epd_app_release_tf(epd_service_t *service, uint32_t release_id)` 并在关闭所有 TF 句柄后针对 `release_id` 返回 `true` 时（例如正在播放内部 Flash 音频的音乐服务），该应用可与常驻固件核心服务一起**保持不被中断**；
3. 主机安全弹出磁盘并关闭 USB 读卡器后，系统自动重新挂载 `/sdcard` 并递增卡会话代数，应用即可恢复访问。

## 相关文档

- [应用内存与资源准入](../development/application-memory.md)
- [应用存储与持久化](../development/application-storage.md)
- [存储与文件 API](../reference/api-storage.md)
- [ADR-002：内存分区策略](decisions/002-memory-partitioning.md)
- [ADR-009：记账内存治理与冷状态检查点](decisions/009-memory-accounting-and-cold-state.md)
