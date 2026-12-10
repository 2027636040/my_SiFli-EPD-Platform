/**
 * @file board_service.h
 * @brief 板级服务（纯 C）：文件系统挂载、SD 卡电源、开关机流程
 *
 * 由原 Board/SF32Paper C++ 类抽取而来，去掉多板卡抽象层。
 */
#ifndef __BOARD_SERVICE_H__
#define __BOARD_SERVICE_H__

#include <rtthread.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 开机流程：处理唤醒来源（冷启动/休眠唤醒）
 */
void board_power_up(void);

/**
 * @brief Early boot low-battery lockout before EPD/TPS65185 initialization.
 *
 * If unplugged and VBAT < BATTERY_CRITICAL_BOOT_MV (3.40 V), enters PMU
 * Hibernate directly without powering or refreshing the e-ink panel.
 */
void board_boot_low_battery_guard(void);

/**
 * @brief Early boot 5-second power-key hold guard before EPD/LVGL init.
 *
 * When waking from Hibernate/Shutdown via the shared PA34 key line, verifies
 * via ADC that KEY1 (Power) is held continuously for 5 seconds; accidental
 * taps, early releases, or KEY2/KEY3 wakes return directly to Hibernate.
 * Software restarts, DFU reboots, watchdog resets, and cold POR bypass it.
 */
void board_boot_power_key_guard(void);

/**
 * @brief Mount internal Flash at /flash and start asynchronous SD card management.
 */
void board_start_filesystem(void);

typedef enum
{
    BOARD_POWER_ERROR_NONE = 0,
    BOARD_POWER_ERROR_SAVE,     /* Persistence barrier is pending or failed; services remain running. */
    BOARD_POWER_ERROR_BUSY,     /* Installer, card transition or a writable file is still active. */
    BOARD_POWER_ERROR_START,    /* Finalization thread could not be created/started. */
    BOARD_POWER_ERROR_WAKEUP,   /* SDK could not configure the power-key wake source. */
    BOARD_POWER_ERROR_RETURNED, /* Reset/shutdown returned without terminating execution. */
    BOARD_POWER_ERROR_FRONTLIGHT, /* Frontlight could not confirm zero output. */
    BOARD_POWER_ERROR_DISPLAY,  /* Shutdown wallpaper could not be prepared/refreshed. */
    BOARD_POWER_ERROR_TOUCH,    /* Touch controller could not stop scanning. */
    BOARD_POWER_ERROR_STORAGE,  /* TF card could not be safely unmounted and powered down. */
    BOARD_POWER_ERROR_PERIPHERALS,
    BOARD_POWER_WAIT_INSTALLER,
    BOARD_POWER_WAIT_CARD_READER,
    BOARD_POWER_WAIT_RESET,
    BOARD_POWER_WAIT_KEY,
    BOARD_POWER_WAIT_COMPUTE,
    BOARD_POWER_WAIT_DMA,
    BOARD_POWER_WAIT_LCPU,
} board_power_error_t;

/* UI thread: accept a shutdown (false) or restart (true) request. No I/O here.
 * False means busy/rejected; an accepted request can still fail during process.
 * While pending, block new application/installer actions and background discovery.
 * Keep the UI event loop alive; do not wait for a worker or a thread to exit. */
bool board_power_request(bool restart);
/* UI thread: enqueue an automatic low-battery shutdown.
 * skip_display=false shows the "Low battery, please charge" prompt page before
 * Hibernate; skip_display=true enters Hibernate without boosting/refreshing
 * the panel (used when waking from sleep at critical voltage < 3.40 V). */
bool board_power_request_low_battery(bool skip_display);
bool board_power_shutdown_low_battery(void);
bool board_power_shutdown_skip_display(void);

/* UI thread, after LVGL drawing has completed. Flush first, then reuse the
 * catalog's cooperative page/service release. The final storage barrier and
 * SDK power operation run on a worker. The new EPD board waits for the real
 * shutdown wallpaper's full refresh, panel/rail completion and zero frontlight
 * output, then enters Hibernate. Restart does not display the wallpaper.
 * No forced stop or timeout power-cut.
 * A SAVE error has not stopped any application; normal operation can resume. */
void board_power_process(void);
bool board_power_pending(void);
bool board_power_shutdown_pending(void);
/* Sticky until the next accepted request; display an error when pending is false. */
board_power_error_t board_power_error(void);

/** Legacy entry: enqueue shutdown; the UI must continue board_power_process(). */
void board_prepare_to_sleep(void);

#ifdef __cplusplus
}
#endif

#endif /* __BOARD_SERVICE_H__ */
