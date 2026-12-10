#include "epd_ui_schedule.h"
#include "ui/platform/epd_power.h"
#include <rthw.h>
#include <lvgl.h>
#include "src/misc/lv_timer_private.h"

#ifdef LVGL_V9
#include "littlevgl2rtt.h"
extern void __real_littlevgl2rtt_fps_init(lv_display_t *disp);
static lv_timer_t *fps_timer;

void __wrap_littlevgl2rtt_fps_init(lv_display_t *disp)
{
    lv_timer_t *before = lv_timer_get_next(NULL);
    __real_littlevgl2rtt_fps_init(disp);
    lv_timer_t *after = lv_timer_get_next(NULL);
    if (after && after != before && after->period == 500u)
    {
        fps_timer = after;
        if (!get_display_fps_and_cpu_load())
            lv_timer_pause(fps_timer);
    }
}

static void fps_sync_timer(void)
{
    if (!fps_timer) return;
    bool enabled = get_display_fps_and_cpu_load() != 0;
    bool paused = lv_timer_get_paused(fps_timer);
    if (enabled && paused) lv_timer_resume(fps_timer);
    else if (!enabled && !paused) lv_timer_pause(fps_timer);
}
#endif

#ifdef GUI_APP_FRAMEWORK
#include "gui_app_int.h"

extern struct rt_mailbox gui_app_mbx;
extern task_t __real_port_app_sche_task_create(task_handler_t task_handler, uint32_t period, void *user_data);
extern void __real_port_app_sche_task_del(task_t task_handler);

static lv_timer_t *appfwk_timer;
static task_handler_t appfwk_real_cb;
static volatile bool appfwk_pending;

static bool appfwk_has_work_locked(void)
{
    return appfwk_pending || gui_app_mbx.entry != 0 || app_schedule_state_get() != APP_SCHE_IDLE;
}

static void appfwk_sync_timer(void)
{
    lv_timer_t *timer = appfwk_timer;
    if (!timer) return;
    rt_base_t level = rt_hw_interrupt_disable();
    bool has_msg = appfwk_pending || gui_app_mbx.entry != 0;
    bool active = has_msg || app_schedule_state_get() != APP_SCHE_IDLE;
    if (has_msg) appfwk_pending = false;
    rt_hw_interrupt_enable(level);

    if (active)
    {
        if (lv_timer_get_paused(timer)) lv_timer_resume(timer);
        if (has_msg) lv_timer_ready(timer);
    }
    else if (!lv_timer_get_paused(timer))
    {
        lv_timer_pause(timer);
    }
}

static void appfwk_wrapped_task(task_t h)
{
    if (appfwk_real_cb) appfwk_real_cb(h);
    rt_base_t level = rt_hw_interrupt_disable();
    bool active = appfwk_has_work_locked();
    rt_hw_interrupt_enable(level);
    if (!active && h == (task_t)appfwk_timer && appfwk_timer && !lv_timer_get_paused(appfwk_timer))
        lv_timer_pause(appfwk_timer);
}

task_t __wrap_port_app_sche_task_create(task_handler_t task_handler, uint32_t period, void *user_data)
{
    /* The SDK polls gui_app_mbx every 2 * PKG_LVGL_DISP_REFR_PERIOD (300 ms).
     * Pause that timer while the mailbox and scheduler are idle, and wake it
     * immediately on rt_mb_send(&gui_app_mbx, ...). */
    appfwk_real_cb = task_handler;
    task_t created = __real_port_app_sche_task_create(appfwk_wrapped_task, period, user_data);
    appfwk_timer = (lv_timer_t *)created;
    return created;
}

void __wrap_port_app_sche_task_del(task_t task_handler)
{
    if (task_handler == (task_t)appfwk_timer)
    {
        appfwk_timer = RT_NULL;
        appfwk_real_cb = RT_NULL;
    }
    __real_port_app_sche_task_del(task_handler);
}

void epd_ui_schedule_on_mb_send(struct rt_mailbox *mb)
{
    if (mb == &gui_app_mbx)
    {
        appfwk_pending = true;
        epd_power_notify();
    }
}
#endif

static void timer_resumed(void *owner)
{
    /* The GUI thread rechecks its timers before it blocks. */
    if (rt_thread_self() != (rt_thread_t)owner) epd_power_notify();
}

static rt_err_t set_priority(rt_thread_t thread, rt_uint8_t priority)
{
    if (!thread) return -RT_ERROR;
    return rt_thread_control(thread, RT_THREAD_CTRL_CHANGE_PRIORITY, &priority);
}

rt_err_t epd_ui_schedule_start(void)
{
    rt_err_t result;
    /* Bluetooth (HIGH) and continuous audio (HIGH + 1) run before drawing. */
#if LV_USE_OS && (LV_USE_DRAW_SW || LV_USE_DRAW_EPIC)
    const rt_uint8_t draw_priority = RT_THREAD_PRIORITY_HIGH + 3;
#endif
#if LV_USE_OS && LV_USE_DRAW_SW
    /* All software draw workers use the SDK's fixed thread name. */
    struct rt_object_information *info = rt_object_get_information(RT_Object_Class_Thread);
    rt_list_t *node;
    unsigned workers = 0;
    rt_enter_critical();
    rt_list_for_each(node, &info->object_list)
    {
        rt_thread_t thread = (rt_thread_t)rt_list_entry(node, struct rt_object, list);
        if (rt_strncmp(thread->name, "swdraw", RT_NAME_MAX) != 0) continue;
        ++workers;
        result = set_priority(thread, draw_priority);
        if (result != RT_EOK)
        {
            rt_exit_critical();
            return result;
        }
    }
    rt_exit_critical();
    if (workers != LV_DRAW_SW_DRAW_UNIT_CNT) return -RT_ERROR;
#endif
#if LV_USE_OS && LV_USE_DRAW_EPIC
    result = set_priority(rt_thread_find("epic_task"), draw_priority);
    if (result != RT_EOK) return result;
#endif
    /* Keep the EPD display driver thread below audio server/decoders and BT. */
    rt_thread_t lcd = rt_thread_find("lcd_task");
    if (lcd)
    {
        result = set_priority(lcd, RT_THREAD_PRIORITY_HIGH + 2);
        if (result != RT_EOK) return result;
    }
    rt_thread_t owner = rt_thread_self();
    result = set_priority(owner, RT_THREAD_PRIORITY_MIDDLE);
    if (result == RT_EOK) lv_timer_handler_set_resume_cb(timer_resumed, owner);
    return result;
}

void epd_ui_schedule_poll(void)
{
    lv_lock();
#ifdef LVGL_V9
    fps_sync_timer();
#endif
#ifdef GUI_APP_FRAMEWORK
    appfwk_sync_timer();
#endif
    lv_unlock();
}

uint32_t epd_ui_schedule_next_delay(void)
{
    /* Deferred UI work can change timer readiness after lv_timer_handler(). */
    uint32_t delay = LV_NO_TIMER_READY;
    lv_lock();
#ifdef LVGL_V9
    fps_sync_timer();
#endif
#ifdef GUI_APP_FRAMEWORK
    appfwk_sync_timer();
#endif
    const uint32_t now = lv_tick_get();
    for (lv_timer_t *timer = lv_timer_get_next(NULL); timer; timer = lv_timer_get_next(timer))
    {
        if (lv_timer_get_paused(timer)) continue;
        const uint32_t elapsed = now - timer->last_run;
        if (elapsed >= timer->period)
        {
            delay = 0;
            break;
        }
        const uint32_t remaining = timer->period - elapsed;
        if (remaining < delay) delay = remaining;
    }
    lv_unlock();
    return delay;
}
