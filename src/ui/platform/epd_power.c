#include "app_service_internal.h"
#include "storage_internal.h"
#include "platform/epd_lock_internal.h"
#include "ui_settings_internal.h"
#include "epd_power.h"
#include "epd_power_policy.h"
#include "epd_input.h"
#include "epd_lock.h"
#include "epd_refresh.h"
#include "ui_shell.h"
#include "ui_settings.h"
#include "ui_font.h"
#include "ui_internal.h"
#include "apps/reading_fonts.h"
#include "boards/board_pm.h"
#include "boards/board_service.h"
#include "app_service.h"
#include "sleep_guard.h"
#include "epd_compute.h"
#include "frontlight.h"
#include "reading_font.h"
#include "wallpaper.h"
#include "storage.h"
#include "platform/app_module.h"
#include "system_reset_guard.h"
#include "portal/portal.h"
#include "net/network_time.h"
#include "net/bt_pan.h"
#include "net/bt_hid_internal.h"
#include "boards/battery/battery.h"
#ifdef RT_USING_PM
#include "bf0_pm.h"
#if defined(SF32LB57X) && defined(SOC_BF0_HCPU) && defined(BSP_USING_NOR_FLASH2)
#include "drv_flash.h"
#endif
#endif
#ifdef AUDIO_USING_MANAGER
#include "platform/epd_pcm_output.h"
#else
static inline bool epd_audio_is_active(void) { return false; }
#endif
#if defined(RT_USING_WIFI) && defined(RT_WLAN_DEVICE_STA_NAME)
#include "net/wlan_service.h"
#endif
#include <rthw.h>
#if defined(EPD_BOARD_SF32LB57_EPD) && defined(BSP_USING_TOUCHD) && defined(PM_DEEP_ENABLE)
#include "bsp_touch_pm.h"
#include "bsp_touch_ft5446.h"
#include "ui_control_center.h"
#include "ui_navigation.h"
#define EPD_FOREGROUND_STANDBY 1
#endif
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>
#endif

typedef enum { POWER_ACTIVE, POWER_PREPARING, POWER_DRAWING, POWER_DRAINING, POWER_ASLEEP, POWER_RESUMING } power_state_t;
static struct rt_event wake_event;
static bool initialized;
static volatile power_state_t state;
static volatile bool key_wakeup;
static volatile bool sleep_requested;
static bool manual_sleep;
static bool input_changed;
static bool time_suspending, time_parked;
static bool battery_suspending, bt_hid_suspending, bt_suspending;
#if defined(RT_USING_WIFI) && defined(RT_WLAN_DEVICE_STA_NAME)
static bool wlan_suspending;
#endif
static bool resume_user_wakeup;
static bool board_resumed;
static uint32_t prepare_started, last_activity, standby_quiet_since;
extern bool epd_compute_idle(void);
extern bool epd_compute_arm_idle_notify(void (*cb)(void));
#define WAKE_EVENT_WORK 1u
#define WAKE_EVENT_IDLE 2u
#define POWER_PREPARE_TIMEOUT_MS 60000u
#define FOREGROUND_STANDBY_IDLE_MS 80u
#define FOREGROUND_STANDBY_MAX_WAIT_MS 10000u
#define FOREGROUND_STANDBY_MIN_WAIT_MS 30u
#define TOUCH_STANDBY_IDLE_MS 300u
#define TOUCH_STANDBY_QUIET_MS 60u
#define TOUCH_STANDBY_BUSY_BACKOFF_MS 500u
#define TOUCH_STANDBY_MIN_DELAY_MS 200u
#define TOUCH_STANDBY_POLL_FAST_MS 75u
#define TOUCH_STANDBY_POLL_SLOW_MS 100u
#define TOUCH_STANDBY_POLL_SLOW_AFTER_MS 2000u
static epd_power_policy_t policy;
static lv_obj_t *wallpaper;
static uint32_t wallpaper_submission;
typedef enum { SHUTDOWN_IDLE, SHUTDOWN_WAIT, SHUTDOWN_DRAW, SHUTDOWN_DRAIN,
               SHUTDOWN_PERIPHERALS, SHUTDOWN_RETRY, SHUTDOWN_READY } shutdown_state_t;
static shutdown_state_t shutdown_state;
static uint32_t shutdown_started, shutdown_reported;
typedef enum {
    PERIPHERAL_TIME, PERIPHERAL_BATTERY, PERIPHERAL_BLUETOOTH, PERIPHERAL_WLAN
} power_peripheral_t;
static const char *const peripheral_names[] = {"network time", "battery", "Bluetooth", "Wi-Fi"};
static power_peripheral_t shutdown_retry_peripheral;
#define SHUTDOWN_WALLPAPER_TIMEOUT_MS 4000u

/* The UI thread owns the SDK scene bit. Ordinary event waits keep it held;
 * only the completed display-to-sleep handoff releases the run requirement. */
static void ui_run_active(bool active)
{
#ifdef RT_USING_PM
    static bool held;
    if (active)
    {
        if (held && (rt_pm_run_mode_get() == PM_RUN_MODE_HIGH_SPEED || board_pm_panel_clock_owned()))
            return;
#if defined(SF32LB57X) && defined(SOC_BF0_HCPU) && defined(BSP_USING_NOR_FLASH2)
        rt_flash_lock(FLASH2_BASE_ADDR);
#endif
        pm_scenario_start(PM_SCENARIO_UI);
#if defined(SF32LB57X) && defined(SOC_BF0_HCPU) && defined(BSP_USING_NOR_FLASH2)
        rt_flash_unlock(FLASH2_BASE_ADDR);
#endif
        held = true;
    }
    else if (held)
    {
        pm_scenario_stop(PM_SCENARIO_UI);
        held = false;
    }
#else
    (void)active;
#endif
}

rt_err_t epd_power_init(void)
{
    if (initialized) return RT_EOK;
    rt_err_t result = rt_event_init(&wake_event, "ui_wake", RT_IPC_FLAG_FIFO);
    if (result == RT_EOK)
    {
        ui_run_active(true);
        initialized = true;
    }
    return result;
}

