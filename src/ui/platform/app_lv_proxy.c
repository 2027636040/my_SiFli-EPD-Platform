/*
 * SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_lv_proxy.h"
#include <string.h>
#ifndef EPD_LV_PROXY_HOST
#include <rtthread.h>
#include <rtm.h>
#define EPD_RTM_EXPORT_ALIAS(impl_fn, exported_name)                                       \
    const char __rtmsym_##exported_name##_name[] SECTION(".rodata.name") = #exported_name; \
    RT_USED const struct rt_module_symtab __rtmsym_##exported_name SECTION("RTMSymTab") =  \
    {                                                                                      \
        (void *)&impl_fn,                                                                  \
        __rtmsym_##exported_name##_name                                                    \
    }
#define PROXY_STATIC
#else
#include <stdlib.h>
#define EPD_RTM_EXPORT_ALIAS(impl_fn, exported_name)
#define PROXY_STATIC
#endif

/* Per-owner safety quotas (prevent a single faulty app from exhausting lv_psram). */
#define APP_LV_MAX_OBJS      1500u
#define APP_LV_MAX_EVENTS    256u
#define APP_LV_MAX_TIMERS    32u
#define APP_LV_MAX_ANIMS     64u
#define APP_LV_MAX_TIMELINES 16u
#define APP_LV_MAX_GROUPS    16u
#define APP_LV_MAX_ASYNCS    64u
#define APP_LV_EV_STACK_MAX  32u

typedef struct app_lv_node {
    struct app_lv_node *prev;
    struct app_lv_node *next;
} app_lv_node_t;

typedef struct app_lv_scope {
    struct app_lv_scope *next;
    epd_memory_owner_t owner;
    app_lv_node_t events;
    app_lv_node_t timers;
    app_lv_node_t anims;
    app_lv_node_t timelines;
    app_lv_node_t groups;
    uint16_t created_objs;
    uint16_t event_count;
    uint16_t timer_count;
    uint16_t anim_count;
    uint16_t timeline_count;
    uint16_t group_count;
    uint16_t pin_count;
} app_lv_scope_t;

typedef struct proxy_obj_sentinel proxy_obj_sentinel_t;

typedef struct proxy_event {
    app_lv_node_t scope_link;
    struct proxy_event *obj_next;
    proxy_obj_sentinel_t *sentinel;
    app_lv_scope_t *scope;
    epd_memory_owner_t owner;
    void *target;            /* lv_obj_t * or lv_display_t * */
    lv_event_dsc_t *dsc;     /* native dsc for lv_obj_t (NULL for display) */
    lv_event_cb_t real_cb;
    void *real_user_data;
    uint16_t dispatch_depth;
    bool is_display;
    bool removed;
} proxy_event_t;

struct proxy_obj_sentinel {
    struct proxy_obj_sentinel *next;
    lv_obj_t *obj;
    lv_event_dsc_t *dsc;
    proxy_event_t *events;
    bool deleting;
};

typedef struct proxy_timer {
    app_lv_node_t scope_link;
    app_lv_scope_t *scope;
    epd_memory_owner_t owner;
    lv_timer_t *timer;
    lv_timer_cb_t real_cb;
    void *real_user_data;
    int32_t remaining_repeats;
    uint16_t in_callback;
    bool deleted;
} proxy_timer_t;

typedef struct proxy_async {
    struct proxy_async *next;
    epd_memory_owner_t owner;
    lv_async_cb_t cb;
    void *user_data;
} proxy_async_t;

typedef struct proxy_anim {
    app_lv_node_t scope_link;
    struct proxy_anim *tl_next;
    app_lv_scope_t *scope;
    epd_memory_owner_t owner;
    void *var;
    lv_anim_exec_xcb_t real_exec_cb;
    lv_anim_custom_exec_cb_t real_custom_exec_cb;
    lv_anim_start_cb_t real_start_cb;
    lv_anim_completed_cb_t real_completed_cb;
    lv_anim_deleted_cb_t real_deleted_cb;
    lv_anim_get_value_cb_t real_get_value_cb;
    lv_anim_path_cb_t real_path_cb;
    void *real_user_data;
    lv_anim_t *running;
    uint16_t in_callback;
    bool timeline_owned;
    bool removed;
} proxy_anim_t;

typedef struct proxy_timeline {
    app_lv_node_t scope_link;
    app_lv_scope_t *scope;
    epd_memory_owner_t owner;
    lv_anim_timeline_t *timeline;
    proxy_anim_t *entries;
    uint16_t in_callback;
    bool deleted;
} proxy_timeline_t;

typedef struct proxy_group {
    app_lv_node_t scope_link;
    app_lv_scope_t *scope;
    epd_memory_owner_t owner;
    lv_group_t *group;
    lv_group_focus_cb_t real_focus_cb;
    lv_group_edge_cb_t real_edge_cb;
    uint16_t in_callback;
    bool deleted;
} proxy_group_t;

static app_lv_scope_t *scopes_head;
static proxy_obj_sentinel_t *sentinels_head;
static proxy_async_t *async_head, *async_tail;
static uint16_t async_count;
static lv_timer_t *async_pump_timer;

static struct {
    lv_event_t *ev;
    void *real_ud;
} ev_stack[APP_LV_EV_STACK_MAX];
static unsigned ev_stack_depth;

static struct {
    lv_anim_t *anim;
    proxy_anim_t *pa;
} anim_stack[APP_LV_EV_STACK_MAX];
static unsigned anim_stack_depth;

/* ---------- Doubly-linked intrusive list helpers ---------- */

static inline void node_init_head(app_lv_node_t *h) { h->prev = h; h->next = h; }
static inline bool node_empty(const app_lv_node_t *h) { return h->next == h; }
static inline void node_push(app_lv_node_t *h, app_lv_node_t *n)
{
    n->next = h->next;
    n->prev = h;
    h->next->prev = n;
    h->next = n;
}
static inline void node_unlink(app_lv_node_t *n)
{
    if (!n->prev || !n->next) return;
    n->prev->next = n->next;
    n->next->prev = n->prev;
    n->prev = n->next = NULL;
}

/* ---------- System-owned control allocation helpers ---------- */

static void *proxy_alloc(size_t size)
{
    epd_memory_owner_t prev = EPD_MEMORY_OWNER_INVALID;
    if (epd_memory_owner_current() != EPD_MEMORY_OWNER_SYSTEM)
        prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    void *p = lv_malloc_zeroed(size);
    if (prev != EPD_MEMORY_OWNER_INVALID)
        epd_memory_owner_leave_trusted(prev);
    return p;
}

static void proxy_free(void *p)
{
    if (!p) return;
    epd_memory_owner_t prev = EPD_MEMORY_OWNER_INVALID;
    if (epd_memory_owner_current() != EPD_MEMORY_OWNER_SYSTEM)
        prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
    lv_free(p);
    if (prev != EPD_MEMORY_OWNER_INVALID)
        epd_memory_owner_leave_trusted(prev);
}

/* ---------- Scope lookup / GC ---------- */

static app_lv_scope_t *scope_find(epd_memory_owner_t owner)
{
    for (app_lv_scope_t *s = scopes_head; s; s = s->next)
        if (s->owner == owner) return s;
    return NULL;
}

