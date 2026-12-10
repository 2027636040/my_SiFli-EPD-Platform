/*
 * SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lvgl.h"
#include "app_lv_proxy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)

/* Simulated owner hierarchy:
 *   0: SYSTEM
 *   1: App A root (APP) -> 2: App A page 1 (PAGE), 3: App A page 2 (PAGE), 4: App A service (SERVICE)
 *   5: App B root (APP) -> 6: App B page 1 (PAGE)
 */
enum {
    OWN_SYS = 0,
    OWN_A_ROOT = 1,
    OWN_A_P1 = 2,
    OWN_A_P2 = 3,
    OWN_A_SVC = 4,
    OWN_B_ROOT = 5,
    OWN_B_P1 = 6,
    OWN_MAX = 8
};

static epd_memory_owner_t current_owner = OWN_SYS;
static epd_memory_owner_t owner_parent[OWN_MAX];
static epd_memory_owner_t owner_account[OWN_MAX];
static epd_memory_scope_kind_t owner_scope[OWN_MAX];
static bool owner_closed[OWN_MAX];
static epd_memory_owner_t enter_stack[64];
static unsigned enter_depth;

static lv_obj_t *page_screens[OWN_MAX];
static lv_obj_t *page_overlays[OWN_MAX];
static bool page_active[OWN_MAX];

static uint32_t sim_tick = 1000;
static uint32_t sim_tick_cb(void) { return sim_tick; }
static uint32_t fb_pixels[160 * 120];
static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{ (void)a; (void)px; lv_display_flush_ready(d); }

static void init_owners(void)
{
    memset(owner_closed, 0, sizeof(owner_closed));
    memset(page_screens, 0, sizeof(page_screens));
    memset(page_overlays, 0, sizeof(page_overlays));
    memset(page_active, 0, sizeof(page_active));
    current_owner = OWN_SYS;
    enter_depth = 0;

    owner_parent[OWN_SYS] = OWN_SYS; owner_account[OWN_SYS] = OWN_SYS; owner_scope[OWN_SYS] = EPD_MEMORY_SCOPE_APP;
    owner_parent[OWN_A_ROOT] = OWN_SYS; owner_account[OWN_A_ROOT] = OWN_A_ROOT; owner_scope[OWN_A_ROOT] = EPD_MEMORY_SCOPE_APP;
    owner_parent[OWN_A_P1] = OWN_A_ROOT; owner_account[OWN_A_P1] = OWN_A_ROOT; owner_scope[OWN_A_P1] = EPD_MEMORY_SCOPE_PAGE;
    owner_parent[OWN_A_P2] = OWN_A_ROOT; owner_account[OWN_A_P2] = OWN_A_ROOT; owner_scope[OWN_A_P2] = EPD_MEMORY_SCOPE_PAGE;
    owner_parent[OWN_A_SVC] = OWN_A_ROOT; owner_account[OWN_A_SVC] = OWN_A_ROOT; owner_scope[OWN_A_SVC] = EPD_MEMORY_SCOPE_SERVICE;
    owner_parent[OWN_B_ROOT] = OWN_SYS; owner_account[OWN_B_ROOT] = OWN_B_ROOT; owner_scope[OWN_B_ROOT] = EPD_MEMORY_SCOPE_APP;
    owner_parent[OWN_B_P1] = OWN_B_ROOT; owner_account[OWN_B_P1] = OWN_B_ROOT; owner_scope[OWN_B_P1] = EPD_MEMORY_SCOPE_PAGE;
}

epd_memory_owner_t epd_memory_owner_current(void) { return current_owner; }

bool epd_memory_owner_get(epd_memory_owner_t owner, epd_memory_owner_snapshot_t *out)
{
    if (owner >= OWN_MAX) return false;
    memset(out, 0, sizeof(*out));
    out->owner = owner;
    out->parent = owner_parent[owner];
    out->account = owner_account[owner];
    out->kind = owner_scope[owner];
    out->closed = owner_closed[owner];
    out->references = 1;
    return true;
}

epd_memory_owner_t epd_memory_owner_enter_trusted(epd_memory_owner_t owner)
{
    if (owner >= OWN_MAX) return EPD_MEMORY_OWNER_INVALID;
    CHECK(enter_depth < 64);
    enter_stack[enter_depth++] = current_owner;
    epd_memory_owner_t prev = current_owner;
    current_owner = owner;
    return prev;
}

