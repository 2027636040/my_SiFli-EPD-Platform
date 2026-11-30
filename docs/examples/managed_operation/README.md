# 受管操作与常驻冷状态参考实现

本目录包含两段底层参考代码，由主机回归套件 `tests/unified_operation/run.py` 直接编译验证：

1. **`operation_example_start` / `operation_example_cancel` / `operation_example_finish`**：展示基于 `platform/epd_operation.h` 与 `platform/epd_operation_runtime.h` 的任务作用域绑定、分步让出（`epd_operation_yield`）、取消与完成释放流程（该部分 API 已通过 `RTM_EXPORT` 向动态应用导出）。
2. **`operation_example_save_position` / `operation_example_restore_position`**：演示**固件常驻存储服务侧**的 `epd_cold_state_put` / `epd_cold_state_get` / `epd_cold_state_copy` 调用方式。

> **注意（动态 `.sap` 应用边界）**
> `epd_cold_state_*` 在 `src/platform/epd_cold_state.h` 中受 `#if !defined(BUILD_DLMODULE) && !defined(RTT_IN_MODULE)` 保护，仅限平台常驻固件内部调用，**不会**向动态模块导出。
> 动态 `.sap` 应用若需持久化冷状态检查点，请使用 `platform/epd_cold_runtime.h` 的 `epd_checkpoint_*` 与 `platform/epd_cold_budget.h` 的 `epd_cold_budget_*`，完整可运行模板见 `docs/examples/managed_app/`（`epd_dev.py init <id> --template managed --dir <dir>`）。