static app_lv_scope_t *scope_get(epd_memory_owner_t owner, bool create)
{
    app_lv_scope_t *s = scope_find(owner);
    if (s || !create) return s;
    if (!app_lv_owner_is_open(owner)) return NULL;
    s = proxy_alloc(sizeof(*s));
    if (!s) return NULL;
    s->owner = owner;
    node_init_head(&s->events);
    node_init_head(&s->timers);
    node_init_head(&s->anims);
    node_init_head(&s->timelines);
    node_init_head(&s->groups);
    s->next = scopes_head;
    scopes_head = s;
    return s;
}

static bool scope_is_empty(const app_lv_scope_t *s)
{
    return node_empty(&s->events) && node_empty(&s->timers) &&
           node_empty(&s->anims) && node_empty(&s->timelines) &&
           node_empty(&s->groups);
}

static void scope_reap_if_empty(app_lv_scope_t *s)
{
    if (!s || s->pin_count || !scope_is_empty(s)) return;
    if (app_lv_owner_is_open(s->owner)) return;
    app_lv_scope_t **link = &scopes_head;
    while (*link && *link != s) link = &(*link)->next;
    if (*link) *link = s->next;
    proxy_free(s);
}

static uint32_t count_subtree_objs(const lv_obj_t *root, uint32_t limit)
{
    if (!root) return 0u;
    const lv_obj_t *stack[64];
    unsigned sp = 0;
    uint32_t total = 0u;
    stack[sp++] = root;
    while (sp && total < limit)
    {
        const lv_obj_t *cur = stack[--sp];
        ++total;
        uint32_t cnt = lv_obj_get_child_count(cur);
        for (uint32_t i = 0; i < cnt && total < limit; ++i)
        {
            const lv_obj_t *child = lv_obj_get_child(cur, (int32_t)i);
            if (!child) continue;
            if (sp < 64u) stack[sp++] = child;
            else ++total;
        }
    }
    return total;
}

/* ---------- Layer & Object Proxies ---------- */

PROXY_STATIC lv_obj_t *epd_lv_proxy_layer_top(void)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_layer_top();
    if (!app_lv_owner_is_open(caller)) return NULL;
    return app_lv_page_overlay_for_owner(caller, true);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_layer_top, lv_layer_top);

PROXY_STATIC lv_obj_t *epd_lv_proxy_display_get_layer_top(lv_display_t *disp)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_display_get_layer_top(disp);
    if (disp && disp != lv_display_get_default()) return NULL;
    if (!app_lv_owner_is_open(caller)) return NULL;
    return app_lv_page_overlay_for_owner(caller, true);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_display_get_layer_top, lv_display_get_layer_top);

PROXY_STATIC lv_obj_t *epd_lv_proxy_screen_active(void)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_screen_active();
    if (!app_lv_owner_is_open(caller)) return NULL;
    lv_obj_t *active = lv_screen_active();
    return (active && app_lv_caller_owns_obj(caller, active)) ? active : NULL;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_screen_active, lv_screen_active);

PROXY_STATIC lv_obj_t *epd_lv_proxy_display_get_screen_active(lv_display_t *disp)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_display_get_screen_active(disp);
    if (disp && disp != lv_display_get_default()) return NULL;
    return epd_lv_proxy_screen_active();
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_display_get_screen_active, lv_display_get_screen_active);

PROXY_STATIC lv_obj_t *epd_lv_proxy_obj_create(lv_obj_t *parent)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_obj_create(parent);
    /* Dynamic apps may never create unmanaged raw screens (parent == NULL) or
     * mount widgets onto system / foreign-page trees. */
    if (!parent || !app_lv_owner_is_open(caller) || !app_lv_caller_owns_obj(caller, parent))
        return NULL;
    app_lv_scope_t *scope = scope_get(caller, true);
    if (!scope) return NULL;
    if (scope->created_objs >= APP_LV_MAX_OBJS)
    {
        epd_memory_owner_t page_owner = app_lv_owner_of_obj(parent);
        uint32_t live = count_subtree_objs(app_lv_page_screen_for_owner(page_owner), APP_LV_MAX_OBJS) +
                        count_subtree_objs(app_lv_page_overlay_for_owner(page_owner, false), APP_LV_MAX_OBJS);
        if (live >= APP_LV_MAX_OBJS) return NULL;
        scope->created_objs = (uint16_t)live;
    }
    lv_obj_t *obj = lv_obj_create(parent);
    if (obj) ++scope->created_objs;
    return obj;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_obj_create, lv_obj_create);

PROXY_STATIC void epd_lv_proxy_obj_set_parent(lv_obj_t *obj, lv_obj_t *parent)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) { lv_obj_set_parent(obj, parent); return; }
    if (!obj || !parent || !app_lv_owner_is_open(caller)) return;
    if (!app_lv_caller_owns_obj(caller, obj) || !app_lv_caller_owns_obj(caller, parent)) return;
    lv_obj_set_parent(obj, parent);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_obj_set_parent, lv_obj_set_parent);

/* ---------- Event Proxy ---------- */

static proxy_obj_sentinel_t *sentinel_find(const lv_obj_t *obj)
{
    for (proxy_obj_sentinel_t *s = sentinels_head; s; s = s->next)
        if (s->obj == obj) return s;
    return NULL;
}

static void proxy_event_detach_from_sentinel(proxy_event_t *pe)
{
    if (!pe->sentinel) return;
    proxy_event_t **link = &pe->sentinel->events;
    while (*link && *link != pe) link = &(*link)->obj_next;
    if (*link) *link = pe->obj_next;
    pe->obj_next = NULL;
    pe->sentinel = NULL;
}

static void proxy_event_release(proxy_event_t *pe)
{
    if (!pe) return;
    if (!pe->removed)
    {
        pe->removed = true;
        if (pe->scope && pe->scope->event_count) --pe->scope->event_count;
        node_unlink(&pe->scope_link);
        proxy_event_detach_from_sentinel(pe);
    }
    if (pe->dispatch_depth == 0u)
    {
        app_lv_scope_t *scope = pe->scope;
        proxy_free(pe);
        scope_reap_if_empty(scope);
    }
}

static void proxy_obj_delete_sentinel(lv_event_t *e)
{
    proxy_obj_sentinel_t *s = lv_event_get_user_data(e);
    if (!s || lv_event_get_target_obj(e) != s->obj) return;
    s->deleting = true;
    /* Unlink sentinel from global list first so reentrant lookups don't see it. */
    proxy_obj_sentinel_t **link = &sentinels_head;
    while (*link && *link != s) link = &(*link)->next;
    if (*link) *link = s->next;
    /* Because the sentinel is always kept as the last event dsc on s->obj,
     * all user LV_EVENT_DELETE callbacks on s->obj have already executed. */
    proxy_event_t *pe = s->events;
    s->events = NULL;
    while (pe)
    {
        proxy_event_t *next = pe->obj_next;
        pe->obj_next = NULL;
        pe->sentinel = NULL;
        proxy_event_release(pe);
        pe = next;
    }
    proxy_free(s);
}

static proxy_obj_sentinel_t *sentinel_ensure_last(lv_obj_t *obj)
{
    proxy_obj_sentinel_t *s = sentinel_find(obj);
    if (s)
    {
        if (s->deleting) return NULL;
        if (s->dsc) lv_obj_remove_event_dsc(obj, s->dsc);
        s->dsc = lv_obj_add_event_cb(obj, proxy_obj_delete_sentinel, LV_EVENT_DELETE, s);
        return s->dsc ? s : NULL;
    }
    s = proxy_alloc(sizeof(*s));
    if (!s) return NULL;
    s->obj = obj;
    s->dsc = lv_obj_add_event_cb(obj, proxy_obj_delete_sentinel, LV_EVENT_DELETE, s);
    if (!s->dsc)
    {
        proxy_free(s);
        return NULL;
    }
    s->next = sentinels_head;
    sentinels_head = s;
    return s;
}

