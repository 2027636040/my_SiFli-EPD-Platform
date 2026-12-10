/* SPDX-License-Identifier: Apache-2.0 */
#include "board_pm.h"
#include <rtthread.h>
#include <rtdevice.h>
#include <rthw.h>
#include "board.h"
#include "mem_section.h"
#include <string.h>

#if defined(BSP_USING_PM) && defined(PM_DEEP_ENABLE)
#include "bf0_pm.h"
#include "bf0_hal_aon.h"
#include <drivers/pin.h>
#include "drv_gpio.h"
#include "drv_lcd.h"
#include "epd_panel_pm.h"
#include "bsp_touch_pm.h"
#include "bsp_touch_ft5446.h"
#include "platform/epd_power.h"
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>
#endif
#if defined(BSP_USING_SDMMC2) && defined(PKG_USING_EPD_SDCARD)
#include <drivers/mmcsd_core.h>
#include "sdcard_sdio_bridge.h"
static struct rt_mmcsd_host *tf_host;
static const struct rt_mmcsd_host_ops *sdk_tf_ops;
static struct rt_mmcsd_host_ops board_tf_ops;
static bool tf_clock_parked, tf_clock_eligible;
static uint32_t tf_clock_parks, tf_clock_resumes;

static void board_tf_unpark_locked(bool *was_parked)
{
    bool parked = tf_clock_parked;
    if (parked)
    {
        CLEAR_BIT(hwp_sdmmc2->CLKCR, SD_CLKCR_STOP_CLK);
        tf_clock_parked = false;
        ++tf_clock_resumes;
    }
    if (was_parked) *was_parked = parked;
}

void board_pm_tf_clock_ensure_running(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool was_parked = false;
    board_tf_unpark_locked(&was_parked);
    rt_hw_interrupt_enable(level);
    /* Allow >= 8 SD clock cycles after un-gating before sending the next CMD. */
    if (was_parked) HAL_Delay_us(20);
}

void board_pm_tf_clock_reset(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    tf_clock_parked = false;
    rt_hw_interrupt_enable(level);
}

static void board_tf_request(struct rt_mmcsd_host *host, struct rt_mmcsd_req *req)
{
    board_pm_tf_clock_ensure_running();
    sdk_tf_ops->request(host, req);
}

static void board_tf_set_iocfg(struct rt_mmcsd_host *host, struct rt_mmcsd_io_cfg *io_cfg)
{
    if (io_cfg && io_cfg->clock) board_pm_tf_clock_ensure_running();
    else board_pm_tf_clock_reset();
    sdk_tf_ops->set_iocfg(host, io_cfg);
}

static bool board_tf_attach_ops_locked(struct rt_mmcsd_host *host)
{
    if (!host || !host->ops || !host->ops->request || !host->ops->set_iocfg) return false;
    if (host->ops == &board_tf_ops) return true;
    if (sdk_tf_ops && sdk_tf_ops != host->ops) return false;
    sdk_tf_ops = host->ops;
    board_tf_ops = *sdk_tf_ops;
    board_tf_ops.request = board_tf_request;
    board_tf_ops.set_iocfg = board_tf_set_iocfg;
    host->ops = &board_tf_ops;
    return true;
}
#else
void board_pm_tf_clock_ensure_running(void) {}
void board_pm_tf_clock_reset(void) {}
#endif

/* low_power_init uses this weak SDK policy before board_pm_init runs.
 * Keep boot safe even when initialization fails. The SDK still owns WFE/WFI,
 * device suspend/resume, RAM retention and tick compensation. */
const pm_policy_t pm_policy[] = {{30, PM_SLEEP_MODE_IDLE}};
/* Policy thresholds are milliseconds. Fit inside the 8 ms pointer poll and
 * 20 ms UI wait cap; 2 ms matches the SDK's two-tick tickless floor at 1 kHz.
 * Shorter deadlines and NONE/IDLE requests still keep the CPU in IDLE. */
#ifdef EPD_TEST_DEBUG
/* LIGHT masks UART interrupts on SF32LB57. Keep ordinary test interactions
 * in IDLE so the first console command can be received without a wake aid. */
