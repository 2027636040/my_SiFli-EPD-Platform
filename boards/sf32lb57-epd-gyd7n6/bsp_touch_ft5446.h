/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_BSP_TOUCH_FT5446_H
#define EPD_BSP_TOUCH_FT5446_H

#include <stdbool.h>
#include <rtthread.h>

/* Nonblocking snapshot after verified configuration and IRQ enable. */
bool bsp_touch_ft5446_active(void);

/* Switch between active trigger-IRQ mode (G_MODE=1) and low-power level-held
 * polling standby (G_MODE=0, IRQ masked). Call from thread context with IRQs
 * enabled while HCPU is in active run mode so I2C runs at full speed. */
rt_err_t bsp_touch_ft5446_set_poll_standby(bool enabled, bool notify_contact);
/* Nonblocking snapshot of whether touch is parked in G_MODE=0 poll standby. */
bool bsp_touch_ft5446_in_poll_standby(void);
/* Lock-free, zero-I2C check of CTP_INT (PA02) during G_MODE=0 poll standby. */
bool bsp_touch_ft5446_poll_contact(void);

#endif
