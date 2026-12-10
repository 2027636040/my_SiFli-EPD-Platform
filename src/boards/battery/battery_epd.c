/* SPDX-License-Identifier: Apache-2.0 */
#include "battery.h"
#include "epd_shared_service.h"
#include "ui/ui_app.h"

#include <rtdevice.h>
#include <rthw.h>
#include <stdlib.h>
#include <string.h>
#include "mem_section.h"
#define DBG_TAG "battery"
#define DBG_LVL DBG_INFO
#include <rtdbg.h>
#ifdef BSP_USING_CHARGER
#include "charge.h"
#include "bsp_epd_charge.h"
#endif
#if defined(BSP_USING_CHARGER) && defined(USING_BATTERY_CALCULATOR)
#include "battery_calculator.h"
static battery_calculator_t calculator;
static battery_calculator_config_t calculator_config;
static bool calculator_ready;
#endif

#define BATTERY_ADC_CHANNEL 11
#define BATTERY_STATUS_FALLBACK_MS 1000
#define BATTERY_USB_VOLTAGE_PERIOD_MS 10000
#define BATTERY_IDLE_VOLTAGE_PERIOD_MS 30000
#define BATTERY_HEALTHY_VOLTAGE_PERIOD_MS 60000
#define BATTERY_HEALTHY_MV 3600u
#define BATTERY_LOW_RECHECK_MS 2000
#define BATTERY_LOW_RECOVER_MV 3480u
#define BATTERY_LOW_FAST_MV 3350u
#define BATTERY_LOW_CONFIRM_COUNT 3u
#define BATTERY_LOW_FAST_CONFIRM_COUNT 2u
#define BATTERY_VALID_MIN_MV 1500u
#define BATTERY_VALID_MAX_MV 5000u
#ifndef EPD_USB_DETECT_PIN
#define EPD_USB_DETECT_PIN 6
#endif
/* The SDK holds the shared ADC semaphore across sampling delays. Finish
 * ahead of drawing/GUI work so key identification does not wait for them;
 * Bluetooth and continuous audio still take precedence. */
#define BATTERY_THREAD_PRIORITY (RT_THREAD_PRIORITY_HIGH + 2)

static battery_snapshot_t published = {.percentage = -1};
static struct rt_mutex lifecycle_lock;
static bool lock_ready;
static struct rt_semaphore wakeup;
static struct rt_thread worker;
L2_RET_BSS_SECT_BEGIN(battery_stack)
ALIGN(RT_ALIGN_SIZE)
static rt_uint8_t worker_stack[2048] L2_RET_BSS_SECT(battery_stack);
L2_RET_BSS_SECT_END
static rt_device_t adc;
static bool active, stopping, initializing;
static bool sleep_hold, refresh_requested;
static bool charge_irq_available, charge_changed;
static rt_err_t sleep_result = RT_EOK;
static uint8_t low_voltage_streak;
static bool low_shutdown_req;
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>
static unsigned status_samples, voltage_samples;
static bool sim_active, sim_usb_present;
static uint32_t sim_voltage_mv;

