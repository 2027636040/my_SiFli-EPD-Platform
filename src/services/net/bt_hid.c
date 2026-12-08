/**
 * @file bt_hid.c
 * @brief Platform BLE HOGP (HID over GATT) Remote Control service.
 *
 * Implements:
 *  - HID Service (0x1812): Keyboard Input (Report ID 1, 8B), Keyboard LED Output
 *    (Report ID 1, 1B), Consumer Control Input (Report ID 2, 2B), Boot Keyboard
 *    Input/Output, Protocol Mode, HID Info, Report Map, HID Control Point.
 *  - Device Information Service (0x180A): Manufacturer Name + PnP ID.
 *  - Battery Service (0x180F): via SDK ble_bass_init() backed by battery_get_percentage().
 *  - Deterministic LE Static Random Address derived from public BD_ADDR so BLE HID
 *    never collides with Classic BT (PAN/A2DP/HFP) and persists across reboots.
 *  - Microsoft Swift Pair + Appearance (Keyboard 961) + HIDS UUID 0x1812 advertising.
 *  - Strict EPD_MEMORY_OWNER_SYSTEM wrapping for all platform BLE allocations,
 *    automatic cleanup on dynamic app unload, Bluetooth toggle, network reset, and sleep.
 */

#include "platform/epd_bt_hid.h"
#include "net/bt_hid_internal.h"

#include <string.h>
#include <stdlib.h>

#ifdef EPD_BT_HID_HOST_TEST
/* Host unit test mode compiles pure validation, report packing, and state machine logic. */
#else
#include <rtdevice.h>
#include <rthw.h>
#include <ipc/workqueue.h>
#include "net/bt_pan.h"
#include "boards/battery/battery.h"
#include "platform/epd_memory_manager.h"
#define LOG_TAG "bt_hid"
#include "log.h"

#if defined(BSP_BLE_SIBLES) && defined(BSP_BLE_CONNECTION_MANAGER)
#include "att.h"
#include "bf0_ble_common.h"
#include "bf0_ble_gap.h"
#include "bf0_sibles.h"
#include "bf0_sibles_advertising.h"
#include "bf0_ble_bass.h"
#include "ble_connection_manager.h"
#define EPD_BT_HID_SUPPORTED 1
#endif

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>
#endif
#endif /* EPD_BT_HID_HOST_TEST */

/* ==================== Pure Protocol Helpers (Shared with Host Tests) ==================== */

#define BT_HID_DEFAULT_NAME "SiFli EPD Remote"
#define BT_HID_SUSPEND_TIMEOUT_MS 5000u
#define BT_HID_APPEARANCE_KEYBOARD 961u /* 0x03C1: HID Keyboard */
#define BT_HID_MS_COMPANY_ID 0x0006u

/* Standard USB HID 1.11, Country = 0, Flags = NormallyConnectable (0x02). */
static const uint8_t k_hid_info[4] = {0x11u, 0x01u, 0x00u, 0x02u};
static const uint8_t k_report_ref_kbd_in[2] = {0x01u, 0x01u};
static const uint8_t k_report_ref_kbd_out[2] = {0x01u, 0x02u};
static const uint8_t k_report_ref_consumer_in[2] = {0x02u, 0x01u};
static const uint8_t k_dis_manuf[] = "SiFli";
/* PnP ID: Bluetooth SIG vendor source (0x02), VID 0x038F (SiFli/custom), PID 0x0057, Ver 0x0001 */
static const uint8_t k_dis_pnp_id[7] = {0x02u, 0x8Fu, 0x03u, 0x57u, 0x00u, 0x01u, 0x00u};

/* Combined Keyboard (Report ID 1) + Consumer Control (Report ID 2) HID Report Map. */
static const uint8_t k_hid_report_map[] = {
    /* Report ID 1: Standard 8-byte Boot-compatible Keyboard */
    0x05u, 0x01u,       /* Usage Page (Generic Desktop) */
    0x09u, 0x06u,       /* Usage (Keyboard) */
    0xA1u, 0x01u,       /* Collection (Application) */
    0x85u, 0x01u,       /*   Report ID (1) */
    /* Modifier bits (Left Ctrl .. Right GUI, 0xE0..0xE7) */
    0x05u, 0x07u,       /*   Usage Page (Keyboard/Keypad) */
    0x19u, 0xE0u,       /*   Usage Minimum (224) */
    0x29u, 0xE7u,       /*   Usage Maximum (231) */
    0x15u, 0x00u,       /*   Logical Minimum (0) */
    0x25u, 0x01u,       /*   Logical Maximum (1) */
    0x75u, 0x01u,       /*   Report Size (1) */
    0x95u, 0x08u,       /*   Report Count (8) */
    0x81u, 0x02u,       /*   Input (Data, Variable, Absolute) */
    /* Reserved byte */
    0x95u, 0x01u,       /*   Report Count (1) */
    0x75u, 0x08u,       /*   Report Size (8) */
    0x81u, 0x01u,       /*   Input (Constant) */
    /* LED output report (5 LED bits + 3 padding bits = 1 byte) */
    0x95u, 0x05u,       /*   Report Count (5) */
    0x75u, 0x01u,       /*   Report Size (1) */
    0x05u, 0x08u,       /*   Usage Page (LEDs) */
    0x19u, 0x01u,       /*   Usage Minimum (Num Lock) */
    0x29u, 0x05u,       /*   Usage Maximum (Kana) */
    0x91u, 0x02u,       /*   Output (Data, Variable, Absolute) */
    0x95u, 0x01u,       /*   Report Count (1) */
    0x75u, 0x03u,       /*   Report Size (3) */
    0x91u, 0x01u,       /*   Output (Constant) */
    /* 6-key rollover array (unsigned 16-bit max = 231 = 0x00E7) */
    0x95u, 0x06u,       /*   Report Count (6) */
    0x75u, 0x08u,       /*   Report Size (8) */
    0x15u, 0x00u,       /*   Logical Minimum (0) */
    0x26u, 0xE7u, 0x00u,/*   Logical Maximum (231) */
    0x05u, 0x07u,       /*   Usage Page (Keyboard/Keypad) */
    0x19u, 0x00u,       /*   Usage Minimum (0) */
    0x2Au, 0xE7u, 0x00u,/*   Usage Maximum (231) */
    0x81u, 0x00u,       /*   Input (Data, Array) */
    0xC0u,              /* End Collection */

    /* Report ID 2: Consumer Control (16-bit single usage array: 0x0000..0x03FF) */
    0x05u, 0x0Cu,       /* Usage Page (Consumer) */
    0x09u, 0x01u,       /* Usage (Consumer Control) */
    0xA1u, 0x01u,       /* Collection (Application) */
    0x85u, 0x02u,       /*   Report ID (2) */
    0x15u, 0x00u,       /*   Logical Minimum (0) */
    0x26u, 0xFFu, 0x03u,/*   Logical Maximum (0x03FF) */
    0x19u, 0x00u,       /*   Usage Minimum (0x0000) */
    0x2Au, 0xFFu, 0x03u,/*   Usage Maximum (0x03FF) */
    0x75u, 0x10u,       /*   Report Size (16) */
    0x95u, 0x01u,       /*   Report Count (1) */
    0x81u, 0x00u,       /*   Input (Data, Array) */
    0xC0u,              /* End Collection */
};

static bool bt_hid_validate_utf8_name(const char *name, size_t *out_len)
{
    if (!name || !name[0]) return false;
    size_t len = 0;
    while (len <= EPD_BT_HID_NAME_MAX_BYTES && name[len]) ++len;
    if (len == 0 || len > EPD_BT_HID_NAME_MAX_BYTES) return false;
    for (size_t i = 0; i < len;)
    {
        unsigned char c = (unsigned char)name[i++];
        unsigned count;
        uint32_t cp, minimum;
        if (c < 0x80u)
        {
            if (c < 0x20u || c == 0x7Fu) return false;
            continue;
        }
        if (c >= 0xC2u && c <= 0xDFu) { count = 1; cp = c & 0x1Fu; minimum = 0x80u; }
        else if (c >= 0xE0u && c <= 0xEFu) { count = 2; cp = c & 0x0Fu; minimum = 0x800u; }
        else if (c >= 0xF0u && c <= 0xF4u) { count = 3; cp = c & 0x07u; minimum = 0x10000u; }
        else return false;
        if (count > len - i) return false;
        while (count--)
        {
            c = (unsigned char)name[i++];
            if ((c & 0xC0u) != 0x80u) return false;
            cp = (cp << 6) | (c & 0x3Fu);
        }
        if (cp < minimum || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu))
            return false;
    }
    if (out_len) *out_len = len;
    return true;
}