static const pm_policy_t normal_policy[] = {{2, PM_SLEEP_MODE_IDLE}};
#else
static const pm_policy_t normal_policy[] = {{2, PM_SLEEP_MODE_LIGHT}};
#endif
static const pm_policy_t sleep_policy[] = {{30, PM_SLEEP_MODE_DEEP}};
static bool initialized;
static bool system_sleep, foreground_standby, touch_poll_standby;
static bool deep_attempt;
static uint32_t foreground_returns, touch_poll_returns;
static uint32_t deep_returns, timer_wakes, wake_bits;
static uint32_t sd_clock_seen;
static rt_tick_t sleep_started;
L2_RET_BSS_SECT_BEGIN(board_pm_tele)
static uint64_t total_deep_sleep_ticks L2_RET_BSS_SECT(board_pm_tele);
static rt_tick_t standby_started L2_RET_BSS_SECT(board_pm_tele);
static uint32_t total_deep_returns L2_RET_BSS_SECT(board_pm_tele);
L2_RET_BSS_SECT_END
static bool pm_tele_zeroed;
static rt_err_t touch_resume_result;
static uint32_t key_wsr_mask;
static const struct rt_pin_ops *sdk_pin_ops;
static struct rt_pin_ops board_pin_ops;
static void (*key_irq_handler)(void *);
static void *key_irq_args;
static rt_uint32_t key_irq_mode;
static volatile rt_tick_t key_press_tick;
static volatile bool key_press_valid;

static void record_key_edge(void)
{
    if (board_pm_key_pressed())
    {
        if (!key_press_valid)
        {
            key_press_tick = rt_tick_get();
            key_press_valid = true;
        }
    }
    else
    {
        key_press_valid = false;
    }
}

static void board_key_irq(void *args)
{
    (void)args;
    /* GPIO dispatch has already cleared WSR. Even an already-released short
     * pulse must reach the coordinator before SDK debounce/ADC sampling.
     * Keep both edges: the coordinator consumes the whole wake gesture, and
     * the original handler still needs the release to finish its state. */
    record_key_edge();
    (void)epd_power_key_wakeup();
    if (key_irq_handler) key_irq_handler(key_irq_args);
}

static rt_err_t board_pin_attach_irq(struct rt_device *device, rt_int32_t pin,
                                    rt_uint32_t mode, void (*handler)(void *), void *args)
{
    if (pin != BSP_KEY1_PIN || !handler)
        return sdk_pin_ops->pin_attach_irq(device, pin, mode, handler, args);

    rt_base_t level = rt_hw_interrupt_disable();
    rt_err_t result;
    if (key_irq_handler && (key_irq_handler != handler || key_irq_args != args || key_irq_mode != mode))
        result = RT_EBUSY; /* Preserve this SDK's positive attach-error convention. */
    else
    {
        result = sdk_pin_ops->pin_attach_irq(device, pin, mode, board_key_irq, RT_NULL);
        if (result == RT_EOK)
        {
            key_irq_handler = handler;
            key_irq_args = args;
            key_irq_mode = mode;
        }
    }
    rt_hw_interrupt_enable(level);
    return result;
}

static rt_err_t board_pin_detach_irq(struct rt_device *device, rt_int32_t pin)
{
    if (pin != BSP_KEY1_PIN) return sdk_pin_ops->pin_detach_irq(device, pin);
    rt_base_t level = rt_hw_interrupt_disable();
    rt_err_t result = sdk_pin_ops->pin_detach_irq(device, pin);
    if (pin == BSP_KEY1_PIN && result == RT_EOK)
    {
        key_irq_handler = RT_NULL;
        key_irq_args = RT_NULL;
        if (initialized)
        {
            rt_pm_policy_register(1, normal_policy);
            system_sleep = foreground_standby = touch_poll_standby = false;
            /* Touch restoration can use I2C; defer it to the UI thread. */
            (void)epd_power_key_wakeup();
        }
    }
    rt_hw_interrupt_enable(level);
    return result;
}

static void capture_key_wakeup(void)
{
    if (initialized && (HAL_HPAON_GET_WSR() & key_wsr_mask))
    {
        record_key_edge();
        (void)epd_power_key_wakeup();
    }
}