static void battery_stats(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "sim"))
    {
        if (argc == 3 && !strcmp(argv[2], "off"))
        {
            rt_base_t level = rt_hw_interrupt_disable();
            sim_active = false;
            low_voltage_streak = 0;
            low_shutdown_req = false;
            refresh_requested = true;
            if (active && !stopping && !sleep_hold) rt_sem_release(&wakeup);
            rt_hw_interrupt_enable(level);
            rt_kprintf("bat_sim off\n");
            return;
        }
        if (argc == 4)
        {
            int mv = atoi(argv[2]);
            int usb = atoi(argv[3]);
            if (mv >= 1500 && mv <= 5000 && (usb == 0 || usb == 1))
            {
                rt_base_t level = rt_hw_interrupt_disable();
                sim_active = true;
                sim_voltage_mv = (uint32_t)mv;
                sim_usb_present = usb != 0;
                refresh_requested = true;
                if (active && !stopping && !sleep_hold) rt_sem_release(&wakeup);
                rt_hw_interrupt_enable(level);
                rt_kprintf("bat_sim mv=%u usb=%u\n", (unsigned)mv, (unsigned)usb);
                return;
            }
        }
        rt_kprintf("usage: battery_stats [sim <1500..5000> <0|1> | sim off]\n");
        return;
    }
    battery_snapshot_t state;
    battery_get_snapshot(&state);
    rt_base_t level = rt_hw_interrupt_disable();
    unsigned streak = low_voltage_streak;
    unsigned req = low_shutdown_req;
    unsigned sim = sim_active;
    rt_hw_interrupt_enable(level);
    rt_kprintf("bat_pm %u %u %u %u %u mv=%u pct=%d chg=%u low=%u/%u sim=%u\n",
               (unsigned)charge_irq_available,
               (unsigned)state.charge_valid, (unsigned)state.usb_present, status_samples, voltage_samples,
               (unsigned)state.voltage_mv, state.percentage_valid ? state.percentage : -1,
               (unsigned)state.charging, streak, req, sim);
}
MSH_CMD_EXPORT(battery_stats, IRQ valid USB status ADC and low-battery sim);
#endif

#ifdef BSP_USING_CHARGER
static void charge_edge(void *context)
{
    (void)context;
    rt_base_t level = rt_hw_interrupt_disable();
    bool notify = !charge_changed;
    charge_changed = true;
    if (notify && active && !stopping && !sleep_hold) rt_sem_release(&wakeup);
    rt_hw_interrupt_enable(level);
}
#endif
static rt_err_t adc_release_result = RT_EOK;
static uint8_t low_power;

static int battery_lock_init(void)
{
    rt_err_t result = rt_mutex_init(&lifecycle_lock, "batlife", RT_IPC_FLAG_PRIO);
    lock_ready = result == RT_EOK;
    return result;
}
INIT_PREV_EXPORT(battery_lock_init);

void battery_get_snapshot(battery_snapshot_t *out)
{
    if (!out) return;
    rt_base_t level = rt_hw_interrupt_disable();
    *out = published;
    rt_hw_interrupt_enable(level);
}

static void publish(const battery_snapshot_t *next)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool changed = published.percentage_valid != next->percentage_valid ||
                   published.percentage != next->percentage ||
                   published.charge_valid != next->charge_valid ||
                   published.charging != next->charging;
    published = *next;
    rt_hw_interrupt_enable(level);
    if (changed) ui_app_status_changed();
}

rt_err_t battery_suspend(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (!sleep_hold)
    {
        sleep_hold = true;
        sleep_result = active || initializing ? -RT_EBUSY : adc_release_result;
        /* Keep the lifetime check and wake atomic with stop/start cleanup. */
        if (active && !stopping) rt_sem_release(&wakeup);
    }
    rt_hw_interrupt_enable(level);
    return RT_EOK;
}

rt_err_t battery_suspend_result(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    rt_err_t result = initializing ? -RT_EBUSY :
        (sleep_hold ? sleep_result : (active ? -RT_EINVAL : adc_release_result));
    rt_hw_interrupt_enable(level);
    return result;
}

void battery_resume(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (sleep_hold)
    {
        sleep_hold = false;
        refresh_requested = true;
        if (active && !stopping) rt_sem_release(&wakeup);
    }
    rt_hw_interrupt_enable(level);
}

static void acquire_adc(void)
{
    adc = rt_device_find("bat1");
    if (adc && rt_device_open(adc, RT_DEVICE_OFLAG_RDONLY) != RT_EOK) adc = RT_NULL;
    /* The SDK converter configures/enables its slot under gpadc_lock and stops
     * conversion before releasing it. enable/disable bypass that lock and
     * overwrite bat1->channel, which belongs to ADC button wake restoration.
     * Own only a device reference; do not alter the shared slot or PM channel. */
}

static rt_err_t release_adc(void)
{
    /* Only the worker closes its reference, after its last read has returned.
     * The SDK ADC has no close callback and leaves other clients untouched. */
    rt_err_t result = adc ? rt_device_close(adc) : RT_EOK;
    rt_base_t level = rt_hw_interrupt_disable();
    /* A rejected close keeps ownership: resume reuses this reference and the
     * next suspend retries closing it instead of opening an additional one. */
    if (result == RT_EOK) adc = RT_NULL;
    adc_release_result = result == -RT_EBUSY ? -RT_ERROR : result;
    rt_hw_interrupt_enable(level);
    return adc_release_result;
}

