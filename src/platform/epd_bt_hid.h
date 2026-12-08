/**
 * @file epd_bt_hid.h
 * @brief Bluetooth Low Energy HID Remote Control API (Keyboard + Consumer Control)
 *
 * Exposes the SF32LB57 EPD device as a standard Bluetooth LE HOGP (HID over GATT)
 * wireless keyboard and multimedia remote control for PCs, phones, and tablets.
 *
 * Threading & ownership:
 *  - All functions are thread-safe and may be called from LVGL UI or worker threads.
 *  - Only one owner (dynamic app or system shell) may acquire the remote at a time.
 *  - Ownership is released automatically if the owning dynamic app exits or unloads.
 *  - Key-tap helpers (`epd_bt_hid_send_key`, `epd_bt_hid_send_consumer`) are
 *    non-blocking: the press report is sent immediately and the matching release
 *    report is scheduled on the system workqueue.
 */
#ifndef __EPD_BT_HID_H__
#define __EPD_BT_HID_H__

#include <rtthread.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Maximum UTF-8 byte length (excluding NUL) for the BLE HID advertising name. */
#define EPD_BT_HID_NAME_MAX_BYTES 24u
/** Standard USB HID boot/report keyboard rollover slot count. */
#define EPD_BT_HID_MAX_KEYS 6u
/** Default tap hold duration in milliseconds when hold_ms == 0. */
#define EPD_BT_HID_DEFAULT_TAP_MS 40u
/** Minimum and maximum clamped tap hold duration in milliseconds. */
#define EPD_BT_HID_MIN_TAP_MS 10u
#define EPD_BT_HID_MAX_TAP_MS 500u

/* ==================== Keyboard Modifier Bitmask ==================== */

#define EPD_BT_HID_MOD_NONE   0x00u
#define EPD_BT_HID_MOD_LCTRL  0x01u
#define EPD_BT_HID_MOD_LSHIFT 0x02u
#define EPD_BT_HID_MOD_LALT   0x04u
#define EPD_BT_HID_MOD_LGUI   0x08u /**< Windows key / macOS Command (Left) */
#define EPD_BT_HID_MOD_RCTRL  0x10u
#define EPD_BT_HID_MOD_RSHIFT 0x20u
#define EPD_BT_HID_MOD_RALT   0x40u
#define EPD_BT_HID_MOD_RGUI   0x80u /**< Windows key / macOS Command (Right) */

/* ==================== Keyboard LED Output Bitmask ==================== */

#define EPD_BT_HID_LED_NUMLOCK    0x01u
#define EPD_BT_HID_LED_CAPSLOCK   0x02u
#define EPD_BT_HID_LED_SCROLLLOCK 0x04u

/* ==================== USB HID Keyboard Usage IDs (Page 0x07) ==================== */