void epd_memory_owner_leave_trusted(epd_memory_owner_t previous)
{
    CHECK(enter_depth > 0 && enter_stack[enter_depth - 1] == previous);
    --enter_depth;
    current_owner = previous;
}

bool app_lv_owner_matches(epd_memory_owner_t owner, epd_memory_owner_t root)
{
    if (owner >= OWN_MAX || root >= OWN_MAX) return false;
    for (;;)
    {
        if (owner == root) return true;
        if (owner == OWN_SYS) return false;
        owner = owner_parent[owner];
    }
}

bool app_lv_same_app(epd_memory_owner_t a, epd_memory_owner_t b)
{
    if (a >= OWN_MAX || b >= OWN_MAX) return false;
    if (a == b) return true;
    return owner_account[a] != OWN_SYS && owner_account[a] == owner_account[b];
}

bool app_lv_owner_is_open(epd_memory_owner_t owner)
{
    if (owner >= OWN_MAX) return false;
    while (owner != OWN_SYS)
    {
        if (owner_closed[owner]) return false;
        owner = owner_parent[owner];
    }
    return true;
}

epd_memory_owner_t app_lv_owner_of_obj(const lv_obj_t *obj)
{
    if (!obj) return EPD_MEMORY_OWNER_INVALID;
    const lv_obj_t *cur = obj, *root = obj;
    while (cur)
    {
        for (unsigned i = 1; i < OWN_MAX; ++i)
            if (page_overlays[i] == cur) return i;
        root = cur;
        cur = lv_obj_get_parent(cur);
    }
    for (unsigned i = 1; i < OWN_MAX; ++i)
        if (page_screens[i] == root) return i;
    return OWN_SYS;
}

bool app_lv_caller_owns_obj(epd_memory_owner_t caller, const lv_obj_t *obj)
{
    if (caller == OWN_SYS) return true;
    if (!obj || caller >= OWN_MAX) return false;
    epd_memory_owner_t o = app_lv_owner_of_obj(obj);
    if (o == EPD_MEMORY_OWNER_INVALID || o == OWN_SYS) return false;
    if (o == caller) return true;
    if (owner_account[caller] == OWN_SYS || owner_account[caller] != owner_account[o])
        return false;
    return owner_scope[caller] != EPD_MEMORY_SCOPE_PAGE;
}

lv_obj_t *app_lv_page_screen_for_owner(epd_memory_owner_t owner)
{
    if (owner < OWN_MAX && page_screens[owner]) return page_screens[owner];
    if (owner < OWN_MAX && owner_scope[owner] != EPD_MEMORY_SCOPE_PAGE)
        for (unsigned i = 1; i < OWN_MAX; ++i)
            if (owner_account[i] == owner_account[owner] && page_active[i] && page_screens[i])
                return page_screens[i];
    return NULL;
}

static void host_ov_deleted(lv_event_t *e)
{
    unsigned idx = (unsigned)(uintptr_t)lv_event_get_user_data(e);
    if (idx < OWN_MAX && page_overlays[idx] == lv_event_get_target_obj(e))
        page_overlays[idx] = NULL;
}

