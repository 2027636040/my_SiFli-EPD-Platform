/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_PANEL_PM_H
#define EPD_PANEL_PM_H
#include <stdbool.h>
#include <stdint.h>

/* Passive cumulative panel refresh statistics (zero overhead). */
void epd_panel_get_stats(uint32_t *full_count, uint32_t *partial_count, uint32_t *error_count);

/* Nonblocking read-only snapshot; false while the power mutex is owned,
 * a refresh is active, power-up is pending, or panel rails remain powered.
 * The caller must also drain the SDK LCD queue and stop new submissions. */
bool epd_panel_idle(void);

/* Result of the last complete frame, including all chunks and rail discharge.
 * Read only after stopping submissions and draining the SDK and panel queues. */
bool epd_panel_last_frame_succeeded(void);

/* Mark the controller for restoration before the next scan. Safe in the PM
 * notification with interrupts masked; hardware access runs in lcd_task. */
void epd_panel_resume(void);

/* Drop TPS65185 from 150 uA STANDBY_HOT into 10 uA COLD_SLEEP before entering
 * system DEEP sleep or foreground standby. Non-blocking when rails are idle. */
void epd_panel_sleep(void);

/* True while the panel driver holds a lowered HCLK for an active EPD scan or
 * rail discharge; UI clock restores must not bump HCLK mid-scan. */
bool epd_panel_clock_owned(void);
#endif