static void update_low_battery_guard(const battery_snapshot_t *snap, bool sampled_voltage)
{
    bool notify = false;
    rt_base_t level = rt_hw_interrupt_disable();
    if (snap->charge_valid && snap->usb_present)
    {
        low_voltage_streak = 0;
        low_shutdown_req = false;
    }
    else if (sampled_voltage && snap->voltage_valid && snap->charge_valid &&
             !snap->usb_present && snap->voltage_mv >= BATTERY_VALID_MIN_MV &&
             snap->voltage_mv <= BATTERY_VALID_MAX_MV)
    {
        if (snap->voltage_mv <= BATTERY_LOW_SHUTDOWN_MV)
        {
            if (low_voltage_streak < 255u) ++low_voltage_streak;
            unsigned need = snap->voltage_mv <= BATTERY_LOW_FAST_MV ?
                BATTERY_LOW_FAST_CONFIRM_COUNT : BATTERY_LOW_CONFIRM_COUNT;
            if (low_voltage_streak >= need && !low_shutdown_req)
            {
                low_shutdown_req = true;
                notify = true;
            }
        }
        else if (snap->voltage_mv >= BATTERY_LOW_RECOVER_MV)
        {
            low_voltage_streak = 0;
            low_shutdown_req = false;
        }
    }
    unsigned streak = low_voltage_streak;
    rt_hw_interrupt_enable(level);
    if (notify)
    {
        LOG_W("continuous low battery %lu mV (streak=%u, unplugged); requesting shutdown",
              (unsigned long)snap->voltage_mv, streak);
        ui_app_status_changed();
    }
}

static void sample(bool sample_voltage)
{
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    ++status_samples;
    if (sample_voltage) ++voltage_samples;
#endif
    battery_snapshot_t next;
    battery_get_snapshot(&next);
    next.charge_valid = false;
    bool simulated = false;
    rt_uint32_t sim_raw = 0;
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        if (sim_active)
        {
            simulated = true;
            next.usb_present = sim_usb_present;
            next.charging = sim_usb_present;
            next.charge_valid = true;
            sim_raw = sim_voltage_mv * 10u;
        }
        rt_hw_interrupt_enable(level);
    }
#endif
#ifdef BSP_USING_CHARGER
    if (!simulated && epd_charge_ready())
    {
        uint8_t detected = 0, charging = 0;
        rt_charge_err_t detect_result = rt_charge_get_detect_status(&detected);
        rt_charge_err_t charge_result = rt_charge_get_status(&charging);
        if (detect_result == RT_CHARGE_EOK && charge_result == RT_CHARGE_EOK)
        {
            next.usb_present = detected != 0;
            next.charging = next.usb_present && charging != 0;
            next.charge_valid = true;
        }
    }
#endif
    if (!next.charge_valid) next.percentage_valid = false;
    if (!sample_voltage)
    {
        /* Status polling preserves the last measurement; only fresh voltage
         * samples advance the SDK's voltage and percentage filters. */
        update_low_battery_guard(&next, false);
        publish(&next);
        return;
    }
    next.voltage_valid = false;
    next.percentage_valid = false;
    rt_uint32_t voltage = 0;
    if (simulated)
    {
        voltage = sim_raw;
        next.voltage_mv = voltage / 10u;
        next.voltage_valid = true;
        next.last_success_tick = rt_tick_get();
    }
    else if (adc && rt_device_read(adc, BATTERY_ADC_CHANNEL, &voltage, sizeof(voltage)) ==
                    sizeof(voltage))
    {
        next.voltage_mv = voltage / 10u;
        next.voltage_valid = true;
        next.last_success_tick = rt_tick_get();
    }