void epd_power_notify(void)
{
    if (!initialized) return;
    (void)rt_event_send(&wake_event, WAKE_EVENT_WORK);
}

void epd_power_notify_idle(void)
{
    if (!initialized) return;
    (void)rt_event_send(&wake_event, WAKE_EVENT_IDLE);
}

#ifdef EPD_FOREGROUND_STANDBY
static void standby_idle_notify(void)
{
    if (!initialized) return;
    (void)rt_event_send(&wake_event, WAKE_EVENT_IDLE);
}
#endif

bool epd_power_key_wakeup(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool consume = state != POWER_ACTIVE;
    if (consume && !key_wakeup)
    {
        key_wakeup = true;
        epd_input_consume_wakeup();
    }
    rt_hw_interrupt_enable(level);
    if (consume) epd_power_notify();
    return consume;
}

void epd_power_activity(void)
{
    if (state == POWER_ASLEEP) return;
    ui_run_active(true);
    input_changed = true;
    last_activity = lv_tick_get();
    standby_quiet_since = last_activity;
    epd_refresh_note_activity();
    epd_power_policy_activity(&policy, last_activity);
    epd_power_notify();
}

bool epd_power_sleeping(void) { return state == POWER_ASLEEP; }

bool epd_power_display_parked(void)
{
    return epd_power_sleeping() || shutdown_state >= SHUTDOWN_PERIPHERALS;
}
bool epd_power_transitioning(void)
{
    return state != POWER_ACTIVE || shutdown_state != SHUTDOWN_IDLE;
}

static bool peripheral_resume(power_peripheral_t peripheral)
{
    switch (peripheral)
    {
    case PERIPHERAL_TIME:
        if (time_suspending || time_parked) network_time_resume();
        time_suspending = time_parked = false;
        return true;
    case PERIPHERAL_BATTERY:
        if (battery_suspending) battery_resume();
        battery_suspending = false;
        return true;
    case PERIPHERAL_BLUETOOTH:
        if (bt_suspending && btpan_resume() != RT_EOK) return false;
        bt_suspending = false;
        if (bt_hid_suspending) bt_hid_platform_resume();
        bt_hid_suspending = false;
        return true;
    case PERIPHERAL_WLAN:
#if defined(RT_USING_WIFI) && defined(RT_WLAN_DEVICE_STA_NAME)
        if (wlan_suspending) wlan_service_resume();
        wlan_suspending = false;
#endif
        return true;
    }
    return false;
}

static bool peripherals_resume(void)
{
    peripheral_resume(PERIPHERAL_WLAN);
    bool complete = peripheral_resume(PERIPHERAL_BLUETOOTH);
    peripheral_resume(PERIPHERAL_BATTERY);
    peripheral_resume(PERIPHERAL_TIME);
    return complete;
}

static rt_err_t peripherals_prepare(power_peripheral_t *waiting, bool shutdown)
{
    rt_err_t result;
    if (!time_suspending)
    {
        *waiting = PERIPHERAL_TIME;
        result = network_time_suspend();
        if (result != RT_EOK) return !shutdown && result == -RT_EBUSY ? -RT_ERROR : result;
        time_suspending = true;
    }
    if (!battery_suspending)
    {
        *waiting = PERIPHERAL_BATTERY;
        result = battery_suspend();
        if (result != RT_EOK) return !shutdown && result == -RT_EBUSY ? -RT_ERROR : result;
        battery_suspending = true;
    }
    /* Finish DNS/UDP work before taking either network interface down. */
    *waiting = PERIPHERAL_TIME;
    result = network_time_suspend_result();
    if (result != RT_EOK) return result;
    *waiting = PERIPHERAL_BATTERY;
    result = battery_suspend_result();
    if (result != RT_EOK) return result;
    if (!bt_hid_suspending)
    {
        *waiting = PERIPHERAL_BLUETOOTH;
        result = bt_hid_platform_suspend();
        if (result != RT_EOK) return result;
        bt_hid_suspending = true;
    }
    *waiting = PERIPHERAL_BLUETOOTH;
    result = bt_hid_platform_suspend_result();
    if (result != RT_EOK) return result;
    if (!bt_suspending)
    {
        *waiting = PERIPHERAL_BLUETOOTH;
        result = btpan_suspend();
        if (result != RT_EOK) return result;
        bt_suspending = true;
    }
#if defined(RT_USING_WIFI) && defined(RT_WLAN_DEVICE_STA_NAME)
    if (!wlan_suspending)
    {
        *waiting = PERIPHERAL_WLAN;
        result = wlan_service_suspend();
        if (result != RT_EOK) return result;
        wlan_suspending = true;
    }
#endif
    *waiting = PERIPHERAL_BLUETOOTH;
    result = btpan_suspend_result();
    if (result != RT_EOK && result != -RT_EBUSY) return result;
#if defined(RT_USING_WIFI) && defined(RT_WLAN_DEVICE_STA_NAME)
    rt_err_t wlan_result = wlan_service_suspend_result();
    if (wlan_result != RT_EOK && (wlan_result != -RT_EBUSY || result == RT_EOK))
    {
        *waiting = PERIPHERAL_WLAN;
        return wlan_result;
    }
#endif
    return result;
}