#define EPD_BT_HID_KEY_NONE        0x00u
#define EPD_BT_HID_KEY_A           0x04u
#define EPD_BT_HID_KEY_B           0x05u
#define EPD_BT_HID_KEY_C           0x06u
#define EPD_BT_HID_KEY_D           0x07u
#define EPD_BT_HID_KEY_E           0x08u
#define EPD_BT_HID_KEY_F           0x09u
#define EPD_BT_HID_KEY_G           0x0Au
#define EPD_BT_HID_KEY_H           0x0Bu
#define EPD_BT_HID_KEY_I           0x0Cu
#define EPD_BT_HID_KEY_J           0x0Du
#define EPD_BT_HID_KEY_K           0x0Eu
#define EPD_BT_HID_KEY_L           0x0Fu
#define EPD_BT_HID_KEY_M           0x10u
#define EPD_BT_HID_KEY_N           0x11u
#define EPD_BT_HID_KEY_O           0x12u
#define EPD_BT_HID_KEY_P           0x13u
#define EPD_BT_HID_KEY_Q           0x14u
#define EPD_BT_HID_KEY_R           0x15u
#define EPD_BT_HID_KEY_S           0x16u
#define EPD_BT_HID_KEY_T           0x17u
#define EPD_BT_HID_KEY_U           0x18u
#define EPD_BT_HID_KEY_V           0x19u
#define EPD_BT_HID_KEY_W           0x1Au
#define EPD_BT_HID_KEY_X           0x1Bu
#define EPD_BT_HID_KEY_Y           0x1Cu
#define EPD_BT_HID_KEY_Z           0x1Du
#define EPD_BT_HID_KEY_1           0x1Eu
#define EPD_BT_HID_KEY_2           0x1Fu
#define EPD_BT_HID_KEY_3           0x20u
#define EPD_BT_HID_KEY_4           0x21u
#define EPD_BT_HID_KEY_5           0x22u
#define EPD_BT_HID_KEY_6           0x23u
#define EPD_BT_HID_KEY_7           0x24u
#define EPD_BT_HID_KEY_8           0x25u
#define EPD_BT_HID_KEY_9           0x26u
#define EPD_BT_HID_KEY_0           0x27u
#define EPD_BT_HID_KEY_ENTER       0x28u
#define EPD_BT_HID_KEY_ESC         0x29u
#define EPD_BT_HID_KEY_BACKSPACE   0x2Au
#define EPD_BT_HID_KEY_TAB         0x2Bu
#define EPD_BT_HID_KEY_SPACE       0x2Cu
#define EPD_BT_HID_KEY_MINUS       0x2Du
#define EPD_BT_HID_KEY_EQUAL       0x2Eu
#define EPD_BT_HID_KEY_LEFTBRACE   0x2Fu
#define EPD_BT_HID_KEY_RIGHTBRACE  0x30u
#define EPD_BT_HID_KEY_BACKSLASH   0x31u
#define EPD_BT_HID_KEY_SEMICOLON   0x33u
#define EPD_BT_HID_KEY_APOSTROPHE  0x34u
#define EPD_BT_HID_KEY_GRAVE       0x35u
#define EPD_BT_HID_KEY_COMMA       0x36u
#define EPD_BT_HID_KEY_DOT         0x37u
#define EPD_BT_HID_KEY_SLASH       0x38u
#define EPD_BT_HID_KEY_CAPSLOCK    0x39u
#define EPD_BT_HID_KEY_F1          0x3Au
#define EPD_BT_HID_KEY_F2          0x3Bu
#define EPD_BT_HID_KEY_F3          0x3Cu
#define EPD_BT_HID_KEY_F4          0x3Du
#define EPD_BT_HID_KEY_F5          0x3Eu
#define EPD_BT_HID_KEY_F6          0x3Fu
#define EPD_BT_HID_KEY_F7          0x40u
#define EPD_BT_HID_KEY_F8          0x41u
#define EPD_BT_HID_KEY_F9          0x42u
#define EPD_BT_HID_KEY_F10         0x43u
#define EPD_BT_HID_KEY_F11         0x44u
#define EPD_BT_HID_KEY_F12         0x45u
#define EPD_BT_HID_KEY_PRINTSCREEN 0x46u
#define EPD_BT_HID_KEY_SCROLLLOCK  0x47u
#define EPD_BT_HID_KEY_PAUSE       0x48u
#define EPD_BT_HID_KEY_INSERT      0x49u
#define EPD_BT_HID_KEY_HOME        0x4Au
#define EPD_BT_HID_KEY_PAGEUP      0x4Bu
#define EPD_BT_HID_KEY_DELETE      0x4Cu
#define EPD_BT_HID_KEY_END         0x4Du
#define EPD_BT_HID_KEY_PAGEDOWN    0x4Eu
#define EPD_BT_HID_KEY_RIGHT       0x4Fu
#define EPD_BT_HID_KEY_LEFT        0x50u
#define EPD_BT_HID_KEY_DOWN        0x51u
#define EPD_BT_HID_KEY_UP          0x52u

/* ==================== USB HID Consumer Control Usage IDs (Page 0x0C) ==================== */

#define EPD_BT_HID_CONSUMER_NONE            0x0000u
#define EPD_BT_HID_CONSUMER_POWER           0x0030u
#define EPD_BT_HID_CONSUMER_SNAPSHOT        0x0065u
#define EPD_BT_HID_CONSUMER_BRIGHTNESS_UP   0x006Fu
#define EPD_BT_HID_CONSUMER_BRIGHTNESS_DOWN 0x0070u
#define EPD_BT_HID_CONSUMER_PLAY            0x00B0u
#define EPD_BT_HID_CONSUMER_PAUSE           0x00B1u
#define EPD_BT_HID_CONSUMER_NEXT_TRACK      0x00B5u
#define EPD_BT_HID_CONSUMER_PREV_TRACK      0x00B6u
#define EPD_BT_HID_CONSUMER_STOP            0x00B7u
#define EPD_BT_HID_CONSUMER_EJECT           0x00B8u /**< Toggles on-screen keyboard on iOS/iPadOS */
#define EPD_BT_HID_CONSUMER_PLAY_PAUSE      0x00CDu
#define EPD_BT_HID_CONSUMER_MUTE            0x00E2u
#define EPD_BT_HID_CONSUMER_VOL_UP          0x00E9u
#define EPD_BT_HID_CONSUMER_VOL_DOWN        0x00EAu
#define EPD_BT_HID_CONSUMER_AC_SEARCH       0x0221u
#define EPD_BT_HID_CONSUMER_AC_HOME         0x0223u
#define EPD_BT_HID_CONSUMER_AC_BACK         0x0224u
#define EPD_BT_HID_CONSUMER_AC_FORWARD      0x0225u

