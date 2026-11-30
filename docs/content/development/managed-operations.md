---
title: "受管异步操作与冷状态"
description: "在动态应用中使用 epd_operation 受管任务、容量动态扩容、冷状态持久化与 checkpoint 检查点，实现可安全取消与跨卸载恢复的异步工作。"
---

# 受管异步操作与冷状态

当应用需要执行**可取消、可分步让出、可动态扩容内存额度**的异步任务，或需要在实例低内存回收/卸载后恢复轻量业务状态时，应接入 `epd_operation.h`、`epd_cold_state.h`、`epd_cold_budget.h` 与 `epd_cold_runtime.h`（均已由 `platform/epd_app.h` 自动包含）。

::: tip 选型速判
- **只需保存普通配置文件**：用 [应用存储与持久化](application-storage.md) 中的 `storage_record_save()` / `storage_file_replace()` 即可。
- **只需在退出/内存回收后恢复少量关键状态（≤ 4084 字节，如计数、光标、阅读锚点）**：使用本页的 **`epd_checkpoint_*`**。
- **需编写带容量准入、动态扩容和严格取消结算的重型异步任务**：组合使用 **`epd_operation_*` + `epd_resource_*` + `epd_app_task_*`**，直接参考完整可运行模板 [docs/examples/managed_app](../../examples/managed_app/README.md)。
:::

## 一、动态应用可调用的公开接口

以下公开接口均已通过 `RTM_EXPORT` 向动态模块导出（注意：`epd_cold_state_*` 在 `epd_cold_state.h` 中受 `#if !defined(BUILD_DLMODULE) && !defined(RTT_IN_MODULE)` 保护，与 `*_init` / `*_pump` / `*_dispatch` / `epd_cold_runtime_*` 一样仅限平台常驻固件内部调用，**不向动态模块导出**；动态应用持久化冷状态一律使用 `epd_checkpoint_*`）：

| 接口族 | 职责 |
| --- | --- |
| `epd_operation_scope_open/get/close/release` | 打开、查询、关闭（拒绝新提交）并释放操作作用域。 |
| `epd_operation_runtime_executors` | 获取平台共享 worker、GUI 接收线程与 worker 清理线程标识。 |
| `epd_operation_submit/cancel/yield/complete` | 提交异步操作、请求取消、分步让出执行权与宣告执行完成。 |
| `epd_operation_get/retry_delivery/release` | 查询操作状态、在接收方空出缓冲后重试投递、释放观察句柄。 |
| `epd_operation_owner_drained` | 只读检查指定 owner 及其后代操作是否已全部收尾。 |
| `epd_cold_budget_begin/temporary/finish/snapshot` | 查询并协调冷状态持久化的临时预算配额。 |
| `epd_checkpoint_register/register_edits/changed/get/restore/retry/unregister` | 面向动态应用模型的高层检查点协议：捕获、异步恢复、合并并发编辑与显式重试（底层由平台常驻 `epd_cold_state` 承载）。 |
| `epd_app_background_subscribe/unsubscribe` | 在页面或受管 worker 中订阅后台留存与持久化快照。 |

## 二、受管异步操作基本模式

`epd_operation_*` 极简状态机参考见 [operation_example.c](../../examples/managed_operation/operation_example.c) 第 10～82 行（注：该文件第 91～108 行演示的是固件常驻侧 `epd_cold_state_*`，动态 `.sap` 模块不可直接编译链接）；面向动态应用的完整动态扩容、检查点与取消结算模板请使用 `python tools/epd_dev.py init memdemo --template managed --dir <app-dir>`（源码见 [docs/examples/managed_app](../../examples/managed_app/README.md) 与 `modules/hello/hello_state.c`）。

```c
/* 将字段保存在覆盖整个任务寿命的应用状态对象中 */
epd_app_task_group_t group;
epd_memory_owner_t task;
operation_example_t *job = &app->job;

if (epd_app_task_group_create(&group) != EPD_MEMORY_OK) {
    return false;
}
if (epd_app_task_begin(group, &task) != EPD_MEMORY_OK) {
    epd_app_task_group_release(group);
    return false;
}
if (!operation_example_start(job, task, instance_gen, input, input_size, timeout_ticks)) {
    epd_app_task_end(task);
    epd_app_task_group_release(group);
    return false;
}
```