#if defined(BSP_USING_CHARGER) && defined(USING_BATTERY_CALCULATOR)
    if (calculator_ready && next.voltage_valid && next.charge_valid)
    {
        /* The unmodified SDK reference tables use 0.1 mV (41808 = 4180.8 mV).
         * Pass the ADC value in that same unit; only the snapshot uses mV. */
        uint32_t errors = epd_charge_error_sequence();
        battery_calculator_t candidate = calculator;
        int percentage = battery_calculator_get_percent(&candidate, voltage);
        if (epd_charge_error_sequence() == errors)
        {
            /* Hardware charge-complete: USB present, charger IC terminated
             * (STAT1 high -> !charging), and terminal voltage confirms full. */
            if (next.usb_present && !next.charging && next.voltage_mv >= 4100u)
            {
                percentage = 100;
                candidate.last_percent = 100;
            }
            calculator = candidate;
            next.percentage = percentage;
            next.percentage_valid = true;
        }
        else
        {
            next.charge_valid = false;
        }
    }
#endif
    update_low_battery_guard(&next, true);
    publish(&next);
}

static void battery_worker(void *parameter)
{
    (void)parameter;
    const rt_tick_t poll_period = rt_tick_from_millisecond(BATTERY_STATUS_FALLBACK_MS);
    rt_tick_t last_voltage_attempt = 0, last_status_attempt = 0;
    bool first_sample = true;
    bool parked = false;
    rt_err_t release_result = RT_EOK;
    for (;;)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        bool stop = stopping;
        bool held = sleep_hold;
        bool refresh = refresh_requested;
        bool edge = charge_changed;
        refresh_requested = charge_changed = false;
        rt_hw_interrupt_enable(level);
        if (stop) break;
        if (held)
        {
            /* Resume followed immediately by suspend is a new close attempt,
             * even if the worker never observed the intervening awake state. */
            if (!parked || refresh) release_result = release_adc();
            parked = true;
            first_sample = true;
            level = rt_hw_interrupt_disable();
            if (sleep_hold) sleep_result = release_result;
            bool wait = sleep_hold && !stopping;
            rt_hw_interrupt_enable(level);
            if (wait) rt_sem_take(&wakeup, RT_WAITING_FOREVER);
            continue;
        }
        parked = false;
        if (refresh) first_sample = true;
        battery_snapshot_t previous;
        battery_get_snapshot(&previous);
        uint32_t idle_period_ms = (previous.voltage_valid && previous.voltage_mv > BATTERY_HEALTHY_MV) ?
            BATTERY_HEALTHY_VOLTAGE_PERIOD_MS : BATTERY_IDLE_VOLTAGE_PERIOD_MS;
        rt_tick_t voltage_period = rt_tick_from_millisecond(previous.usb_present ?
            BATTERY_USB_VOLTAGE_PERIOD_MS : idle_period_ms);
        {
            rt_base_t slevel = rt_hw_interrupt_disable();
            bool fast_recheck = low_voltage_streak > 0u && !low_shutdown_req && !previous.usb_present;
            rt_hw_interrupt_enable(slevel);
            if (fast_recheck) voltage_period = rt_tick_from_millisecond(BATTERY_LOW_RECHECK_MS);
        }
        rt_tick_t started = rt_tick_get();
        rt_tick_t voltage_age = started - last_voltage_attempt;
        rt_tick_t status_age = started - last_status_attempt;
        bool poll_status = !charge_irq_available || !previous.charge_valid;
        bool sample_voltage = first_sample || voltage_age >= voltage_period;
        if (!sample_voltage && !edge && (!poll_status || status_age < poll_period))
        {
            /* A stale wake token must not create an extra status/ADC sample. */
            rt_tick_t delay = voltage_period - voltage_age;
            if (poll_status && poll_period - status_age < delay) delay = poll_period - status_age;
            rt_sem_take(&wakeup, (rt_int32_t)delay);
            continue;
        }
        if (first_sample && !adc) acquire_adc();
        last_status_attempt = started;
        if (sample_voltage)
        {
            last_voltage_attempt = started;
            first_sample = false;
        }
        sample(sample_voltage);
    }
    if (!parked || adc) release_result = release_adc();
    rt_base_t level = rt_hw_interrupt_disable();
    if (sleep_hold) sleep_result = release_result;
    rt_hw_interrupt_enable(level);
}

