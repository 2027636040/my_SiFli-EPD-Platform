/*
 * SPDX-FileCopyrightText: 2019-2026 SiFli Technologies(Nanjing) Co., Ltd
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lvgl.h"
#include "ui/platform/epd_input.h"
#include "ui/platform/epd_app.h"
#include "platform/epd_memory_manager.h"
#include "boards/controls/buttons.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)
enum { UI_SETTING_TOUCH };
enum { shell_touch_unlocked };
static bool epd_keyboard_back(lv_obj_t *owner);
static bool mock_locked, mock_sleeping, mock_wake_consume, mock_btn_pressed, mock_edge_valid;
static uint32_t mock_edge_tick;
static unsigned lock_calls, power_menu_calls;
static bool ui_navigation_cancel(void) { return false; }
static bool ui_shell_locked(void) { return mock_locked; }
static void ui_shell_lock(void) { ++lock_calls; }
static void ui_shell_power_menu(void) { ++power_menu_calls; }
static void frontlight_wake(void) {}
static bool ui_settings_enabled(int setting) { (void)setting; return true; }
static bool ui_settings_set(int setting, int value) { (void)setting; (void)value; return true; }
static const char *epd_get_str(int id) { (void)id; return ""; }
void epd_app_toast(const char *text, uint32_t duration_ms) { (void)text; (void)duration_ms; }
static bool epd_power_sleeping(void) { return mock_sleeping; }
static bool epd_power_key_wakeup(void)
{
    if (!mock_wake_consume) return false;
    mock_wake_consume = false;
    epd_input_consume_wakeup();
    return true;
}
static void epd_power_notify(void) {}
static void epd_power_activity(void) {}
static void epd_refresh_request_interaction(void) {}
static void gui_app_exec_now(void) {}
static void gui_app_goback(void) {}
static rt_tick_t rt_tick_get(void) { return lv_tick_get(); }
static rt_tick_t rt_tick_from_millisecond(int ms) { return (rt_tick_t)ms; }
static rt_base_t rt_hw_interrupt_disable(void) { return 0; }
static void rt_hw_interrupt_enable(rt_base_t level) { (void)level; }
void buttons_init(buttons_callback_t callback) { (void)callback; }
bool buttons_pressed(void) { return mock_btn_pressed; }
bool buttons_press_tick(uint32_t *tick)
{
    if (!tick || !mock_edge_valid) return false;
    *tick = mock_edge_tick;
    return true;
}

static uint32_t current, refs[16], parents[16], accounts[16];
static epd_memory_scope_kind_t scopes_kind[16];
static uint32_t captured_owner;
static bool closed[16], fail_enter, close_on_restore;
static unsigned depth, callbacks;
static uint32_t stack[128];
static lv_obj_t *owned_roots[16];

epd_memory_owner_t epd_memory_owner_current(void) { return current == 12 && captured_owner ? captured_owner : current; }
bool epd_memory_owner_retain(epd_memory_owner_t owner)
{
    if (owner >= 16 || (owner && !refs[owner])) return false;
    if (owner) ++refs[owner];
    return true;
}
void epd_memory_owner_release(epd_memory_owner_t owner)
{
    CHECK(owner < 16);
    if (owner) { CHECK(refs[owner] > 0); --refs[owner]; }
}
epd_memory_owner_t epd_memory_owner_enter(epd_memory_owner_t owner)
{
    if (fail_enter || owner >= 16 || (owner && !refs[owner])) return EPD_MEMORY_OWNER_INVALID;
    CHECK(epd_memory_owner_retain(current));
    CHECK(depth < 128);
    stack[depth++] = current;
    uint32_t previous = current;
    current = owner;
    return previous;
}
void epd_memory_owner_leave(epd_memory_owner_t previous)
{
    CHECK(depth && stack[--depth] == previous);
    CHECK(!previous || refs[previous]);
    current = previous;
    epd_memory_owner_release(previous);
    if (close_on_restore && previous == 2) {
        close_on_restore = false;
        closed[1] = true;
    }
}
bool epd_memory_owner_retain_trusted(epd_memory_owner_t owner) { return epd_memory_owner_retain(owner); }
void epd_memory_owner_release_trusted(epd_memory_owner_t owner) { epd_memory_owner_release(owner); }
epd_memory_owner_t epd_memory_owner_enter_trusted(epd_memory_owner_t owner) { return epd_memory_owner_enter(owner); }
void epd_memory_owner_leave_trusted(epd_memory_owner_t previous) { epd_memory_owner_leave(previous); }
bool epd_memory_owner_get(epd_memory_owner_t owner, epd_memory_owner_snapshot_t *out)
{
    if (owner >= 16 || (owner && !refs[owner])) return false;
    *out = (epd_memory_owner_snapshot_t){0};
    out->owner = owner; out->parent = parents[owner];
    out->account = accounts[owner]; out->kind = scopes_kind[owner];
    out->closed = closed[owner]; out->references = refs[owner];
    return true;
}

static epd_memory_owner_t app_lv_owner_of_obj(const lv_obj_t *obj)
{
    for (const lv_obj_t *p = obj; p; p = lv_obj_get_parent(p))
        for (unsigned i = 1; i < 16; ++i)
            if (owned_roots[i] == p) return i;
    return EPD_MEMORY_OWNER_SYSTEM;
}

static bool app_lv_caller_owns_obj(epd_memory_owner_t caller, const lv_obj_t *obj)
{
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return true;
    if (!obj || caller >= 16) return false;
    epd_memory_owner_t owner = app_lv_owner_of_obj(obj);
    if (owner == EPD_MEMORY_OWNER_SYSTEM) return false;
    if (owner == caller) return true;
    return accounts[caller] != 0 && accounts[caller] == accounts[owner] &&
           scopes_kind[caller] != EPD_MEMORY_SCOPE_PAGE;
}

/* Compile the complete production input implementation; only hardware includes
 * are replaced. All LVGL objects, events and groups use the real host library. */
