---
title: "应用内存与资源准入"
description: "理解 HCPU SRAM/PSRAM 分区预算、记账内存分配器、后台留存策略、后台状态订阅以及重型任务的活动容量准入协议。"
---

# 应用内存与资源准入

SF32LB57 HCPU 拥有 **445.75 KiB 片内 SRAM** 与 **13.5 MiB PSRAM**。SRAM 供 RTOS 内核、中断栈与硬件受限结构使用；动态应用的业务数据、解码缓冲、网络响应与工作线程栈一律应放在 **PSRAM**。

## 一、默认内存归属与分配器

包含 `platform/epd_app.h` 后，平台自动为每个运行中的应用实例建立记账账户，页面回调、受管后台服务、LVGL 定时器/事件回调均在对应账户上下文中运行。

```c
#include <stdbool.h>
#include "platform/epd_memory.h"

static bool process_buffer(size_t capacity)
{
    unsigned char *buf = epd_app_alloc(capacity, EPD_APP_PSRAM);
    if (!buf) {
        return false;
    }
    /* 使用 buf 处理业务 */
    epd_app_free(buf);
    return true;
}
```

- `epd_app_alloc(size, EPD_APP_PSRAM)` 失败直接返回 `NULL`，**不会静默回退到稀缺 SRAM**。
- 扩容使用 `epd_app_realloc(ptr, new_size, EPD_APP_PSRAM)`，区域必须与原分配一致，先用临时变量接收返回值防丢失原指针。
- 瞬时统计查询：`epd_app_psram_available()`（可用 PSRAM）、`epd_app_psram_capacity()`（PSRAM 总容量，声明于 `platform/epd_memory.h`）、`epd_app_ui_available()`（UI 线程 LVGL 私有堆可用量，声明于 `platform/epd_app.h`）。**统计值不构成预留，也无法保证同等大小连续块必定分配成功**，每次分配均须检查 `NULL` 并有降级路径。

| 资源来源 | 正确释放方式 |
| --- | --- |
| `epd_app_alloc` / `epd_app_realloc` | `epd_app_free()`（接受 `NULL`） |
| `lv_malloc` | `lv_free()` |
| LVGL 控件 | 在 UI 线程删除（子对象随父对象级联删除） |
| `epd_app_font_create` / `epd_app_reading_font_create` | 移除所有控件与绘制引用后调用 `epd_app_font_destroy()` |
| HTTP / AI / 语音结果 | `epd_http_response_clear()` / `epd_ai_result_clear()` / `epd_speech_event_release()` |
| 跨核计算共享缓冲 | `epd_compute_buffer_alloc()` 配对 `epd_compute_buffer_free()` |

自定义工作线程请优先使用受管后台服务（`epd_app_background`）；确需独立线程时使用 `epd_thread_create_psram()` 将栈放入 PSRAM，切勿随意占用 SRAM 线程栈。

## 二、后台留存策略（`EPD_APP_BG_*`）

离开前台后，应用通过 `epd_app_background_set()` 声明留存需求：

| 策略 | 行为 |
| --- | --- |
| `EPD_APP_BG_RELEASE`（默认） | 退出前台后停止工作、排空在途任务并释放运行实例。 |
| `EPD_APP_BG_STATE` | 内存充裕时保留实例（`RETAINED`）；低内存压力回收时先落盘检查点或业务数据再安全卸载（`COLD` / `RELEASED`）。 |
| `EPD_APP_BG_TASKS` | 保护指定任务组内已接受的工作继续运行，完成后自动转为 `after_tasks`（`RELEASE` 或 `STATE`）。 |

```c
#include "services/app_background.h"

epd_app_background_policy_t policy = {
    .mode = EPD_APP_BG_STATE,
    .group = EPD_APP_TASK_GROUP_NONE,
    .after_tasks = EPD_APP_BG_RELEASE,
};
uint32_t rev = 0;
epd_memory_result_t res = epd_app_background_set(&policy, &rev);
```

- 任务组配合使用：`epd_app_task_group_create()` → `epd_app_task_begin()` → 设 `EPD_APP_BG_TASKS` → 任务结束调 `epd_app_task_end()` → `epd_app_task_group_release()`。空闲线程不得记为活跃任务；留存策略不自动持有休眠锁（电源锁见 [电源管理与休眠锁](../services/power-management.md)）。

## 三、后台状态订阅

页面需要展示实时留存/保存状态时，在 `GUI_APP_MSG_ONSTART` 调用 `epd_app_background_subscribe()`，在 `ONSTOP` 销毁控件前调用 `epd_app_background_unsubscribe()`：

