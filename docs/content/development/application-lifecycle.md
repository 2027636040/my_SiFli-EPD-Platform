---
title: "应用生命周期与后台服务"
description: "掌握动态应用前台页面回调（ONSTART/ONRESUME/ONPAUSE/ONSTOP）、多页面导航、受管后台线程、UI 分步服务、停止协议与留存策略。"
---

# 应用生命周期与后台服务

SiFli-EPD-Platform 将动态应用的运行实体划分为**前台页面**与**受管后台服务**两部分，两者共享同一个动态模块（`<id>.so`）的引用计数。只要页面尚未退出、后台线程尚未返回或仍有在途受管回调，平台就不会执行 `dlclose()` 卸载模块代码。

::: tip 线程铁律
- **所有 LVGL 对象创建、修改、销毁、字体查询与 `epd_get_str()` 只能在 UI 线程调用。**
- **所有阻塞性网络请求、长耗时解析、文件重型 I/O 必须在受管后台工作线程执行**，通过加锁快照 + `epd_service_ui_request()` 驱动 UI 线程更新。
:::

## 一、前台页面生命周期

应用由 `app_main(intent_t intent)` 启动，注册首个页面的消息回调并声明页面私有状态大小（由 `app_fwk` 管理分配）：

```text
app_main(intent)
   └─▶ GUI_APP_MSG_ONSTART   创建控件、分配页面业务缓冲、监听缩放/语言与按键
         └─▶ GUI_APP_MSG_ONRESUME  页面可见：加载图片资源、按需重排与刷新显示
               │   ▲
               ▼   │  （切至子页 / 锁屏 / 切出前台 ↔ 返回本页）
         GUI_APP_MSG_ONPAUSE       页面不可见：释放页面图片引用、暂停临时轮询
               │
               ▼  （用户返回退出 / 框架关闭页面）
         GUI_APP_MSG_ONSTOP        停止定时器、释放页面业务内存、解除后台订阅
```

### 页面回调规范与常见陷阱

| 回调 | 推荐职责 | 注意事项 |
| --- | --- | --- |
| `GUI_APP_MSG_ONSTART` | 初始化页面状态结构体（`gui_app_this_page_memory()`）、`epd_app_header()`/`epd_app_set_immersive()`、创建控件与 `epd_app_ui_listen()`。 | 若关键初始化失败，在返回前调用 `epd_app_page_start_failed(err)` 通知导航层安全回收，不拖累常驻后台服务。 |
| `GUI_APP_MSG_ONRESUME` | 调用 `epd_app_image_set()` 绑定图片；比对 `page->scale_rev` 与 `epd_ui_scale_revision()` 及 `epd_locale_revision()` 决定是否重排和重译。 | **不要**用函数内 `static` 局部变量记录 `scale_rev`，必须保存在页面实例结构体中，否则重新打开页面会漏掉重排。 |
| `GUI_APP_MSG_ONPAUSE` | 调用 `epd_app_image_release()` 释放图片缓存引用，暂停非必要的界面定时器。 | 页面对象本身仍存活，不要在此销毁控件。 |
| `GUI_APP_MSG_ONSTOP` | 删除本页创建的 `lv_timer_t`、释放 `epd_app_alloc()` 申请的业务缓冲、解除 `epd_app_background_unsubscribe()`，将指向本页的全局指针置空。 | 页面关闭后平台禁止普通 LVGL 回调再执行；LVGL 控件随屏幕自动销毁，无需在 `ONSTOP` 后再访问控件指针。 |

### LVGL v9 定时器规范

平台使用 **LVGL v9**，`lv_timer_t` 是不透明结构体，获取上下文必须使用 `lv_timer_get_user_data(timer)`（不可访问 LVGL v8 的 `timer->user_data`）：

```c
#include <stdbool.h>
#include "platform/epd_app.h"

typedef struct {
    bool active;
    lv_obj_t *status_label;
} my_page_t;

static void on_poll_timer(lv_timer_t *timer)
{
    my_page_t *page = lv_timer_get_user_data(timer);
    if (!page || !page->active) {
        return;
    }
    epd_app_text(page->status_label, "已更新");
}
```