static void proxy_event_trampoline(lv_event_t *e)
{
    proxy_event_t *pe = lv_event_get_user_data(e);
    if (!pe || pe->removed || !pe->real_cb) return;
    lv_event_code_t code = lv_event_get_code(e);
    bool is_delete = (!pe->is_display && code == LV_EVENT_DELETE);
    if (!is_delete && !app_lv_owner_is_open(pe->owner)) return;
    if (ev_stack_depth >= APP_LV_EV_STACK_MAX) return;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pe->owner);
    if (prev == EPD_MEMORY_OWNER_INVALID) return;
    unsigned slot = ev_stack_depth++;
    ev_stack[slot].ev = e;
    ev_stack[slot].real_ud = pe->real_user_data;
    ++pe->dispatch_depth;
    pe->real_cb(e);
    --pe->dispatch_depth;
    --ev_stack_depth;
    epd_memory_owner_leave_trusted(prev);
    if (pe->removed && pe->dispatch_depth == 0u)
    {
        app_lv_scope_t *scope = pe->scope;
        proxy_free(pe);
        scope_reap_if_empty(scope);
    }
}

lv_event_dsc_t *app_lv_proxy_obj_add_event_cb(lv_obj_t *obj, lv_event_cb_t cb,
                                              lv_event_code_t filter, void *user_data)
{
    if (!obj || !cb) return NULL;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
        return lv_obj_add_event_cb(obj, cb, filter, user_data);
    if (!app_lv_owner_is_open(caller) || !app_lv_caller_owns_obj(caller, obj))
        return NULL;
    proxy_obj_sentinel_t *existing = sentinel_find(obj);
    if (existing && existing->deleting) return NULL;
    app_lv_scope_t *scope = scope_get(caller, true);
    if (!scope || scope->event_count >= APP_LV_MAX_EVENTS) return NULL;
    proxy_event_t *pe = proxy_alloc(sizeof(*pe));
    if (!pe) return NULL;
    pe->scope = scope;
    pe->owner = caller;
    pe->target = obj;
    pe->real_cb = cb;
    pe->real_user_data = user_data;
    pe->dsc = lv_obj_add_event_cb(obj, proxy_event_trampoline, filter, pe);
    if (!pe->dsc)
    {
        proxy_free(pe);
        return NULL;
    }
    proxy_obj_sentinel_t *s = sentinel_ensure_last(obj);
    if (!s)
    {
        lv_obj_remove_event_dsc(obj, pe->dsc);
        proxy_free(pe);
        return NULL;
    }
    pe->sentinel = s;
    pe->obj_next = s->events;
    s->events = pe;
    node_push(&scope->events, &pe->scope_link);
    ++scope->event_count;
    return pe->dsc;
}

PROXY_STATIC lv_event_dsc_t *epd_lv_proxy_obj_add_event_cb(lv_obj_t *obj, lv_event_cb_t cb,
                                                           lv_event_code_t filter, void *user_data)
{
    return app_lv_proxy_obj_add_event_cb(obj, cb, filter, user_data);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_obj_add_event_cb, lv_obj_add_event_cb);

PROXY_STATIC uint32_t epd_lv_proxy_obj_remove_event_cb_with_user_data(lv_obj_t *obj, lv_event_cb_t cb,
                                                                      void *user_data)
{
    if (!obj) return 0u;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
        return lv_obj_remove_event_cb_with_user_data(obj, cb, user_data);
    if (!app_lv_caller_owns_obj(caller, obj)) return 0u;
    proxy_obj_sentinel_t *s = sentinel_find(obj);
    if (!s) return 0u;
    uint32_t removed = 0u;
    proxy_event_t *pe = s->events;
    while (pe)
    {
        proxy_event_t *next = pe->obj_next;
        if (!pe->removed && app_lv_same_app(pe->owner, caller) &&
            (!cb || pe->real_cb == cb) && pe->real_user_data == user_data)
        {
            if (pe->dsc) lv_obj_remove_event_dsc(obj, pe->dsc);
            pe->dsc = NULL;
            proxy_event_release(pe);
            ++removed;
        }
        pe = next;
    }
    return removed;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_obj_remove_event_cb_with_user_data, lv_obj_remove_event_cb_with_user_data);

PROXY_STATIC uint32_t epd_lv_proxy_obj_remove_event_cb(lv_obj_t *obj, lv_event_cb_t cb)
{
    if (!obj) return 0u;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
        return lv_obj_remove_event_cb(obj, cb);
    if (!app_lv_caller_owns_obj(caller, obj)) return 0u;
    proxy_obj_sentinel_t *s = sentinel_find(obj);
    if (!s) return 0u;
    uint32_t removed = 0u;
    proxy_event_t *pe = s->events;
    while (pe)
    {
        proxy_event_t *next = pe->obj_next;
        if (!pe->removed && app_lv_same_app(pe->owner, caller) &&
            (!cb || pe->real_cb == cb))
        {
            if (pe->dsc) lv_obj_remove_event_dsc(obj, pe->dsc);
            pe->dsc = NULL;
            proxy_event_release(pe);
            ++removed;
        }
        pe = next;
    }
    return removed;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_obj_remove_event_cb, lv_obj_remove_event_cb);

PROXY_STATIC bool epd_lv_proxy_obj_remove_event(lv_obj_t *obj, uint32_t index)
{
    if (!obj) return false;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
        return lv_obj_remove_event(obj, index);
    if (!app_lv_caller_owns_obj(caller, obj)) return false;
    proxy_obj_sentinel_t *s = sentinel_find(obj);
    if (!s) return false;
    lv_event_dsc_t *dsc = lv_obj_get_event_dsc(obj, index);
    if (!dsc) return false;
    for (proxy_event_t *pe = s->events; pe; pe = pe->obj_next)
    {
        if (!pe->removed && pe->dsc == dsc && app_lv_same_app(pe->owner, caller))
        {
            lv_obj_remove_event_dsc(obj, pe->dsc);
            pe->dsc = NULL;
            proxy_event_release(pe);
            return true;
        }
    }
    return false;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_obj_remove_event, lv_obj_remove_event);

PROXY_STATIC bool epd_lv_proxy_obj_remove_event_dsc(lv_obj_t *obj, lv_event_dsc_t *dsc)
{
    if (!obj || !dsc) return false;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
        return lv_obj_remove_event_dsc(obj, dsc);
    if (!app_lv_caller_owns_obj(caller, obj)) return false;
    proxy_obj_sentinel_t *s = sentinel_find(obj);
    if (!s) return false;
    for (proxy_event_t *pe = s->events; pe; pe = pe->obj_next)
    {
        if (!pe->removed && pe->dsc == dsc && app_lv_same_app(pe->owner, caller))
        {
            lv_obj_remove_event_dsc(obj, pe->dsc);
            pe->dsc = NULL;
            proxy_event_release(pe);
            return true;
        }
    }
    return false;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_obj_remove_event_dsc, lv_obj_remove_event_dsc);