static void bt_hid_derive_static_random_addr(const uint8_t pub_addr[6], uint8_t out_addr[6])
{
    memcpy(out_addr, pub_addr, 6);
    out_addr[0] ^= 0x5Au;
    out_addr[1] ^= 0x3Cu;
    /* BLE Core Spec Vol 6 Part B 1.3.2.1: two MSBs of static random address must be 11,
     * and the remaining 46 bits must not be all 0s or all 1s. */
    out_addr[5] |= 0xC0u;
    bool all_zero = true;
    bool all_one = true;
    for (unsigned i = 0; i < 6; ++i)
    {
        uint8_t b = (i == 5) ? (uint8_t)(out_addr[i] & 0x3Fu) : out_addr[i];
        uint8_t max_b = (i == 5) ? 0x3Fu : 0xFFu;
        if (b != 0) all_zero = false;
        if (b != max_b) all_one = false;
    }
    if (all_zero || all_one) out_addr[0] ^= 0x01u;
}

static uint16_t bt_hid_clamp_tap_ms(uint16_t hold_ms)
{
    if (hold_ms == 0) return EPD_BT_HID_DEFAULT_TAP_MS;
    if (hold_ms < EPD_BT_HID_MIN_TAP_MS) return EPD_BT_HID_MIN_TAP_MS;
    if (hold_ms > EPD_BT_HID_MAX_TAP_MS) return EPD_BT_HID_MAX_TAP_MS;
    return hold_ms;
}

static void bt_hid_pack_keyboard_report(uint8_t report[8], uint8_t modifiers,
                                        const uint8_t *keys, uint8_t key_count)
{
    memset(report, 0, 8);
    report[0] = modifiers;
    if (!keys || key_count == 0) return;
    if (key_count > EPD_BT_HID_MAX_KEYS) key_count = EPD_BT_HID_MAX_KEYS;
    unsigned dst = 0;
    for (unsigned i = 0; i < key_count && dst < EPD_BT_HID_MAX_KEYS; ++i)
    {
        uint8_t code = keys[i];
        if (code == 0 || code > 0xE7u) continue;
        bool dup = false;
        for (unsigned j = 0; j < dst; ++j)
            if (report[2 + j] == code) { dup = true; break; }
        if (!dup) report[2 + dst++] = code;
    }
}

static void bt_hid_pack_consumer_report(uint8_t report[2], uint16_t usage)
{
    if (usage > 0x03FFu) usage = 0;
    report[0] = (uint8_t)(usage & 0xFFu);
    report[1] = (uint8_t)((usage >> 8) & 0xFFu);
}

/* ==================== Real Firmware BLE HOGP Backend ==================== */

#if !defined(EPD_BT_HID_HOST_TEST) && defined(EPD_BT_HID_SUPPORTED)

/* Matches private struct sibles_random_addr in SDK bf0_sibles_internal.h */
typedef struct
{
    uint8_t addr_type;
    uint8_t addr[BD_ADDR_LEN];
} bt_hid_random_addr_t;

enum
{
    DIS_IDX_SVC = 0,
    DIS_IDX_MANUF_CHAR,
    DIS_IDX_MANUF_VAL,
    DIS_IDX_PNP_CHAR,
    DIS_IDX_PNP_VAL,
    DIS_ATT_NB
};

static struct attm_desc g_dis_att_db[DIS_ATT_NB] = {
    [DIS_IDX_SVC]        = {ATT_DECL_PRIMARY_SERVICE, PERM(RD, ENABLE), 0, 0},
    [DIS_IDX_MANUF_CHAR] = {ATT_DECL_CHARACTERISTIC,  PERM(RD, ENABLE), 0, 0},
    [DIS_IDX_MANUF_VAL]  = {ATT_CHAR_MANUF_NAME,      PERM(RD, ENABLE), PERM(RI, ENABLE), sizeof(k_dis_manuf) - 1},
    [DIS_IDX_PNP_CHAR]   = {ATT_DECL_CHARACTERISTIC,  PERM(RD, ENABLE), 0, 0},
    [DIS_IDX_PNP_VAL]    = {ATT_CHAR_PNP_ID,          PERM(RD, ENABLE), PERM(RI, ENABLE), sizeof(k_dis_pnp_id)},
};

enum
{
    HIDS_IDX_SVC = 0,

    HIDS_IDX_PROTO_MODE_CHAR,
    HIDS_IDX_PROTO_MODE_VAL,

    HIDS_IDX_INFO_CHAR,
    HIDS_IDX_INFO_VAL,

    HIDS_IDX_REPORT_MAP_CHAR,
    HIDS_IDX_REPORT_MAP_VAL,

    HIDS_IDX_CTRL_PT_CHAR,
    HIDS_IDX_CTRL_PT_VAL,

    HIDS_IDX_KBD_IN_CHAR,
    HIDS_IDX_KBD_IN_VAL,
    HIDS_IDX_KBD_IN_CCCD,
    HIDS_IDX_KBD_IN_REF,

    HIDS_IDX_KBD_OUT_CHAR,
    HIDS_IDX_KBD_OUT_VAL,
    HIDS_IDX_KBD_OUT_REF,

    HIDS_IDX_CONS_IN_CHAR,
    HIDS_IDX_CONS_IN_VAL,
    HIDS_IDX_CONS_IN_CCCD,
    HIDS_IDX_CONS_IN_REF,

    HIDS_IDX_BOOT_KBD_IN_CHAR,
    HIDS_IDX_BOOT_KBD_IN_VAL,
    HIDS_IDX_BOOT_KBD_IN_CCCD,

    HIDS_IDX_BOOT_KBD_OUT_CHAR,
    HIDS_IDX_BOOT_KBD_OUT_VAL,

    HIDS_ATT_NB
};

static struct attm_desc g_hids_att_db[HIDS_ATT_NB] = {
    [HIDS_IDX_SVC] = {ATT_DECL_PRIMARY_SERVICE, PERM(RD, ENABLE), 0, 0},

    [HIDS_IDX_PROTO_MODE_CHAR] = {ATT_DECL_CHARACTERISTIC, PERM(RD, ENABLE), 0, 0},
    [HIDS_IDX_PROTO_MODE_VAL]  = {
        ATT_CHAR_PROTOCOL_MODE,
        PERM(RD, ENABLE) | PERM(WRITE_COMMAND, ENABLE),
        PERM(RI, ENABLE), 1
    },

    [HIDS_IDX_INFO_CHAR] = {ATT_DECL_CHARACTERISTIC, PERM(RD, ENABLE), 0, 0},
    [HIDS_IDX_INFO_VAL]  = {
        ATT_CHAR_HID_INFO,
        PERM(RD, ENABLE) | PERM(RP, UNAUTH),
        PERM(RI, ENABLE), sizeof(k_hid_info)
    },

    [HIDS_IDX_REPORT_MAP_CHAR] = {ATT_DECL_CHARACTERISTIC, PERM(RD, ENABLE), 0, 0},
    [HIDS_IDX_REPORT_MAP_VAL]  = {
        ATT_CHAR_REPORT_MAP,
        PERM(RD, ENABLE) | PERM(RP, UNAUTH),
        PERM(RI, ENABLE), sizeof(k_hid_report_map)
    },

    [HIDS_IDX_CTRL_PT_CHAR] = {ATT_DECL_CHARACTERISTIC, PERM(RD, ENABLE), 0, 0},
    [HIDS_IDX_CTRL_PT_VAL]  = {
        ATT_CHAR_HID_CTNL_PT,
        PERM(WRITE_COMMAND, ENABLE) | PERM(WP, UNAUTH),
        0, 1
    },

    [HIDS_IDX_KBD_IN_CHAR] = {ATT_DECL_CHARACTERISTIC, PERM(RD, ENABLE), 0, 0},
    [HIDS_IDX_KBD_IN_VAL]  = {
        ATT_CHAR_REPORT,
        PERM(RD, ENABLE) | PERM(NTF, ENABLE) | PERM(RP, UNAUTH),
        PERM(UUID_LEN, UUID_16) | PERM(RI, ENABLE), 8
    },
    [HIDS_IDX_KBD_IN_CCCD] = {
        ATT_DESC_CLIENT_CHAR_CFG,
        PERM(RD, ENABLE) | PERM(WRITE_REQ, ENABLE) | PERM(RP, UNAUTH) | PERM(WP, UNAUTH),
        PERM(RI, ENABLE), 2
    },
    [HIDS_IDX_KBD_IN_REF] = {
        ATT_DESC_REPORT_REF,
        PERM(RD, ENABLE) | PERM(RP, UNAUTH),
        PERM(RI, ENABLE), 2
    },

    [HIDS_IDX_KBD_OUT_CHAR] = {ATT_DECL_CHARACTERISTIC, PERM(RD, ENABLE), 0, 0},
    [HIDS_IDX_KBD_OUT_VAL]  = {
        ATT_CHAR_REPORT,
        PERM(RD, ENABLE) | PERM(WRITE_REQ, ENABLE) | PERM(WRITE_COMMAND, ENABLE) |
        PERM(RP, UNAUTH) | PERM(WP, UNAUTH),
        PERM(UUID_LEN, UUID_16) | PERM(RI, ENABLE), 1
    },
    [HIDS_IDX_KBD_OUT_REF] = {
        ATT_DESC_REPORT_REF,
        PERM(RD, ENABLE) | PERM(RP, UNAUTH),
        PERM(RI, ENABLE), 2
    },