### 多页面导航

- 打开子页面：`gui_app_create_page_for_app_ext("myapp", "detail", detail_msg_handler, NULL, sizeof(detail_page_t));`（参数结构体须提前完整声明，再取 `sizeof(...)`）。
- 返回上一级：`gui_app_goback();`，并通过 `epd_app_input_back(screen, back_btn)` 将系统返回手势/按键绑定到标准返回按钮。

---

## 二、受管后台服务（`epd_app_background`）

需要在页面关闭后继续执行下载、定时刷新、AI 流式调用、媒体播放或向内容看板发布摘要的应用，应接入平台受管服务管理器，**禁止自行裸建不受管的 `rt_thread_create()` 线程**。

### 1. 清单与符号导出

1. 在 `app.json` 声明 `"background": true`；
2. 在 `exports.map` 的 `global:` 段导出 `epd_app_background`；
3. 在 C 源码文件作用域直接定义 `const epd_background_t epd_app_background = { ... };`。

::: warning 强制参数范围（越界会被直接拒绝启动）
当设置 `.run` 工作线程时，服务管理器（[app_service.c](../../../src/services/app_service.c#L1077-L1078)）严格校验：
- `.stack_size`：必须在 **`2048`～`32768`** 字节之间（栈自动分配自 PSRAM）；
- `.priority`：必须在 **`20`～`RT_THREAD_PRIORITY_MAX - 1`** 之间（推荐 `24`；填 `10` 会导致 `app_service_start()` 拒绝启动、记录 `stage=worker_config rc=-10` 即 `-RT_EINVAL` 并返回 `NULL`）。
:::

### 2. 完整工作线程 + UI 步进 + 停止回调模式

```c
#define LOG_TAG "bgdemo"
#include <rtdbg.h>
#include "services/app_service.h"
#include "services/net/network.h"

static void on_stop_signal(void *ctx)
{
    /* 收到停止请求时立即通知正在阻塞的 AI / HTTP / 计算任务取消 */
    (void)ctx;
}

static void my_service_run(epd_service_t *service)
{
    epd_service_on_stop(service, on_stop_signal, NULL);
    LOG_I("background worker started");

    while (!epd_service_cancelled(service)) {
        /* 超时单位为 RT-Thread ticks，使用 RT_TICK_PER_SECOND 或 rt_tick_from_millisecond() */
        uint32_t events = epd_service_wait(service, RT_TICK_PER_SECOND * 5);

        if (events & EPD_SERVICE_STOP) {
            break;
        }
        if (events & (EPD_SERVICE_WAKE | EPD_SERVICE_NETWORK)) {
            if (!network_ready()) {
                continue;
            }
            /* epd_service_sleep_acquire 返回 bool（true 表示加锁成功） */
            if (!epd_service_sleep_acquire(service)) {
                continue;
            }
            /* 执行受保护的后台任务 */
            epd_service_sleep_release(service);

            /* 请求 UI 线程在 100 ms 内执行一次 ui_process 合并刷新 */
            epd_service_ui_request(service, 100u);
        }
    }

    epd_service_on_stop(service, NULL, NULL);
    LOG_I("background worker exited");
}

static bool my_ui_process(epd_service_t *service, bool stopping)
{
    (void)service;
    if (stopping) {
        /* 此时 worker 与命令入口均已返回，释放仍由 UI 持有的服务资源 */
        return true;
    }
    /* 有界 UI 更新（切勿阻塞等待网络或信号量） */
    return false;
}

const epd_background_t epd_app_background = {
    .run = my_service_run,
    .stack_size = 8192u,
    .priority = 24u,
    .network = true,
    .ui_process = my_ui_process,
};
```

### 3. 纯 UI 分步服务（无独立工作线程）

若任务只需要在 UI 线程分步执行（例如安全更新摘要文字或读取多语言表），可仅设置 `.ui_process`（不设 `.run`、`.network`、`.stack_size`、`.priority`）：

```c
const epd_background_t epd_app_background = {
    .ui_process = my_ui_process,
};
```

`run` 与 `ui_process` 至少设置一个，也可同时设置（共享服务槽位与模块引用）。完整 AI + TTS + 看板摘要的实战范例见 [docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c)。

### 4. 按需启动与常驻启动

- `"background": true` 且安装在内部 Flash 的应用会在开机目录扫描或安装完成后自动启动后台服务；安装在 TF 卡的应用会在当前插卡会话经用户确认加载后启动。
- `"background": false` 的应用（如 `books`）不会开机常驻，可在页面打开时通过 `app_service_start("<id>", &epd_app_background, dlmodule_find("<id>"))`（调用 `dlmodule_find()` 须显式 `#include <dlmodule.h>`）按需启动，并在页面退出后调用 `app_service_stop("<id>")` 停止。

---

## 三、停止协议与后台留存策略

### 平台优雅停止顺序

无论是用户卸载、原地升级（在 Stage B 符号预检通过之后）、关机还是 TF 卡读卡器交接，平台都按以下顺序停止应用，**绝不使用 `rt_thread_delete()` 粗暴强杀线程**：

1. 阻止新的页面打开或服务启动请求；
2. 通知 UI 线程依次退出该应用全部活动页面（触发 `ONPAUSE` → `ONSTOP`）；
3. 触发 `epd_service_on_stop()` 回调，置停止标志并向工作线程投递 `EPD_SERVICE_STOP`；
4. 等待 `run()` 线程取消在途请求、释放休眠锁/文件句柄、注销网络订阅（`network_unsubscribe()`）并自然返回，同时等待在途 `command` 调用与 `reclaim_holds` / `cleanup_holds` 归零；
5. 若服务标脏则先触发 `flush()`，再以 `stopping = true` 调用 `ui_process()`；待返回 `true` 后释放模块引用，由 `app_modules_process()` 依次完成 `app_background_prepare_close()`（`EPD_APP_BG_STATE` 模式下捕获 `epd_checkpoint`）、排空冷状态/`epd_operation`/`epd_resource` 所有者、执行 `cleanup_func` 并最终调用 `dlclose()`。

### 后台留存策略（`epd_app_background_set`）

前台页面退出后，默认采用 `EPD_APP_BG_RELEASE`（停止并释放实例）。应用可通过 `services/app_background.h` 向平台声明更明确的留存意图：

```c
#include "services/app_background.h"

epd_app_background_policy_t policy = {
    .mode = EPD_APP_BG_STATE,          /* EPD_APP_BG_RELEASE / STATE / TASKS */
    .group = EPD_APP_TASK_GROUP_NONE,  /* 仅 EPD_APP_BG_TASKS 时传入任务组 */
    .after_tasks = EPD_APP_BG_RELEASE, /* 任务完成后切回的策略 */
};
uint32_t revision = 0;
epd_memory_result_t res = epd_app_background_set(&policy, &revision);
```

- `EPD_APP_BG_STATE`：内存充裕时保留实例，内存紧张回收前经检查点或业务持久化后安全卸载。
- `EPD_APP_BG_TASKS`：保护指定任务组（`epd_app_task_group_create()` + `epd_app_task_begin()`）内已受理的异步工作完成，再自动转入 `after_tasks`。
- 需要让页面实时展示后台留存与持久化状态时，使用 `epd_app_background_subscribe()`，详见 [应用内存与资源准入](application-memory.md#三后台状态订阅)。

### 安装事务与 TF 卡释放说明

动态应用的 Stage B 预检、原子目录切换（`.app-install` / `.app-old` / `app-transaction.bin`）与 TF 卡 35 秒卸载保护协议详见 [应用运行时与安装事务](../architecture/application-runtime.md) 及 [SAP 安装包格式与预检](../reference/sap-format.md)。网络事件细节详见 [网络服务与状态订阅](../services/wifi.md)。

## 相关文档

- [应用内存与资源准入](application-memory.md)
- [受管异步操作与冷状态](managed-operations.md)
- [电源管理与休眠锁](../services/power-management.md)
- [应用运行时与安装事务](../architecture/application-runtime.md)