PROXY_STATIC void *epd_lv_proxy_event_get_user_data(lv_event_t *e)
{
    for (unsigned i = ev_stack_depth; i > 0u; --i)
        if (ev_stack[i - 1u].ev == e) return ev_stack[i - 1u].real_ud;
    return lv_event_get_user_data(e);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_event_get_user_data, lv_event_get_user_data);

PROXY_STATIC void epd_lv_proxy_display_add_event_cb(lv_display_t *disp, lv_event_cb_t cb,
                                                    lv_event_code_t filter, void *user_data)
{
    if (!disp || !cb) return;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
    {
        lv_display_add_event_cb(disp, cb, filter, user_data);
        return;
    }
    if (disp != lv_display_get_default() || !app_lv_owner_is_open(caller)) return;
    app_lv_scope_t *scope = scope_get(caller, true);
    if (!scope || scope->event_count >= APP_LV_MAX_EVENTS) return;
    proxy_event_t *pe = proxy_alloc(sizeof(*pe));
    if (!pe) return;
    pe->scope = scope;
    pe->owner = caller;
    pe->target = disp;
    pe->real_cb = cb;
    pe->real_user_data = user_data;
    pe->is_display = true;
    lv_display_add_event_cb(disp, proxy_event_trampoline, filter, pe);
    node_push(&scope->events, &pe->scope_link);
    ++scope->event_count;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_display_add_event_cb, lv_display_add_event_cb);

static uint32_t display_remove_matching(lv_display_t *disp, epd_memory_owner_t caller,
                                        lv_event_cb_t cb, bool check_ud, void *user_data)
{
    uint32_t removed = 0u;
    for (app_lv_scope_t *s = scopes_head; s; s = s->next)
    {
        if (!app_lv_same_app(s->owner, caller)) continue;
        app_lv_node_t *cur = s->events.next;
        while (cur != &s->events)
        {
            app_lv_node_t *next = cur->next;
            proxy_event_t *pe = (proxy_event_t *)cur;
            if (pe->is_display && pe->target == disp && !pe->removed &&
                (!cb || pe->real_cb == cb) && (!check_ud || pe->real_user_data == user_data))
            {
                lv_display_remove_event_cb_with_user_data(disp, proxy_event_trampoline, pe);
                proxy_event_release(pe);
                ++removed;
            }
            cur = next;
        }
    }
    return removed;
}

PROXY_STATIC uint32_t epd_lv_proxy_display_remove_event_cb_with_user_data(lv_display_t *disp,
                                                                          lv_event_cb_t cb,
                                                                          void *user_data)
{
    if (!disp) return 0u;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
        return lv_display_remove_event_cb_with_user_data(disp, cb, user_data);
    return display_remove_matching(disp, caller, cb, true, user_data);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_display_remove_event_cb_with_user_data, lv_display_remove_event_cb_with_user_data);

/* ---------- Timer & Async Proxy ---------- */

static proxy_timer_t *timer_find(const lv_timer_t *timer)
{
    if (!timer) return NULL;
    for (app_lv_scope_t *s = scopes_head; s; s = s->next)
    {
        for (app_lv_node_t *cur = s->timers.next; cur != &s->timers; cur = cur->next)
        {
            proxy_timer_t *pt = (proxy_timer_t *)cur;
            if (pt->timer == timer) return pt;
        }
    }
    return NULL;
}

static void proxy_timer_release(proxy_timer_t *pt)
{
    if (!pt) return;
    if (!pt->deleted)
    {
        pt->deleted = true;
        if (pt->scope && pt->scope->timer_count) --pt->scope->timer_count;
        node_unlink(&pt->scope_link);
    }
    if (pt->in_callback == 0u)
    {
        app_lv_scope_t *scope = pt->scope;
        proxy_free(pt);
        scope_reap_if_empty(scope);
    }
}

static void proxy_timer_trampoline(lv_timer_t *t)
{
    proxy_timer_t *pt = lv_timer_get_user_data(t);
    if (!pt) return;
    if (pt->deleted || !app_lv_owner_is_open(pt->owner))
    {
        pt->timer = NULL;
        lv_timer_delete(t);
        proxy_timer_release(pt);
        return;
    }
    bool will_auto_delete = (pt->remaining_repeats == 1);
    if (pt->remaining_repeats > 0) --pt->remaining_repeats;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pt->owner);
    if (prev == EPD_MEMORY_OWNER_INVALID) return;
    ++pt->in_callback;
    if (pt->real_cb) pt->real_cb(t);
    --pt->in_callback;
    epd_memory_owner_leave_trusted(prev);
    /* Native LVGL deletes the timer right after cb returns when repeat hits 0. */
    if (will_auto_delete && !pt->deleted)
    {
        pt->timer = NULL;
        proxy_timer_release(pt);
    }
    else if (pt->deleted && pt->in_callback == 0u)
    {
        app_lv_scope_t *scope = pt->scope;
        proxy_free(pt);
        scope_reap_if_empty(scope);
    }
}

PROXY_STATIC lv_timer_t *epd_lv_proxy_timer_create(lv_timer_cb_t cb, uint32_t period, void *user_data)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
        return lv_timer_create(cb, period, user_data);
    if (!app_lv_owner_is_open(caller)) return NULL;
    app_lv_scope_t *scope = scope_get(caller, true);
    if (!scope || scope->timer_count >= APP_LV_MAX_TIMERS) return NULL;
    proxy_timer_t *pt = proxy_alloc(sizeof(*pt));
    if (!pt) return NULL;
    pt->scope = scope;
    pt->owner = caller;
    pt->real_cb = cb;
    pt->real_user_data = user_data;
    pt->remaining_repeats = -1;
    pt->timer = lv_timer_create(proxy_timer_trampoline, period, pt);
    if (!pt->timer)
    {
        proxy_free(pt);
        return NULL;
    }
    node_push(&scope->timers, &pt->scope_link);
    ++scope->timer_count;
    return pt->timer;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_timer_create, lv_timer_create);

PROXY_STATIC void epd_lv_proxy_timer_delete(lv_timer_t *timer)
{
    if (!timer) return;
    proxy_timer_t *pt = timer_find(timer);
    if (!pt)
    {
        if (epd_memory_owner_current() == EPD_MEMORY_OWNER_SYSTEM)
            lv_timer_delete(timer);
        return;
    }
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller != EPD_MEMORY_OWNER_SYSTEM && !app_lv_same_app(pt->owner, caller))
        return;
    pt->timer = NULL;
    lv_timer_delete(timer);
    proxy_timer_release(pt);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_timer_delete, lv_timer_delete);

PROXY_STATIC void epd_lv_proxy_timer_set_cb(lv_timer_t *timer, lv_timer_cb_t cb)
{
    if (!timer) return;
    proxy_timer_t *pt = timer_find(timer);
    if (!pt)
    {
        if (epd_memory_owner_current() == EPD_MEMORY_OWNER_SYSTEM)
            lv_timer_set_cb(timer, cb);
        return;
    }
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller != EPD_MEMORY_OWNER_SYSTEM && !app_lv_same_app(pt->owner, caller))
        return;
    pt->real_cb = cb;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_timer_set_cb, lv_timer_set_cb);

PROXY_STATIC void *epd_lv_proxy_timer_get_user_data(lv_timer_t *timer)
{
    if (!timer) return NULL;
    proxy_timer_t *pt = timer_find(timer);
    return pt ? pt->real_user_data : lv_timer_get_user_data(timer);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_timer_get_user_data, lv_timer_get_user_data);