lv_obj_t *app_lv_page_overlay_for_owner(epd_memory_owner_t owner, bool create)
{
    unsigned slot = 0;
    if (owner < OWN_MAX && page_screens[owner]) slot = owner;
    else if (owner < OWN_MAX && owner_scope[owner] != EPD_MEMORY_SCOPE_PAGE)
    {
        for (unsigned i = 1; i < OWN_MAX; ++i)
            if (owner_account[i] == owner_account[owner] && page_active[i] && page_screens[i])
            { slot = i; break; }
    }
    if (!slot || !app_lv_owner_is_open(slot)) return NULL;
    if (page_overlays[slot]) return page_overlays[slot];
    if (!create) return NULL;
    lv_obj_t *ov = lv_obj_create(lv_layer_top());
    if (!ov) return NULL;
    lv_obj_move_background(ov);
    if (!page_active[slot]) lv_obj_add_flag(ov, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(ov, host_ov_deleted, LV_EVENT_DELETE, (void *)(uintptr_t)slot);
    page_overlays[slot] = ov;
    return ov;
}

void app_lv_page_destroy_overlays_for_owner(epd_memory_owner_t owner)
{
    for (unsigned i = 1; i < OWN_MAX; ++i)
        if (page_overlays[i] && app_lv_owner_matches(i, owner))
        {
            lv_obj_t *ov = page_overlays[i];
            page_overlays[i] = NULL;
            lv_obj_delete(ov);
        }
}

static void assert_all_empty(void)
{
    unsigned sc, ev, tm, an, tl, gr, as;
    app_lv_proxy_stats_for_test(&sc, &ev, &tm, &an, &tl, &gr, &as);
    if (sc || ev || tm || an || tl || gr || as)
        fprintf(stderr, "LEAK: scopes=%u ev=%u tm=%u an=%u tl=%u gr=%u as=%u\n", sc, ev, tm, an, tl, gr, as);
    CHECK(!sc && !ev && !tm && !an && !tl && !gr && !as && enter_depth == 0 && current_owner == OWN_SYS);
}

/* ---------- Callback fixtures ---------- */
static int ud1 = 111, ud2 = 222;
static int click_hits, delete_hits, disp_hits_a, disp_hits_b;
static int timer_hits, async_hits_a, async_hits_b;
static int anim_x_val, anim_y_val, anim_x_del, anim_y_del, tl_val;
static int group_focus_hits, group_edge_hits;
static bool delete_tries_create;

static void ev_cb_1(lv_event_t *e)
{
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    CHECK(epd_lv_proxy_event_get_user_data(e) == &ud1);
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) ++click_hits;
    else if (lv_event_get_code(e) == LV_EVENT_DELETE)
    {
        ++delete_hits;
        if (delete_tries_create)
        {
            CHECK(epd_lv_proxy_timer_create(NULL, 10, NULL) == NULL);
            CHECK(epd_lv_proxy_obj_create(page_screens[OWN_A_P1]) == NULL);
        }
    }
}

static void ev_cb_2(lv_event_t *e)
{
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    CHECK(epd_lv_proxy_event_get_user_data(e) == &ud2);
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) ++click_hits;
    else if (lv_event_get_code(e) == LV_EVENT_DELETE) ++delete_hits;
}

static void ev_self_remove(lv_event_t *e)
{
    lv_obj_t *t = lv_event_get_target_obj(e);
    CHECK(epd_lv_proxy_event_get_user_data(e) == &ud1);
    CHECK(epd_lv_proxy_obj_remove_event_cb_with_user_data(t, ev_self_remove, &ud1) == 1u);
    ++click_hits;
}

static void ev_self_delete_obj(lv_event_t *e)
{
    lv_obj_t *t = lv_event_get_target_obj(e);
    CHECK(epd_lv_proxy_event_get_user_data(e) == &ud2);
    ++click_hits;
    lv_obj_delete(t);
}

static void disp_cb_a(lv_event_t *e)
{
    CHECK(epd_memory_owner_current() == OWN_A_SVC);
    CHECK(epd_lv_proxy_event_get_user_data(e) == &ud1);
    ++disp_hits_a;
}

static void disp_cb_b(lv_event_t *e)
{
    CHECK(epd_memory_owner_current() == OWN_B_P1);
    CHECK(epd_lv_proxy_event_get_user_data(e) == &ud2);
    ++disp_hits_b;
}

static void timer_once_cb(lv_timer_t *t)
{
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    CHECK(epd_lv_proxy_timer_get_user_data(t) == &ud1);
    ++timer_hits;
}

static void timer_self_del_cb(lv_timer_t *t)
{
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    CHECK(epd_lv_proxy_timer_get_user_data(t) == &ud2);
    ++timer_hits;
    epd_lv_proxy_timer_delete(t);
}

static void async_cb_a(void *ud)
{
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    CHECK(ud == &ud1);
    ++async_hits_a;
}

static void async_cb_b(void *ud)
{
    (void)ud;
    ++async_hits_b;
}

static void anim_exec_x(void *var, int32_t v)
{
    (void)var;
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    anim_x_val = v;
}

static void anim_exec_y(void *var, int32_t v)
{
    (void)var;
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    anim_y_val = v;
}

static void anim_del_x(lv_anim_t *a)
{
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    CHECK(epd_lv_proxy_anim_get_user_data(a) == &ud1);
    ++anim_x_del;
}

static void anim_del_y(lv_anim_t *a)
{
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    CHECK(epd_lv_proxy_anim_get_user_data(a) == &ud2);
    ++anim_y_del;
}

static void tl_exec_cb(void *var, int32_t v)
{
    (void)var;
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    tl_val = v;
}