static void board_pm_notify(uint8_t event, uint8_t mode, void *data)
{
    (void)data;
    bool entering = event == RT_PM_ENTER_SLEEP;
    deep_attempt = entering && (system_sleep || foreground_standby || touch_poll_standby) &&
                   mode == PM_SLEEP_MODE_DEEP;
#if defined(BSP_USING_SDMMC2) && defined(PKG_USING_EPD_SDCARD)
    tf_clock_eligible = entering && (mode == PM_SLEEP_MODE_LIGHT || mode == PM_SLEEP_MODE_DEEP);
#endif
    /* pm.c calls EXIT with interrupts masked, before GPIO1_IRQHandler clears
     * PMUC PIN WSR. SF57 HAL_HPAON_GET_WSR includes those PMUC bits. */
    if (event == RT_PM_EXIT_SLEEP)
    {
        if (mode == PM_SLEEP_MODE_DEEP) epd_panel_resume();
        capture_key_wakeup();
    }
}

/* The SF57 SDK calls these hooks with IRQs masked on either side of WFI.
 * A device suspend veto never reaches them. Keep the measurement passive. */
void BSP_PowerDownCustom(int coreid, bool is_deep_sleep)
{
    (void)is_deep_sleep;
    if (coreid != CORE_ID_HCPU) return;
#if defined(BSP_USING_SDMMC2) && defined(PKG_USING_EPD_SDCARD)
    if (tf_clock_eligible && !tf_host) tf_host = sdcard_sdio_find(EPD_SDCARD_DEVICE_NAME);
    /* Keep a mounted card powered while parking SD2_CLK on demand. Only park
     * after chaining host->ops so the next SD transaction restores SD2_CLK
     * before issuing a command; waking the MCU without TF I/O keeps the clock
     * stopped so the card stays in low-power sleep instead of burning ~7 mA.
     * DAT0 low can mean internal programming even after host transfer ends. */
    if (tf_clock_eligible && tf_host && !tf_host->bus_lock.owner &&
        tf_host->io_cfg.power_mode != MMCSD_POWER_OFF && tf_host->io_cfg.clock != 0 &&
        sdcard_sdio_state(tf_host) == SDCARD_SDIO_DONE &&
        tf_host->card && tf_host->card->card_type == CARD_TYPE_SD &&
        !(hwp_sdmmc2->SR & (SD_SR_CMD_BUSY | SD_SR_DATA_BUSY)) &&
        HAL_GPIO_ReadPin(hwp_gpio1, 49) == GPIO_PIN_SET &&
        !(hwp_sdmmc2->CLKCR & SD_CLKCR_STOP_CLK) &&
        board_tf_attach_ops_locked(tf_host))
    {
        SET_BIT(hwp_sdmmc2->CLKCR, SD_CLKCR_STOP_CLK);
        tf_clock_parked = (hwp_sdmmc2->CLKCR & SD_CLKCR_STOP_CLK) != 0;
        if (tf_clock_parked) ++tf_clock_parks;
    }
#endif
    if (!deep_attempt || !system_sleep) return;
#ifdef BSP_USING_SDMMC1
    if (!(hwp_sdmmc1->CLKCR & SD_CLKCR_STOP_CLK)) sd_clock_seen |= 1u;
#endif
#ifdef BSP_USING_SDMMC2
    if (!(hwp_sdmmc2->CLKCR & SD_CLKCR_STOP_CLK)) sd_clock_seen |= 2u;
#endif
}

void BSP_PowerUpCustom(bool is_deep_sleep)
{
    (void)is_deep_sleep;
    /* SDMMC2 clock stays parked on MCU wake until an actual TF command runs
     * via board_tf_request/board_tf_set_iocfg -> board_pm_tf_clock_ensure_running. */
    if (!deep_attempt) return;
    if (foreground_standby || touch_poll_standby)
    {
        if (touch_poll_standby) ++touch_poll_returns;
        else ++foreground_returns;
        return;
    }
    uint32_t source = HAL_HPAON_GET_WSR();
    ++deep_returns;
    if (pm_tele_zeroed) ++total_deep_returns;
    if (source & HPSYS_AON_WSR_LPTIM1) ++timer_wakes;
    wake_bits |= source;
}

void aon_irq_handler_hook(uint32_t status)
{
    /* The SDK removed PIN bits from status; read the still-latched register.
     * GPIO dispatch remains owned by the SDK and performs the eventual clear. */
    (void)status;
    capture_key_wakeup();
}

