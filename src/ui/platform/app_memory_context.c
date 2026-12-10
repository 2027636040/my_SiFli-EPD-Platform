/*
 * SPDX-FileCopyrightText: 2019-2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_memory.h"
#include "app_module.h"
#include "app_background.h"
#include "app_lv_proxy.h"
#include "epd_app.h"
#include "platform/epd_operation_runtime.h"
#include "platform/epd_resource_runtime.h"
#include "gui_app_context.h"
#include "gui_app_int.h"
#include <lvgl.h>
#include <rtthread.h>
#include <rtm.h>
#include <string.h>

#define PAGE_CONTEXT_COUNT 64

typedef struct {
    const void *page;
    void *screen;
    void *overlay_root;
    epd_memory_owner_t app;
    epd_memory_owner_t owner;
    bool active;
    bool closing;
} page_context_t;

/* app_fwk page callbacks and destruction run on the GUI thread. */
static page_context_t pages[PAGE_CONTEXT_COUNT];

void epd_app_page_start_failed(int error)
{
    const subpage_node_t *page = app_schedule_get_this_page();
    if (!error || !page || page->state != page_st_created) return;
    const char *id = page->parent->id;
    app_memory_load_watch_t *watch = app_memory_load_current();
    if (watch && watch->target && !strcmp(watch->target, id)) {
        gui_app_context_start_failed(id, error);
        if (watch->retire_gui) return;
    }
    (void)gui_app_goback();
}
RTM_EXPORT(epd_app_page_start_failed);

epd_memory_owner_t app_memory_foreground_page(void *context, epd_memory_owner_t account)
{
    (void)context;
    const void *page = gui_app_page_get_actived();
    for (unsigned i = 0; page && i < PAGE_CONTEXT_COUNT; ++i) {
        epd_memory_owner_snapshot_t state;
        if (pages[i].page == page && pages[i].active && !pages[i].closing &&
            epd_memory_owner_get(pages[i].owner, &state) && !state.closed && state.account == account)
            return pages[i].owner;
    }
    return EPD_MEMORY_OWNER_INVALID;
}

uint32_t gui_app_context_enter(const char *appid, const void *page)
{
    if (page)
        for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
            if (pages[i].page == page) {
                const subpage_node_t *existing = page;
                if (!pages[i].screen && existing->scr) pages[i].screen = existing->scr;
                return epd_memory_owner_enter_trusted(pages[i].owner);
            }

    epd_memory_owner_t root = app_module_owner_acquire(appid);
    if (root == EPD_MEMORY_OWNER_INVALID)
    {
        if (!app_module_loaded(appid)) return epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
        if (page) epd_app_page_start_failed(-RT_EBUSY);
        return UINT32_MAX;
    }

    if (!page) {
        uint32_t previous = epd_memory_owner_enter_trusted(root);
        epd_memory_owner_release_trusted(root);
        return previous;
    }

    /* A failed ONSTART never initialized the page. Skip later callbacks if
     * its scope could not be created. */
    const subpage_node_t *node = page;
    if (node->state != page_st_created) {
        epd_memory_owner_release_trusted(root);
        return UINT32_MAX;
    }
    page_context_t *slot = NULL;
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
        if (!pages[i].page && !pages[i].closing) { slot = &pages[i]; break; }
    epd_memory_owner_t owner = slot ? epd_memory_scope_create_trusted(root, EPD_MEMORY_SCOPE_PAGE) : EPD_MEMORY_OWNER_INVALID;
    uint32_t previous = owner != EPD_MEMORY_OWNER_INVALID ? epd_memory_owner_enter_trusted(owner) : UINT32_MAX;
    epd_memory_owner_release_trusted(root);
    if (previous == UINT32_MAX) {
        if (owner != EPD_MEMORY_OWNER_INVALID) {
            epd_memory_owner_close_trusted(owner);
            epd_memory_owner_release_trusted(owner);
        }
        epd_app_page_start_failed(-RT_ENOMEM);
        return UINT32_MAX;
    }
    slot->page = page;
    slot->screen = node->scr;
    slot->overlay_root = NULL;
    slot->app = root;
    slot->owner = owner;
    return previous;
}

void gui_app_context_leave(uint32_t previous)
{
    epd_memory_owner_leave_trusted(previous);
}

static void overlay_root_deleted(lv_event_t *event)
{
    page_context_t *slot = lv_event_get_user_data(event);
    if (slot && slot->overlay_root == lv_event_get_target_obj(event))
        slot->overlay_root = NULL;
}

