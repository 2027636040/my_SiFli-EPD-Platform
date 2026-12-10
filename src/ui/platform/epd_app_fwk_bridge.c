/*
 * SPDX-FileCopyrightText: 2019-2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Non-intrusive bridge over SiFli-SDK middleware/app_fwk:
 *  1. Wraps app_schedule_init() to intercept app entry, subpage lifecycle
 *     callbacks, and subpage_node_t destruction without modifying SDK
 *     app_schedule.c.
 *  2. Wraps all public gui_app_* message-enqueue APIs to allocate queued
 *     gui_app_msg_t blocks under EPD_MEMORY_OWNER_SYSTEM so applications with
 *     exhausted or closed quotas can still exit cleanly without modifying SDK
 *     gui_app_fwk.c.
 */
#include "app_memory.h"
#include "gui_app_context.h"
#include "gui_app_int.h"
#include "epd_memory_manager.h"
#include <mem_section.h>
#include <rtthread.h>
#include <string.h>

#ifdef GUI_APP_FRAMEWORK

#define EPD_APP_ENTRY_SLOTS 16u
#define EPD_APP_USAGE_SLOTS 16u

typedef struct
{
    char id[GUI_APP_ID_MAX_LEN];
    uint32_t opens;
} epd_app_usage_slot_t;

typedef struct
{
    char id[GUI_APP_ID_MAX_LEN];
    gui_app_entry_func_ptr_t entry;
    bool used;
    bool started;
} epd_app_entry_slot_t;

L2_RET_BSS_SECT_BEGIN(epd_app_fwk_bridge)
static epd_app_entry_slot_t s_app_entries[EPD_APP_ENTRY_SLOTS] L2_RET_BSS_SECT(epd_app_fwk_bridge);
static epd_app_usage_slot_t s_app_usage[EPD_APP_USAGE_SLOTS] L2_RET_BSS_SECT(epd_app_fwk_bridge);
L2_RET_BSS_SECT_END
static bool s_usage_zeroed;

static void record_app_open(const char *app_id)
{
    if (!app_id || !app_id[0]) return;
    if (!s_usage_zeroed)
    {
        memset(s_app_usage, 0, sizeof(s_app_usage));
        s_usage_zeroed = true;
    }
    int free_idx = -1;
    for (int i = 0; i < (int)EPD_APP_USAGE_SLOTS; ++i)
    {
        if (s_app_usage[i].id[0])
        {
            if (strncmp(s_app_usage[i].id, app_id, GUI_APP_ID_MAX_LEN) == 0)
            {
                s_app_usage[i].opens++;
                return;
            }
        }
        else if (free_idx < 0)
        {
            free_idx = i;
        }
    }
    if (free_idx >= 0)
    {
        rt_strncpy(s_app_usage[free_idx].id, app_id, GUI_APP_ID_MAX_LEN - 1);
        s_app_usage[free_idx].id[GUI_APP_ID_MAX_LEN - 1] = '\0';
        s_app_usage[free_idx].opens = 1u;
    }
}

size_t epd_app_usage_snapshot(char (*out_ids)[32], uint32_t *out_counts, size_t cap, bool reset)
{
    if (!s_usage_zeroed || !out_ids || !out_counts || cap == 0) return 0;
    size_t n = 0;
    rt_base_t level = rt_hw_interrupt_disable();
    for (int i = 0; i < (int)EPD_APP_USAGE_SLOTS && n < cap; ++i)
    {
        if (s_app_usage[i].id[0] && s_app_usage[i].opens > 0)
        {
            rt_strncpy(out_ids[n], s_app_usage[i].id, 31u);
            out_ids[n][31] = '\0';
            out_counts[n] = s_app_usage[i].opens;
            if (reset) s_app_usage[i].opens = 0;
            n++;
        }
    }
    rt_hw_interrupt_enable(level);
    return n;
}
static app_load_func s_orig_app_load;
static app_destory_func s_orig_app_destroy;
static app_sche_free_func s_orig_sche_free;
static app_sche_subpage_func s_orig_subpage_func;

static epd_app_entry_slot_t *find_entry_slot(const char *app_id, bool create)
{
    if (!app_id || !app_id[0]) return NULL;
    epd_app_entry_slot_t *free_slot = NULL;
    for (unsigned i = 0; i < EPD_APP_ENTRY_SLOTS; ++i)
    {
        if (s_app_entries[i].used && strncmp(s_app_entries[i].id, app_id, GUI_APP_ID_MAX_LEN) == 0)
            return &s_app_entries[i];
        if (create && !s_app_entries[i].used && !free_slot)
            free_slot = &s_app_entries[i];
    }
    if (!create) return NULL;
    if (!free_slot) free_slot = &s_app_entries[0];
    memset(free_slot, 0, sizeof(*free_slot));
    rt_strncpy(free_slot->id, app_id, GUI_APP_ID_MAX_LEN - 1);
    free_slot->id[GUI_APP_ID_MAX_LEN - 1] = '\0';
    free_slot->used = true;
    return free_slot;
}