    [HIDS_IDX_CONS_IN_CHAR] = {ATT_DECL_CHARACTERISTIC, PERM(RD, ENABLE), 0, 0},
    [HIDS_IDX_CONS_IN_VAL]  = {
        ATT_CHAR_REPORT,
        PERM(RD, ENABLE) | PERM(NTF, ENABLE) | PERM(RP, UNAUTH),
        PERM(UUID_LEN, UUID_16) | PERM(RI, ENABLE), 2
    },
    [HIDS_IDX_CONS_IN_CCCD] = {
        ATT_DESC_CLIENT_CHAR_CFG,
        PERM(RD, ENABLE) | PERM(WRITE_REQ, ENABLE) | PERM(RP, UNAUTH) | PERM(WP, UNAUTH),
        PERM(RI, ENABLE), 2
    },
    [HIDS_IDX_CONS_IN_REF] = {
        ATT_DESC_REPORT_REF,
        PERM(RD, ENABLE) | PERM(RP, UNAUTH),
        PERM(RI, ENABLE), 2
    },

    [HIDS_IDX_BOOT_KBD_IN_CHAR] = {ATT_DECL_CHARACTERISTIC, PERM(RD, ENABLE), 0, 0},
    [HIDS_IDX_BOOT_KBD_IN_VAL]  = {
        ATT_CHAR_BOOT_KB_IN_REPORT,
        PERM(RD, ENABLE) | PERM(NTF, ENABLE) | PERM(RP, UNAUTH),
        PERM(RI, ENABLE), 8
    },
    [HIDS_IDX_BOOT_KBD_IN_CCCD] = {
        ATT_DESC_CLIENT_CHAR_CFG,
        PERM(RD, ENABLE) | PERM(WRITE_REQ, ENABLE) | PERM(RP, UNAUTH) | PERM(WP, UNAUTH),
        PERM(RI, ENABLE), 2
    },

    [HIDS_IDX_BOOT_KBD_OUT_CHAR] = {ATT_DECL_CHARACTERISTIC, PERM(RD, ENABLE), 0, 0},
    [HIDS_IDX_BOOT_KBD_OUT_VAL]  = {
        ATT_CHAR_BOOT_KB_OUT_REPORT,
        PERM(RD, ENABLE) | PERM(WRITE_REQ, ENABLE) | PERM(WRITE_COMMAND, ENABLE) |
        PERM(RP, UNAUTH) | PERM(WP, UNAUTH),
        PERM(RI, ENABLE), 1
    },
};

typedef enum
{
    BT_HID_ADV_UNINIT = 0,
    BT_HID_ADV_READY,
    BT_HID_ADV_STARTING,
    BT_HID_ADV_STARTED,
    BT_HID_ADV_STOPPING,
} bt_hid_adv_state_t;

typedef struct
{
    struct rt_mutex lock;
    struct rt_work init_work;
    struct rt_work adv_work;
    struct rt_work kbd_release_work;
    struct rt_work cons_release_work;

    sibles_hdl dis_hdl;
    sibles_hdl hids_hdl;

    bool ble_ready;
    bool services_registered;
    bool adv_initialized;
    bool acquired;
    bool adv_wanted;
    bool name_dirty;
    bool suspending;
    bool resume_adv;
    bool manual_disconnect;
    bool kbd_tap_pending;
    bool cons_tap_pending;
    bool conn_param_requested;

    epd_memory_owner_t owner;
    bt_hid_adv_state_t adv_state;

    uint8_t conn_idx;
    bool encrypted;
    bool bonded;
    uint8_t bond_count;
    uint8_t protocol_mode; /* 0 = Boot, 1 = Report (default) */
    uint8_t ctrl_point;
    uint8_t led_state;
    uint16_t kbd_cccd;
    uint16_t cons_cccd;
    uint16_t boot_kbd_cccd;
    uint8_t kbd_report[8];
    uint8_t cons_report[2];
    uint8_t peer_addr[BD_ADDR_LEN];
    uint8_t local_addr[BD_ADDR_LEN];
    char device_name[EPD_BT_HID_NAME_MAX_BYTES + 1];

    uint32_t revision;
    rt_tick_t suspend_started;
} bt_hid_state_t;

/* Only the tiny advertising context (required by SDK macro) + state pointer live in static BSS. */
SIBLES_ADVERTISING_CONTEXT_DECLAR(g_bt_hid_adv_ctx);
static bt_hid_state_t *g_bt_hid;
static volatile bool g_bt_hid_ble_powered;

/* Override weak SDK hook so our BLE HID advertising uses Flags = 0x06 (LE Gen Disc | BR/EDR Not Supported). */
uint8_t sibles_advertising_disc_mode_get(void)
{
    return GAPM_ADV_MODE_CUSTOMIZE;
}

static epd_memory_owner_t bt_hid_caller_owner(void)
{
    epd_memory_owner_t cur = epd_memory_owner_current();
    if (cur == EPD_MEMORY_OWNER_INVALID || cur == EPD_MEMORY_OWNER_SYSTEM)
        return EPD_MEMORY_OWNER_SYSTEM;
    epd_memory_owner_snapshot_t snap;
    if (epd_memory_owner_get(cur, &snap) && snap.account != EPD_MEMORY_OWNER_INVALID)
        return snap.account;
    return cur;
}

static void bt_hid_init_work_fn(struct rt_work *work, void *work_data);
static void bt_hid_adv_work_fn(struct rt_work *work, void *work_data);
static void bt_hid_kbd_release_fn(struct rt_work *work, void *work_data);
static void bt_hid_cons_release_fn(struct rt_work *work, void *work_data);

static bt_hid_state_t *bt_hid_ensure_state(void)
{
    if (g_bt_hid) return g_bt_hid;

    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    bt_hid_state_t *s = rt_calloc(1, sizeof(*s));
    if (s)
    {
        rt_mutex_init(&s->lock, "bt_hid", RT_IPC_FLAG_PRIO);
        rt_work_init(&s->init_work, bt_hid_init_work_fn, s);
        rt_work_init(&s->adv_work, bt_hid_adv_work_fn, s);
        rt_work_init(&s->kbd_release_work, bt_hid_kbd_release_fn, s);
        rt_work_init(&s->cons_release_work, bt_hid_cons_release_fn, s);
        s->conn_idx = INVALID_CONN_IDX;
        s->protocol_mode = 1u;
        s->owner = EPD_MEMORY_OWNER_INVALID;
        memcpy(s->device_name, BT_HID_DEFAULT_NAME, sizeof(BT_HID_DEFAULT_NAME));
    }
    epd_memory_owner_leave_trusted(prev);

    if (!s) return NULL;
    rt_base_t level = rt_hw_interrupt_disable();
    if (!g_bt_hid)
    {
        g_bt_hid = s;
        s = NULL;
    }
    rt_hw_interrupt_enable(level);
    if (s)
    {
        epd_memory_owner_t p2 = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
        rt_mutex_detach(&s->lock);
        rt_free(s);
        epd_memory_owner_leave_trusted(p2);
    }
    return g_bt_hid;
}

static uint8_t bt_hid_count_bonds(void)
{
#ifndef BLE_CM_BOND_DISABLE
    conn_manager_get_bonded_dev_t devs;
    memset(&devs, 0, sizeof(devs));
    return connection_manager_get_bonded_devices((uint8_t *)&devs);
#else
    return 0;
#endif
}

static uint8_t bt_hid_bass_cbk(uint8_t conn_idx, uint8_t event)
{
    (void)conn_idx;
    if (event == BLE_BASS_GET_BATTERY_LVL)
    {
        int pct = battery_get_percentage();
        if (pct < 0) return 100u;
        if (pct > 100) return 100u;
        return (uint8_t)pct;
    }
    return 100u;
}

static uint8_t *bt_hid_dis_get_cbk(uint8_t conn_idx, uint8_t idx, uint16_t *len)
{
    (void)conn_idx;
    *len = 0;
    switch (idx)
    {
    case DIS_IDX_MANUF_VAL:
        *len = sizeof(k_dis_manuf) - 1;
        return (uint8_t *)k_dis_manuf;
    case DIS_IDX_PNP_VAL:
        *len = sizeof(k_dis_pnp_id);
        return (uint8_t *)k_dis_pnp_id;
    default:
        return NULL;
    }
}

static uint8_t bt_hid_dis_set_cbk(uint8_t conn_idx, sibles_set_cbk_t *para)
{
    (void)conn_idx;
    (void)para;
    return 0;
}