static void resume_locked(bool user_wakeup)
{
    resume_user_wakeup = resume_user_wakeup || user_wakeup;
    if (manual_sleep)
    {
        rt_kprintf("sys_sleep: cancelled\n");
        manual_sleep = false;
    }
    /* Critical low-battery wake (< 3.40 V, unplugged): exit DEEP sleep policy
     * and wake storage just enough for board_service to flush/unmount cleanly,
     * keeping the panel, touch controller, frontlight, and radios dark. */
    if (board_power_shutdown_skip_display())
    {
        ui_run_active(true);
        if (!board_resumed && !board_pm_exit_sleep_for_shutdown())
        {
            state = POWER_RESUMING;
            return;
        }
        board_resumed = true;
        if (!storage_set_sleep(false))
        {
            state = POWER_RESUMING;
            return;
        }
        sleep_guard_cancel();
        rt_base_t level = rt_hw_interrupt_disable();
        resume_user_wakeup = false;
        key_wakeup = false;
        state = POWER_ACTIVE;
        last_activity = lv_tick_get();
        board_resumed = false;
        rt_hw_interrupt_enable(level);
        frontlight_set_suspended(true);
        epd_refresh_set_maintenance(true);
        return;
    }
    /* SDK scene activation may wait for SDIO before raising the clocks.
     * Keep IRQs enabled and restore it before touching display resources. */
    ui_run_active(true);
    if (!board_resumed && !board_pm_set_system_sleep(false))
    {
        state = POWER_RESUMING;
        return;
    }
    board_resumed = true;
    if (!storage_set_sleep(false))
    {
        state = POWER_RESUMING;
        return;
    }
    sleep_guard_cancel();
    epd_compute_resume_dispatch();
    ui_font_reader_resume();
    if (!peripherals_resume())
    {
        state = POWER_RESUMING;
        return;
    }
    /* Keep ordinary drawing suppressed until the retained wallpaper is gone. */
    if (wallpaper)
    {
        lv_obj_delete(wallpaper);
        wallpaper = NULL;
    }
    rt_base_t level = rt_hw_interrupt_disable();
    user_wakeup = resume_user_wakeup || key_wakeup;
    resume_user_wakeup = false;
    key_wakeup = false;
    state = POWER_ACTIVE;
    last_activity = lv_tick_get();
    board_resumed = false;
    rt_hw_interrupt_enable(level);
    portal_resume();
    app_service_resume();
    policy.timing = false;
    frontlight_set_suspended(board_power_shutdown_pending());
    if (user_wakeup)
    {
        epd_power_policy_activity(&policy, lv_tick_get());
        /* A removed application may have removed its lock subpage as well. */
        epd_lock_process();
        frontlight_wake();
        lv_display_trigger_activity(NULL);
    }
    if (board_pm_touch_resume_result() != RT_EOK)
        epd_power_policy_fail(&policy, ui_settings_sleep_timeout_ms());
    epd_refresh_set_maintenance(false);
    epd_refresh_request_interaction();
    epd_refresh_process();
}

static void prepare_failed(const char *stage, rt_err_t result)
{
    epd_power_policy_fail(&policy, ui_settings_sleep_timeout_ms());
    rt_kprintf("sleep: %s failed (%d), automatic retry paused\n", stage, result);
    resume_locked(false);
}

static bool can_prepare(const sleep_guard_snapshot_t *guard)
{
    return board_pm_available() && board_pm_touch_resume_result() == RT_EOK &&
           guard->held_count == guard->draining_count &&
           !board_power_pending() && !system_reset_blocks_apps() &&
           !storage_changing() && !storage_release_requested() &&
           !app_service_stopping() && !ui_shell_modal_visible() &&
           !board_pm_key_pressed();
}

static void shutdown_observe_submission(void)
{
    if (shutdown_state == SHUTDOWN_DRAW &&
        epd_refresh_submission() != wallpaper_submission)
    {
        shutdown_state = SHUTDOWN_DRAIN;
        epd_refresh_set_maintenance(true);
    }
}

