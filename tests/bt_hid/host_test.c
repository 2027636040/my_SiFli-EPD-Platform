/* Host unit tests for src/services/net/bt_hid.c pure protocol & validation helpers. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int rt_err_t;
typedef size_t rt_size_t;
#define RT_EOK 0
#define RT_ERROR 1
#define RT_EINVAL 10

#define EPD_BT_HID_HOST_TEST 1
#include "../../src/services/net/bt_hid.c"

static void test_utf8_name_validation(void)
{
    size_t len = 0;
    assert(!bt_hid_validate_utf8_name(NULL, &len));
    assert(!bt_hid_validate_utf8_name("", &len));
    assert(!bt_hid_validate_utf8_name("Bad\x01Name", &len));
    assert(!bt_hid_validate_utf8_name("Bad\x7FName", &len));
    assert(!bt_hid_validate_utf8_name("1234567890123456789012345", &len)); /* 25 > 24 */
    assert(bt_hid_validate_utf8_name("123456789012345678901234", &len) && len == 24);
    assert(bt_hid_validate_utf8_name("SiFli EPD Remote", &len) && len == 16);
    assert(bt_hid_validate_utf8_name("\xE5\xA2\xA8\xE6\xB0\xB4\xE5\xB1\x8F\xE9\x81\xA5\xE6\x8E\xA7", &len) && len == 15);
    /* Invalid truncated UTF-8 & overlong encoding & surrogate */
    assert(!bt_hid_validate_utf8_name("\xE5\xA2", &len));
    assert(!bt_hid_validate_utf8_name("\xC0\xAF", &len));
    assert(!bt_hid_validate_utf8_name("\xED\xA0\x80", &len));
}

static void test_static_random_address_derivation(void)
{
    uint8_t pub[6] = {0x44, 0x50, 0x45, 0x56, 0x42, 0x02};
    uint8_t out1[6], out2[6];
    bt_hid_derive_static_random_addr(pub, out1);
    bt_hid_derive_static_random_addr(pub, out2);
    /* Deterministic across reboots */
    assert(memcmp(out1, out2, 6) == 0);
    /* Distinct from Classic public BD_ADDR */
    assert(memcmp(out1, pub, 6) != 0);
    /* BLE Core Spec static random address requires two MSBs == 11 */
    assert((out1[5] & 0xC0u) == 0xC0u);

    /* Corner cases: all-zero and all-one lower 46 bits must be fixed up */
    uint8_t zpub[6] = {0x5A, 0x3C, 0x00, 0x00, 0x00, 0x00};
    bt_hid_derive_static_random_addr(zpub, out1);
    assert((out1[5] & 0xC0u) == 0xC0u);
    assert((out1[0] | out1[1] | out1[2] | out1[3] | out1[4] | (out1[5] & 0x3Fu)) != 0);

    uint8_t fpub[6] = {0xA5, 0xC3, 0xFF, 0xFF, 0xFF, 0xFF};
    bt_hid_derive_static_random_addr(fpub, out1);
    assert((out1[5] & 0xC0u) == 0xC0u);
    assert(!(out1[0] == 0xFF && out1[1] == 0xFF && out1[2] == 0xFF &&
             out1[3] == 0xFF && out1[4] == 0xFF && (out1[5] & 0x3Fu) == 0x3Fu));
}

static void test_report_packing_and_clamping(void)
{
    assert(bt_hid_clamp_tap_ms(0) == EPD_BT_HID_DEFAULT_TAP_MS);
    assert(bt_hid_clamp_tap_ms(1) == EPD_BT_HID_MIN_TAP_MS);
    assert(bt_hid_clamp_tap_ms(80) == 80);
    assert(bt_hid_clamp_tap_ms(9999) == EPD_BT_HID_MAX_TAP_MS);

    uint8_t rep[8];
    uint8_t keys[6] = {EPD_BT_HID_KEY_C, 0x00, EPD_BT_HID_KEY_C, 0xFF, EPD_BT_HID_KEY_V, EPD_BT_HID_KEY_ENTER};
    bt_hid_pack_keyboard_report(rep, EPD_BT_HID_MOD_LCTRL | EPD_BT_HID_MOD_LSHIFT, keys, 6);
    assert(rep[0] == (EPD_BT_HID_MOD_LCTRL | EPD_BT_HID_MOD_LSHIFT));
    assert(rep[1] == 0);
    assert(rep[2] == EPD_BT_HID_KEY_C);
    assert(rep[3] == EPD_BT_HID_KEY_V);
    assert(rep[4] == EPD_BT_HID_KEY_ENTER);
    assert(rep[5] == 0 && rep[6] == 0 && rep[7] == 0);

    bt_hid_pack_keyboard_report(rep, 0, NULL, 0);
    for (unsigned i = 0; i < 8; ++i) assert(rep[i] == 0);

    uint8_t crep[2];
    bt_hid_pack_consumer_report(crep, EPD_BT_HID_CONSUMER_PLAY_PAUSE);
    assert(crep[0] == 0xCDu && crep[1] == 0x00u);
    bt_hid_pack_consumer_report(crep, EPD_BT_HID_CONSUMER_AC_BACK);
    assert(crep[0] == 0x24u && crep[1] == 0x02u);
    bt_hid_pack_consumer_report(crep, 0xFFFFu);
    assert(crep[0] == 0x00u && crep[1] == 0x00u);
}

static void test_hid_report_map_structure(void)
{
    /* Walk HID short items to verify balanced Collections, Report IDs 1 & 2, and exact end. */
    size_t i = 0;
    int depth = 0;
    bool seen_id1 = false, seen_id2 = false;
    while (i < sizeof(k_hid_report_map))
    {
        uint8_t hdr = k_hid_report_map[i++];
        assert(hdr != 0xFEu); /* No long items */
        uint8_t size_code = hdr & 0x03u;
        size_t sz = (size_code == 3u) ? 4u : size_code;
        assert(i + sz <= sizeof(k_hid_report_map));
        uint8_t tag = hdr & 0xFCu;
        if (tag == 0xA0u) ++depth;      /* Collection */
        else if (tag == 0xC0u) --depth; /* End Collection */
        else if (tag == 0x84u && sz == 1u)
        {
            if (k_hid_report_map[i] == 1u) seen_id1 = true;
            if (k_hid_report_map[i] == 2u) seen_id2 = true;
        }
        assert(depth >= 0);
        i += sz;
    }
    assert(depth == 0);
    assert(seen_id1 && seen_id2);
    /* Verify unsigned 2-byte max (0x26, 0xE7, 0x00) instead of buggy signed 1-byte 0x25, 0xE7 */
    bool found_unsigned_231 = false;
    for (size_t k = 0; k + 2 < sizeof(k_hid_report_map); ++k)
        if (k_hid_report_map[k] == 0x26u && k_hid_report_map[k + 1] == 0xE7u && k_hid_report_map[k + 2] == 0x00u)
            found_unsigned_231 = true;
    assert(found_unsigned_231);
}

int main(void)
{
    test_utf8_name_validation();
    test_static_random_address_derivation();
    test_report_packing_and_clamping();
    test_hid_report_map_structure();
    printf("bt_hid host tests: PASS (4/4)\n");
    return 0;
}
