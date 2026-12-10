/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_BOARD_PM_H
#define EPD_BOARD_PM_H

#include <stdbool.h>
#include <rtthread.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Idempotent. Call after SDK component initialization, before buttons_init.
 * available() stays false until the PA34 raw IRQ registration is chained;
 * initialization/registration failure leaves DEEP disabled. Unsupported
 * boards remain unavailable. No separate buttons hook is required. */
void board_pm_init(void);
bool board_pm_available(void);

/* UI thread, after stopping submissions and closing the frontlight.
 * true: commit only after the LCD queue, scan and rail discharge are idle and
 * PA34 is released. Failure restores the ordinary policy and returns false.
 * false: restore the ordinary policy and attempt touch recovery. True reports
 * policy restoration; board_pm_touch_resume_result() retains touch failures.
 * Call with interrupts and scheduling enabled; touch I2C/reset may block.
 * The caller owns the input/work synchronization boundary around this call.
 * This selects SDK policy; it does not put the CPU to sleep or release apps. */
bool board_pm_set_system_sleep(bool enabled);
/* Restore normal PM policy during a silent critical-low-battery shutdown
 * without re-powering the touch controller. */
bool board_pm_exit_sleep_for_shutdown(void);
/* Select DEEP only for the current foreground event wait. Does not park the
 * UI or peripherals; the caller restores the active policy after the wait. */
bool board_pm_set_foreground_standby(bool enabled);
/* Select DEEP during foreground idle while touch stays powered in polling mode. */
bool board_pm_set_touch_poll_standby(bool enabled);
/* True when periodic DEEP touch-poll standby is enabled for this build/mode. */
bool board_pm_touch_poll_standby_enabled(void);
/* Snapshot of non-AON hot-plug pins (USB/TF detect) for periodic DEEP polling. */
uint32_t board_pm_non_aon_snapshot(void);
/* Drop panel PMIC from hot standby to cold sleep when display is idle. */
void board_pm_panel_sleep(void);
/* True while an active EPD scan owns lowered HCLK (do not bump mid-scan). */
bool board_pm_panel_clock_owned(void);
/* Ensure the SDMMC2 TF clock is running before an explicit host/card access. */
void board_pm_tf_clock_ensure_running(void);
/* Clear parked-clock state when the TF slot is powered down. */
void board_pm_tf_clock_reset(void);
/* UI thread: resume error clears only after verified active touch, including
 * framework close/reopen recovery. A failed touch does not block services. */
rt_err_t board_pm_touch_resume_result(void);

/* Nonblocking snapshots. Stop new draws before using display_idle as a barrier.
 * The key level is the shared physical line, independent of ADC identification. */
bool board_pm_display_idle(void);
/* Read the previous complete frame result only after stopping new submissions
 * and observing board_pm_display_idle() == true. */
bool board_pm_display_succeeded(void);
bool board_pm_key_pressed(void);
/* Tick captured at the PA34 physical rising edge before debounce/ADC latency. */
bool board_pm_key_press_tick(rt_tick_t *tick);

typedef struct
{
    uint64_t deep_sleep_ms;
    uint32_t deep_returns;
    uint32_t foreground_returns;
    uint32_t touch_poll_returns;
    uint32_t timer_wakes;
} board_pm_stats_t;
void board_pm_get_stats(board_pm_stats_t *out);

#ifdef __cplusplus
}
#endif
#endif