static lv_obj_t *low_battery_view_create(lv_obj_t *parent)
{
    if (!parent) return NULL;
    lv_display_t *disp = lv_display_get_default();
    int32_t w = disp ? lv_display_get_horizontal_resolution(disp) : WIDTH;
    int32_t h = disp ? lv_display_get_vertical_resolution(disp) : HEIGHT;

    lv_obj_t *view = lv_obj_create(parent);
    if (!view) return NULL;
    lv_obj_remove_style_all(view);
    lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(view, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(view, 0, 0);
    lv_obj_set_size(view, w, h);
    lv_obj_set_style_bg_color(view, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(view, LV_OPA_COVER, 0);
    lv_obj_set_layout(view, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(view, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(view, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(view, epd_ui_px(20), 0);
    lv_obj_set_style_pad_hor(view, epd_ui_px(48), 0);

    lv_obj_t *icon_row = lv_obj_create(view);
    if (icon_row)
    {
        lv_obj_remove_style_all(icon_row);
        lv_obj_remove_flag(icon_row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(icon_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_layout(icon_row, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(icon_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(icon_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(icon_row, epd_ui_px(4), 0);
        lv_obj_set_style_pad_bottom(icon_row, epd_ui_px(18), 0);

        lv_obj_t *body = lv_obj_create(icon_row);
        if (body)
        {
            lv_obj_remove_style_all(body);
            lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(body, epd_ui_px(164), epd_ui_px(90));
            lv_obj_set_style_bg_color(body, lv_color_white(), 0);
            lv_obj_set_style_bg_opa(body, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(body, lv_color_black(), 0);
            lv_obj_set_style_border_width(body, epd_ui_px(6), 0);
            lv_obj_set_style_radius(body, epd_ui_px(16), 0);

            lv_obj_t *bar = lv_obj_create(body);
            if (bar)
            {
                lv_obj_remove_style_all(bar);
                lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_size(bar, epd_ui_px(18), epd_ui_px(54));
                lv_obj_set_style_bg_color(bar, lv_color_black(), 0);
                lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
                lv_obj_set_style_radius(bar, epd_ui_px(4), 0);
                lv_obj_align(bar, LV_ALIGN_LEFT_MID, epd_ui_px(12), 0);
            }

            lv_obj_t *bang = lv_label_create(body);
            if (bang)
            {
                lv_obj_remove_style_all(bang);
                lv_label_set_text(bang, "!");
                lv_obj_set_style_text_font(bang, ui_font_title(), 0);
                lv_obj_set_style_text_color(bang, lv_color_black(), 0);
                lv_obj_align(bang, LV_ALIGN_CENTER, epd_ui_px(10), 0);
            }
        }

        lv_obj_t *cap = lv_obj_create(icon_row);
        if (cap)
        {
            lv_obj_remove_style_all(cap);
            lv_obj_remove_flag(cap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(cap, epd_ui_px(11), epd_ui_px(36));
            lv_obj_set_style_bg_color(cap, lv_color_black(), 0);
            lv_obj_set_style_bg_opa(cap, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(cap, epd_ui_px(4), 0);
        }
    }

    int32_t text_w = w > epd_ui_px(96) ? w - epd_ui_px(96) : w;
    lv_obj_t *title = lv_label_create(view);
    if (title)
    {
        lv_obj_remove_style_all(title);
        lv_obj_set_width(title, text_w);
        lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(title, ui_font_title(), 0);
        lv_obj_set_style_text_color(title, lv_color_black(), 0);
        lv_label_set_text(title, epd_get_str(shell_low_battery_title));
    }

    lv_obj_t *hint = lv_label_create(view);
    if (hint)
    {
        lv_obj_remove_style_all(hint);
        lv_obj_set_width(hint, text_w);
        lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(hint, ui_font_body(), 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(0x333333), 0);
        lv_label_set_text(hint, epd_get_str(shell_low_battery_hint));
    }
    return view;
}

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static volatile int lowbat_preview_req;
static lv_obj_t *lowbat_preview_obj;

static void lowbat_preview_process(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    int req = lowbat_preview_req;
    lowbat_preview_req = 0;
    rt_hw_interrupt_enable(level);
    if (!req) return;
    if (lowbat_preview_obj)
    {
        lv_obj_delete(lowbat_preview_obj);
        lowbat_preview_obj = NULL;
    }
    if (req > 0)
    {
        lowbat_preview_obj = low_battery_view_create(lv_layer_sys());
        epd_refresh_request_clean_full();
        epd_refresh_request_interaction();
        if (lowbat_preview_obj) lv_obj_invalidate(lowbat_preview_obj);
        epd_refresh_process();
    }
    else
    {
        epd_refresh_request_full();
        epd_refresh_request_interaction();
        lv_obj_invalidate(lv_screen_active());
        epd_refresh_process();
    }
}
#endif

rt_err_t epd_power_shutdown_prepare(void)
{
    if (!initialized) return -RT_ERROR;
    if (shutdown_state == SHUTDOWN_IDLE)
    {
        if (state != POWER_ACTIVE) resume_locked(false);
        if (state != POWER_ACTIVE) return -RT_EBUSY;
        files_release_storage();
        reading_fonts_release_storage();
        shutdown_started = lv_tick_get();
        shutdown_state = SHUTDOWN_WAIT;
        epd_refresh_set_maintenance(true);
    }
    shutdown_observe_submission();
    if (shutdown_state == SHUTDOWN_READY) return RT_EOK;
    if (shutdown_state == SHUTDOWN_RETRY)
    {
        if (lv_tick_elaps(shutdown_started) < 200 ||
            !peripheral_resume(shutdown_retry_peripheral)) return -RT_EBUSY;
        shutdown_state = SHUTDOWN_PERIPHERALS;
    }
    if (shutdown_state == SHUTDOWN_PERIPHERALS)
    {
        power_peripheral_t peripheral;
        rt_err_t result = peripherals_prepare(&peripheral, true);
        if (result != RT_EOK)
        {
            if (lv_tick_elaps(shutdown_reported) >= 2000)
            {
                rt_kprintf("poweroff: waiting for %s (%d)\n", peripheral_names[peripheral], result);
                shutdown_reported = lv_tick_get();
            }
            if (result != -RT_EBUSY)
            {
                shutdown_started = lv_tick_get();
                shutdown_retry_peripheral = peripheral;
                shutdown_state = SHUTDOWN_RETRY;
            }
            return result;
        }
        shutdown_state = SHUTDOWN_READY;
        return RT_EOK;
    }
    if (!reading_font_release_storage()) return -RT_EBUSY;
    if (shutdown_state != SHUTDOWN_DRAIN &&
        lv_tick_elaps(shutdown_started) >= SHUTDOWN_WALLPAPER_TIMEOUT_MS)
    {
        rt_kprintf("poweroff: keeping the last display frame\n");
        epd_refresh_set_maintenance(true);
        shutdown_state = SHUTDOWN_DRAIN;
    }
    if (shutdown_state == SHUTDOWN_DRAIN)
    {
        if (!epd_refresh_idle() || !board_pm_display_idle()) return -RT_EBUSY;
        if (!board_power_shutdown_skip_display() && wallpaper && !board_pm_display_succeeded())
            rt_kprintf("poweroff: shutdown wallpaper refresh failed\n");
        epd_input_clear();
        ui_run_active(false);
        shutdown_reported = lv_tick_get();
        shutdown_state = SHUTDOWN_PERIPHERALS;
        return -RT_EBUSY;
    }
    if (shutdown_state == SHUTDOWN_WAIT)
    {
        if (board_power_shutdown_skip_display())
        {
            shutdown_state = SHUTDOWN_DRAIN;
            return -RT_EBUSY;
        }
        if (board_power_shutdown_low_battery())
        {
            if (!epd_refresh_idle() || !board_pm_display_idle()) return -RT_EBUSY;
            if (wallpaper)
            {
                lv_obj_delete(wallpaper);
                wallpaper = NULL;
            }
            wallpaper = low_battery_view_create(lv_layer_sys());
            if (!wallpaper)
            {
                shutdown_state = SHUTDOWN_DRAIN;
                return -RT_EBUSY;
            }
            wallpaper_submission = epd_refresh_submission();
            shutdown_state = SHUTDOWN_DRAW;
            epd_refresh_set_maintenance(false);
            epd_refresh_request_clean_full();
            epd_refresh_request_interaction();
            lv_obj_invalidate(wallpaper);
            epd_refresh_process();
            return -RT_EBUSY;
        }
        if (!wallpaper_init())
        {
            shutdown_state = SHUTDOWN_DRAIN;
            return -RT_EBUSY;
        }
        wallpaper_status_t status;
        wallpaper_get_status(&status);
        if (!status.ready || status.busy ||
            !epd_refresh_idle() || !board_pm_display_idle()) return -RT_EBUSY;
        wallpaper = wallpaper_view_create(lv_layer_sys());
        if (!wallpaper)
        {
            shutdown_state = SHUTDOWN_DRAIN;
            return -RT_EBUSY;
        }
        /* Cover both application pages and the shell's power menu. */
        lv_obj_add_flag(wallpaper, LV_OBJ_FLAG_CLICKABLE);
        wallpaper_submission = epd_refresh_submission();
        shutdown_state = SHUTDOWN_DRAW;
        epd_refresh_set_maintenance(false);
        epd_refresh_request_full();
        epd_refresh_request_interaction();
        lv_obj_invalidate(wallpaper);
        epd_refresh_process();
    }
    return -RT_EBUSY;
}

bool epd_power_shutdown_cancel(void)
{
    if (shutdown_state == SHUTDOWN_IDLE) return true;
    if (!peripherals_resume()) return false;
    epd_refresh_set_maintenance(true);
    if (wallpaper)
    {
        lv_obj_delete(wallpaper);
        wallpaper = NULL;
    }
    shutdown_state = SHUTDOWN_IDLE;
    ui_run_active(true);
    reading_font_storage_changed();
    policy.timing = false;
    epd_refresh_set_maintenance(false);
    epd_refresh_request_full();
    epd_refresh_request_interaction();
    epd_refresh_process();
    return true;
}

void epd_power_process(void)
{
    if (!initialized) return;
    rt_base_t level = rt_hw_interrupt_disable();
    bool key = key_wakeup;
    bool requested = sleep_requested;
    key_wakeup = false;
    sleep_requested = false;
    rt_hw_interrupt_enable(level);
    bool activity = input_changed;
    input_changed = false;
    if (state == POWER_RESUMING)
    {
        resume_locked(key);
        return;
    }
    if (state != POWER_ACTIVE && board_power_shutdown_pending())
    {
        resume_locked(false);
        return;
    }
    if (shutdown_state != SHUTDOWN_IDLE)
    {
        /* This also runs immediately after LVGL, before another frame can
         * overwrite the shutdown image while the board waits for the panel. */
        shutdown_observe_submission();
        return;
    }
    if (key && state == POWER_ASLEEP)
    {
        uint32_t mv = 0;
        bool usb = false;
        if (battery_probe_critical_low(&mv, &usb))
        {
            rt_kprintf("wake: critical low battery (%lu mV, unplugged); entering Hibernate without panel boost\n",
                       (unsigned long)mv);
            if (board_power_request_low_battery(true))
            {
                resume_locked(false);
                return;
            }
        }
    }
    if (key && state != POWER_ACTIVE)
    {
        resume_locked(true);
        return;
    }
    if (state != POWER_ASLEEP && !board_power_pending() && battery_low_shutdown_requested())
    {
        if (board_power_request_low_battery(false))
        {
            if (state != POWER_ACTIVE) resume_locked(false);
            return;
        }
    }
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    if (state == POWER_ACTIVE && !board_power_pending()) lowbat_preview_process();
#endif
    if (requested && state != POWER_ACTIVE)
    {
        rt_kprintf("sys_sleep: %s\n", state == POWER_ASLEEP ? "already asleep" : "in progress");
        requested = false;
    }
    if (state == POWER_ASLEEP) return;
    if (state == POWER_ACTIVE) wallpaper_rotation_prepare();
    sleep_guard_snapshot_t guard;
    sleep_guard_snapshot(&guard);
    if (requested)
    {
        epd_power_policy_activity(&policy, lv_tick_get());
        if (!can_prepare(&guard))
        {
            rt_kprintf("sys_sleep: unavailable or busy\n");
            return;
        }
        if (!epd_lock_enter())
        {
            rt_kprintf("sys_sleep: cannot enter lock screen\n");
            return;
        }
        sleep_guard_snapshot(&guard);
    }
    bool eligible = epd_lock_active() && can_prepare(&guard);
    if (state != POWER_ACTIVE)
    {
        if (!eligible || activity || guard.state != SLEEP_GUARD_PREPARING)
        {
            rt_kprintf("sleep: interrupted state=%u eligible=%u activity=%u guard=%u held=%u draining=%u\n",
                       (unsigned)state, eligible, activity, (unsigned)guard.state,
                       (unsigned)guard.held_count, (unsigned)guard.draining_count);
            resume_locked(false);
            return;
        }
        if (lv_tick_elaps(prepare_started) >= POWER_PREPARE_TIMEOUT_MS)
        {
            prepare_failed("preparation", -RT_ETIMEOUT);
            return;
        }
    }
    else
    {
        (void)wallpaper_init();
        if (requested)
        {
            if (!eligible)
            {
                rt_kprintf("sys_sleep: unavailable or busy\n");
                return;
            }
        }
        else if (!epd_power_policy_update(&policy, lv_tick_get(), eligible,
                                         guard.revision, ui_settings_sleep_timeout_ms())) return;
        if (!sleep_guard_prepare())
        {
            if (requested) rt_kprintf("sys_sleep: busy\n");
            return;
        }
        manual_sleep = requested;
        state = POWER_PREPARING;
        prepare_started = lv_tick_get();
        time_parked = true;
        frontlight_set_suspended(true);
        epd_input_clear();
        /* Finish the old frame before allowing the system wallpaper frame. */
        epd_refresh_set_maintenance(true);
    }

    if (state == POWER_PREPARING)
    {
        /* Close idle LAN sockets before suspending the network beneath them.
         * Accepted requests hold the sleep guard until their response drains. */
        if (!portal_prepare_sleep()) return;
        power_peripheral_t peripheral;
        rt_err_t result = peripherals_prepare(&peripheral, false);
        if (result == -RT_EBUSY)
        {
            /* A radio may defer the handoff while its current owner is busy.
             * Release the prepare hold and rearm the normal inactivity timer. */
            if ((peripheral == PERIPHERAL_BLUETOOTH && !bt_suspending)
#if defined(RT_USING_WIFI) && defined(RT_WLAN_DEVICE_STA_NAME)
                || (peripheral == PERIPHERAL_WLAN && !wlan_suspending)
#endif
            )
            {
                epd_power_policy_activity(&policy, lv_tick_get());
                resume_locked(false);
                return;
            }
        }
        else if (result != RT_EOK)
        {
            prepare_failed(peripheral_names[peripheral], result);
            return;
        }
        if (!epd_refresh_idle() || !board_pm_display_idle()) return;
        wallpaper = wallpaper_view_create(lv_layer_sys());
        if (!wallpaper)
        {
            prepare_failed("wallpaper", -RT_ENOMEM);
            return;
        }
        wallpaper_submission = epd_refresh_submission();
        state = POWER_DRAWING;
        epd_refresh_set_maintenance(false);
        epd_refresh_request_clean_full();
        epd_refresh_request_interaction();
        lv_obj_invalidate(wallpaper);
        epd_refresh_process();
    }
    if (state == POWER_DRAWING && epd_refresh_submission() != wallpaper_submission)
    {
        state = POWER_DRAINING;
        epd_refresh_set_maintenance(true);
    }
    if (state != POWER_DRAINING || !epd_refresh_idle() || !board_pm_display_idle()) return;
    if (!board_pm_display_succeeded())
    {
        prepare_failed("display", -RT_ERROR);
        return;
    }

    power_peripheral_t peripheral;
    rt_err_t peripheral_result = peripherals_prepare(&peripheral, false);
    if (peripheral_result == -RT_EBUSY) return;
    if (peripheral_result != RT_EOK)
    {
        prepare_failed(peripheral_names[peripheral], peripheral_result);
        return;
    }

    frontlight_snapshot_t light;
    frontlight_get(&light);
    if (light.available && (!light.output_valid || light.output_pending || light.output_percent)) return;
    /* commit and acquire share the guard's interrupt-protected boundary. An
     * interrupt after this check leaves a wake event for the following wait. */
    if (board_pm_key_pressed())
    {
        (void)epd_power_key_wakeup();
        resume_locked(true);
        return;
    }
    sleep_guard_snapshot(&guard);
    if (guard.held_count || !storage_set_sleep(true)) return;
    if (!sleep_guard_commit())
    {
        sleep_guard_snapshot(&guard);
        if (guard.state != SLEEP_GUARD_PREPARING) resume_locked(false);
        return;
    }
    state = POWER_ASLEEP;
    if (!board_pm_set_system_sleep(true))
    {
        if (key_wakeup || board_pm_key_pressed()) resume_locked(true);
        else prepare_failed("board", -RT_ERROR);
    }
    else
    {
        wallpaper_rotation_shown();
        if (manual_sleep) rt_kprintf("sys_sleep: sleep enabled\n");
        manual_sleep = false;
        ui_run_active(false);
    }
}

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static void sys_sleep(int argc, char **argv)
{
    (void)argv;
    if (argc != 1)
    {
        rt_kprintf("usage: sys_sleep\n");
        return;
    }
    rt_base_t level = rt_hw_interrupt_disable();
    const char *message = !initialized ? "not ready" :
        state == POWER_ASLEEP ? "already asleep" :
        state != POWER_ACTIVE || sleep_requested ? "in progress" : NULL;
    if (!message) sleep_requested = true;
    rt_hw_interrupt_enable(level);
    rt_kprintf("sys_sleep: %s\n", message ? message : "requested");
    if (!message) epd_power_notify();
}
MSH_CMD_EXPORT(sys_sleep, Show sleep wallpaper and request system sleep);

static void sys_wake(void)
{
    rt_kprintf("sys_wake: %s\n", epd_power_key_wakeup() ? "requested" : "already active");
}
MSH_CMD_EXPORT(sys_wake, Request the normal power key wakeup);

static void lowbat_preview(int argc, char **argv)
{
    int req = (argc >= 2 && !strcmp(argv[1], "off")) ? -1 : 1;
    lowbat_preview_req = req;
    epd_power_notify();
    rt_kprintf("lowbat_preview %s\n", req > 0 ? "on" : "off");
}
MSH_CMD_EXPORT(lowbat_preview, Preview the low-battery shutdown prompt screen);
#endif

uint32_t epd_power_next_delay(uint32_t delay)
{
    if (shutdown_state >= SHUTDOWN_PERIPHERALS)
        return delay < 100u ? delay : 100u;
    if (state == POWER_ACTIVE && !board_power_pending())
    {
        uint32_t remaining = epd_power_policy_delay(&policy, lv_tick_get());
        if (remaining < delay) delay = remaining;
    }
    if ((board_power_pending() || storage_release_requested() || storage_changing() ||
         app_modules_retiring() || (state != POWER_ACTIVE && state != POWER_ASLEEP)) &&
        delay > 20u) delay = 20u;
#ifdef EPD_FOREGROUND_STANDBY
    if (state == POWER_ACTIVE && !ui_control_center_visible() && !ui_navigation_busy() &&
        !epd_audio_is_active())
    {
        uint32_t wait_ms = 0u;
        if (bsp_touch_disabled() && !ui_shell_locked())
        {
            uint32_t idle = lv_tick_elaps(last_activity);
            if (idle < FOREGROUND_STANDBY_IDLE_MS) wait_ms = FOREGROUND_STANDBY_IDLE_MS - idle;
            if (!wait_ms && (!app_service_workers_idle() || !epd_compute_idle()))
                wait_ms = TOUCH_STANDBY_BUSY_BACKOFF_MS;
        }
        else if (!bsp_touch_disabled() && board_pm_touch_poll_standby_enabled())
        {
            uint32_t idle = lv_tick_elaps(last_activity);
            uint32_t quiet = lv_tick_elaps(standby_quiet_since);
            if (idle < TOUCH_STANDBY_IDLE_MS) wait_ms = TOUCH_STANDBY_IDLE_MS - idle;
            if (quiet < TOUCH_STANDBY_QUIET_MS && TOUCH_STANDBY_QUIET_MS - quiet > wait_ms)
                wait_ms = TOUCH_STANDBY_QUIET_MS - quiet;
            if (!wait_ms && (!app_service_workers_idle() || !epd_compute_idle()))
                wait_ms = TOUCH_STANDBY_BUSY_BACKOFF_MS;
        }
        if (wait_ms && wait_ms < delay) delay = wait_ms;
    }
#endif
    delay = frontlight_next_delay(delay);
    return epd_input_next_delay(delay);
}

static bool foreground_standby_allowed(uint32_t delay)
{
#ifdef EPD_FOREGROUND_STANDBY
    if (delay < FOREGROUND_STANDBY_MIN_WAIT_MS || !bsp_touch_disabled() ||
        state != POWER_ACTIVE || shutdown_state != SHUTDOWN_IDLE ||
        epd_audio_is_active() ||
        storage_changing() || storage_release_requested() || app_modules_retiring() ||
        ui_shell_locked() || ui_control_center_visible() || ui_navigation_busy() ||
        lv_tick_elaps(last_activity) < FOREGROUND_STANDBY_IDLE_MS ||
        !btpan_is_standby_idle()) return false;

    frontlight_snapshot_t light;
    frontlight_get(&light);
    if (light.available && (!light.output_valid || light.output_pending || light.output_percent))
        return false;

    sleep_guard_snapshot_t guard;
    sleep_guard_snapshot(&guard);
    return !guard.held_count && can_prepare(&guard) && epd_refresh_idle() && board_pm_display_idle() &&
           app_service_workers_idle() && epd_compute_idle();
#else
    (void)delay;
    return false;
#endif
}

static bool touch_standby_allowed(uint32_t delay)
{
#ifdef EPD_FOREGROUND_STANDBY
    if (!board_pm_touch_poll_standby_enabled() || delay < TOUCH_STANDBY_MIN_DELAY_MS ||
        bsp_touch_disabled() || !bsp_touch_ft5446_active() ||
        state != POWER_ACTIVE || shutdown_state != SHUTDOWN_IDLE ||
        epd_audio_is_active() ||
        storage_changing() || storage_release_requested() || app_modules_retiring() ||
        ui_control_center_visible() || ui_navigation_busy() ||
        lv_tick_elaps(last_activity) < TOUCH_STANDBY_IDLE_MS ||
        lv_tick_elaps(standby_quiet_since) < TOUCH_STANDBY_QUIET_MS ||
        !btpan_is_standby_idle() || !app_service_workers_idle() || !epd_compute_idle())
        return false;
#if defined(RT_USING_WIFI) && defined(RT_WLAN_DEVICE_STA_NAME)
    wlan_radio_status_t wifi;
    if (wlan_service_radio_status(&wifi) == RT_EOK && wifi.enabled) return false;
#endif
    frontlight_snapshot_t light;
    frontlight_get(&light);
    if (light.available && (!light.output_valid || light.output_pending || light.output_percent))
        return false;

    sleep_guard_snapshot_t guard;
    sleep_guard_snapshot(&guard);
    return !guard.held_count && can_prepare(&guard) && epd_refresh_idle() && board_pm_display_idle();
#else
    (void)delay;
    return false;
#endif
}

#ifdef EPD_FOREGROUND_STANDBY
/* True when the system is idle and only waiting out the brief standby settle
 * window (or panel discharge) before entering DEEP standby, so keeping 48 MHz
 * avoids a wasted 240 MHz PLL ramp right before DEEP sleep. */
static bool standby_imminent(uint32_t delay)
{
    if (state != POWER_ACTIVE || shutdown_state != SHUTDOWN_IDLE ||
        epd_audio_is_active() || storage_changing() || storage_release_requested() ||
        app_modules_retiring() || ui_control_center_visible() || ui_navigation_busy() ||
        !btpan_is_standby_idle() || !app_service_workers_idle() || !epd_compute_idle())
        return false;
    bool fg_mode = bsp_touch_disabled() && !ui_shell_locked() &&
                   delay >= FOREGROUND_STANDBY_MIN_WAIT_MS;
    bool touch_mode = !bsp_touch_disabled() && board_pm_touch_poll_standby_enabled() &&
                      bsp_touch_ft5446_active() && delay >= TOUCH_STANDBY_MIN_DELAY_MS;
    if (!fg_mode && !touch_mode) return false;
#if defined(RT_USING_WIFI) && defined(RT_WLAN_DEVICE_STA_NAME)
    if (touch_mode)
    {
        wlan_radio_status_t wifi;
        if (wlan_service_radio_status(&wifi) == RT_EOK && wifi.enabled) return false;
    }
#endif
    frontlight_snapshot_t light;
    frontlight_get(&light);
    if (light.available && (!light.output_valid || light.output_pending || light.output_percent))
        return false;
    sleep_guard_snapshot_t guard;
    sleep_guard_snapshot(&guard);
    return !guard.held_count && can_prepare(&guard);
}
#endif

void epd_power_wait(uint32_t delay)
{
    static uint8_t no_wait_streak;
    rt_uint32_t events = 0;
    /* Consume an already-pending wake without paying PM/I2C transition cost. */
    if (rt_event_recv(&wake_event, WAKE_EVENT_WORK | WAKE_EVENT_IDLE,
        RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR, RT_WAITING_NO, &events) == RT_EOK)
    {
        if ((events & WAKE_EVENT_WORK) && state == POWER_ACTIVE && shutdown_state == SHUTDOWN_IDLE)
            ui_run_active(true);
        if ((events & WAKE_EVENT_WORK) || !epd_refresh_idle() ||
            state != POWER_ACTIVE || shutdown_state != SHUTDOWN_IDLE)
        {
            /* Bound back-to-back non-blocking UI iterations so a busy UI
             * producer cannot permanently starve priority >= 20 workers/shell. */
            if (++no_wait_streak >= 8u)
            {
                no_wait_streak = 0;
                rt_thread_delay(1);
            }
            return;
        }
    }
    no_wait_streak = 0;

    if (delay < TOUCH_STANDBY_MIN_DELAY_MS)
        standby_quiet_since = lv_tick_get();

    /* Drop panel PMIC from hot standby (~150 uA) to cold sleep (~10 uA) once
     * the post-interaction window has elapsed and the display is idle. */
    if (state == POWER_ACTIVE && shutdown_state == SHUTDOWN_IDLE)
    {
        uint32_t panel_idle_ms = TOUCH_STANDBY_IDLE_MS;
#ifdef EPD_FOREGROUND_STANDBY
        if (bsp_touch_disabled()) panel_idle_ms = FOREGROUND_STANDBY_IDLE_MS;
#endif
        if (lv_tick_elaps(last_activity) >= panel_idle_ms &&
            epd_refresh_idle() && board_pm_display_idle())
        {
            board_pm_panel_sleep();
        }
    }

    if (foreground_standby_allowed(delay))
    {
        ui_run_active(false);
        bool standby = board_pm_set_foreground_standby(true);
        if (standby)
        {
            uint32_t started = lv_tick_get();
            uint32_t non_aon = board_pm_non_aon_snapshot();
            for (;;)
            {
                uint32_t remaining = delay;
                if (delay != UINT32_MAX)
                {
                    uint32_t elapsed = lv_tick_elaps(started);
                    if (elapsed >= delay) break;
                    remaining = delay - elapsed;
                }
                if (remaining < FOREGROUND_STANDBY_MIN_WAIT_MS) break;
                uint32_t slice = remaining > FOREGROUND_STANDBY_MAX_WAIT_MS ?
                                 FOREGROUND_STANDBY_MAX_WAIT_MS : remaining;
                rt_err_t wait_err = rt_event_recv(&wake_event, WAKE_EVENT_WORK,
                    RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR,
                    rt_tick_from_millisecond(slice), &events);
                if (wait_err == RT_EOK) break;
                if (board_pm_key_pressed() || !bsp_touch_disabled() ||
                    epd_audio_is_active() ||
                    board_pm_non_aon_snapshot() != non_aon ||
                    !app_service_workers_idle() || !epd_compute_idle()) break;
            }
            (void)board_pm_set_foreground_standby(false);
        }
        ui_run_active(true);
        standby_quiet_since = lv_tick_get();
        return;
    }

#ifdef EPD_FOREGROUND_STANDBY
    if (touch_standby_allowed(delay))
    {
        rt_err_t poll_err = bsp_touch_ft5446_set_poll_standby(true, false);
        if (poll_err == -RT_EBUSY)
        {
            /* A finger arrived during transition; stay active and process it. */
            last_activity = lv_tick_get();
            standby_quiet_since = last_activity;
            return;
        }
        if (poll_err == RT_EOK)
        {
            bool touch_woke = false;
            ui_run_active(false);
            bool deep_on = board_pm_set_touch_poll_standby(true);
            if (deep_on)
            {
                uint32_t started = lv_tick_get();
                uint32_t non_aon = board_pm_non_aon_snapshot();
                for (;;)
                {
                    uint32_t remaining = delay;
                    if (delay != UINT32_MAX)
                    {
                        uint32_t elapsed = lv_tick_elaps(started);
                        if (elapsed >= delay) break;
                        remaining = delay - elapsed;
                    }
                    if (remaining < FOREGROUND_STANDBY_MIN_WAIT_MS) break;
                    uint32_t poll_ms = lv_tick_elaps(last_activity) >= TOUCH_STANDBY_POLL_SLOW_AFTER_MS ?
                                       TOUCH_STANDBY_POLL_SLOW_MS : TOUCH_STANDBY_POLL_FAST_MS;
                    uint32_t slice = remaining > poll_ms ? poll_ms : remaining;
                    rt_err_t wait_err = rt_event_recv(&wake_event, WAKE_EVENT_WORK,
                        RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR,
                        rt_tick_from_millisecond(slice), &events);
                    /* Always sample touch BEFORE exiting on wake_event so a
                     * concurrent background wakeup can never mask a live finger. */
                    if (bsp_touch_ft5446_poll_contact())
                    {
                        touch_woke = true;
                        break;
                    }
                    if (wait_err == RT_EOK || board_pm_key_pressed() ||
                        epd_audio_is_active() ||
                        !board_pm_touch_poll_standby_enabled() ||
                        board_pm_non_aon_snapshot() != non_aon ||
                        !app_service_workers_idle() || !epd_compute_idle())
                        break;
                }
                (void)board_pm_set_touch_poll_standby(false);
            }
            ui_run_active(true);
            (void)bsp_touch_ft5446_set_poll_standby(false, touch_woke);
            standby_quiet_since = lv_tick_get();
            if (touch_woke) last_activity = standby_quiet_since;
            return;
        }
    }

    bool armed_svc = false, armed_comp = false;
    if (state == POWER_ACTIVE && shutdown_state == SHUTDOWN_IDLE &&
        !ui_control_center_visible() && !ui_navigation_busy() &&
        delay >= TOUCH_STANDBY_MIN_DELAY_MS)
    {
        if (!app_service_workers_idle())
        {
            armed_svc = app_service_arm_idle_notify(standby_idle_notify);
            if (!armed_svc) return;
        }
        if (!epd_compute_idle())
        {
            armed_comp = epd_compute_arm_idle_notify(standby_idle_notify);
            if (!armed_comp)
            {
                if (armed_svc) (void)app_service_arm_idle_notify(RT_NULL);
                return;
            }
        }
    }
#endif

#ifdef EPD_FOREGROUND_STANDBY
    if (state == POWER_ACTIVE && shutdown_state == SHUTDOWN_IDLE &&
        !board_pm_panel_clock_owned() && !standby_imminent(delay))
    {
        ui_run_active(true);
    }
#else
    if (state == POWER_ACTIVE && shutdown_state == SHUTDOWN_IDLE &&
        !board_pm_panel_clock_owned())
    {
        ui_run_active(true);
    }
#endif

    rt_int32_t timeout = delay == UINT32_MAX ? RT_WAITING_FOREVER :
        delay ? rt_tick_from_millisecond(delay) : 1;
    rt_err_t wait_err = rt_event_recv(&wake_event, WAKE_EVENT_WORK | WAKE_EVENT_IDLE,
        RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR, timeout, &events);
#ifdef EPD_FOREGROUND_STANDBY
    if (armed_svc) (void)app_service_arm_idle_notify(RT_NULL);
    if (armed_comp) (void)epd_compute_arm_idle_notify(RT_NULL);
#endif
    if (wait_err == RT_EOK && (events & WAKE_EVENT_WORK) &&
        state == POWER_ACTIVE && shutdown_state == SHUTDOWN_IDLE)
    {
        ui_run_active(true);
    }
}