void battery_init(void)
{
    if (!lock_ready || rt_mutex_take(&lifecycle_lock, RT_WAITING_FOREVER) != RT_EOK)
        return;
    epd_shared_service_guard_t guard = {0};
    if (active) goto done;
    if (!epd_shared_service_enter(&guard)) goto done;
    rt_base_t level = rt_hw_interrupt_disable();
    initializing = true;
    stopping = false;
    if (sleep_hold) sleep_result = -RT_EBUSY;
    rt_hw_interrupt_enable(level);
    battery_snapshot_t initial = {0};
    initial.percentage = -1;
    publish(&initial);
    battery_set_low_power_state(0);
#if defined(BSP_USING_CHARGER) && defined(USING_BATTERY_CALCULATOR)
    calculator_config = (battery_calculator_config_t) {
        .charging_table = charging_curve_table,
        .charging_table_size = charging_curve_table_size,
        .discharging_table = discharge_curve_table,
        .discharging_table_size = discharge_curve_table_size,
        .charge_filter_threshold = 50, /* 5 mV in the SDK table's 0.1 mV unit. */
        .discharge_filter_threshold = 50,
        .filter_count = 3, /* Confirm large changes over three 10-second samples. */
        .secondary_filter_enabled = true,
        /* 0.9^10 ~= 0.35: retain the one-second filter's decay time. */
        .secondary_filter_weight_pre = 35,
        .secondary_filter_weight_cur = 65,
    };
    calculator_ready = charging_curve_table_size && discharge_curve_table_size &&
        battery_calculator_init(&calculator, &calculator_config) == BATTERY_CALC_SUCCESS;
#endif
    if (rt_sem_init(&wakeup, "batwake", 0, RT_IPC_FLAG_FIFO) != RT_EOK) goto done;
#ifdef BSP_USING_CHARGER
    charge_irq_available = epd_charge_listen(charge_edge, RT_NULL);
#endif
    if (rt_thread_init(&worker, "battery", battery_worker, RT_NULL,
                       worker_stack, sizeof(worker_stack), BATTERY_THREAD_PRIORITY, 10) != RT_EOK)
        goto failed;
    initial.running = true;
    publish(&initial);
    level = rt_hw_interrupt_disable();
    active = true;
    rt_hw_interrupt_enable(level);
    if (rt_thread_startup(&worker) != RT_EOK)
    {
        level = rt_hw_interrupt_disable();
        active = false;
        rt_hw_interrupt_enable(level);
        rt_thread_detach(&worker);
        initial.running = false;
        publish(&initial);
        goto failed;
    }
    goto done;
failed:
    rt_sem_detach(&wakeup);
done:
    if (guard.active) epd_shared_service_leave(&guard);
    {
        rt_base_t saved = rt_hw_interrupt_disable();
        initializing = false;
        if (!active && sleep_hold) sleep_result = adc_release_result;
        rt_hw_interrupt_enable(saved);
    }
    rt_mutex_release(&lifecycle_lock);
}

void battery_stop(void)
{
    if (!lock_ready || rt_mutex_take(&lifecycle_lock, RT_WAITING_FOREVER) != RT_EOK)
        return;
    if (active)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        stopping = true;
        rt_hw_interrupt_enable(level);
        rt_sem_release(&wakeup);
        /* This static thread has no cleanup callback. RT_THREAD_CLOSE becomes
         * observable only after RT-Thread detaches it in rt_thread_exit(). */
        for (;;)
        {
            level = rt_hw_interrupt_disable();
            bool exited = (worker.stat & RT_THREAD_STAT_MASK) == RT_THREAD_CLOSE;
            rt_hw_interrupt_enable(level);
            if (exited) break;
            rt_thread_mdelay(1);
        }
        level = rt_hw_interrupt_disable();
        active = false;
        if (sleep_hold) sleep_result = adc_release_result;
        rt_hw_interrupt_enable(level);
        rt_sem_detach(&wakeup);
        battery_snapshot_t stopped;
        battery_get_snapshot(&stopped);
        stopped.running = false;
        stopped.voltage_valid = false;
        stopped.charge_valid = false;
        stopped.percentage_valid = false;
        publish(&stopped);
    }
    rt_mutex_release(&lifecycle_lock);
}

