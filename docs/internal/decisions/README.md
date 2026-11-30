---
title: "架构决策记录索引"
---

# 架构决策记录索引

本目录以架构决策记录（Architecture Decision Record，ADR）的形式沉淀 SiFli EPD Platform 的关键架构选择、权衡过程与演进历史。子系统架构文档说明“当前系统如何运作”，而 ADR 回答“为什么这样设计，以及随性能与生态演进做了哪些修订”。

## ADR 总览

| 编号 | 标题 | 状态 | 修订与关联 |
| --- | --- | --- | --- |
| [ADR-001](001-dual-core-architecture.md) | 双核架构与任务分工 | 已采纳（部分修订） | 阅读合成执行核由 [ADR-006](006-hcpu-render-and-epd-fastpath.md) 修订 |
| [ADR-002](002-memory-partitioning.md) | 内存分区策略 | 已采纳（部分修订） | 记账治理与冷状态由 [ADR-009](009-memory-accounting-and-cold-state.md) 补充 |
| [ADR-003](003-technology-stack.md) | 技术栈选型 | 已采纳 | 随 SDK 2.5.x 与 LVGL 9 持续维护 |
| [ADR-004](004-dynamic-application-model.md) | 动态应用模型 | 已采纳（部分修订） | 独立 SDK、运行库导出与 Stage B 预检由 [ADR-007](007-portable-sdk-and-stage-b-preflight.md) 演进 |
| [ADR-005](005-platform-comparison.md) | 平台定位与差异化 | 已采纳 | 明确与通用移动系统及嵌入式框架的边界 |
| [ADR-006](006-hcpu-render-and-epd-fastpath.md) | HCPU 本地光栅化与刷新快路径 | 已采纳 | 修订 ADR-001 / ADR-002 中的页面合成核归属 |
| [ADR-007](007-portable-sdk-and-stage-b-preflight.md) | 便携式 App SDK 与 Stage B 预检 | 已采纳 | 扩展 ADR-004，建立外部开发者独立工作流与安装事务安全网 |
| [ADR-008](008-firmware-build-profiles.md) | 固件构建变体与裁剪策略 | 已采纳 | 规范 `release` / `release-console` / `debug` / `release-slim` 四变体 |
| [ADR-009](009-memory-accounting-and-cold-state.md) | 记账内存治理与冷状态检查点 | 已采纳 | 扩展 ADR-002，防止应用堆失控并支持低内存无缝恢复 |

## 状态约定

- **提议中**：正在评审的技术方案
- **已采纳**：当前生产代码库正在执行的架构决策
- **已采纳（部分修订）**：核心原则依然成立，其中部分实现边界已由后续 ADR 演进
- **已取代 / 已废弃**：不再使用的历史方案

## 按主题快速导览

- **多核协作与翻页延迟优化**：[ADR-001](001-dual-core-architecture.md) → [ADR-006](006-hcpu-render-and-epd-fastpath.md)
- **内存边界、记账与低内存稳定性**：[ADR-002](002-memory-partitioning.md) → [ADR-009](009-memory-accounting-and-cold-state.md)
- **动态应用机制与独立 SDK 生态**：[ADR-004](004-dynamic-application-model.md) → [ADR-007](007-portable-sdk-and-stage-b-preflight.md)
- **技术底座、定位与发布裁剪**：[ADR-003](003-technology-stack.md)、[ADR-005](005-platform-comparison.md)、[ADR-008](008-firmware-build-profiles.md)

## 相关文档

- [系统架构总览](../../content/architecture/architecture.md)
- [阅读引擎与异构计算](../../content/architecture/reading-architecture.md)
- [应用运行时与安装事务](../../content/architecture/application-runtime.md)
- [内存治理与存储体系](../../content/architecture/memory-storage.md)