static uint8_t *bt_hid_hids_get_cbk(uint8_t conn_idx, uint8_t idx, uint16_t *len)
{
    (void)conn_idx;
    bt_hid_state_t *s = g_bt_hid;
    *len = 0;
    if (!s) return NULL;

    switch (idx)
    {
    case HIDS_IDX_PROTO_MODE_VAL:
        *len = 1;
        return &s->protocol_mode;
    case HIDS_IDX_INFO_VAL:
        *len = sizeof(k_hid_info);
        return (uint8_t *)k_hid_info;
    case HIDS_IDX_REPORT_MAP_VAL:
        *len = sizeof(k_hid_report_map);
        return (uint8_t *)k_hid_report_map;
    case HIDS_IDX_KBD_IN_VAL:
    case HIDS_IDX_BOOT_KBD_IN_VAL:
        *len = sizeof(s->kbd_report);
        return s->kbd_report;
    case HIDS_IDX_KBD_IN_CCCD:
        *len = sizeof(s->kbd_cccd);
        return (uint8_t *)&s->kbd_cccd;
    case HIDS_IDX_KBD_IN_REF:
        *len = sizeof(k_report_ref_kbd_in);
        return (uint8_t *)k_report_ref_kbd_in;
    case HIDS_IDX_KBD_OUT_VAL:
    case HIDS_IDX_BOOT_KBD_OUT_VAL:
        *len = 1;
        return &s->led_state;
    case HIDS_IDX_KBD_OUT_REF:
        *len = sizeof(k_report_ref_kbd_out);
        return (uint8_t *)k_report_ref_kbd_out;
    case HIDS_IDX_CONS_IN_VAL:
        *len = sizeof(s->cons_report);
        return s->cons_report;
    case HIDS_IDX_CONS_IN_CCCD:
        *len = sizeof(s->cons_cccd);
        return (uint8_t *)&s->cons_cccd;
    case HIDS_IDX_CONS_IN_REF:
        *len = sizeof(k_report_ref_consumer_in);
        return (uint8_t *)k_report_ref_consumer_in;
    case HIDS_IDX_BOOT_KBD_IN_CCCD:
        *len = sizeof(s->boot_kbd_cccd);
        return (uint8_t *)&s->boot_kbd_cccd;
    default:
        return NULL;
    }
}

static uint8_t bt_hid_hids_set_cbk(uint8_t conn_idx, sibles_set_cbk_t *para)
{
    (void)conn_idx;
    bt_hid_state_t *s = g_bt_hid;
    if (!s || !para || !para->value) return 0;

    switch (para->idx)
    {
    case HIDS_IDX_PROTO_MODE_VAL:
        if (para->len >= 1)
        {
            s->protocol_mode = para->value[0] ? 1u : 0u;
            LOG_I("HID protocol mode=%u", (unsigned)s->protocol_mode);
        }
        break;
    case HIDS_IDX_CTRL_PT_VAL:
        if (para->len >= 1)
            s->ctrl_point = para->value[0];
        break;
    case HIDS_IDX_KBD_IN_CCCD:
        if (para->len >= 2)
            memcpy(&s->kbd_cccd, para->value, 2);
        else if (para->len == 1)
            s->kbd_cccd = para->value[0];
        break;
    case HIDS_IDX_CONS_IN_CCCD:
        if (para->len >= 2)
            memcpy(&s->cons_cccd, para->value, 2);
        else if (para->len == 1)
            s->cons_cccd = para->value[0];
        break;
    case HIDS_IDX_BOOT_KBD_IN_CCCD:
        if (para->len >= 2)
            memcpy(&s->boot_kbd_cccd, para->value, 2);
        else if (para->len == 1)
            s->boot_kbd_cccd = para->value[0];
        break;
    case HIDS_IDX_KBD_OUT_VAL:
    case HIDS_IDX_BOOT_KBD_OUT_VAL:
        if (para->len >= 1)
        {
            s->led_state = para->value[0];
            ++s->revision;
        }
        break;
    default:
        break;
    }
    return 0;
}

static uint8_t bt_hid_adv_event_cb(uint8_t event, void *context, void *data)
{
    (void)context;
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return 0;

    switch (event)
    {
    case SIBLES_ADV_EVT_ADV_STARTED:
    {
        sibles_adv_evt_startted_t *evt = (sibles_adv_evt_startted_t *)data;
        if (evt && evt->status == HL_ERR_NO_ERROR)
        {
            s->adv_state = BT_HID_ADV_STARTED;
            LOG_I("BLE HID adv started");
            /* If caller stopped or sleep started while starting, stop immediately. */
            if (!s->adv_wanted || !s->acquired || s->suspending ||
                s->conn_idx != INVALID_CONN_IDX || !btpan_is_bluetooth_allowed())
            {
                s->adv_state = BT_HID_ADV_STOPPING;
                sibles_advertising_stop(g_bt_hid_adv_ctx);
            }
        }
        else
        {
            LOG_W("BLE HID adv start failed status=%u", evt ? (unsigned)evt->status : 255u);
            s->adv_state = BT_HID_ADV_UNINIT;
            s->adv_initialized = false;
            s->adv_wanted = false;
        }
        ++s->revision;
        break;
    }
    case SIBLES_ADV_EVT_ADV_STOPPED:
    {
        s->adv_state = BT_HID_ADV_READY;
        ++s->revision;
        if (s->adv_wanted && s->acquired && !s->suspending &&
            s->conn_idx == INVALID_CONN_IDX && btpan_is_bluetooth_allowed())
        {
            rt_work_submit(&s->adv_work, 0);
        }
        break;
    }
    case SIBLES_ADV_EVT_ADV_DELETED:
    {
        s->adv_state = BT_HID_ADV_UNINIT;
        s->adv_initialized = false;
        ++s->revision;
        break;
    }
    default:
        break;
    }
    return 0;
}

static void bt_hid_apply_gap_name_sys(const char *name)
{
    size_t nlen = strlen(name);
    ble_gap_dev_name_t *dev_name = rt_malloc(sizeof(ble_gap_dev_name_t) + nlen);
    if (!dev_name) return;
    dev_name->len = (uint16_t)nlen;
    memcpy(dev_name->name, name, nlen);
    ble_gap_set_dev_name(dev_name);
    rt_free(dev_name);
}

static bool bt_hid_configure_adv_sys(bt_hid_state_t *s, const char *name, bool update_only)
{
    sibles_advertising_para_t para;
    memset(&para, 0, sizeof(para));

    uint16_t appearance = BT_HID_APPEARANCE_KEYBOARD;
    uint16_t uuid_hids = ATT_SVC_HID;
    static const uint8_t k_swift_pair[3] = {0x03u, 0x00u, 0x80u};
    size_t name_len = strlen(name);

    sibles_adv_type_srv_uuid_t *uuid_field =
        rt_calloc(1, sizeof(sibles_adv_type_srv_uuid_t) + sizeof(sibles_adv_uuid_t));
    sibles_adv_type_manufacturer_data_t *mfg_field =
        rt_calloc(1, sizeof(sibles_adv_type_manufacturer_data_t) + sizeof(k_swift_pair));
    sibles_adv_type_name_t *name_field =
        rt_calloc(1, sizeof(sibles_adv_type_name_t) + name_len);

    if (!uuid_field || !mfg_field || !name_field)
    {
        rt_free(uuid_field);
        rt_free(mfg_field);
        rt_free(name_field);
        return false;
    }

    uuid_field->count = 1u;
    uuid_field->uuid_list[0].uuid_len = ATT_UUID_16_LEN;
    memcpy(uuid_field->uuid_list[0].uuid.uuid_16, &uuid_hids, ATT_UUID_16_LEN);

    mfg_field->company_id = BT_HID_MS_COMPANY_ID;
    mfg_field->data_len = sizeof(k_swift_pair);
    memcpy(mfg_field->additional_data, k_swift_pair, sizeof(k_swift_pair));

    name_field->name_len = (uint8_t)name_len;
    memcpy(name_field->name, name, name_len);

    para.own_addr_type = GAPM_STATIC_ADDR;
    para.config.adv_mode = SIBLES_ADV_CONNECT_MODE;
    para.config.mode_config.conn_config.duration = 0; /* Infinite until stopped or connected */
    para.config.mode_config.conn_config.interval = 0x30u; /* 30 ms fast discovery */
    para.config.max_tx_pwr = 0x7F;
    para.config.is_auto_restart = 0u; /* Lifecycle controlled explicitly by bt_hid */
    para.config.is_rsp_data_duplicate = 0u;

    para.adv_data.disc_mode = GAPM_ADV_MODE_CUSTOMIZE;
    para.adv_data.flags = 0x06u; /* LE General Discoverable | BR/EDR Not Supported */
    para.adv_data.appearance = &appearance;
    para.adv_data.completed_uuid = uuid_field;
    para.adv_data.manufacturer_data = mfg_field;

    para.rsp_data.disc_mode = 0u;
    para.rsp_data.completed_name = name_field;

    para.evt_handler = bt_hid_adv_event_cb;

    bt_hid_apply_gap_name_sys(name);

    uint8_t ret;
    if (update_only)
    {
        ret = sibles_advertising_update_adv_and_scan_rsp_data(
            g_bt_hid_adv_ctx, &para.adv_data, &para.rsp_data);
    }
    else
    {
        ret = sibles_advertising_init(g_bt_hid_adv_ctx, &para);
        if (ret == SIBLES_ADV_NO_ERR)
        {
            s->adv_initialized = true;
            s->adv_state = BT_HID_ADV_READY;
        }
    }

    rt_free(uuid_field);
    rt_free(mfg_field);
    rt_free(name_field);
    return ret == SIBLES_ADV_NO_ERR;
}