float battery_get_voltage(void)
{
    battery_snapshot_t value;
    battery_get_snapshot(&value);
    return value.voltage_valid ? (float)value.voltage_mv : 0.0f;
}

int battery_get_percentage(void)
{
    battery_snapshot_t value;
    battery_get_snapshot(&value);
    return value.percentage_valid ? value.percentage : -1;
}

bool battery_is_charging(void)
{
    battery_snapshot_t value;
    battery_get_snapshot(&value);
    return value.charge_valid && value.charging;
}

uint8_t battery_get_low_power_state(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    uint8_t value = low_power;
    rt_hw_interrupt_enable(level);
    return value;
}

void battery_set_low_power_state(uint8_t value)
{
    rt_base_t level = rt_hw_interrupt_disable();
    low_power = value;
    rt_hw_interrupt_enable(level);
}

bool battery_low_shutdown_requested(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool req = low_shutdown_req;
    rt_hw_interrupt_enable(level);
    return req;
}

static bool probe_usb_present(void)
{
#ifdef BSP_USING_CHARGER
    if (epd_charge_ready())
    {
        uint8_t detected = 0;
        if (rt_charge_get_detect_status(&detected) == RT_CHARGE_EOK)
            return detected != 0;
    }
#endif
    return rt_pin_read(EPD_USB_DETECT_PIN) == PIN_HIGH;
}

bool battery_probe_critical_low(uint32_t *out_mv, bool *out_usb)
{
    if (out_mv) *out_mv = 0u;
    if (out_usb) *out_usb = false;
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        bool sim = sim_active;
        bool sim_usb = sim_usb_present;
        uint32_t sim_mv = sim_voltage_mv;
        rt_hw_interrupt_enable(level);
        if (sim)
        {
            if (out_usb) *out_usb = sim_usb;
            if (out_mv) *out_mv = sim_mv;
            return !sim_usb && sim_mv >= BATTERY_VALID_MIN_MV &&
                   sim_mv < BATTERY_CRITICAL_BOOT_MV;
        }
    }
#endif
    bool usb = probe_usb_present();
    if (out_usb) *out_usb = usb;
    if (usb) return false;

    rt_device_t probe_adc = rt_device_find("bat1");
    if (!probe_adc || rt_device_open(probe_adc, RT_DEVICE_OFLAG_RDONLY) != RT_EOK)
        return false;
    uint32_t samples[3] = {0, 0, 0};
    unsigned valid = 0u;
    for (unsigned i = 0u; i < 3u; ++i)
    {
        rt_uint32_t raw = 0;
        if (rt_device_read(probe_adc, BATTERY_ADC_CHANNEL, &raw, sizeof(raw)) == sizeof(raw))
        {
            uint32_t mv = raw / 10u;
            if (mv >= BATTERY_VALID_MIN_MV && mv <= BATTERY_VALID_MAX_MV)
                samples[valid++] = mv;
        }
        if (i + 1u < 3u) rt_thread_mdelay(2);
    }
    (void)rt_device_close(probe_adc);
    if (valid == 0u) return false;

    uint32_t mv = samples[0];
    if (valid == 2u)
        mv = (samples[0] + samples[1]) / 2u;
    else if (valid == 3u)
    {
        if (samples[0] > samples[1]) { uint32_t t = samples[0]; samples[0] = samples[1]; samples[1] = t; }
        if (samples[1] > samples[2]) { uint32_t t = samples[1]; samples[1] = samples[2]; samples[2] = t; }
        if (samples[0] > samples[1]) { uint32_t t = samples[0]; samples[0] = samples[1]; samples[1] = t; }
        mv = samples[1];
    }
    if (out_mv) *out_mv = mv;
    /* Re-check USB_DET in case cable was plugged during the 4 ms ADC window. */
    usb = probe_usb_present();
    if (out_usb) *out_usb = usb;
    return !usb && mv < BATTERY_CRITICAL_BOOT_MV;
}