PROXY_STATIC void epd_lv_proxy_timer_set_repeat_count(lv_timer_t *timer, int32_t repeat_count)
{
    if (!timer) return;
    proxy_timer_t *pt = timer_find(timer);
    if (pt)
    {
        epd_memory_owner_t caller = epd_memory_owner_current();
        if (caller != EPD_MEMORY_OWNER_SYSTEM && !app_lv_same_app(pt->owner, caller))
            return;
        pt->remaining_repeats = repeat_count;
    }
    lv_timer_set_repeat_count(timer, repeat_count);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_timer_set_repeat_count, lv_timer_set_repeat_count);

static void async_pump_cb(lv_timer_t *t)
{
    lv_timer_pause(t);
    /* Snapshot current queue so newly enqueued items wait for the next tick. */
    proxy_async_t *batch = async_head;
    async_head = async_tail = NULL;
    async_count = 0u;
    while (batch)
    {
        proxy_async_t *item = batch;
        batch = item->next;
        epd_memory_owner_t owner = item->owner;
        lv_async_cb_t cb = item->cb;
        void *ud = item->user_data;
        proxy_free(item);
        if (!cb || !app_lv_owner_is_open(owner)) continue;
        epd_memory_owner_t prev = epd_memory_owner_enter_trusted(owner);
        if (prev == EPD_MEMORY_OWNER_INVALID) continue;
        cb(ud);
        epd_memory_owner_leave_trusted(prev);
    }
    if (async_head && async_pump_timer)
    {
        lv_timer_resume(async_pump_timer);
        lv_timer_ready(async_pump_timer);
    }
}

PROXY_STATIC lv_result_t epd_lv_proxy_async_call(lv_async_cb_t async_xcb, void *user_data)
{
    if (!async_xcb) return LV_RESULT_INVALID;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
        return lv_async_call(async_xcb, user_data);
    if (!app_lv_owner_is_open(caller) || async_count >= APP_LV_MAX_ASYNCS)
        return LV_RESULT_INVALID;
    if (!async_pump_timer)
    {
        epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
        async_pump_timer = lv_timer_create(async_pump_cb, 1, NULL);
        if (async_pump_timer) lv_timer_pause(async_pump_timer);
        if (prev != EPD_MEMORY_OWNER_INVALID) epd_memory_owner_leave_trusted(prev);
        if (!async_pump_timer) return LV_RESULT_INVALID;
    }
    proxy_async_t *item = proxy_alloc(sizeof(*item));
    if (!item) return LV_RESULT_INVALID;
    item->owner = caller;
    item->cb = async_xcb;
    item->user_data = user_data;
    if (async_tail) async_tail->next = item;
    else async_head = item;
    async_tail = item;
    ++async_count;
    lv_timer_resume(async_pump_timer);
    lv_timer_ready(async_pump_timer);
    return LV_RESULT_OK;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_async_call, lv_async_call);

PROXY_STATIC lv_result_t epd_lv_proxy_async_call_cancel(lv_async_cb_t async_xcb, void *user_data)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM)
        return lv_async_call_cancel(async_xcb, user_data);
    bool removed = false;
    proxy_async_t **link = &async_head;
    proxy_async_t *prev_node = NULL;
    while (*link)
    {
        proxy_async_t *cur = *link;
        if (app_lv_same_app(cur->owner, caller) &&
            cur->cb == async_xcb && cur->user_data == user_data)
        {
            *link = cur->next;
            if (cur == async_tail) async_tail = prev_node;
            if (async_count) --async_count;
            proxy_free(cur);
            removed = true;
            continue;
        }
        prev_node = cur;
        link = &cur->next;
    }
    if (!async_head && async_pump_timer) lv_timer_pause(async_pump_timer);
    return removed ? LV_RESULT_OK : LV_RESULT_INVALID;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_async_call_cancel, lv_async_call_cancel);

/* ---------- Animation & Timeline Proxy ---------- */

static void proxy_anim_release(proxy_anim_t *pa)
{
    if (!pa) return;
    if (!pa->removed)
    {
        pa->removed = true;
        if (!pa->timeline_owned)
        {
            if (pa->scope && pa->scope->anim_count) --pa->scope->anim_count;
            node_unlink(&pa->scope_link);
        }
    }
    if (!pa->timeline_owned && pa->in_callback == 0u)
    {
        app_lv_scope_t *scope = pa->scope;
        proxy_free(pa);
        scope_reap_if_empty(scope);
    }
}

static proxy_anim_t *anim_active_proxy(const lv_anim_t *a)
{
    for (unsigned i = anim_stack_depth; i > 0u; --i)
        if (anim_stack[i - 1u].anim == a) return anim_stack[i - 1u].pa;
    return NULL;
}

static void proxy_anim_custom_exec_cb(lv_anim_t *a, int32_t value)
{
    proxy_anim_t *pa = lv_anim_get_user_data(a);
    if (!pa || pa->removed || !app_lv_owner_is_open(pa->owner)) return;
    if (!pa->timeline_owned && !pa->running) pa->running = a;
    if (anim_stack_depth >= APP_LV_EV_STACK_MAX) return;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pa->owner);
    if (prev == EPD_MEMORY_OWNER_INVALID) return;
    unsigned slot = anim_stack_depth++;
    anim_stack[slot].anim = a;
    anim_stack[slot].pa = pa;
    ++pa->in_callback;
    if (pa->real_custom_exec_cb) pa->real_custom_exec_cb(a, value);
    else if (pa->real_exec_cb) pa->real_exec_cb(a->var, value);
    --pa->in_callback;
    --anim_stack_depth;
    epd_memory_owner_leave_trusted(prev);
    if (pa->removed && !pa->timeline_owned && pa->in_callback == 0u)
    {
        app_lv_scope_t *scope = pa->scope;
        proxy_free(pa);
        scope_reap_if_empty(scope);
    }
}

static int32_t proxy_anim_get_value_cb(lv_anim_t *a)
{
    proxy_anim_t *pa = lv_anim_get_user_data(a);
    if (!pa || pa->removed || !pa->real_get_value_cb || !app_lv_owner_is_open(pa->owner))
        return 0;
    if (!pa->timeline_owned && !pa->running) pa->running = a;
    if (anim_stack_depth >= APP_LV_EV_STACK_MAX) return 0;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pa->owner);
    if (prev == EPD_MEMORY_OWNER_INVALID) return 0;
    unsigned slot = anim_stack_depth++;
    anim_stack[slot].anim = a;
    anim_stack[slot].pa = pa;
    ++pa->in_callback;
    int32_t val = pa->real_get_value_cb(a);
    --pa->in_callback;
    --anim_stack_depth;
    epd_memory_owner_leave_trusted(prev);
    return val;
}

static void proxy_anim_start_cb(lv_anim_t *a)
{
    proxy_anim_t *pa = lv_anim_get_user_data(a);
    if (!pa || pa->removed || !pa->real_start_cb || !app_lv_owner_is_open(pa->owner)) return;
    if (anim_stack_depth >= APP_LV_EV_STACK_MAX) return;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pa->owner);
    if (prev == EPD_MEMORY_OWNER_INVALID) return;
    unsigned slot = anim_stack_depth++;
    anim_stack[slot].anim = a;
    anim_stack[slot].pa = pa;
    ++pa->in_callback;
    pa->real_start_cb(a);
    --pa->in_callback;
    --anim_stack_depth;
    epd_memory_owner_leave_trusted(prev);
    if (pa->removed && !pa->timeline_owned && pa->in_callback == 0u)
    {
        app_lv_scope_t *scope = pa->scope;
        proxy_free(pa);
        scope_reap_if_empty(scope);
    }
}