```c
#include "services/app_background.h"

typedef struct {
    epd_app_background_subscription_t sub;
    epd_app_background_event_t latest;
    bool has_state;
} bg_view_t;

static void on_bg_event(const epd_app_background_event_t *event, void *ctx)
{
    bg_view_t *view = ctx;
    view->latest = *event; /* event 指针仅在本次回调内有效，按值复制 */
    view->has_state = true;
}
```

事件快照包含 `instance_generation`、`state.actual`（`EPD_APP_BG_FOREGROUND` / `EPD_APP_BG_RUNNING` / `EPD_APP_BG_RETAINED` / `EPD_APP_BG_STOPPING` / `EPD_APP_BG_COLD` / `EPD_APP_BG_RELEASED`）、`state.revision`、`state.applied_revision`、`state.dirty_revision`、`state.saved_revision`、`reason` 与 `result`。初始与变更事件可能自动合并为最新快照。

## 四、资源分级与重型操作容量准入

使用公共图片、阅读、字体或音频组件时，组件已内置资源准入。仅当应用实现**自有大型解码器或重型计算**时，才需通过 `platform/epd_activity_work.h` 申报单次工作的物理峰值（平台为 `NEARBY` / `OPTIONAL` 统一保留 **1 MiB** 准入余量，防止预取挤爆前台交互）：

| 优先级 | 适用场景 |
| --- | --- |
| `EPD_RESOURCE_INTERACTIVE` | 当前前台页面直接交互必需 |
| `EPD_RESOURCE_CONTINUOUS` | 已接受的持续后台任务 |
| `EPD_RESOURCE_NEARBY` | 服务当前交互活动的邻近预取（需关联父活动） |
| `EPD_RESOURCE_OPTIONAL` | 可随时丢弃重建的远期缓存 |

```c
/* 重型计算准入示意片段（signal_worker_event 为唤醒工作线程的回调） */
#include "platform/epd_activity_work.h"

/* 1. 在前台页面回调非阻塞入队，申报新增峰值（含分配器开销；文件读取 SRAM 可用 epd_resource_file_io_peak() 估算） */
epd_activity_work_t *work = epd_activity_work_queue(
    EPD_RESOURCE_INTERACTIVE, 0, psram_peak, sram_peak,
    signal_worker_event, NULL);

/* 2. 在工作线程轮询准入：0=等待唤醒，-1=拒绝结束，1=获准进入分配上下文 */
int ready = epd_activity_work_ready(work);
if (ready == 1) {
    epd_activity_guard_t guard;
    if (epd_activity_work_enter(work, &guard)) {
        /* 执行 epd_app_alloc 与本段重型计算 */
        epd_activity_work_leave(&guard);
    }
    epd_activity_work_close(work);
} else if (ready < 0) {
    /* 准入被拒绝或取消时仍须关闭句柄，防止泄漏 */
    epd_activity_work_close(work);
}
```

- 唤醒回调 `signal_worker_event` 运行在常驻工作线程，**不得访问 LVGL 或页面指针**，仅触发静态事件/信号量。
- **区分两类活动工作句柄**：
  - **非阻塞入队句柄（`epd_activity_work_queue()`）**：离开 `guard` 后使用 `epd_activity_work_prepare()`、`epd_activity_work_reserve()`、`epd_activity_work_trim()` 与 `epd_activity_work_settle()`（完成首屏显示后归还闲置额度，并以 `epd_activity_work_activity(work)` 作为 `NEARBY` 预取的父活动）；**不可**对其调用 `replenish` / `pause` / `resume`（会直接返回 `false`）。
  - **同步工作线程可恢复句柄（`epd_activity_work_open(psram, sram)`）**：适用于阻塞式独立解码 worker（如 `modules/music/music_flac_worker.c`），支持在离开 `guard` 后使用 `epd_activity_work_replenish()` / `replenish_to()` / `trim()` / `pause()` / `resume()`。
- 完整接线可参考 `modules/gallery/gallery_service.c`（队列式活动准入）、`modules/gallery/gallery_decode.c`（上下文内 `epd_resource_context_reserve()`）与 [docs/examples/managed_app](../../examples/managed_app/README.md)。

## 相关文档

- [受管异步操作与冷状态](managed-operations.md)
- [内存治理与存储体系](../architecture/memory-storage.md)
- [ADR-009：记账内存治理与冷状态检查点](../architecture/decisions/009-memory-accounting-and-cold-state.md)