static void group_focus_cb(lv_group_t *g)
{
    (void)g;
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    ++group_focus_hits;
}

static void group_edge_cb(lv_group_t *g, bool next)
{
    (void)g; (void)next;
    CHECK(epd_memory_owner_current() == OWN_A_P1);
    ++group_edge_hits;
}

int main(void)
{
    init_owners();
    lv_init();
    lv_tick_set_cb(sim_tick_cb);
    lv_display_t *disp = lv_display_create(160, 120);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_set_buffers(disp, fb_pixels, NULL, sizeof(fb_pixels), LV_DISPLAY_RENDER_MODE_FULL);

    lv_obj_t *scr_sys = lv_screen_active();
    lv_obj_t *scr_a1 = lv_obj_create(NULL);
    lv_obj_t *scr_a2 = lv_obj_create(NULL);
    lv_obj_t *scr_b1 = lv_obj_create(NULL);
    page_screens[OWN_A_P1] = scr_a1;
    page_screens[OWN_A_P2] = scr_a2;
    page_screens[OWN_B_P1] = scr_b1;
    page_active[OWN_A_P1] = true;

    /* 1. Cross-page & system mounting rejection + service same-app access */
    current_owner = OWN_A_P1;
    CHECK(epd_lv_proxy_obj_create(NULL) == NULL);
    CHECK(epd_lv_proxy_obj_create(scr_sys) == NULL);
    CHECK(epd_lv_proxy_obj_create(lv_layer_top()) == NULL);
    CHECK(epd_lv_proxy_obj_create(scr_a2) == NULL);
    CHECK(epd_lv_proxy_obj_create(scr_b1) == NULL);
    lv_obj_t *btn_a1 = epd_lv_proxy_obj_create(scr_a1);
    CHECK(btn_a1 != NULL);
    epd_lv_proxy_obj_set_parent(btn_a1, scr_sys);
    CHECK(lv_obj_get_parent(btn_a1) == scr_a1);
    epd_lv_proxy_obj_set_parent(btn_a1, scr_a2);
    CHECK(lv_obj_get_parent(btn_a1) == scr_a1);
    epd_lv_proxy_obj_set_parent(btn_a1, scr_b1);
    CHECK(lv_obj_get_parent(btn_a1) == scr_a1);
    CHECK(epd_lv_proxy_obj_add_event_cb(scr_sys, ev_cb_1, LV_EVENT_CLICKED, &ud1) == NULL);
    CHECK(epd_lv_proxy_obj_add_event_cb(scr_a2, ev_cb_1, LV_EVENT_CLICKED, &ud1) == NULL);
    CHECK(epd_lv_proxy_obj_add_event_cb(scr_b1, ev_cb_1, LV_EVENT_CLICKED, &ud1) == NULL);

    current_owner = OWN_A_SVC;
    lv_obj_t *svc_child = epd_lv_proxy_obj_create(scr_a1);
    CHECK(svc_child != NULL);
    CHECK(epd_lv_proxy_obj_create(scr_sys) == NULL);
    CHECK(epd_lv_proxy_obj_create(scr_b1) == NULL);

    /* 2. lv_screen_active() strict isolation */
    current_owner = OWN_SYS;
    lv_screen_load(scr_sys);
    CHECK(epd_lv_proxy_screen_active() == scr_sys);
    current_owner = OWN_A_P1; CHECK(epd_lv_proxy_screen_active() == NULL);
    current_owner = OWN_A_SVC; CHECK(epd_lv_proxy_screen_active() == NULL);
    current_owner = OWN_SYS;
    lv_screen_load(scr_a1);
    current_owner = OWN_A_P1; CHECK(epd_lv_proxy_screen_active() == scr_a1);
    current_owner = OWN_A_SVC; CHECK(epd_lv_proxy_screen_active() == scr_a1);
    current_owner = OWN_A_P2; CHECK(epd_lv_proxy_screen_active() == NULL);
    current_owner = OWN_B_P1; CHECK(epd_lv_proxy_screen_active() == NULL);

    /* 3. Per-page lv_layer_top() overlay redirection + z-order behind system modal */
    current_owner = OWN_SYS;
    lv_obj_t *sys_modal = lv_obj_create(lv_layer_top());
    current_owner = OWN_A_P1;
    lv_obj_t *ov_a1 = epd_lv_proxy_layer_top();
    CHECK(ov_a1 != NULL && ov_a1 != lv_layer_top() && lv_obj_get_parent(ov_a1) == lv_layer_top());
    CHECK(lv_obj_get_index(ov_a1) < lv_obj_get_index(sys_modal));
    lv_obj_t *popup = epd_lv_proxy_obj_create(ov_a1);
    CHECK(popup != NULL);
    CHECK(epd_lv_proxy_obj_add_event_cb(popup, ev_cb_1, LV_EVENT_DELETE, &ud1) != NULL);
    current_owner = OWN_A_P2;
    CHECK(epd_lv_proxy_obj_create(ov_a1) == NULL);
    current_owner = OWN_SYS;
    owner_closed[OWN_A_P1] = true;
    app_lv_proxy_cancel_owner(OWN_A_P1);
    CHECK(page_overlays[OWN_A_P1] == NULL && delete_hits == 1);
    lv_obj_delete(sys_modal);
    owner_closed[OWN_A_P1] = false;

    /* 4. Object events, transparent user_data, LV_EVENT_DELETE ordering, reentrancy */
    current_owner = OWN_A_P1;
    lv_event_dsc_t *d1 = epd_lv_proxy_obj_add_event_cb(btn_a1, ev_cb_1, LV_EVENT_ALL, &ud1);
    lv_event_dsc_t *d2 = epd_lv_proxy_obj_add_event_cb(btn_a1, ev_cb_2, LV_EVENT_ALL, &ud2);
    CHECK(d1 && d2);
    current_owner = OWN_SYS;
    click_hits = 0; delete_hits = 0;
    lv_obj_send_event(btn_a1, LV_EVENT_CLICKED, NULL);
    CHECK(click_hits == 2);

    /* Remove by dsc + verify foreign app cannot remove */
    current_owner = OWN_B_P1;
    CHECK(!epd_lv_proxy_obj_remove_event_dsc(btn_a1, d1));
    current_owner = OWN_A_P1;
    CHECK(epd_lv_proxy_obj_remove_event_dsc(btn_a1, d1));
    CHECK(epd_lv_proxy_obj_add_event_cb(btn_a1, ev_self_remove, LV_EVENT_CLICKED, &ud1) != NULL);
    current_owner = OWN_SYS;
    lv_obj_send_event(btn_a1, LV_EVENT_CLICKED, NULL);
    CHECK(click_hits == 4);
    lv_obj_send_event(btn_a1, LV_EVENT_CLICKED, NULL);
    CHECK(click_hits == 5); /* ev_self_remove did not fire again */

    /* Self-deleting object inside CLICKED: user LV_EVENT_DELETE must still run before sentinel */
    current_owner = OWN_A_P1;
    CHECK(epd_lv_proxy_obj_add_event_cb(btn_a1, ev_self_delete_obj, LV_EVENT_CLICKED, &ud2) != NULL);
    current_owner = OWN_SYS;
    lv_obj_send_event(btn_a1, LV_EVENT_CLICKED, NULL);
    CHECK(click_hits == 7 && delete_hits == 1);

    /* 5. Closed owner skips CLICKED, allows DELETE cleanup, blocks new allocations inside DELETE */
    current_owner = OWN_A_P1;
    lv_obj_t *btn_closed = epd_lv_proxy_obj_create(scr_a1);
    CHECK(epd_lv_proxy_obj_add_event_cb(btn_closed, ev_cb_1, LV_EVENT_ALL, &ud1) != NULL);
    current_owner = OWN_SYS;
    owner_closed[OWN_A_P1] = true;
    click_hits = 0; delete_hits = 0; delete_tries_create = true;
    lv_obj_send_event(btn_closed, LV_EVENT_CLICKED, NULL);
    CHECK(click_hits == 0);
    lv_obj_delete(btn_closed);
    CHECK(delete_hits == 1);
    delete_tries_create = false;
    app_lv_proxy_cancel_owner(OWN_A_P1);
    owner_closed[OWN_A_P1] = false;

    /* 6. Display event isolation + same-app cross-scope removal */
    current_owner = OWN_A_SVC;
    epd_lv_proxy_display_add_event_cb(disp, disp_cb_a, LV_EVENT_REFR_READY, &ud1);
    current_owner = OWN_B_P1;
    epd_lv_proxy_display_add_event_cb(disp, disp_cb_b, LV_EVENT_REFR_READY, &ud2);
    current_owner = OWN_SYS;
    lv_display_send_event(disp, LV_EVENT_REFR_READY, NULL);
    CHECK(disp_hits_a == 1 && disp_hits_b == 1);
    /* App A cannot remove App B's display callback */
    current_owner = OWN_A_P2;
    CHECK(epd_lv_proxy_display_remove_event_cb_with_user_data(disp, disp_cb_b, &ud2) == 0u);
    /* App A page 2 CAN remove App A service's display callback (same app) */
    CHECK(epd_lv_proxy_display_remove_event_cb_with_user_data(disp, disp_cb_a, &ud1) == 1u);
    current_owner = OWN_SYS;
    lv_display_send_event(disp, LV_EVENT_REFR_READY, NULL);
    CHECK(disp_hits_a == 1 && disp_hits_b == 2);
    owner_closed[OWN_B_ROOT] = true;
    app_lv_proxy_cancel_owner(OWN_B_ROOT);
    lv_display_send_event(disp, LV_EVENT_REFR_READY, NULL);
    CHECK(disp_hits_b == 2);
    owner_closed[OWN_B_ROOT] = false;

    /* 7. Timers: one-shot auto-delete, self-delete, cross-app deny, quota, cancel */
    current_owner = OWN_A_P1;
    lv_timer_t *t_once = epd_lv_proxy_timer_create(timer_once_cb, 10, &ud1);
    CHECK(t_once != NULL);
    epd_lv_proxy_timer_set_repeat_count(t_once, 1);
    lv_timer_t *t_self = epd_lv_proxy_timer_create(timer_self_del_cb, 10, &ud2);
    CHECK(t_self != NULL);
    /* Cross-app delete denied */
    current_owner = OWN_B_P1;
    epd_lv_proxy_timer_delete(t_once);
    current_owner = OWN_SYS;
    sim_tick += 20;
    lv_timer_handler();
    CHECK(timer_hits == 2);
    sim_tick += 20;
    lv_timer_handler();
    CHECK(timer_hits == 2);

    /* Timer quota (32 max) */
    current_owner = OWN_A_P1;
    for (unsigned i = 0; i < 32; ++i)
        CHECK(epd_lv_proxy_timer_create(timer_once_cb, 5000, &ud1) != NULL);
    CHECK(epd_lv_proxy_timer_create(timer_once_cb, 5000, &ud1) == NULL);
    current_owner = OWN_SYS;
    owner_closed[OWN_A_ROOT] = true;
    app_lv_proxy_cancel_owner(OWN_A_ROOT);
    owner_closed[OWN_A_ROOT] = false;

    /* 8. Async call queue + cancel */
    current_owner = OWN_A_P1;
    CHECK(epd_lv_proxy_async_call(async_cb_a, &ud1) == LV_RESULT_OK);
    CHECK(epd_lv_proxy_async_call(async_cb_a, &ud2) == LV_RESULT_OK);
    CHECK(epd_lv_proxy_async_call_cancel(async_cb_a, &ud2) == LV_RESULT_OK);
    current_owner = OWN_B_P1;
    CHECK(epd_lv_proxy_async_call(async_cb_b, &ud2) == LV_RESULT_OK);
    current_owner = OWN_SYS;
    owner_closed[OWN_B_ROOT] = true;
    app_lv_proxy_cancel_owner(OWN_B_ROOT);
    sim_tick += 5;
    lv_timer_handler();
    CHECK(async_hits_a == 1 && async_hits_b == 0);
    owner_closed[OWN_B_ROOT] = false;

    /* 9. Animations: two sibling anims on same obj, delete only one, then delete obj */
    current_owner = OWN_A_P1;
    lv_obj_t *anim_obj = epd_lv_proxy_obj_create(scr_a1);
    lv_anim_t ax, ay;
    lv_anim_init(&ax);
    lv_anim_set_var(&ax, anim_obj);
    lv_anim_set_exec_cb(&ax, anim_exec_x);
    lv_anim_set_values(&ax, 0, 100);
    lv_anim_set_duration(&ax, 100);
    lv_anim_set_deleted_cb(&ax, anim_del_x);
    lv_anim_set_user_data(&ax, &ud1);
    CHECK(epd_lv_proxy_anim_start(&ax) != NULL);

    lv_anim_init(&ay);
    lv_anim_set_var(&ay, anim_obj);
    lv_anim_set_exec_cb(&ay, anim_exec_y);
    lv_anim_set_values(&ay, 0, 200);
    lv_anim_set_duration(&ay, 100);
    lv_anim_set_deleted_cb(&ay, anim_del_y);
    lv_anim_set_user_data(&ay, &ud2);
    CHECK(epd_lv_proxy_anim_start(&ay) != NULL);

    CHECK(epd_lv_proxy_anim_delete(anim_obj, anim_exec_x));
    CHECK(anim_x_del == 1 && anim_y_del == 0);
    CHECK(epd_lv_proxy_anim_get(anim_obj, anim_exec_x) == NULL);
    CHECK(epd_lv_proxy_anim_get(anim_obj, anim_exec_y) != NULL);

    current_owner = OWN_SYS;
    sim_tick += 50;
    lv_timer_handler();
    CHECK(anim_y_val > 0);
    /* Deleting anim_obj auto-deletes anim y via native LVGL */
    lv_obj_delete(anim_obj);
    CHECK(anim_y_del == 1);

    /* Forced cancel suppresses user deleted_cb */
    current_owner = OWN_A_P1;
    int dummy_var = 0;
    lv_anim_init(&ax);
    lv_anim_set_var(&ax, &dummy_var);
    lv_anim_set_exec_cb(&ax, anim_exec_x);
    lv_anim_set_values(&ax, 0, 50);
    lv_anim_set_duration(&ax, 500);
    lv_anim_set_deleted_cb(&ax, anim_del_x);
    lv_anim_set_user_data(&ax, &ud1);
    CHECK(epd_lv_proxy_anim_start(&ax) != NULL);
    current_owner = OWN_SYS;
    owner_closed[OWN_A_P1] = true;
    app_lv_proxy_cancel_owner(OWN_A_P1);
    CHECK(anim_x_del == 1);
    owner_closed[OWN_A_P1] = false;

    /* 10. Animation timeline proxy */
    current_owner = OWN_A_P1;
    lv_anim_timeline_t *tl = epd_lv_proxy_anim_timeline_create();
    CHECK(tl != NULL);
    lv_anim_init(&ax);
    lv_anim_set_var(&ax, &dummy_var);
    lv_anim_set_exec_cb(&ax, tl_exec_cb);
    lv_anim_set_values(&ax, 0, 100);
    lv_anim_set_duration(&ax, 100);
    epd_lv_proxy_anim_timeline_add(tl, 0, &ax);
    lv_anim_timeline_set_progress(tl, LV_ANIM_TIMELINE_PROGRESS_MAX / 2);
    CHECK(tl_val >= 45 && tl_val <= 55);
    current_owner = OWN_SYS;
    owner_closed[OWN_A_ROOT] = true;
    app_lv_proxy_cancel_owner(OWN_A_ROOT);
    owner_closed[OWN_A_ROOT] = false;

    /* 11. Group proxy + cross-app denial + cancel */
    current_owner = OWN_A_P1;
    lv_group_t *g = epd_lv_proxy_group_create();
    CHECK(g != NULL);
    epd_lv_proxy_group_set_focus_cb(g, group_focus_cb);
    epd_lv_proxy_group_set_edge_cb(g, group_edge_cb);
    lv_obj_t *gbtn = epd_lv_proxy_obj_create(scr_a1);
    lv_group_add_obj(g, gbtn);
    lv_group_focus_obj(gbtn);
    CHECK(group_focus_hits >= 1);
    lv_group_set_wrap(g, false);
    lv_group_focus_next(g);
    CHECK(group_edge_hits >= 1);
    current_owner = OWN_B_P1;
    epd_lv_proxy_group_delete(g); /* Must be denied */
    current_owner = OWN_SYS;
    owner_closed[OWN_A_ROOT] = true;
    app_lv_proxy_cancel_owner(OWN_A_ROOT);
    app_lv_proxy_cancel_owner(OWN_A_ROOT); /* Idempotent */
    owner_closed[OWN_B_ROOT] = true;
    app_lv_proxy_cancel_owner(OWN_B_ROOT);

    /* 12. Verify zero leaked proxy nodes or scopes */
    assert_all_empty();

    lv_screen_load(scr_sys);
    lv_obj_delete(scr_a1);
    lv_obj_delete(scr_a2);
    lv_obj_delete(scr_b1);
    app_lv_proxy_reset_for_test();
    lv_display_delete(disp);
    lv_deinit();
    printf("PASS native_lv_proxy: 12 isolation, lifecycle, reentrancy, quota & teardown suites\n");
    return 0;
}