static void proxy_anim_completed_cb(lv_anim_t *a)
{
    proxy_anim_t *pa = lv_anim_get_user_data(a);
    if (!pa || pa->removed || !pa->real_completed_cb || !app_lv_owner_is_open(pa->owner)) return;
    if (anim_stack_depth >= APP_LV_EV_STACK_MAX) return;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pa->owner);
    if (prev == EPD_MEMORY_OWNER_INVALID) return;
    unsigned slot = anim_stack_depth++;
    anim_stack[slot].anim = a;
    anim_stack[slot].pa = pa;
    ++pa->in_callback;
    pa->real_completed_cb(a);
    --pa->in_callback;
    --anim_stack_depth;
    epd_memory_owner_leave_trusted(prev);
    if (pa->removed && !pa->timeline_owned && pa->in_callback == 0u)
    {
        app_lv_scope_t *scope = pa->scope;
        proxy_free(pa);
        scope_reap_if_empty(scope);
    }
}

static void proxy_anim_deleted_cb(lv_anim_t *a)
{
    proxy_anim_t *pa = lv_anim_get_user_data(a);
    if (!pa) return;
    pa->running = NULL;
    if (a->var == pa) a->var = pa->var;
    if (!pa->removed && pa->real_deleted_cb && app_lv_owner_is_open(pa->owner) &&
        anim_stack_depth < APP_LV_EV_STACK_MAX)
    {
        epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pa->owner);
        if (prev != EPD_MEMORY_OWNER_INVALID)
        {
            unsigned slot = anim_stack_depth++;
            anim_stack[slot].anim = a;
            anim_stack[slot].pa = pa;
            ++pa->in_callback;
            pa->real_deleted_cb(a);
            --pa->in_callback;
            --anim_stack_depth;
            epd_memory_owner_leave_trusted(prev);
        }
    }
    if (!pa->timeline_owned) proxy_anim_release(pa);
}

static int32_t proxy_anim_path_cb(const lv_anim_t *a)
{
    proxy_anim_t *pa = lv_anim_get_user_data(a);
    if (!pa || pa->removed || !pa->real_path_cb || !app_lv_owner_is_open(pa->owner))
        return a->end_value;
    if (anim_stack_depth >= APP_LV_EV_STACK_MAX) return a->end_value;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pa->owner);
    if (prev == EPD_MEMORY_OWNER_INVALID) return a->end_value;
    unsigned slot = anim_stack_depth++;
    anim_stack[slot].anim = (lv_anim_t *)a;
    anim_stack[slot].pa = pa;
    ++pa->in_callback;
    int32_t val = pa->real_path_cb(a);
    --pa->in_callback;
    --anim_stack_depth;
    epd_memory_owner_leave_trusted(prev);
    return val;
}

static void wrap_anim_copy(lv_anim_t *dst, const lv_anim_t *src, proxy_anim_t *pa)
{
    *dst = *src;
    if (src->var == src) dst->var = dst;
    pa->var = src->var;
    pa->real_exec_cb = src->exec_cb;
    pa->real_custom_exec_cb = src->custom_exec_cb;
    pa->real_start_cb = src->start_cb;
    pa->real_completed_cb = src->completed_cb;
    pa->real_deleted_cb = src->deleted_cb;
    pa->real_get_value_cb = src->get_value_cb;
    pa->real_path_cb = src->path_cb;
    pa->real_user_data = src->user_data;
    dst->user_data = pa;
    if (src->exec_cb || src->custom_exec_cb)
    {
        dst->exec_cb = NULL;
        dst->custom_exec_cb = proxy_anim_custom_exec_cb;
    }
    if (src->start_cb) dst->start_cb = proxy_anim_start_cb;
    if (src->completed_cb) dst->completed_cb = proxy_anim_completed_cb;
    if (src->get_value_cb) dst->get_value_cb = proxy_anim_get_value_cb;
    if (src->path_cb) dst->path_cb = proxy_anim_path_cb;
    dst->deleted_cb = proxy_anim_deleted_cb;
}

static void proxy_anim_stop_single(proxy_anim_t *pa, bool suppress_deleted_cb)
{
    lv_anim_t *run = pa->running;
    pa->running = NULL;
    ++pa->in_callback;
    if (suppress_deleted_cb)
    {
        pa->real_deleted_cb = NULL;
        proxy_anim_release(pa);
    }
    if (run)
    {
        /* Tag ONLY this animation node with its unique proxy pointer so
         * native lv_anim_delete removes solely this node and never clobbers
         * sibling animations on the same var (including LVGL scroll anims). */
        run->var = pa;
        lv_anim_delete(pa, NULL);
    }
    --pa->in_callback;
    proxy_anim_release(pa);
}

PROXY_STATIC lv_anim_t *epd_lv_proxy_anim_start(const lv_anim_t *a)
{
    if (!a) return NULL;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_anim_start(a);
    if (!app_lv_owner_is_open(caller)) return NULL;
    app_lv_scope_t *scope = scope_get(caller, true);
    if (!scope || scope->anim_count >= APP_LV_MAX_ANIMS) return NULL;
    proxy_anim_t *pa = proxy_alloc(sizeof(*pa));
    if (!pa) return NULL;
    pa->scope = scope;
    pa->owner = caller;
    lv_anim_t wrapped;
    wrap_anim_copy(&wrapped, a, pa);
    bool self_var = (a->var == a);
    node_push(&scope->anims, &pa->scope_link);
    ++scope->anim_count;
    lv_anim_t *res = lv_anim_start(&wrapped);
    if (!res)
    {
        proxy_anim_release(pa);
        return NULL;
    }
    if (pa->removed) return NULL;
    pa->running = res;
    if (self_var) pa->var = res;
    return res;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_anim_start, lv_anim_start);

PROXY_STATIC bool epd_lv_proxy_anim_delete(void *var, lv_anim_exec_xcb_t exec_cb)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_anim_delete(var, exec_cb);
    bool deleted = false;
    for (app_lv_scope_t *s = scopes_head; s; s = s->next)
    {
        if (!app_lv_same_app(s->owner, caller)) continue;
        app_lv_node_t *cur = s->anims.next;
        while (cur != &s->anims)
        {
            app_lv_node_t *next = cur->next;
            proxy_anim_t *pa = (proxy_anim_t *)cur;
            if (!pa->removed && (!var || pa->var == var) &&
                (!exec_cb || pa->real_exec_cb == exec_cb))
            {
                bool had_running = pa->running != NULL;
                proxy_anim_stop_single(pa, false);
                if (had_running) deleted = true;
            }
            cur = next;
        }
    }
    return deleted;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_anim_delete, lv_anim_delete);

PROXY_STATIC lv_anim_t *epd_lv_proxy_anim_get(void *var, lv_anim_exec_xcb_t exec_cb)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_anim_get(var, exec_cb);
    for (app_lv_scope_t *s = scopes_head; s; s = s->next)
    {
        if (!app_lv_same_app(s->owner, caller)) continue;
        for (app_lv_node_t *cur = s->anims.next; cur != &s->anims; cur = cur->next)
        {
            proxy_anim_t *pa = (proxy_anim_t *)cur;
            if (!pa->removed && pa->running && pa->var == var &&
                (!exec_cb || pa->real_exec_cb == exec_cb))
                return pa->running;
        }
    }
    return NULL;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_anim_get, lv_anim_get);