static int epd_wrapped_app_entry(intent_t param)
{
    gui_runing_app_t *p_app = rt_container_of(param, gui_runing_app_t, param);
    epd_app_entry_slot_t *slot = find_entry_slot(p_app->id, false);
    bool first_start = slot ? !slot->started : false;
    if (slot) slot->started = true;
    if (first_start) record_app_open(p_app->id);
    gui_app_entry_func_ptr_t orig_entry = slot ? slot->entry : NULL;

    uint32_t previous_context = gui_app_context_enter(p_app->id, NULL);
    int ret_v;
    if (previous_context == UINT32_MAX)
    {
        ret_v = -RT_ENOMEM;
    }
    else
    {
        ret_v = orig_entry ? orig_entry(param) : -1;
        gui_app_context_leave(previous_context);
    }
    if (ret_v && first_start)
        gui_app_context_start_failed(p_app->id, ret_v);
    return ret_v;
}

static void epd_wrapped_app_load(const char *app_id, app_entity_info *p_app_info)
{
    if (!s_orig_app_load) return;
    s_orig_app_load(app_id, p_app_info);
    if (p_app_info && p_app_info->entry_func)
    {
        epd_app_entry_slot_t *slot = find_entry_slot(app_id, true);
        if (slot)
        {
            slot->entry = (gui_app_entry_func_ptr_t)(uintptr_t)p_app_info->entry_func;
            slot->started = false;
            p_app_info->entry_func = (uint32_t)(uintptr_t)&epd_wrapped_app_entry;
        }
    }
}

static void epd_wrapped_app_destroy(const char *app_id, const app_entity_info *p_app_info)
{
    epd_app_entry_slot_t *slot = find_entry_slot(app_id, false);
    app_entity_info restored;
    const app_entity_info *forward = p_app_info;
    if (slot)
    {
        if (p_app_info)
        {
            restored = *p_app_info;
            restored.entry_func = (uint32_t)(uintptr_t)slot->entry;
            forward = &restored;
        }
        memset(slot, 0, sizeof(*slot));
    }
    if (s_orig_app_destroy) s_orig_app_destroy(app_id, forward);
}

static void epd_wrapped_sche_free(void *ptr)
{
    if (ptr && app_memory_context_is_live_page(ptr))
    {
        const subpage_node_t *cur_page = (const subpage_node_t *)ptr;
        if (cur_page->parent)
            gui_app_context_page_destroyed(cur_page->parent->id, cur_page);
    }
    if (s_orig_sche_free) s_orig_sche_free(ptr);
}

static void epd_wrapped_subpage_func(gui_page_msg_cb_t func, gui_app_msg_type_t msg_id,
                                     const char *app_id, const char *subpage_id)
{
    subpage_node_t *subpage = app_schedule_get_this_page();
    uint32_t previous_context = gui_app_context_enter(app_id, subpage);
    if (previous_context == UINT32_MAX) return;
    if (msg_id == GUI_APP_MSG_ONRESUME)
        gui_app_context_page_active(app_id, subpage, true);
    if (s_orig_subpage_func)
        s_orig_subpage_func(func, msg_id, app_id, subpage_id);
    else if (func)
        func(msg_id, (void *)app_id);
    if (msg_id == GUI_APP_MSG_ONPAUSE || msg_id == GUI_APP_MSG_ONSTOP)
        gui_app_context_page_active(app_id, subpage, false);
    gui_app_context_leave(previous_context);
}

extern uint32_t __real_app_schedule_init(app_load_func ld_func,
                                         app_destory_func app_dstry_func,
                                         app_sche_debug_func debug_func,
                                         app_sche_hook_func idle_hook,
                                         app_sche_malloc_func malloc_func,
                                         app_sche_free_func free_func,
                                         app_sche_subpage_func subpage_func);

uint32_t __wrap_app_schedule_init(app_load_func ld_func,
                                  app_destory_func app_dstry_func,
                                  app_sche_debug_func debug_func,
                                  app_sche_hook_func idle_hook,
                                  app_sche_malloc_func malloc_func,
                                  app_sche_free_func free_func,
                                  app_sche_subpage_func subpage_func)
{
    memset(s_app_entries, 0, sizeof(s_app_entries));
    s_orig_app_load = ld_func;
    s_orig_app_destroy = app_dstry_func;
    s_orig_sche_free = free_func;
    s_orig_subpage_func = subpage_func;
    return __real_app_schedule_init(epd_wrapped_app_load,
                                    epd_wrapped_app_destroy,
                                    debug_func,
                                    idle_hook,
                                    malloc_func,
                                    epd_wrapped_sche_free,
                                    epd_wrapped_subpage_func);
}

/* ---------- Framework mailbox message SYSTEM-owner wrappers ---------- */

static epd_memory_owner_t sys_enter(void)
{
    return epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
}

static void sys_leave(epd_memory_owner_t prev)
{
    if (prev != EPD_MEMORY_OWNER_INVALID)
        epd_memory_owner_leave_trusted(prev);
}