/* ==================== State & Status Snapshot ==================== */

typedef enum
{
    EPD_BT_HID_OFF = 0,     /**< Bluetooth disabled, stack not ready, or not acquired */
    EPD_BT_HID_IDLE,        /**< Acquired, radio idle (not advertising or connected) */
    EPD_BT_HID_ADVERTISING, /**< Advertising as BLE HID keyboard, waiting for host */
    EPD_BT_HID_CONNECTED,   /**< BLE ACL link up; waiting for link encryption/bonding */
    EPD_BT_HID_READY,       /**< Encrypted BLE HID session ready to send reports */
} epd_bt_hid_state_t;

typedef struct
{
    epd_bt_hid_state_t state;
    uint32_t revision;          /**< Monotonic counter bumped on every status change */
    bool supported;             /**< True on firmware built with BLE HOGP support */
    bool bt_enabled;            /**< True when platform Bluetooth is enabled and allowed */
    bool acquired;              /**< True when any owner currently holds the HID remote */
    bool owned_by_caller;       /**< True when the calling owner holds the HID remote */
    bool encrypted;             /**< True when the active BLE link is encrypted */
    bool bonded;                /**< True when the active peer is bonded */
    uint8_t bond_count;         /**< Number of stored BLE peer bonds */
    uint8_t led_state;          /**< Host keyboard LED bitmask (EPD_BT_HID_LED_*) */
    uint8_t peer_addr[6];       /**< Active peer BD_ADDR (zeroed when disconnected) */
    uint8_t local_addr[6];      /**< Local BLE static random address advertised for HID */
    char device_name[EPD_BT_HID_NAME_MAX_BYTES + 1];
} epd_bt_hid_status_t;

/* ==================== Lifecycle & Pairing Control ==================== */

/** Acquire exclusive ownership of the BLE HID remote service for the current owner. */
rt_err_t epd_bt_hid_acquire(void);

/** Release ownership, stop advertising, and disconnect any active HID host link. */
void epd_bt_hid_release(void);

/**
 * Set the BLE advertising local name (valid non-empty UTF-8, <= 24 bytes, no controls).
 * Takes effect immediately for subsequent or active advertising.
 */
rt_err_t epd_bt_hid_set_device_name(const char *name);

/** Start discoverable BLE HID advertising so a PC/phone/tablet can pair or reconnect. */
rt_err_t epd_bt_hid_start_advertising(void);

/** Stop BLE HID advertising without dropping an already connected link. */
rt_err_t epd_bt_hid_stop_advertising(void);

/** Disconnect the active BLE HID host link. */
rt_err_t epd_bt_hid_disconnect(void);

/** Disconnect, stop advertising, and delete stored BLE HID pairing bonds. */
rt_err_t epd_bt_hid_clear_bonds(void);

/** Copy a consistent status snapshot without blocking on BLE I/O. */
rt_err_t epd_bt_hid_get_status(epd_bt_hid_status_t *out);

/* ==================== HID Report Transmission ==================== */

/**
 * Send a raw 8-byte USB HID keyboard report (Report ID 1 / Boot Keyboard Input).
 * Passing key_count == 0 and modifiers == 0 releases all keys.
 */
rt_err_t epd_bt_hid_send_keyboard(uint8_t modifiers,
                                  const uint8_t keys[EPD_BT_HID_MAX_KEYS],
                                  uint8_t key_count);

/**
 * Non-blocking key tap: sends (modifiers, keycode) immediately and schedules an
 * all-zero release report after hold_ms (0 -> EPD_BT_HID_DEFAULT_TAP_MS).
 */
rt_err_t epd_bt_hid_send_key(uint8_t modifiers, uint8_t keycode, uint16_t hold_ms);

/**
 * Non-blocking consumer control tap (media, volume, home/back, iOS keyboard eject).
 * Sends the 16-bit Consumer usage (Report ID 2) and schedules a release report.
 */
rt_err_t epd_bt_hid_send_consumer(uint16_t usage, uint16_t hold_ms);

/** Cancel pending tap-release timers and send all-zero Keyboard + Consumer reports. */
rt_err_t epd_bt_hid_release_all(void);

#ifdef __cplusplus
}
#endif

#endif /* __EPD_BT_HID_H__ */