void board_pm_init(void)
{
    if (initialized || !rt_device_find("pm")) return;
    struct rt_device_pin *pins = (struct rt_device_pin *)rt_device_find("pin");
    if (!pins || !pins->ops || !pins->ops->pin_attach_irq || !pins->ops->pin_detach_irq) return;
    rt_base_t level = rt_hw_interrupt_disable();
    int8_t pin = HAL_HPAON_QueryWakeupPin(GET_GPIO_INSTANCE(BSP_KEY1_PIN),
                                        GET_GPIOx_PIN(BSP_KEY1_PIN));
    if (pin >= 0 && pm_enable_pin_wakeup((uint8_t)pin, AON_PIN_MODE_POS_EDGE) == RT_EOK)
    {
        key_wsr_mask = 1UL << (HPSYS_AON_WSR_PIN_FIRST_POS + pin);
        /* Install before buttons_init. Keep the SDK's pin operations intact;
         * only PA34 registration is chained, not the shared GPIO1 vector.
         * Missing/failed button registration keeps available() false. */
        sdk_pin_ops = pins->ops;
        board_pin_ops = *sdk_pin_ops;
        board_pin_ops.pin_attach_irq = board_pin_attach_irq;
        board_pin_ops.pin_detach_irq = board_pin_detach_irq;
        pins->ops = &board_pin_ops;
        rt_pm_notify_set(board_pm_notify, RT_NULL);
        /* This SDK's selector ignores LIGHT request counts. Use its policy
         * API to cap ordinary idle at LIGHT; NONE/IDLE device requests still
         * veto both policies in _pm_enter_sleep. */
        rt_pm_policy_register(1, normal_policy);
        if (!pm_tele_zeroed)
        {
            total_deep_sleep_ticks = 0;
            standby_started = 0;
            total_deep_returns = 0;
            pm_tele_zeroed = true;
        }
        initialized = true;
    }
    rt_hw_interrupt_enable(level);
}

static int board_pm_auto_init(void)
{
    board_pm_init();
    return RT_EOK;
}
INIT_ENV_EXPORT(board_pm_auto_init);

bool board_pm_available(void)
{
    return initialized && key_irq_handler != RT_NULL;
}

bool board_pm_touch_poll_standby_enabled(void)
{
#ifdef EPD_TEST_DEBUG
    return false;
#else
    return initialized;
#endif
}

void board_pm_panel_sleep(void)
{
    epd_panel_sleep();
}

bool board_pm_panel_clock_owned(void)
{
    return epd_panel_clock_owned();
}

uint32_t board_pm_non_aon_snapshot(void)
{
    uint32_t bits = 0;
#ifdef EPD_USB_DETECT_PIN
    if (rt_pin_read(EPD_USB_DETECT_PIN) == PIN_HIGH) bits |= 1u;
#else
    if (rt_pin_read(6) == PIN_HIGH) bits |= 1u;
#endif
#ifdef EPD_SDCARD_DETECT_PIN
    if (rt_pin_read(EPD_SDCARD_DETECT_PIN) == PIN_HIGH) bits |= 2u;
#endif
    return bits;
}

bool board_pm_set_foreground_standby(bool enabled)
{
    if (!initialized) return false;
    rt_base_t level = rt_hw_interrupt_disable();
    if (!system_sleep && !touch_poll_standby)
    {
        /* PA02 is not an AON wake pin. Do not select DEEP with live touch. */
        bool allowed = enabled && key_irq_handler && bsp_touch_disabled() &&
                       !board_pm_key_pressed() && !(HAL_HPAON_GET_WSR() & key_wsr_mask);
#ifdef BSP_USING_SDMMC1
        allowed = allowed && rt_pin_read(8) == PIN_LOW;
#endif
        if (foreground_standby != allowed)
        {
            if (pm_tele_zeroed)
            {
                if (allowed) standby_started = rt_tick_get();
                else if (standby_started)
                {
                    total_deep_sleep_ticks += (uint32_t)(rt_tick_get() - standby_started);
                    standby_started = 0;
                }
            }
            foreground_standby = allowed;
            if (allowed) epd_panel_sleep();
            rt_pm_policy_register(1, allowed ? sleep_policy : normal_policy);
        }
    }
    bool active = foreground_standby;
    rt_hw_interrupt_enable(level);
    return active;
}