PROXY_STATIC void epd_lv_proxy_anim_set_user_data(lv_anim_t *a, void *user_data)
{
    if (!a) return;
    proxy_anim_t *pa = anim_active_proxy(a);
    if (pa) { pa->real_user_data = user_data; return; }
    lv_anim_set_user_data(a, user_data);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_anim_set_user_data, lv_anim_set_user_data);

PROXY_STATIC void *epd_lv_proxy_anim_get_user_data(const lv_anim_t *a)
{
    if (!a) return NULL;
    proxy_anim_t *pa = anim_active_proxy(a);
    if (pa) return pa->real_user_data;
    return lv_anim_get_user_data(a);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_anim_get_user_data, lv_anim_get_user_data);

static proxy_timeline_t *timeline_find(const lv_anim_timeline_t *at)
{
    if (!at) return NULL;
    for (app_lv_scope_t *s = scopes_head; s; s = s->next)
    {
        for (app_lv_node_t *cur = s->timelines.next; cur != &s->timelines; cur = cur->next)
        {
            proxy_timeline_t *pt = (proxy_timeline_t *)cur;
            if (pt->timeline == at) return pt;
        }
    }
    return NULL;
}

static void proxy_timeline_free_entries(proxy_timeline_t *pt)
{
    proxy_anim_t *e = pt->entries;
    pt->entries = NULL;
    while (e)
    {
        proxy_anim_t *next = e->tl_next;
        e->tl_next = NULL;
        e->removed = true;
        e->timeline_owned = false;
        if (e->in_callback == 0u) proxy_free(e);
        e = next;
    }
}

PROXY_STATIC lv_anim_timeline_t *epd_lv_proxy_anim_timeline_create(void)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_anim_timeline_create();
    if (!app_lv_owner_is_open(caller)) return NULL;
    app_lv_scope_t *scope = scope_get(caller, true);
    if (!scope || scope->timeline_count >= APP_LV_MAX_TIMELINES) return NULL;
    proxy_timeline_t *pt = proxy_alloc(sizeof(*pt));
    if (!pt) return NULL;
    pt->scope = scope;
    pt->owner = caller;
    pt->timeline = lv_anim_timeline_create();
    if (!pt->timeline) { proxy_free(pt); return NULL; }
    node_push(&scope->timelines, &pt->scope_link);
    ++scope->timeline_count;
    return pt->timeline;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_anim_timeline_create, lv_anim_timeline_create);

PROXY_STATIC void epd_lv_proxy_anim_timeline_add(lv_anim_timeline_t *at, uint32_t start_time,
                                                 const lv_anim_t *a)
{
    if (!at || !a) return;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) { lv_anim_timeline_add(at, start_time, a); return; }
    if (!app_lv_owner_is_open(caller)) return;
    proxy_timeline_t *pt = timeline_find(at);
    if (!pt || pt->deleted || !app_lv_same_app(pt->owner, caller)) return;
    proxy_anim_t *pa = proxy_alloc(sizeof(*pa));
    if (!pa) return;
    pa->scope = pt->scope;
    pa->owner = caller;
    pa->timeline_owned = true;
    lv_anim_t wrapped;
    wrap_anim_copy(&wrapped, a, pa);
    pa->tl_next = pt->entries;
    pt->entries = pa;
    lv_anim_timeline_add(at, start_time, &wrapped);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_anim_timeline_add, lv_anim_timeline_add);

PROXY_STATIC void epd_lv_proxy_anim_timeline_delete(lv_anim_timeline_t *at)
{
    if (!at) return;
    proxy_timeline_t *pt = timeline_find(at);
    if (!pt)
    {
        if (epd_memory_owner_current() == EPD_MEMORY_OWNER_SYSTEM)
            lv_anim_timeline_delete(at);
        return;
    }
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller != EPD_MEMORY_OWNER_SYSTEM && !app_lv_same_app(pt->owner, caller)) return;
    if (pt->deleted) return;
    pt->deleted = true;
    pt->timeline = NULL;
    if (pt->scope && pt->scope->timeline_count) --pt->scope->timeline_count;
    node_unlink(&pt->scope_link);
    lv_anim_timeline_delete(at);
    proxy_timeline_free_entries(pt);
    app_lv_scope_t *scope = pt->scope;
    proxy_free(pt);
    scope_reap_if_empty(scope);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_anim_timeline_delete, lv_anim_timeline_delete);

/* ---------- Group Proxy ---------- */

static proxy_group_t *group_find(const lv_group_t *g)
{
    if (!g) return NULL;
    for (app_lv_scope_t *s = scopes_head; s; s = s->next)
    {
        for (app_lv_node_t *cur = s->groups.next; cur != &s->groups; cur = cur->next)
        {
            proxy_group_t *pg = (proxy_group_t *)cur;
            if (pg->group == g) return pg;
        }
    }
    return NULL;
}

static void proxy_group_release(proxy_group_t *pg)
{
    if (!pg) return;
    if (!pg->deleted)
    {
        pg->deleted = true;
        if (pg->scope && pg->scope->group_count) --pg->scope->group_count;
        node_unlink(&pg->scope_link);
    }
    if (pg->in_callback == 0u)
    {
        app_lv_scope_t *scope = pg->scope;
        proxy_free(pg);
        scope_reap_if_empty(scope);
    }
}

static void proxy_group_focus_trampoline(lv_group_t *g)
{
    proxy_group_t *pg = group_find(g);
    if (!pg || pg->deleted || !pg->real_focus_cb || !app_lv_owner_is_open(pg->owner)) return;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pg->owner);
    if (prev == EPD_MEMORY_OWNER_INVALID) return;
    ++pg->in_callback;
    pg->real_focus_cb(g);
    --pg->in_callback;
    epd_memory_owner_leave_trusted(prev);
    if (pg->deleted && pg->in_callback == 0u)
    {
        app_lv_scope_t *scope = pg->scope;
        proxy_free(pg);
        scope_reap_if_empty(scope);
    }
}

static void proxy_group_edge_trampoline(lv_group_t *g, bool next)
{
    proxy_group_t *pg = group_find(g);
    if (!pg || pg->deleted || !pg->real_edge_cb || !app_lv_owner_is_open(pg->owner)) return;
    epd_memory_owner_t prev = epd_memory_owner_enter_trusted(pg->owner);
    if (prev == EPD_MEMORY_OWNER_INVALID) return;
    ++pg->in_callback;
    pg->real_edge_cb(g, next);
    --pg->in_callback;
    epd_memory_owner_leave_trusted(prev);
    if (pg->deleted && pg->in_callback == 0u)
    {
        app_lv_scope_t *scope = pg->scope;
        proxy_free(pg);
        scope_reap_if_empty(scope);
    }
}

PROXY_STATIC lv_group_t *epd_lv_proxy_group_create(void)
{
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return lv_group_create();
    if (!app_lv_owner_is_open(caller)) return NULL;
    app_lv_scope_t *scope = scope_get(caller, true);
    if (!scope || scope->group_count >= APP_LV_MAX_GROUPS) return NULL;
    proxy_group_t *pg = proxy_alloc(sizeof(*pg));
    if (!pg) return NULL;
    pg->scope = scope;
    pg->owner = caller;
    pg->group = lv_group_create();
    if (!pg->group) { proxy_free(pg); return NULL; }
    node_push(&scope->groups, &pg->scope_link);
    ++scope->group_count;
    return pg->group;
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_group_create, lv_group_create);

