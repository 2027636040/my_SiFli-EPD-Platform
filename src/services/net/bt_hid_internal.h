/**
 * @file bt_hid_internal.h
 * @brief Internal platform lifecycle hooks for the BLE HID remote service.
 */
#ifndef __BT_HID_INTERNAL_H__
#define __BT_HID_INTERNAL_H__

#include <rtthread.h>
#include <stdbool.h>
#include "platform/epd_memory_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Defined in bt_pan.c: true when Bluetooth stack is initialized, enabled, and unpaused. */
bool btpan_is_bluetooth_allowed(void);

/** Defined in bt_pan.c: true when no BLE advertising/scan/initiating or BLE ACL link is active. */
bool btpan_ble_is_quiet(void);

/** Called by app_module.c when a dynamic application owner is closing/unloading. */
void bt_hid_platform_owner_closed(epd_memory_owner_t owner);

/** Called by bt_pan.c when user disables Bluetooth or initiates network reset. */
void bt_hid_platform_force_stop(void);

/**
 * Asynchronous sleep/shutdown quiescence called by epd_power.c BEFORE btpan_suspend().
 * Stops BLE HID advertising and disconnects any active BLE HID link.
 */
rt_err_t bt_hid_platform_suspend(void);

/** RT_EOK once BLE HID advertising and links are fully stopped; -RT_EBUSY while draining. */
rt_err_t bt_hid_platform_suspend_result(void);

/** Called by epd_power.c AFTER btpan_resume() completes. */
void bt_hid_platform_resume(void);

#ifdef __cplusplus
}
#endif

#endif /* __BT_HID_INTERNAL_H__ */