### 所有权与取消收尾黄金法则

1. **取消不等于释放**：调用 `epd_operation_cancel()` 只是设置取消意图，**绝不能立即释放输入缓冲、工作区或模块对象**；必须等待执行者在所有访问结束后调用 `epd_operation_complete()` 且清理完成，再释放缓冲、关闭活动、调用 `epd_app_task_end(task)` 与 `epd_app_task_group_release(group)`。
2. **接收与重试**：`receive()` 返回 `true` 才移交结果所有权；返回 `false` 时结果暂留在固定槽位，待接收方有空位后调用 `epd_operation_retry_delivery()`。
3. **独立清理作用域**：清理作用域必须与业务操作作用域分离，切勿在清理回调中重新申请业务大缓冲。
4. **扩容不破坏旧数据**：需要扩大工作缓冲时（如 `managed_app` 从 1 KiB 扩至 4 KiB），先通过 `epd_resource_context_update()` 申请新旧共存峰值，等 `ADMITTED` 修订号匹配后再分配新缓冲、拷贝并释放旧缓冲。

## 三、高层冷状态检查点（`epd_checkpoint_*`）

跨实例卸载恢复小型业务模型（有效业务负载上限 **4,084 字节**）时，使用 `epd_checkpoint_register()` 注册 `capture`（UI 线程序列化）、`restore`（验证并恢复）与 `detach`（安全解绑释放模型引用）三个回调（完整生产用法见 `modules/hello/hello_state.c`）：

```c
epd_checkpoint_spec_t spec = {
    .key = "position",
    .format_version = 1u,
    .source_version = doc_version,
    .maximum_bytes = 8u,
    .optional = false,
    .user = model,
    .capture = capture_position,
    .restore = restore_position,
    .detach = detach_model,
};
if (!epd_checkpoint_register(&spec, &model->checkpoint)) {
    return false;
}
epd_app_background_policy_t policy = {
    .mode = EPD_APP_BG_STATE,
    .group = EPD_APP_TASK_GROUP_NONE,
    .after_tasks = EPD_APP_BG_RELEASE,
};
if (epd_app_background_set(&policy, NULL) != EPD_MEMORY_OK) {
    epd_checkpoint_unregister(model->checkpoint);
    return false;
}
/* 每次修改模型前先标记脏修订，避免迟到恢复覆盖最新编辑 */
if (epd_checkpoint_changed(model->checkpoint)) {
    model->position = new_position;
}
```

- **模型生命周期**：`model` 须具有应用级寿命（不能挂在页面 `ONSTOP` 就销毁的页面结构体上），保持有效直至 GUI 线程的 `detach` 回调返回。
- **数据安全**：`optional = false` 的必需状态保存失败时会保留字节与实例，直到通过 `epd_checkpoint_retry()` 保存成功才允许卸载；`optional = true` 允许在存储满/I/O 失败时按 `RELEASED` 放弃保存并在状态快照中报告错误。
- **不替代业务数据库**：完整笔记、词库、音乐队列等大容量业务数据仍应保存在应用自己的业务存储格式中，并在 `RELEASE` 退出清理阶段通过 `epd_service_cleanup_hold()` / `epd_service_cleanup_release()` 与 `epd_service_owner_acquire(service, true)` 完成最终落盘（平台失败重试间隔限制在 500 ms～5 s，封装辅助见 `modules/common/app_work.h`、`modules/common/app_cleanup.h` 及 `src/services/app_service.h`）。

## 四、平台槽位容量上限

| 机制 | 平台固定上限 |
| --- | --- |
| `epd_operation` | 32 个操作槽位、64 个作用域槽位 |
| `epd_cold_state` | 8 个作业槽位、单条最多 4,096 字节、最多 16 个持久化槽位文件 |
| `epd_checkpoint` | 16 个 provider 槽位、单条有效业务数据最多 4,084 字节 |

平台运行单一共享 operation worker；槽位满时拒绝新提交，但已接受任务的取消与结算始终保留原有槽位不受阻断。

## 相关文档

- [标准受管应用示例（`memdemo`）](../../examples/managed_app/README.md)
- [应用内存与资源准入](application-memory.md)
- [应用生命周期与后台服务](application-lifecycle.md)
- [ADR-009：记账内存治理与冷状态检查点](../architecture/decisions/009-memory-accounting-and-cold-state.md)