PROXY_STATIC void epd_lv_proxy_group_delete(lv_group_t *group)
{
    if (!group) return;
    proxy_group_t *pg = group_find(group);
    if (!pg)
    {
        if (epd_memory_owner_current() == EPD_MEMORY_OWNER_SYSTEM)
            lv_group_delete(group);
        return;
    }
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller != EPD_MEMORY_OWNER_SYSTEM && !app_lv_same_app(pg->owner, caller))
        return;
    pg->group = NULL;
    lv_group_delete(group);
    proxy_group_release(pg);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_group_delete, lv_group_delete);

PROXY_STATIC void epd_lv_proxy_group_set_focus_cb(lv_group_t *group, lv_group_focus_cb_t focus_cb)
{
    if (!group) return;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) { lv_group_set_focus_cb(group, focus_cb); return; }
    proxy_group_t *pg = group_find(group);
    if (!pg || pg->deleted || !app_lv_same_app(pg->owner, caller)) return;
    pg->real_focus_cb = focus_cb;
    lv_group_set_focus_cb(group, focus_cb ? proxy_group_focus_trampoline : NULL);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_group_set_focus_cb, lv_group_set_focus_cb);

PROXY_STATIC void epd_lv_proxy_group_set_edge_cb(lv_group_t *group, lv_group_edge_cb_t edge_cb)
{
    if (!group) return;
    epd_memory_owner_t caller = epd_memory_owner_current();
    if (caller == EPD_MEMORY_OWNER_SYSTEM) { lv_group_set_edge_cb(group, edge_cb); return; }
    proxy_group_t *pg = group_find(group);
    if (!pg || pg->deleted || !app_lv_same_app(pg->owner, caller)) return;
    pg->real_edge_cb = edge_cb;
    lv_group_set_edge_cb(group, edge_cb ? proxy_group_edge_trampoline : NULL);
}
EPD_RTM_EXPORT_ALIAS(epd_lv_proxy_group_set_edge_cb, lv_group_set_edge_cb);

/* ---------- Deterministic, Idempotent Owner Teardown ---------- */

void app_lv_proxy_cancel_owner(epd_memory_owner_t owner)
{
    if (owner == EPD_MEMORY_OWNER_INVALID || owner == EPD_MEMORY_OWNER_SYSTEM) return;

    /* 1. Delete any remaining per-page overlay_root containers belonging to owner. */
    app_lv_page_destroy_overlays_for_owner(owner);

    /* 2. Discard all queued async calls belonging to owner. */
    {
        proxy_async_t **link = &async_head;
        proxy_async_t *prev_node = NULL;
        while (*link)
        {
            proxy_async_t *cur = *link;
            if (app_lv_owner_matches(cur->owner, owner))
            {
                *link = cur->next;
                if (cur == async_tail) async_tail = prev_node;
                if (async_count) --async_count;
                proxy_free(cur);
                continue;
            }
            prev_node = cur;
            link = &cur->next;
        }
        if (!async_head && async_pump_timer) lv_timer_pause(async_pump_timer);
    }

    /* 3. Walk all matching scopes and cancel timelines, anims, timers, events, groups. */
    app_lv_scope_t *s = scopes_head;
    while (s)
    {
        if (!app_lv_owner_matches(s->owner, owner))
        {
            s = s->next;
            continue;
        }
        ++s->pin_count;

        /* 3a. Timelines */
        while (!node_empty(&s->timelines))
        {
            proxy_timeline_t *pt = (proxy_timeline_t *)s->timelines.next;
            lv_anim_timeline_t *at = pt->timeline;
            pt->deleted = true;
            pt->timeline = NULL;
            if (s->timeline_count) --s->timeline_count;
            node_unlink(&pt->scope_link);
            if (at) lv_anim_timeline_delete(at);
            proxy_timeline_free_entries(pt);
            proxy_free(pt);
        }

        /* 3b. Standalone animations */
        while (!node_empty(&s->anims))
        {
            proxy_anim_t *pa = (proxy_anim_t *)s->anims.next;
            proxy_anim_stop_single(pa, true);
        }

        /* 3c. Timers */
        while (!node_empty(&s->timers))
        {
            proxy_timer_t *pt = (proxy_timer_t *)s->timers.next;
            lv_timer_t *t = pt->timer;
            pt->timer = NULL;
            if (t) lv_timer_delete(t);
            proxy_timer_release(pt);
        }

        /* 3d. Remaining events (display callbacks or events on still-living objs) */
        while (!node_empty(&s->events))
        {
            proxy_event_t *pe = (proxy_event_t *)s->events.next;
            if (pe->is_display)
            {
                if (pe->target)
                    lv_display_remove_event_cb_with_user_data((lv_display_t *)pe->target,
                                                              proxy_event_trampoline, pe);
            }
            else if (pe->target && pe->dsc)
            {
                lv_obj_remove_event_dsc((lv_obj_t *)pe->target, pe->dsc);
                pe->dsc = NULL;
            }
            proxy_event_release(pe);
        }

        /* 3e. Groups */
        while (!node_empty(&s->groups))
        {
            proxy_group_t *pg = (proxy_group_t *)s->groups.next;
            lv_group_t *g = pg->group;
            pg->group = NULL;
            if (g) lv_group_delete(g);
            proxy_group_release(pg);
        }

        app_lv_scope_t *next_scope = s->next;
        --s->pin_count;
        scope_reap_if_empty(s);
        s = next_scope;
    }

    /* 4. Wait for any in-flight asynchronous GPU/EPIC draw pass to finish before
     * freeing resources or dlclose()-ing the module code segment. */
    lv_draw_wait_for_finish();
}

#ifdef EPD_LV_PROXY_HOST
void app_lv_proxy_reset_for_test(void)
{
    while (async_head)
    {
        proxy_async_t *n = async_head->next;
        proxy_free(async_head);
        async_head = n;
    }
    async_tail = NULL;
    async_count = 0u;
    if (async_pump_timer)
    {
        lv_timer_delete(async_pump_timer);
        async_pump_timer = NULL;
    }
    while (scopes_head)
    {
        app_lv_scope_t *s = scopes_head;
        scopes_head = s->next;
        proxy_free(s);
    }
    while (sentinels_head)
    {
        proxy_obj_sentinel_t *s = sentinels_head;
        sentinels_head = s->next;
        proxy_free(s);
    }
    ev_stack_depth = 0u;
    anim_stack_depth = 0u;
}

void app_lv_proxy_stats_for_test(unsigned *scopes, unsigned *events, unsigned *timers,
                                 unsigned *anims, unsigned *timelines, unsigned *groups,
                                 unsigned *asyncs)
{
    unsigned sc = 0, ev = 0, tm = 0, an = 0, tl = 0, gr = 0;
    for (app_lv_scope_t *s = scopes_head; s; s = s->next)
    {
        ++sc;
        ev += s->event_count;
        tm += s->timer_count;
        an += s->anim_count;
        tl += s->timeline_count;
        gr += s->group_count;
    }
    if (scopes) *scopes = sc;
    if (events) *events = ev;
    if (timers) *timers = tm;
    if (anims) *anims = an;
    if (timelines) *timelines = tl;
    if (groups) *groups = gr;
    if (asyncs) *asyncs = async_count;
}
#endif
