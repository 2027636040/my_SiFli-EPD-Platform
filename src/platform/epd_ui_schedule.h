#ifndef EPD_UI_SCHEDULE_H
#define EPD_UI_SCHEDULE_H

#include <rtthread.h>
#include <stdint.h>

/* Apply after LVGL has created its workers and before the UI event loop. */
rt_err_t epd_ui_schedule_start(void);
/* Sync event-driven app_fwk scheduling before running LVGL timers. */
void epd_ui_schedule_poll(void);
uint32_t epd_ui_schedule_next_delay(void);

#endif