static void page_destroy_overlay(page_context_t *slot)
{
    if (!slot || !slot->overlay_root) return;
    lv_obj_t *ov = (lv_obj_t *)slot->overlay_root;
    slot->overlay_root = NULL;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    lv_obj_delete(ov);
    if (prev != EPD_MEMORY_OWNER_INVALID) epd_memory_owner_leave_trusted(prev);
}

void gui_app_context_page_active(const char *appid, const void *page, bool active)
{
    epd_memory_owner_t root = app_module_owner_acquire(appid);
    if (root == EPD_MEMORY_OWNER_INVALID) return;
    bool foreground = false;
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
    {
        if (pages[i].page == page)
        {
            pages[i].active = active;
            if (pages[i].overlay_root)
            {
                lv_obj_t *ov = (lv_obj_t *)pages[i].overlay_root;
                if (active) lv_obj_remove_flag(ov, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(ov, LV_OBJ_FLAG_HIDDEN);
            }
            epd_resource_runtime_page_state(pages[i].owner, pages[i].owner, active);
        }
        epd_memory_owner_snapshot_t state;
        if (pages[i].page && pages[i].active &&
            epd_memory_owner_get(pages[i].owner, &state) && state.account == root)
            foreground = true;
    }
    app_background_foreground(root, foreground);
    epd_memory_owner_release_trusted(root);
}

void gui_app_context_page_destroyed(const char *appid, const void *page)
{
    gui_app_context_page_active(appid, page, false);
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
        if (pages[i].page == page)
        {
            epd_memory_owner_t owner = pages[i].owner;
            pages[i].page = NULL;
            pages[i].screen = NULL;
            pages[i].active = false;
            pages[i].closing = true;
            /* Delete the page overlay container before closing owner so any
             * popup LV_EVENT_DELETE callbacks run cleanly while closing=true
             * prevents creating new overlays. */
            page_destroy_overlay(&pages[i]);
            epd_operation_runtime_close_owner(owner);
            epd_resource_runtime_close_owner(owner);
            epd_memory_owner_close_trusted(owner);
            app_lv_proxy_cancel_owner(owner);
            break;
        }
}

bool app_memory_context_is_live_page(const void *page)
{
    if (!page) return false;
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
        if (pages[i].page == page) return true;
    return false;
}

void app_memory_context_process(void)
{
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
        if (pages[i].closing && epd_operation_runtime_owner_drained(pages[i].owner) &&
            !epd_resource_runtime_owner_busy(pages[i].owner))
        {
            page_destroy_overlay(&pages[i]);
            app_lv_proxy_cancel_owner(pages[i].owner);
            epd_memory_owner_release_trusted(pages[i].owner);
            pages[i].screen = NULL;
            pages[i].app = EPD_MEMORY_OWNER_INVALID;
            pages[i].owner = EPD_MEMORY_OWNER_INVALID;
            pages[i].closing = false;
        }
}

/* ---------- Native LVGL Isolation Owner/Tree Predicates ---------- */

bool app_lv_owner_matches(epd_memory_owner_t owner, epd_memory_owner_t root)
{
    epd_memory_owner_snapshot_t state;
    if (root == EPD_MEMORY_OWNER_INVALID || !epd_memory_owner_get(root, &state)) return false;
    for (;;)
    {
        if (!epd_memory_owner_get(owner, &state)) return false;
        if (owner == root) return true;
        if (owner == EPD_MEMORY_OWNER_SYSTEM) return false;
        owner = state.parent;
    }
}

bool app_lv_same_app(epd_memory_owner_t a, epd_memory_owner_t b)
{
    if (a == EPD_MEMORY_OWNER_INVALID || b == EPD_MEMORY_OWNER_INVALID) return false;
    if (a == b) return true;
    epd_memory_owner_snapshot_t sa, sb;
    if (!epd_memory_owner_get(a, &sa) || !epd_memory_owner_get(b, &sb)) return false;
    return sa.account != EPD_MEMORY_OWNER_SYSTEM && sa.account == sb.account;
}

bool app_lv_owner_is_open(epd_memory_owner_t owner)
{
    if (owner == EPD_MEMORY_OWNER_INVALID) return false;
    while (owner != EPD_MEMORY_OWNER_SYSTEM)
    {
        epd_memory_owner_snapshot_t state;
        if (!epd_memory_owner_get(owner, &state) || state.closed) return false;
        owner = state.parent;
    }
    return true;
}

epd_memory_owner_t app_lv_owner_of_obj(const lv_obj_t *obj)
{
    if (!obj) return EPD_MEMORY_OWNER_INVALID;
    const lv_obj_t *cur = obj;
    const lv_obj_t *root = obj;
    while (cur)
    {
        for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
            if (pages[i].overlay_root == cur) return pages[i].owner;
        root = cur;
        cur = lv_obj_get_parent(cur);
    }
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
        if (pages[i].screen == root) return pages[i].owner;
    return EPD_MEMORY_OWNER_SYSTEM;
}

bool app_lv_caller_owns_obj(epd_memory_owner_t caller, const lv_obj_t *obj)
{
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return true;
    if (!obj || caller == EPD_MEMORY_OWNER_INVALID) return false;
    epd_memory_owner_t obj_owner = app_lv_owner_of_obj(obj);
    if (obj_owner == EPD_MEMORY_OWNER_INVALID || obj_owner == EPD_MEMORY_OWNER_SYSTEM)
        return false;
    if (obj_owner == caller) return true;
    epd_memory_owner_snapshot_t sc, so;
    if (!epd_memory_owner_get(caller, &sc) || !epd_memory_owner_get(obj_owner, &so))
        return false;
    if (sc.account == EPD_MEMORY_OWNER_SYSTEM || sc.account != so.account)
        return false;
    /* Strict page isolation: a page scope cannot mutate a sibling page.
     * App-level / service / task scopes of the same app may update their own pages. */
    return sc.kind != EPD_MEMORY_SCOPE_PAGE;
}

lv_obj_t *app_lv_page_screen_for_owner(epd_memory_owner_t owner)
{
    if (owner == EPD_MEMORY_OWNER_INVALID || owner == EPD_MEMORY_OWNER_SYSTEM) return NULL;
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
        if (pages[i].owner == owner && !pages[i].closing && pages[i].screen)
            return (lv_obj_t *)pages[i].screen;
    epd_memory_owner_snapshot_t st;
    if (!epd_memory_owner_get(owner, &st) || st.account == EPD_MEMORY_OWNER_SYSTEM ||
        st.kind == EPD_MEMORY_SCOPE_PAGE)
        return NULL;
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
        if (pages[i].app == st.account && pages[i].active && !pages[i].closing && pages[i].screen)
            return (lv_obj_t *)pages[i].screen;
    return NULL;
}

lv_obj_t *app_lv_page_overlay_for_owner(epd_memory_owner_t owner, bool create)
{
    if (owner == EPD_MEMORY_OWNER_INVALID || owner == EPD_MEMORY_OWNER_SYSTEM) return NULL;
    page_context_t *slot = NULL;
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
        if (pages[i].owner == owner && !pages[i].closing) { slot = &pages[i]; break; }
    if (!slot)
    {
        epd_memory_owner_snapshot_t st;
        if (epd_memory_owner_get(owner, &st) && st.account != EPD_MEMORY_OWNER_SYSTEM &&
            st.kind != EPD_MEMORY_SCOPE_PAGE)
        {
            for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
                if (pages[i].app == st.account && pages[i].active && !pages[i].closing)
                { slot = &pages[i]; break; }
        }
    }
    if (!slot || !app_lv_owner_is_open(slot->owner)) return NULL;
    if (slot->overlay_root) return (lv_obj_t *)slot->overlay_root;
    if (!create) return NULL;

    lv_obj_t *top = lv_layer_top();
    if (!top) return NULL;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    if (prev == EPD_MEMORY_OWNER_INVALID) return NULL;
    lv_obj_t *ov = lv_obj_create(top);
    if (ov)
    {
        lv_obj_remove_style_all(ov);
        lv_obj_set_pos(ov, 0, 0);
        lv_obj_set_size(ov, lv_pct(100), lv_pct(100));
        lv_obj_set_style_bg_opa(ov, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ov, 0, 0);
        lv_obj_remove_flag(ov, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        /* Keep dynamic-app page overlays behind system chrome (header/nav/
         * control center/power menu/toast/card prompt). */
        lv_obj_move_background(ov);
        if (!slot->active) lv_obj_add_flag(ov, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(ov, overlay_root_deleted, LV_EVENT_DELETE, slot);
        slot->overlay_root = ov;
    }
    epd_memory_owner_leave_trusted(prev);
    return ov;
}

void app_lv_page_destroy_overlays_for_owner(epd_memory_owner_t owner)
{
    if (owner == EPD_MEMORY_OWNER_INVALID || owner == EPD_MEMORY_OWNER_SYSTEM) return;
    for (unsigned i = 0; i < PAGE_CONTEXT_COUNT; ++i)
        if (pages[i].overlay_root && app_lv_owner_matches(pages[i].owner, owner))
            page_destroy_overlay(&pages[i]);
}