static void bt_hid_register_services_sys(bt_hid_state_t *s)
{
    if (s->services_registered) return;

    /* 1. Derive and install deterministic Static Random Address distinct from Classic BT MAC. */
    bd_addr_t pub_addr;
    memset(&pub_addr, 0, sizeof(pub_addr));
    if (ble_get_public_address(&pub_addr) == HL_ERR_NO_ERROR)
    {
        bt_hid_derive_static_random_addr(pub_addr.addr, s->local_addr);
    }
    else
    {
        static const uint8_t k_fallback[6] = {0x57u, 0x45u, 0x50u, 0x44u, 0x48u, 0xC1u};
        memcpy(s->local_addr, k_fallback, 6);
    }
    bt_hid_random_addr_t req;
    req.addr_type = 1u;
    memcpy(req.addr, s->local_addr, BD_ADDR_LEN);
    sibles_set_random_addr(0u, (uint8_t *)&req);

    /* 2. Register Device Information Service (0x180A). */
    sibles_register_svc_t dis_svc;
    memset(&dis_svc, 0, sizeof(dis_svc));
    dis_svc.uuid = ATT_SVC_DEVICE_INFO;
    dis_svc.att_db = g_dis_att_db;
    dis_svc.num_entry = DIS_ATT_NB;
    dis_svc.sec_lvl = PERM(SVC_AUTH, NO_AUTH) | PERM(SVC_UUID_LEN, UUID_16);
    s->dis_hdl = sibles_register_svc(&dis_svc);
    if (s->dis_hdl)
        sibles_register_cbk(s->dis_hdl, bt_hid_dis_get_cbk, bt_hid_dis_set_cbk);

    /* 3. Register Battery Service (0x180F). */
    int pct = battery_get_percentage();
    if (pct < 0 || pct > 100) pct = 100;
    ble_bass_init(bt_hid_bass_cbk, (uint8_t)pct);

    /* 4. Register HID Service (0x1812). */
    sibles_register_svc_t hids_svc;
    memset(&hids_svc, 0, sizeof(hids_svc));
    hids_svc.uuid = ATT_SVC_HID;
    hids_svc.att_db = g_hids_att_db;
    hids_svc.num_entry = HIDS_ATT_NB;
    hids_svc.sec_lvl = PERM(SVC_AUTH, NO_AUTH) | PERM(SVC_UUID_LEN, UUID_16);
    s->hids_hdl = sibles_register_svc(&hids_svc);
    if (s->hids_hdl)
    {
        sibles_register_cbk(s->hids_hdl, bt_hid_hids_get_cbk, bt_hid_hids_set_cbk);
        s->services_registered = true;
        LOG_I("BLE HOGP services ready (LE addr %02X:%02X:%02X:%02X:%02X:%02X)",
              s->local_addr[5], s->local_addr[4], s->local_addr[3],
              s->local_addr[2], s->local_addr[1], s->local_addr[0]);
    }
    else
    {
        LOG_E("BLE HOGP HIDS register failed");
    }

    s->bond_count = bt_hid_count_bonds();
    ++s->revision;
}

static void bt_hid_init_work_fn(struct rt_work *work, void *work_data)
{
    (void)work;
    bt_hid_state_t *s = (bt_hid_state_t *)work_data;
    if (!s) return;

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    s->ble_ready = true;
    bt_hid_register_services_sys(s);
    epd_memory_owner_leave_trusted(prev);
    bool need_adv = s->adv_wanted && s->acquired && !s->suspending &&
                    s->conn_idx == INVALID_CONN_IDX && btpan_is_bluetooth_allowed();
    rt_mutex_release(&s->lock);

    if (need_adv) rt_work_submit(&s->adv_work, 0);
}

static void bt_hid_adv_work_fn(struct rt_work *work, void *work_data)
{
    (void)work;
    bt_hid_state_t *s = (bt_hid_state_t *)work_data;
    if (!s) return;

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);

    bool allowed = s->ble_ready && s->services_registered && s->acquired &&
                   !s->suspending && s->conn_idx == INVALID_CONN_IDX &&
                   btpan_is_bluetooth_allowed();

    if (s->adv_wanted && allowed)
    {
        if (!s->adv_initialized)
        {
            if (bt_hid_configure_adv_sys(s, s->device_name, false))
                s->name_dirty = false;
        }
        else if (s->name_dirty && (s->adv_state == BT_HID_ADV_READY || s->adv_state == BT_HID_ADV_STARTED))
        {
            if (bt_hid_configure_adv_sys(s, s->device_name, true))
                s->name_dirty = false;
        }

        if (s->adv_initialized && s->adv_state == BT_HID_ADV_READY)
        {
            s->adv_state = BT_HID_ADV_STARTING;
            uint8_t ret = sibles_advertising_start(g_bt_hid_adv_ctx);
            if (ret != SIBLES_ADV_NO_ERR)
            {
                LOG_W("sibles_advertising_start err=%u", (unsigned)ret);
                s->adv_state = BT_HID_ADV_READY;
            }
            ++s->revision;
        }
    }
    else
    {
        if (s->adv_state == BT_HID_ADV_STARTED)
        {
            s->adv_state = BT_HID_ADV_STOPPING;
            if (sibles_advertising_stop(g_bt_hid_adv_ctx) != SIBLES_ADV_NO_ERR)
                s->adv_state = BT_HID_ADV_READY;
            ++s->revision;
        }
    }

    epd_memory_owner_leave_trusted(prev);
    rt_mutex_release(&s->lock);
}

static rt_err_t bt_hid_notify_locked(bt_hid_state_t *s, uint8_t att_idx,
                                     const uint8_t *payload, uint16_t len)
{
    if (!s->hids_hdl || s->conn_idx == INVALID_CONN_IDX || !s->encrypted)
        return -RT_ERROR;

    sibles_value_t val;
    val.hdl = s->hids_hdl;
    val.idx = att_idx;
    val.len = len;
    val.value = (uint8_t *)payload;

    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    int written = sibles_write_value(s->conn_idx, &val);
    epd_memory_owner_leave_trusted(prev);

    if (written == (int)len) return RT_EOK;
    if (written == 0) return -RT_EBUSY;
    return -RT_ERROR;
}

static rt_err_t bt_hid_send_kbd_report_locked(bt_hid_state_t *s, const uint8_t report[8])
{
    memcpy(s->kbd_report, report, 8);
    uint8_t idx = (s->protocol_mode == 0u) ? HIDS_IDX_BOOT_KBD_IN_VAL : HIDS_IDX_KBD_IN_VAL;
    return bt_hid_notify_locked(s, idx, s->kbd_report, 8u);
}

static rt_err_t bt_hid_send_cons_report_locked(bt_hid_state_t *s, const uint8_t report[2])
{
    memcpy(s->cons_report, report, 2);
    return bt_hid_notify_locked(s, HIDS_IDX_CONS_IN_VAL, s->cons_report, 2u);
}

static void bt_hid_kbd_release_fn(struct rt_work *work, void *work_data)
{
    (void)work;
    bt_hid_state_t *s = (bt_hid_state_t *)work_data;
    if (!s) return;

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (s->kbd_tap_pending)
    {
        s->kbd_tap_pending = false;
        if (s->conn_idx != INVALID_CONN_IDX && s->encrypted)
        {
            static const uint8_t k_zero[8] = {0};
            (void)bt_hid_send_kbd_report_locked(s, k_zero);
        }
        else
        {
            memset(s->kbd_report, 0, sizeof(s->kbd_report));
        }
    }
    rt_mutex_release(&s->lock);
}

static void bt_hid_cons_release_fn(struct rt_work *work, void *work_data)
{
    (void)work;
    bt_hid_state_t *s = (bt_hid_state_t *)work_data;
    if (!s) return;

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (s->cons_tap_pending)
    {
        s->cons_tap_pending = false;
        if (s->conn_idx != INVALID_CONN_IDX && s->encrypted)
        {
            static const uint8_t k_zero[2] = {0};
            (void)bt_hid_send_cons_report_locked(s, k_zero);
        }
        else
        {
            memset(s->cons_report, 0, sizeof(s->cons_report));
        }
    }
    rt_mutex_release(&s->lock);
}