bool board_pm_set_touch_poll_standby(bool enabled)
{
    if (!initialized) return false;
    rt_base_t level = rt_hw_interrupt_disable();
    if (!system_sleep && !foreground_standby)
    {
        bool allowed = enabled && key_irq_handler &&
                       board_pm_touch_poll_standby_enabled() &&
                       bsp_touch_ft5446_in_poll_standby() &&
                       !board_pm_key_pressed() && !(HAL_HPAON_GET_WSR() & key_wsr_mask);
#ifdef BSP_USING_SDMMC1
        allowed = allowed && rt_pin_read(8) == PIN_LOW;
#endif
        if (touch_poll_standby != allowed)
        {
            if (pm_tele_zeroed)
            {
                if (allowed) standby_started = rt_tick_get();
                else if (standby_started)
                {
                    total_deep_sleep_ticks += (uint32_t)(rt_tick_get() - standby_started);
                    standby_started = 0;
                }
            }
            touch_poll_standby = allowed;
            if (allowed) epd_panel_sleep();
            rt_pm_policy_register(1, allowed ? sleep_policy : normal_policy);
        }
    }
    bool active = touch_poll_standby;
    rt_hw_interrupt_enable(level);
    return active;
}

bool board_pm_display_idle(void)
{
    rt_device_t lcd = rt_device_find("lcd");
    bool busy = true;
    if (!lcd || rt_device_control(lcd, RTGRAPHIC_CTRL_GET_BUSY, &busy) != RT_EOK || busy)
        return false;
    return epd_panel_idle();
}

bool board_pm_display_succeeded(void)
{
    return epd_panel_last_frame_succeeded();
}

rt_err_t board_pm_touch_resume_result(void)
{
    if (touch_resume_result != RT_EOK && bsp_touch_ft5446_active())
        touch_resume_result = RT_EOK;
    return touch_resume_result;
}

static void board_touch_resume(void)
{
    rt_err_t result = bsp_touch_set_sleep(false);
    if (result != RT_EOK && result != touch_resume_result)
        rt_kprintf("sleep: touch resume failed (%d); input disabled\n", result);
    touch_resume_result = result;
}

bool board_pm_exit_sleep_for_shutdown(void)
{
    if (!initialized) return false;
    rt_base_t level = rt_hw_interrupt_disable();
    rt_pm_policy_register(1, normal_policy);
    system_sleep = foreground_standby = touch_poll_standby = false;
    rt_hw_interrupt_enable(level);
    return true;
}

bool board_pm_set_system_sleep(bool enabled)
{
    if (!initialized) return false;
    if (enabled && (!board_pm_available() || !board_pm_display_idle()))
    {
        (void)board_pm_set_system_sleep(false);
        return false;
    }

    rt_base_t level = rt_hw_interrupt_disable();
    if (!enabled)
    {
        bool report = system_sleep;
        rt_tick_t sleep_dur = report ? (rt_tick_t)(rt_tick_get() - sleep_started) : 0;
        if (report && pm_tele_zeroed) total_deep_sleep_ticks += sleep_dur;
        rt_pm_policy_register(1, normal_policy);
        system_sleep = foreground_standby = touch_poll_standby = false;
        rt_hw_interrupt_enable(level);
        if (report)
            rt_kprintf("sleep: ticks=%u deep_returns=%u lptim1=%u wake_bits=0x%x sd_clk_seen=0x%x\n",
                       (unsigned)sleep_dur, deep_returns, timer_wakes, wake_bits,
                       sd_clock_seen);
        board_touch_resume();
        return true;
    }
    if (system_sleep)
    {
        rt_hw_interrupt_enable(level);
        return true;
    }
    rt_pm_policy_register(1, normal_policy);
    bool key = board_pm_key_pressed() || (HAL_HPAON_GET_WSR() & key_wsr_mask);
    bool ok = key_irq_handler != RT_NULL && !key;
    if (key) (void)epd_power_key_wakeup();
    rt_hw_interrupt_enable(level);

    /* Touch register access and reset delays require normal thread context. */
    if (ok) ok = bsp_touch_set_sleep(true) == RT_EOK;
#if defined(BSP_USING_SDMMC2) && defined(PKG_USING_EPD_SDCARD)
    if (ok) tf_host = sdcard_sdio_find(EPD_SDCARD_DEVICE_NAME);
#endif
    level = rt_hw_interrupt_disable();
    key = board_pm_key_pressed() || (HAL_HPAON_GET_WSR() & key_wsr_mask);
    if (key) (void)epd_power_key_wakeup();
    ok = ok && key_irq_handler != RT_NULL && !key;
    if (ok)
    {
        epd_panel_sleep();
        deep_returns = timer_wakes = wake_bits = sd_clock_seen = 0;
        sleep_started = rt_tick_get();
        foreground_standby = touch_poll_standby = false;
        system_sleep = true;
        rt_pm_policy_register(1, sleep_policy);
    }
    rt_hw_interrupt_enable(level);
    if (!ok) board_touch_resume();
    return ok;
}

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static void epd_pm_stats(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    uint32_t foreground = foreground_returns;
    uint32_t touch_poll = touch_poll_returns;
    unsigned tf = 0, tf_res = 0, wifi_stop = 0;
#if defined(BSP_USING_SDMMC2) && defined(PKG_USING_EPD_SDCARD)
    tf = tf_clock_parks;
    tf_res = tf_clock_resumes;
#endif
#ifdef BSP_USING_SDMMC1
    wifi_stop = (hwp_sdmmc1->CLKCR & SD_CLKCR_STOP_CLK) != 0;
#endif
    unsigned touch_disabled = bsp_touch_disabled();
    unsigned touch_supply = rt_pin_read(5) == PIN_HIGH;
    rt_hw_interrupt_enable(level);
    rt_kprintf("epd_pm %lu %lu %u/%u %u %u %u\n",
               (unsigned long)foreground, (unsigned long)touch_poll,
               tf, tf_res, wifi_stop, touch_disabled, touch_supply);
}
MSH_CMD_EXPORT(epd_pm_stats, DEEP touch_poll TF SD1 touch_disabled touch_rail);