extern int __real_gui_app_run(const char *cmd);
int __wrap_gui_app_run(const char *cmd)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_run(cmd);
    sys_leave(prev);
    return r;
}

extern void __real_gui_app_run_now(const char *cmd);
void __wrap_gui_app_run_now(const char *cmd)
{
    epd_memory_owner_t prev = sys_enter();
    __real_gui_app_run_now(cmd);
    sys_leave(prev);
}

extern int __real_gui_app_exit(const char *id);
int __wrap_gui_app_exit(const char *id)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_exit(id);
    sys_leave(prev);
    return r;
}

extern int __real_gui_app_run_by_intent(intent_t intent);
int __wrap_gui_app_run_by_intent(intent_t intent)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_run_by_intent(intent);
    sys_leave(prev);
    return r;
}

extern void __real_gui_app_self_exit(void);
void __wrap_gui_app_self_exit(void)
{
    epd_memory_owner_t prev = sys_enter();
    __real_gui_app_self_exit();
    sys_leave(prev);
}

extern void __real_gui_app_cleanup(void);
void __wrap_gui_app_cleanup(void)
{
    epd_memory_owner_t prev = sys_enter();
    __real_gui_app_cleanup();
    sys_leave(prev);
}

extern void __real_gui_app_abort_trans_anim(void);
void __wrap_gui_app_abort_trans_anim(void)
{
    epd_memory_owner_t prev = sys_enter();
    __real_gui_app_abort_trans_anim();
    sys_leave(prev);
}

extern void __real_gui_app_cleanup_bg_apps(void);
void __wrap_gui_app_cleanup_bg_apps(void)
{
    epd_memory_owner_t prev = sys_enter();
    __real_gui_app_cleanup_bg_apps();
    sys_leave(prev);
}

extern void __real_gui_app_cleanup_now(void);
void __wrap_gui_app_cleanup_now(void)
{
    epd_memory_owner_t prev = sys_enter();
    __real_gui_app_cleanup_now();
    sys_leave(prev);
}

extern void __real_gui_app_exec_now(void);
void __wrap_gui_app_exec_now(void)
{
    epd_memory_owner_t prev = sys_enter();
    __real_gui_app_exec_now();
    sys_leave(prev);
}

extern int __real_gui_app_create_page_ext(const char *pg_id, gui_page_msg_cb_t handler, void *usr_data);
int __wrap_gui_app_create_page_ext(const char *pg_id, gui_page_msg_cb_t handler, void *usr_data)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_create_page_ext(pg_id, handler, usr_data);
    sys_leave(prev);
    return r;
}

extern int __real_gui_app_create_page_for_app_ext(const char *app_id, const char *pg_id,
                                                  gui_page_msg_cb_t handler, void *user_data, uint32_t mem_size);
int __wrap_gui_app_create_page_for_app_ext(const char *app_id, const char *pg_id,
                                           gui_page_msg_cb_t handler, void *user_data, uint32_t mem_size)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_create_page_for_app_ext(app_id, pg_id, handler, user_data, mem_size);
    sys_leave(prev);
    return r;
}

extern int __real_gui_app_regist_msg_handler_ext(const char *id, gui_page_msg_cb_t handler,
                                                 void *usr_data, uint32_t mem_size);
int __wrap_gui_app_regist_msg_handler_ext(const char *id, gui_page_msg_cb_t handler,
                                          void *usr_data, uint32_t mem_size)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_regist_msg_handler_ext(id, handler, usr_data, mem_size);
    sys_leave(prev);
    return r;
}

extern void __real_gui_app_remove_page(const char *pg_id);
void __wrap_gui_app_remove_page(const char *pg_id)
{
    epd_memory_owner_t prev = sys_enter();
    __real_gui_app_remove_page(pg_id);
    sys_leave(prev);
}

extern void __real_gui_app_refr_page(const char *pg_id);
void __wrap_gui_app_refr_page(const char *pg_id)
{
    epd_memory_owner_t prev = sys_enter();
    __real_gui_app_refr_page(pg_id);
    sys_leave(prev);
}

extern int __real_gui_app_goback_to_page(const char *pg_id);
int __wrap_gui_app_goback_to_page(const char *pg_id)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_goback_to_page(pg_id);
    sys_leave(prev);
    return r;
}

extern int __real_gui_app_goback(void);
int __wrap_gui_app_goback(void)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_goback();
    sys_leave(prev);
    return r;
}

extern int __real_gui_app_manual_goback_anim(void);
int __wrap_gui_app_manual_goback_anim(void)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_manual_goback_anim();
    sys_leave(prev);
    return r;
}

extern int __real_gui_app_fwk_suspend(void);
int __wrap_gui_app_fwk_suspend(void)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_fwk_suspend();
    sys_leave(prev);
    return r;
}

extern int __real_gui_app_fwk_resume(void);
int __wrap_gui_app_fwk_resume(void)
{
    epd_memory_owner_t prev = sys_enter();
    int r = __real_gui_app_fwk_resume();
    sys_leave(prev);
    return r;
}

#endif /* GUI_APP_FRAMEWORK */