#include "input_impl.inc"

static bool keyboard_deletes;
static bool epd_keyboard_back(lv_obj_t *owner)
{
    if (keyboard_deletes) { keyboard_deletes = false; lv_obj_delete(owner); }
    return false;
}
static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *data)
{ (void)area; (void)data; lv_display_flush_ready(display); }
static uint32_t pixels[160 * 120];
static void check_balanced(void)
{
    CHECK(!scopes && !press_scope && !depth && current == 0);
    for (unsigned i = 1; i < 16; ++i) {
        if (refs[i] != 1) fprintf(stderr, "owner %u refs=%u\n", i, refs[i]);
        CHECK(refs[i] == 1); closed[i] = false; owned_roots[i] = NULL;
    }
}
static void dispatch(lv_obj_t *object)
{
    press_scope = scope_for_owner(object); held_key = BUTTONS_KEY2;
    dispatch_application(EPD_APP_KEY_CLICKED);
}
static void unlisten_self(epd_app_key_t key, epd_app_key_event_t event, void *data)
{
    CHECK(current == 2 && key == EPD_APP_KEY2 && event == EPD_APP_KEY_CLICKED);
    epd_app_input_unlisten(data);
    CHECK(refs[2] > 1); ++callbacks;
}
static void close_self(epd_app_key_t key, epd_app_key_event_t event, void *data)
{
    (void)key; (void)event; (void)data;
    CHECK(current == 2); closed[1] = true;
    epd_input_cleanup_closed(); CHECK(!scopes && refs[2] > 1); ++callbacks;
}
static void noop(epd_app_key_t key, epd_app_key_event_t event, void *data)
{ (void)key; (void)event; (void)data; ++callbacks; }
static bool ops_key(uint32_t key) { CHECK(key == LV_KEY_ESC); ++callbacks; return false; }
static const epd_input_ops_t plain_ops = {NULL, NULL, ops_key};
static lv_group_t *test_group;
static bool replace_ops(uint32_t key)
{
    CHECK(key == LV_KEY_ESC && current == 3);
    epd_input_set_ops(test_group, &plain_ops);
    CHECK(refs[3] > 1); ++callbacks; return true;
}
static const epd_input_ops_t replacing_ops = {replace_ops, NULL, ops_key};