#ifdef EPD_TEST_DEBUG
static void epd_touch_test(int argc, char **argv)
{
    if (argc != 2 || argv[1][0] < '0' || argv[1][0] > '2' || argv[1][1]) return;
    /* Exercise the supply lifecycle without saving a user preference. */
    char mode = argv[1][0];
    rt_err_t result = bsp_touch_set_enabled(mode == '1');
    epd_power_notify();
    if (result == RT_EOK && mode == '2')
    {
        /* UART cannot wake DEEP; restore by a board-side timer. */
        rt_thread_mdelay(4000);
        result = bsp_touch_set_enabled(true);
        epd_power_notify();
    }
    rt_kprintf("touch_pm %d\n", result);
}
MSH_CMD_EXPORT(epd_touch_test, Touch test);
#endif
#endif

#else
void board_pm_init(void) {}
bool board_pm_available(void) { return false; }
bool board_pm_set_system_sleep(bool enabled) { return !enabled; }
bool board_pm_exit_sleep_for_shutdown(void) { return true; }
bool board_pm_set_foreground_standby(bool enabled) { (void)enabled; return false; }
bool board_pm_set_touch_poll_standby(bool enabled) { (void)enabled; return false; }
bool board_pm_touch_poll_standby_enabled(void) { return false; }
void board_pm_panel_sleep(void) {}
bool board_pm_panel_clock_owned(void) { return false; }
uint32_t board_pm_non_aon_snapshot(void) { return 0; }
void board_pm_tf_clock_ensure_running(void) {}
void board_pm_tf_clock_reset(void) {}
rt_err_t board_pm_touch_resume_result(void) { return RT_EOK; }
bool board_pm_display_idle(void) { return false; }
bool board_pm_display_succeeded(void) { return false; }
#endif

bool board_pm_key_pressed(void)
{
#ifdef BSP_KEY1_PIN
    return rt_pin_read(BSP_KEY1_PIN) != 0;
#else
    return false;
#endif
}

bool board_pm_key_press_tick(rt_tick_t *tick)
{
#if defined(BSP_USING_PM) && defined(PM_DEEP_ENABLE)
    if (!tick) return false;
    rt_base_t level = rt_hw_interrupt_disable();
    bool valid = key_press_valid;
    if (valid) *tick = key_press_tick;
    rt_hw_interrupt_enable(level);
    return valid;
#else
    (void)tick;
    return false;
#endif
}

void board_pm_get_stats(board_pm_stats_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
#if defined(BSP_USING_PM) && defined(PM_DEEP_ENABLE)
    rt_base_t level = rt_hw_interrupt_disable();
    uint64_t ticks = pm_tele_zeroed ? total_deep_sleep_ticks : 0;
    out->deep_sleep_ms = ticks * 1000u / RT_TICK_PER_SECOND;
    out->deep_returns = pm_tele_zeroed ? total_deep_returns : deep_returns;
    out->foreground_returns = foreground_returns;
    out->touch_poll_returns = touch_poll_returns;
    out->timer_wakes = timer_wakes;
    rt_hw_interrupt_enable(level);
#endif
}