static void bt_hid_cancel_taps_locked(bt_hid_state_t *s)
{
    if (s->kbd_tap_pending)
    {
        s->kbd_tap_pending = false;
        rt_work_cancel(&s->kbd_release_work);
    }
    if (s->cons_tap_pending)
    {
        s->cons_tap_pending = false;
        rt_work_cancel(&s->cons_release_work);
    }
}

static void bt_hid_stop_radio_locked(bt_hid_state_t *s, bool disconnect_link)
{
    s->adv_wanted = false;
    bt_hid_cancel_taps_locked(s);

    if (s->adv_state == BT_HID_ADV_STARTED)
    {
        s->adv_state = BT_HID_ADV_STOPPING;
        epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
        if (sibles_advertising_stop(g_bt_hid_adv_ctx) != SIBLES_ADV_NO_ERR)
            s->adv_state = BT_HID_ADV_READY;
        epd_memory_owner_leave_trusted(prev);
    }
    if (disconnect_link && s->conn_idx != INVALID_CONN_IDX)
    {
        s->manual_disconnect = true;
        epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
        connection_manager_disconnect(s->conn_idx);
        epd_memory_owner_leave_trusted(prev);
    }
    ++s->revision;
}

static int bt_hid_ble_event_handler(uint16_t event_id, uint8_t *data, uint16_t len, uint32_t context)
{
    (void)len;
    (void)context;

    if (event_id == BLE_POWER_ON_IND)
    {
        g_bt_hid_ble_powered = true;
        bt_hid_state_t *s = bt_hid_ensure_state();
        if (s) rt_work_submit(&s->init_work, 0);
        return 0;
    }

    bt_hid_state_t *s = g_bt_hid;
    if (!s) return 0;

    switch (event_id)
    {
    case BLE_GAP_CONNECTED_IND:
    {
        ble_gap_connect_ind_t *ind = (ble_gap_connect_ind_t *)data;
        if (!ind) break;
        /* Only track slave (peripheral) links for HID remote. */
        if (ind->role != 1u) break;
        s->conn_idx = ind->conn_idx;
        memcpy(s->peer_addr, ind->peer_addr.addr, BD_ADDR_LEN);
        /* Legacy connectable advertising automatically stops when a central connects. */
        if (s->adv_state == BT_HID_ADV_STARTED || s->adv_state == BT_HID_ADV_STARTING)
            s->adv_state = BT_HID_ADV_READY;
        s->encrypted = (connection_manager_get_enc_state(ind->conn_idx) == ENC_STATE_ON);
        s->bonded = (connection_manager_get_bond_state(ind->conn_idx) == BOND_STATE_BONDED);
        s->protocol_mode = 1u;
        s->led_state = 0u;
        s->manual_disconnect = false;
        s->conn_param_requested = false;
        memset(s->kbd_report, 0, sizeof(s->kbd_report));
        memset(s->cons_report, 0, sizeof(s->cons_report));
        ++s->revision;
        LOG_I("BLE HID connected conn=%u enc=%u bond=%u",
              (unsigned)ind->conn_idx, (unsigned)s->encrypted, (unsigned)s->bonded);
        if (!s->acquired || s->suspending || !btpan_is_bluetooth_allowed())
        {
            connection_manager_disconnect(ind->conn_idx);
        }
        break;
    }
    case BLE_GAP_ENCRYPT_IND:
    {
        ble_gap_encrypt_ind_t *ind = (ble_gap_encrypt_ind_t *)data;
        if (!ind || ind->conn_idx != s->conn_idx) break;
        s->encrypted = true;
        s->bonded = (connection_manager_get_bond_state(ind->conn_idx) == BOND_STATE_BONDED);
        s->bond_count = bt_hid_count_bonds();
        ++s->revision;
        LOG_I("BLE HID encrypted conn=%u bonded=%u bonds=%u",
              (unsigned)ind->conn_idx, (unsigned)s->bonded, (unsigned)s->bond_count);
        if (!s->conn_param_requested && !s->suspending)
        {
            s->conn_param_requested = true;
            connection_manager_update_parameter(
                ind->conn_idx, CONNECTION_MANAGER_INTERVAL_HIGH_PERFORMANCE, NULL);
        }
        break;
    }
    case CONNECTION_MANAGER_PAIRING_SUCCEED:
    {
        s->bond_count = bt_hid_count_bonds();
        if (s->conn_idx != INVALID_CONN_IDX)
        {
            s->bonded = true;
            s->encrypted = true;
        }
        ++s->revision;
        LOG_I("BLE HID pairing succeeded (bonds=%u)", (unsigned)s->bond_count);
        break;
    }
    case CONNECTION_MANAGER_PAIRING_FAILED:
    {
        ++s->revision;
        LOG_W("BLE HID pairing failed");
        break;
    }
    case BLE_GAP_DISCONNECTED_IND:
    {
        ble_gap_disconnected_ind_t *ind = (ble_gap_disconnected_ind_t *)data;
        if (!ind || ind->conn_idx != s->conn_idx) break;
        LOG_I("BLE HID disconnected conn=%u reason=0x%02X",
              (unsigned)ind->conn_idx, (unsigned)ind->reason);
        s->conn_idx = INVALID_CONN_IDX;
        s->encrypted = false;
        s->bonded = false;
        s->led_state = 0u;
        s->conn_param_requested = false;
        memset(s->peer_addr, 0, sizeof(s->peer_addr));
        memset(s->kbd_report, 0, sizeof(s->kbd_report));
        memset(s->cons_report, 0, sizeof(s->cons_report));
        bt_hid_cancel_taps_locked(s);
        s->bond_count = bt_hid_count_bonds();
        ++s->revision;
        /* Automatically re-advertise on link drop only if caller still wants remote active. */
        if (s->acquired && s->adv_wanted && !s->suspending &&
            !s->manual_disconnect && btpan_is_bluetooth_allowed())
        {
            rt_work_submit(&s->adv_work, 0);
        }
        s->manual_disconnect = false;
        break;
    }
    default:
        break;
    }
    return 0;
}
/* Run at low priority so connection_manager and bt_pan update link/activity state first. */
BLE_EVENT_REGISTER_LOW(bt_hid_ble_event_handler, NULL);

static epd_bt_hid_state_t bt_hid_compute_state_locked(const bt_hid_state_t *s)
{
    if (!s->ble_ready || !s->services_registered || !btpan_is_bluetooth_allowed() || !s->acquired)
        return EPD_BT_HID_OFF;
    if (s->conn_idx != INVALID_CONN_IDX)
        return s->encrypted ? EPD_BT_HID_READY : EPD_BT_HID_CONNECTED;
    if (s->adv_state == BT_HID_ADV_STARTED || s->adv_state == BT_HID_ADV_STARTING)
        return EPD_BT_HID_ADVERTISING;
    return EPD_BT_HID_IDLE;
}

/* ==================== Public API ==================== */

rt_err_t epd_bt_hid_acquire(void)
{
    bt_hid_state_t *s = bt_hid_ensure_state();
    if (!s) return -RT_ENOMEM;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (g_bt_hid_ble_powered && !s->ble_ready)
    {
        epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
        s->ble_ready = true;
        bt_hid_register_services_sys(s);
        epd_memory_owner_leave_trusted(prev);
    }
    rt_err_t res = RT_EOK;
    if (s->acquired && s->owner != caller)
    {
        res = -RT_EBUSY;
    }
    else
    {
        s->acquired = true;
        s->owner = caller;
        s->bond_count = bt_hid_count_bonds();
        ++s->revision;
    }
    rt_mutex_release(&s->lock);
    return res;
}

void epd_bt_hid_release(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (s->acquired && s->owner == caller)
    {
        s->acquired = false;
        s->owner = EPD_MEMORY_OWNER_INVALID;
        s->resume_adv = false;
        bt_hid_stop_radio_locked(s, true);
    }
    rt_mutex_release(&s->lock);
}