int main(void)
{
    for (unsigned i = 1; i < 16; ++i) refs[i] = 1;
    /* App 1: root=1, page=2, service=3. App 5: root=5, page=6. */
    accounts[1] = accounts[2] = accounts[3] = 1;
    parents[2] = parents[3] = 1;
    scopes_kind[1] = EPD_MEMORY_SCOPE_APP;
    scopes_kind[2] = EPD_MEMORY_SCOPE_PAGE;
    scopes_kind[3] = EPD_MEMORY_SCOPE_SERVICE;
    accounts[5] = accounts[6] = 5;
    parents[6] = 5;
    scopes_kind[5] = EPD_MEMORY_SCOPE_APP;
    scopes_kind[6] = EPD_MEMORY_SCOPE_PAGE;

    lv_init(); lv_display_t *display = lv_display_create(160, 120);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_buffers(display, pixels, NULL, sizeof pixels, LV_DISPLAY_RENDER_MODE_FULL);

    /* 0. Cross-page / system input ownership rejection */
    lv_obj_t *sys_obj = lv_obj_create(lv_screen_active());
    lv_obj_t *app2_obj = lv_obj_create(lv_screen_active());
    owned_roots[6] = app2_obj;
    lv_group_t *sys_grp = epd_app_input_group(sys_obj);
    CHECK(sys_grp != NULL);
    current = 2;
    CHECK(!epd_app_input_group(sys_obj));
    CHECK(!epd_app_input_listen(sys_obj, noop, NULL));
    CHECK(!epd_app_input_group(app2_obj));
    CHECK(!epd_app_input_listen(app2_obj, noop, NULL));
    epd_input_set_ops(sys_grp, &plain_ops);
    CHECK(!scope_for_owner(sys_obj)->ops);
    current = 0;
    lv_obj_delete(sys_obj); lv_obj_delete(app2_obj); check_balanced();

    /* 1. Self-unsubscribe inside callback */
    lv_obj_t *object = lv_obj_create(lv_screen_active());
    owned_roots[2] = object;
    current = 2; CHECK(epd_app_input_listen(object, unlisten_self, object));
    current = 0; dispatch(object); CHECK(callbacks == 1);
    lv_obj_delete(object); check_balanced();

    /* 2. Close self inside callback */
    object = lv_obj_create(lv_screen_active());
    owned_roots[2] = object;
    current = 2; CHECK(epd_app_input_listen(object, close_self, NULL));
    current = 0; dispatch(object); CHECK(callbacks == 2);
    CHECK(lv_obj_is_valid(object)); lv_obj_delete(object); check_balanced();

    /* 3. Root closure removes descendant callbacks on system-created scope of app page */
    object = lv_obj_create(lv_screen_active());
    owned_roots[2] = object;
    test_group = epd_app_input_group(object);
    current = 2; CHECK(epd_app_input_listen(object, noop, NULL));
    current = 3; epd_input_set_ops(test_group, &plain_ops);
    current = 0; closed[1] = true; dispatch(object);
    epd_input_cleanup_closed();
    CHECK(callbacks == 2 && !scope_for_owner(object)->callback && !scope_for_owner(object)->ops);
    CHECK(refs[2] == 1 && refs[3] == 1);
    lv_obj_delete(object); check_balanced();

    /* 4. Back button deletion clears scope->back cleanly */
    object = lv_obj_create(lv_screen_active());
    owned_roots[2] = object;
    current = 2; CHECK(epd_app_input_listen(object, noop, NULL));
    lv_obj_t *back = lv_obj_create(object); epd_app_input_back(object, back);
    current = 0; closed[1] = true;
    lv_obj_delete(back);
    CHECK(scope_for_owner(object)->back == NULL);
    epd_input_cleanup_closed(); CHECK(!scopes && refs[2] == 1);
    epd_input_cleanup_closed(); lv_obj_delete(object); check_balanced();

    /* 5. Callback replacement cancels the rest of the same back gesture */
    object = lv_obj_create(lv_screen_active());
    owned_roots[2] = object;
    test_group = epd_app_input_group(object);
    current = 3; epd_input_set_ops(test_group, &replacing_ops);
    current = 0; epd_input_back(); CHECK(callbacks == 3);
    keyboard_deletes = true; epd_input_back(); CHECK(callbacks == 3);
    check_balanced();

    /* 6. Failed context_enter leaves refs balanced */
    object = lv_obj_create(lv_screen_active());
    owned_roots[2] = object;
    current = 2; fail_enter = true;
    CHECK(!epd_app_input_group(object)); CHECK(refs[2] == 1);
    fail_enter = false; CHECK(epd_app_input_listen(object, noop, NULL));
    current = 0; fail_enter = true; dispatch(object);
    fail_enter = false; CHECK(callbacks == 3); lv_obj_delete(object); check_balanced();

    /* 7. Closure during registration does not return reclaimed group */
    object = lv_obj_create(lv_screen_active());
    owned_roots[2] = object;
    current = 2; close_on_restore = true;
    CHECK(!epd_app_input_group(object));
    current = 0; CHECK(!scopes && refs[2] == 1);
    lv_obj_delete(object); check_balanced();

    /* 8. Queued keys dropped after root closure */
    object = lv_obj_create(lv_screen_active());
    owned_roots[2] = object;
    current = 2; CHECK(epd_app_input_listen(object, noop, NULL));
    current = 0; physical_post(BUTTONS_KEY2, true); physical_post(BUTTONS_KEY2, false);
    closed[1] = true; epd_input_process(); CHECK(callbacks == 3 && !scopes);
    lv_obj_delete(object); check_balanced();

    /* 9. Captured owner preservation */
    object = lv_obj_create(lv_screen_active());
    owned_roots[2] = object;
    current = 12; captured_owner = 2;
    CHECK(epd_app_input_listen(object, noop, NULL));
    CHECK(current == 12 && scope_for_owner(object)->scope_owner == 2);
    dispatch(object); CHECK(current == 12 && callbacks == 4);
    epd_app_input_unlisten(object); lv_obj_delete(object);
    CHECK(current == 12); captured_owner = 0; current = 0; check_balanced();

    /* 10. KEY1 3s long-press triggers power menu IMMEDIATELY while still held
     * (compensating for ~240ms ADC delay) and release does not lock screen. */
    lock_calls = power_menu_calls = 0;
    mock_locked = mock_sleeping = mock_wake_consume = false;
    mock_btn_pressed = true;
    mock_edge_valid = true;
    mock_edge_tick = lv_tick_get();
    lv_tick_inc(240); /* simulate 20ms debounce + ~220ms ADC read */
    physical_post(BUTTONS_KEY1, true);
    epd_input_process();
    CHECK(power_menu_calls == 0 && lock_calls == 0);
    CHECK(epd_input_next_delay(10000) == 2760);
    lv_tick_inc(2759);
    epd_input_process();
    CHECK(power_menu_calls == 0);
    lv_tick_inc(1); /* exact 3000ms from physical edge, still held! */
    epd_input_process();
    CHECK(power_menu_calls == 1 && lock_calls == 0);
    mock_btn_pressed = false;
    mock_edge_valid = false;
    physical_post(BUTTONS_KEY1, false);
    epd_input_process();
    CHECK(power_menu_calls == 1 && lock_calls == 0);

    /* 11. KEY1 short press (< 3s) locks screen without power menu. */
    mock_btn_pressed = true;
    mock_edge_valid = true;
    mock_edge_tick = lv_tick_get();
    lv_tick_inc(240);
    physical_post(BUTTONS_KEY1, true);
    epd_input_process();
    lv_tick_inc(300);
    mock_btn_pressed = false;
    mock_edge_valid = false;
    physical_post(BUTTONS_KEY1, false);
    epd_input_process();
    CHECK(power_menu_calls == 1 && lock_calls == 1);

    /* 12. Continuous 3s KEY1 hold from system sleep pops power menu once awake. */
    mock_sleeping = true;
    mock_wake_consume = true;
    mock_btn_pressed = true;
    mock_edge_valid = true;
    mock_edge_tick = lv_tick_get();
    lv_tick_inc(240);
    physical_post(BUTTONS_KEY1, true);
    epd_input_process();
    CHECK(power_menu_calls == 1);
    mock_sleeping = false; /* woke to lock screen while still holding KEY1 */
    lv_tick_inc(2760);
    epd_input_process();
    CHECK(power_menu_calls == 2 && lock_calls == 1);
    mock_btn_pressed = false;
    mock_edge_valid = false;
    physical_post(BUTTONS_KEY1, false);
    epd_input_process();
    CHECK(power_menu_calls == 2 && lock_calls == 1);

    /* 13. Boot-held KEY1 at epd_input_init() is consumed without power menu or lock. */
    mock_btn_pressed = true;
    CHECK(epd_input_init() == RT_EOK);
    lv_tick_inc(4000);
    epd_input_process();
    CHECK(power_menu_calls == 2 && lock_calls == 1);
    mock_btn_pressed = false;
    lv_tick_inc(150);
    epd_input_process();
    CHECK(power_menu_calls == 2 && lock_calls == 1);

    lv_display_delete(display); lv_deinit(); check_balanced();
    printf("PASS input_context: ownership isolation, close, ancestors, self-unsubscribe, replacement, keyboard delete, failed enter, queued keys, power-key 3s hold\n");
    return 0;
}