rt_err_t epd_bt_hid_set_device_name(const char *name)
{
    size_t len = 0;
    if (!bt_hid_validate_utf8_name(name, &len)) return -RT_EINVAL;

    bt_hid_state_t *s = bt_hid_ensure_state();
    if (!s) return -RT_ENOMEM;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (s->acquired && s->owner != caller)
    {
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    if (strcmp(s->device_name, name) != 0)
    {
        memcpy(s->device_name, name, len + 1);
        s->name_dirty = true;
        ++s->revision;
        if (s->ble_ready)
        {
            epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
            bt_hid_apply_gap_name_sys(s->device_name);
            if (s->adv_initialized &&
                (s->adv_state == BT_HID_ADV_READY || s->adv_state == BT_HID_ADV_STARTED))
            {
                if (bt_hid_configure_adv_sys(s, s->device_name, true))
                    s->name_dirty = false;
            }
            epd_memory_owner_leave_trusted(prev);
        }
    }
    rt_mutex_release(&s->lock);
    return RT_EOK;
}

rt_err_t epd_bt_hid_start_advertising(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return -RT_ERROR;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (!s->acquired || s->owner != caller)
    {
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    if (!btpan_is_bluetooth_allowed() || !s->ble_ready || !s->services_registered)
    {
        rt_mutex_release(&s->lock);
        return -RT_EIO;
    }
    if (s->suspending)
    {
        s->resume_adv = true;
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    s->manual_disconnect = false;
    s->adv_wanted = true;
    ++s->revision;
    bool submit = (s->conn_idx == INVALID_CONN_IDX);
    rt_mutex_release(&s->lock);

    if (submit) rt_work_submit(&s->adv_work, 0);
    return RT_EOK;
}

rt_err_t epd_bt_hid_stop_advertising(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return RT_EOK;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (s->acquired && s->owner != caller)
    {
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    s->adv_wanted = false;
    s->resume_adv = false;
    if (s->adv_state == BT_HID_ADV_STARTED)
    {
        s->adv_state = BT_HID_ADV_STOPPING;
        epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
        if (sibles_advertising_stop(g_bt_hid_adv_ctx) != SIBLES_ADV_NO_ERR)
            s->adv_state = BT_HID_ADV_READY;
        epd_memory_owner_leave_trusted(prev);
    }
    ++s->revision;
    rt_mutex_release(&s->lock);
    return RT_EOK;
}

rt_err_t epd_bt_hid_disconnect(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return RT_EOK;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (s->acquired && s->owner != caller)
    {
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    s->resume_adv = false;
    bt_hid_stop_radio_locked(s, true);
    rt_mutex_release(&s->lock);
    return RT_EOK;
}

rt_err_t epd_bt_hid_clear_bonds(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return -RT_ERROR;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (s->acquired && s->owner != caller)
    {
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    s->resume_adv = false;
    bt_hid_stop_radio_locked(s, true);

    rt_err_t res = RT_EOK;
#ifndef BLE_CM_BOND_DISABLE
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    uint8_t cm_ret = connection_manager_delete_all_bond();
    epd_memory_owner_leave_trusted(prev);
    if (cm_ret != CM_STATUS_OK && cm_ret != CM_FLASH_PEDING)
        res = -RT_ERROR;
#endif
    s->bond_count = bt_hid_count_bonds();
    ++s->revision;
    rt_mutex_release(&s->lock);
    return res;
}

rt_err_t epd_bt_hid_get_status(epd_bt_hid_status_t *out)
{
    if (!out) return -RT_EINVAL;
    memset(out, 0, sizeof(*out));
    out->supported = true;
    out->bt_enabled = btpan_is_bluetooth_allowed();
    memcpy(out->device_name, BT_HID_DEFAULT_NAME, sizeof(BT_HID_DEFAULT_NAME));

    bt_hid_state_t *s = g_bt_hid;
    if (!s) return RT_EOK;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    out->state = bt_hid_compute_state_locked(s);
    out->revision = s->revision;
    out->bt_enabled = btpan_is_bluetooth_allowed();
    out->acquired = s->acquired;
    out->owned_by_caller = s->acquired && (s->owner == caller);
    out->encrypted = s->encrypted;
    out->bonded = s->bonded;
    out->bond_count = s->bond_count;
    out->led_state = s->led_state;
    memcpy(out->peer_addr, s->peer_addr, BD_ADDR_LEN);
    memcpy(out->local_addr, s->local_addr, BD_ADDR_LEN);
    memcpy(out->device_name, s->device_name, sizeof(out->device_name));
    rt_mutex_release(&s->lock);
    return RT_EOK;
}

rt_err_t epd_bt_hid_send_keyboard(uint8_t modifiers,
                                  const uint8_t keys[EPD_BT_HID_MAX_KEYS],
                                  uint8_t key_count)
{
    if (key_count > 0 && !keys) return -RT_EINVAL;
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return -RT_ERROR;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (!s->acquired || s->owner != caller)
    {
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    if (bt_hid_compute_state_locked(s) != EPD_BT_HID_READY)
    {
        rt_mutex_release(&s->lock);
        return -RT_EIO;
    }
    if (s->kbd_tap_pending)
    {
        s->kbd_tap_pending = false;
        rt_work_cancel(&s->kbd_release_work);
    }
    uint8_t report[8];
    bt_hid_pack_keyboard_report(report, modifiers, keys, key_count);
    rt_err_t res = bt_hid_send_kbd_report_locked(s, report);
    rt_mutex_release(&s->lock);
    return res;
}

rt_err_t epd_bt_hid_send_key(uint8_t modifiers, uint8_t keycode, uint16_t hold_ms)
{
    if (modifiers == 0 && keycode == 0) return -RT_EINVAL;
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return -RT_ERROR;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    uint16_t ms = bt_hid_clamp_tap_ms(hold_ms);

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (!s->acquired || s->owner != caller)
    {
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    if (bt_hid_compute_state_locked(s) != EPD_BT_HID_READY)
    {
        rt_mutex_release(&s->lock);
        return -RT_EIO;
    }
    /* If a previous tap has not auto-released yet, emit its release first so rapid taps stay crisp. */
    if (s->kbd_tap_pending)
    {
        s->kbd_tap_pending = false;
        rt_work_cancel(&s->kbd_release_work);
        static const uint8_t k_zero[8] = {0};
        (void)bt_hid_send_kbd_report_locked(s, k_zero);
    }
    uint8_t report[8];
    uint8_t k[1] = {keycode};
    bt_hid_pack_keyboard_report(report, modifiers, keycode ? k : NULL, keycode ? 1u : 0u);
    rt_err_t res = bt_hid_send_kbd_report_locked(s, report);
    if (res == RT_EOK)
    {
        s->kbd_tap_pending = true;
        rt_work_submit(&s->kbd_release_work, rt_tick_from_millisecond(ms));
    }
    rt_mutex_release(&s->lock);
    return res;
}

rt_err_t epd_bt_hid_send_consumer(uint16_t usage, uint16_t hold_ms)
{
    if (usage == 0 || usage > 0x03FFu) return -RT_EINVAL;
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return -RT_ERROR;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    uint16_t ms = bt_hid_clamp_tap_ms(hold_ms);

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (!s->acquired || s->owner != caller)
    {
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    if (bt_hid_compute_state_locked(s) != EPD_BT_HID_READY)
    {
        rt_mutex_release(&s->lock);
        return -RT_EIO;
    }
    if (s->cons_tap_pending)
    {
        s->cons_tap_pending = false;
        rt_work_cancel(&s->cons_release_work);
        static const uint8_t k_zero[2] = {0};
        (void)bt_hid_send_cons_report_locked(s, k_zero);
    }
    uint8_t report[2];
    bt_hid_pack_consumer_report(report, usage);
    rt_err_t res = bt_hid_send_cons_report_locked(s, report);
    if (res == RT_EOK)
    {
        s->cons_tap_pending = true;
        rt_work_submit(&s->cons_release_work, rt_tick_from_millisecond(ms));
    }
    rt_mutex_release(&s->lock);
    return res;
}

rt_err_t epd_bt_hid_release_all(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return RT_EOK;

    epd_memory_owner_t caller = bt_hid_caller_owner();
    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (s->acquired && s->owner != caller)
    {
        rt_mutex_release(&s->lock);
        return -RT_EBUSY;
    }
    bt_hid_cancel_taps_locked(s);
    rt_err_t res = RT_EOK;
    if (s->conn_idx != INVALID_CONN_IDX && s->encrypted)
    {
        static const uint8_t k_zero8[8] = {0};
        static const uint8_t k_zero2[2] = {0};
        rt_err_t r1 = bt_hid_send_kbd_report_locked(s, k_zero8);
        rt_err_t r2 = bt_hid_send_cons_report_locked(s, k_zero2);
        res = (r1 != RT_EOK) ? r1 : r2;
    }
    else
    {
        memset(s->kbd_report, 0, sizeof(s->kbd_report));
        memset(s->cons_report, 0, sizeof(s->cons_report));
    }
    rt_mutex_release(&s->lock);
    return res;
}

/* ==================== Internal Platform Lifecycle Hooks ==================== */

void bt_hid_platform_owner_closed(epd_memory_owner_t owner)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s || owner == EPD_MEMORY_OWNER_INVALID) return;

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (s->acquired && s->owner == owner)
    {
        LOG_I("Releasing BLE HID on owner %u close", (unsigned)owner);
        s->acquired = false;
        s->owner = EPD_MEMORY_OWNER_INVALID;
        s->resume_adv = false;
        bt_hid_stop_radio_locked(s, true);
    }
    rt_mutex_release(&s->lock);
}

void bt_hid_platform_force_stop(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return;

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    s->resume_adv = false;
    bt_hid_stop_radio_locked(s, true);
    rt_mutex_release(&s->lock);
}

rt_err_t bt_hid_platform_suspend(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return RT_EOK;

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (!s->suspending)
    {
        s->suspending = true;
        s->suspend_started = rt_tick_get();
        s->resume_adv = s->acquired && s->adv_wanted && s->conn_idx == INVALID_CONN_IDX;
        bt_hid_stop_radio_locked(s, true);
    }
    rt_mutex_release(&s->lock);
    return RT_EOK;
}

rt_err_t bt_hid_platform_suspend_result(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return RT_EOK;

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    if (!s->suspending)
    {
        rt_mutex_release(&s->lock);
        return RT_EOK;
    }
    bool adv_busy = (s->adv_state == BT_HID_ADV_STARTING ||
                     s->adv_state == BT_HID_ADV_STARTED ||
                     s->adv_state == BT_HID_ADV_STOPPING);
    bool link_busy = (s->conn_idx != INVALID_CONN_IDX) || !btpan_ble_is_quiet();
    rt_err_t res = RT_EOK;
    if (adv_busy || link_busy)
    {
        if ((rt_tick_t)(rt_tick_get() - s->suspend_started) >=
            rt_tick_from_millisecond(BT_HID_SUSPEND_TIMEOUT_MS))
            res = -RT_ETIMEOUT;
        else
            res = -RT_EBUSY;
    }
    rt_mutex_release(&s->lock);
    return res;
}

void bt_hid_platform_resume(void)
{
    bt_hid_state_t *s = g_bt_hid;
    if (!s) return;

    rt_mutex_take(&s->lock, RT_WAITING_FOREVER);
    bool should_adv = s->suspending && s->resume_adv && s->acquired &&
                      btpan_is_bluetooth_allowed();
    s->suspending = false;
    s->resume_adv = false;
    if (should_adv)
    {
        s->adv_wanted = true;
        s->manual_disconnect = false;
    }
    ++s->revision;
    rt_mutex_release(&s->lock);

    if (should_adv) rt_work_submit(&s->adv_work, 0);
}

/* ==================== Debug Shell Command (`bt_hid`) ==================== */

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static const char *bt_hid_state_str(epd_bt_hid_state_t st)
{
    switch (st)
    {
    case EPD_BT_HID_OFF:         return "off";
    case EPD_BT_HID_IDLE:        return "idle";
    case EPD_BT_HID_ADVERTISING: return "advertising";
    case EPD_BT_HID_CONNECTED:   return "connected";
    case EPD_BT_HID_READY:       return "ready";
    default:                     return "unknown";
    }
}

static int cmd_bt_hid(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0)
    {
        epd_bt_hid_status_t st;
        epd_bt_hid_get_status(&st);
        rt_kprintf("bt_hid: state=%s bt=%d acq=%d enc=%d bond=%d bonds=%u led=0x%02x rev=%lu "
                   "name=\"%s\" local=%02X:%02X:%02X:%02X:%02X:%02X "
                   "peer=%02X:%02X:%02X:%02X:%02X:%02X\n",
                   bt_hid_state_str(st.state), st.bt_enabled, st.acquired,
                   st.encrypted, st.bonded, (unsigned)st.bond_count, (unsigned)st.led_state,
                   (unsigned long)st.revision, st.device_name,
                   st.local_addr[5], st.local_addr[4], st.local_addr[3],
                   st.local_addr[2], st.local_addr[1], st.local_addr[0],
                   st.peer_addr[5], st.peer_addr[4], st.peer_addr[3],
                   st.peer_addr[2], st.peer_addr[1], st.peer_addr[0]);
        return 0;
    }
    if (strcmp(argv[1], "start") == 0)
    {
        rt_err_t r = epd_bt_hid_acquire();
        if (r == RT_EOK) r = epd_bt_hid_start_advertising();
        rt_kprintf("bt_hid start: %d\n", r);
        return r;
    }
    if (strcmp(argv[1], "stop") == 0)
    {
        epd_bt_hid_release();
        rt_kprintf("bt_hid stop: ok\n");
        return 0;
    }
    if (strcmp(argv[1], "disc") == 0)
    {
        rt_err_t r = epd_bt_hid_disconnect();
        rt_kprintf("bt_hid disc: %d\n", r);
        return r;
    }
    if (strcmp(argv[1], "clear") == 0)
    {
        rt_err_t r = epd_bt_hid_clear_bonds();
        rt_kprintf("bt_hid clear: %d\n", r);
        return r;
    }
    if (strcmp(argv[1], "name") == 0 && argc >= 3)
    {
        rt_err_t r = epd_bt_hid_set_device_name(argv[2]);
        rt_kprintf("bt_hid name: %d\n", r);
        return r;
    }
    if (strcmp(argv[1], "key") == 0 && argc >= 3)
    {
        uint8_t key = (uint8_t)strtoul(argv[2], NULL, 0);
        uint8_t mod = (argc >= 4) ? (uint8_t)strtoul(argv[3], NULL, 0) : 0u;
        uint16_t hold = (argc >= 5) ? (uint16_t)strtoul(argv[4], NULL, 0) : 0u;
        rt_err_t r = epd_bt_hid_send_key(mod, key, hold);
        rt_kprintf("bt_hid key 0x%02x mod=0x%02x: %d\n", (unsigned)key, (unsigned)mod, r);
        return r;
    }
    if (strcmp(argv[1], "consumer") == 0 && argc >= 3)
    {
        uint16_t usage = (uint16_t)strtoul(argv[2], NULL, 0);
        uint16_t hold = (argc >= 4) ? (uint16_t)strtoul(argv[3], NULL, 0) : 0u;
        rt_err_t r = epd_bt_hid_send_consumer(usage, hold);
        rt_kprintf("bt_hid consumer 0x%04x: %d\n", (unsigned)usage, r);
        return r;
    }
    if (strcmp(argv[1], "release") == 0)
    {
        rt_err_t r = epd_bt_hid_release_all();
        rt_kprintf("bt_hid release: %d\n", r);
        return r;
    }
    rt_kprintf("usage: bt_hid [status|start|stop|disc|clear|name <str>|key <hid> [mod] [ms]|consumer <usage> [ms]|release]\n");
    return -RT_EINVAL;
}
MSH_CMD_EXPORT_ALIAS(cmd_bt_hid, bt_hid, BLE HID remote control diagnostic);
#endif

#elif !defined(EPD_BT_HID_HOST_TEST)

/* Fallback stubs when BLE HOGP is disabled in Kconfig. */
rt_err_t epd_bt_hid_acquire(void) { return -RT_ENOSYS; }
void epd_bt_hid_release(void) {}
rt_err_t epd_bt_hid_set_device_name(const char *name) { (void)name; return -RT_ENOSYS; }
rt_err_t epd_bt_hid_start_advertising(void) { return -RT_ENOSYS; }
rt_err_t epd_bt_hid_stop_advertising(void) { return RT_EOK; }
rt_err_t epd_bt_hid_disconnect(void) { return RT_EOK; }
rt_err_t epd_bt_hid_clear_bonds(void) { return -RT_ENOSYS; }
rt_err_t epd_bt_hid_get_status(epd_bt_hid_status_t *out)
{
    if (!out) return -RT_EINVAL;
    memset(out, 0, sizeof(*out));
    return RT_EOK;
}
rt_err_t epd_bt_hid_send_keyboard(uint8_t modifiers,
                                  const uint8_t keys[EPD_BT_HID_MAX_KEYS],
                                  uint8_t key_count)
{
    (void)modifiers; (void)keys; (void)key_count;
    return -RT_ENOSYS;
}
rt_err_t epd_bt_hid_send_key(uint8_t modifiers, uint8_t keycode, uint16_t hold_ms)
{
    (void)modifiers; (void)keycode; (void)hold_ms;
    return -RT_ENOSYS;
}
rt_err_t epd_bt_hid_send_consumer(uint16_t usage, uint16_t hold_ms)
{
    (void)usage; (void)hold_ms;
    return -RT_ENOSYS;
}
rt_err_t epd_bt_hid_release_all(void) { return RT_EOK; }
void bt_hid_platform_owner_closed(epd_memory_owner_t owner) { (void)owner; }
void bt_hid_platform_force_stop(void) {}
rt_err_t bt_hid_platform_suspend(void) { return RT_EOK; }
rt_err_t bt_hid_platform_suspend_result(void) { return RT_EOK; }
void bt_hid_platform_resume(void) {}

#endif /* !EPD_BT_HID_HOST_TEST */

#ifndef EPD_BT_HID_HOST_TEST
RTM_EXPORT(epd_bt_hid_acquire);
RTM_EXPORT(epd_bt_hid_release);
RTM_EXPORT(epd_bt_hid_set_device_name);
RTM_EXPORT(epd_bt_hid_start_advertising);
RTM_EXPORT(epd_bt_hid_stop_advertising);
RTM_EXPORT(epd_bt_hid_disconnect);
RTM_EXPORT(epd_bt_hid_clear_bonds);
RTM_EXPORT(epd_bt_hid_get_status);
RTM_EXPORT(epd_bt_hid_send_keyboard);
RTM_EXPORT(epd_bt_hid_send_key);
RTM_EXPORT(epd_bt_hid_send_consumer);
RTM_EXPORT(epd_bt_hid_release_all);
#endif
