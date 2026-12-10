/*
 * SPDX-FileCopyrightText: 2019-2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Non-intrusive RT-Thread thread memory context & module global object scope
 * side-table implemented entirely on the platform side via linker --wrap.
 *
 * Keeps struct rt_thread 100% ABI-compatible with upstream SiFli-SDK.
 */
#include "epd_rt_context_port.h"
#include <rthw.h>
#include <rtm.h>
#include <mem_section.h>
#include <string.h>

#ifdef RT_USING_MODULE
#include <dlmodule.h>
#endif

#if defined(RT_USING_THREAD_MEM_CONTEXT) || defined(RT_USING_MODULE_OBJECT_CONTEXT)

#define EPD_THREAD_BOOT_SLOTS 8u
#define EPD_THREAD_EXT_SLOTS  120u

typedef struct
{
    rt_thread_t thread;
    rt_uint32_t mem_context;
#ifdef RT_USING_MODULE_OBJECT_CONTEXT
    struct rt_object_global_scope *global_scope;
#endif
    void (*orig_entry)(void *parameter);
    void (*user_cleanup)(rt_thread_t thread);
} epd_thread_slot_t;

/* Early boot threads (timer, idle, main) use L1 SRAM slots before PSRAM init;
 * after INIT_PREV_EXPORT, 112 additional slots live in retained PSRAM. */
static epd_thread_slot_t s_boot_slots[EPD_THREAD_BOOT_SLOTS];

L2_RET_BSS_SECT_BEGIN(epd_thread_context)
static epd_thread_slot_t s_ext_slots[EPD_THREAD_EXT_SLOTS] L2_RET_BSS_SECT(epd_thread_context);
L2_RET_BSS_SECT_END

static volatile rt_bool_t s_ext_ready;
static epd_thread_slot_t *s_cached_slot;
static volatile rt_bool_t s_post_change_pending;
#if defined(RT_USING_COMPONENTS_INIT) && defined(RT_USING_IDLE_HOOK)
static volatile rt_bool_t s_idle_hook_registered;
#endif

static epd_thread_slot_t *slot_find_locked(rt_thread_t thread)
{
    if (!thread)
        return RT_NULL;
    if (s_cached_slot && s_cached_slot->thread == thread)
        return s_cached_slot;
    for (unsigned i = 0; i < EPD_THREAD_BOOT_SLOTS; ++i)
    {
        if (s_boot_slots[i].thread == thread)
        {
            s_cached_slot = &s_boot_slots[i];
            return s_cached_slot;
        }
    }
    if (s_ext_ready)
    {
        for (unsigned i = 0; i < EPD_THREAD_EXT_SLOTS; ++i)
        {
            if (s_ext_slots[i].thread == thread)
            {
                s_cached_slot = &s_ext_slots[i];
                return s_cached_slot;
            }
        }
    }
    return RT_NULL;
}

static epd_thread_slot_t *slot_alloc_locked(rt_thread_t thread)
{
    if (!thread)
        return RT_NULL;
    epd_thread_slot_t *existing = slot_find_locked(thread);
    if (existing)
        return existing;
    epd_thread_slot_t *slot = RT_NULL;
    for (unsigned i = 0; i < EPD_THREAD_BOOT_SLOTS; ++i)
    {
        if (!s_boot_slots[i].thread)
        {
            slot = &s_boot_slots[i];
            break;
        }
    }
    if (!slot && s_ext_ready)
    {
        for (unsigned i = 0; i < EPD_THREAD_EXT_SLOTS; ++i)
        {
            if (!s_ext_slots[i].thread)
            {
                slot = &s_ext_slots[i];
                break;
            }
        }
    }
    RT_ASSERT(slot != RT_NULL);
    if (!slot)
        return RT_NULL;
    memset(slot, 0, sizeof(*slot));
    slot->thread = thread;
    s_cached_slot = slot;
    return slot;
}

static void slot_free_locked(epd_thread_slot_t *slot)
{
    if (!slot)
        return;
    if (s_cached_slot == slot)
        s_cached_slot = RT_NULL;
    memset(slot, 0, sizeof(*slot));
}

#ifdef RT_USING_THREAD_MEM_CONTEXT

RT_WEAK void rt_thread_mem_context_post_change(void)
{
}

RT_WEAK void rt_thread_mem_context_invoke(rt_thread_t thread, void (*callback)(rt_thread_t))
{
    callback(thread);
}

RT_WEAK void rt_thread_mem_context_changed(rt_thread_t thread,
                                           enum rt_thread_mem_context_reason reason,
                                           rt_uint32_t old_context,
                                           rt_uint32_t new_context)
{
    (void)thread;
    (void)reason;
    (void)old_context;
    (void)new_context;
}

#if defined(RT_USING_PM) || (defined(RT_USING_COMPONENTS_INIT) && defined(RT_USING_IDLE_HOOK))
static void epd_thread_context_flush_post_change(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    rt_bool_t pending = s_post_change_pending;
    s_post_change_pending = RT_FALSE;
    rt_hw_interrupt_enable(level);
    if (pending)
        rt_thread_mem_context_post_change();
}
#endif

#ifdef RT_USING_COMPONENTS_INIT
static int epd_thread_context_init(void)
{
    if (!s_ext_ready)
    {
        memset(s_ext_slots, 0, sizeof(s_ext_slots));
        s_ext_ready = RT_TRUE;
    }
#ifdef RT_USING_IDLE_HOOK
    if (!s_idle_hook_registered)
    {
        if (rt_thread_idle_sethook(epd_thread_context_flush_post_change) == RT_EOK)
            s_idle_hook_registered = RT_TRUE;
    }
#endif
    return RT_EOK;
}
INIT_PREV_EXPORT(epd_thread_context_init);
#endif

#ifdef RT_USING_PM
extern void __real_rt_system_power_manager(void);
void __wrap_rt_system_power_manager(void)
{
    /* Flush any thread cleanup post-change deferred while idle held IRQs off
     * BEFORE the power manager checks sleep readiness. */
    epd_thread_context_flush_post_change();
    __real_rt_system_power_manager();
}
#endif

rt_uint32_t rt_thread_mem_context_get(rt_thread_t thread)
{
    if (!thread)
        thread = rt_thread_self();
    if (!thread)
        return 0;
    rt_base_t level = rt_hw_interrupt_disable();
    epd_thread_slot_t *slot = slot_find_locked(thread);
    rt_uint32_t ctx = slot ? slot->mem_context : 0;
    rt_hw_interrupt_enable(level);
    return ctx;
}
RTM_EXPORT(rt_thread_mem_context_get);

void epd_thread_mem_context_force_set_locked(rt_thread_t thread, rt_uint32_t context)
{
    epd_thread_slot_t *slot = slot_find_locked(thread);
    if (slot)
        slot->mem_context = context;
}

rt_err_t rt_thread_mem_context_set(rt_thread_t thread, rt_uint32_t context)
{
    rt_base_t level;
    rt_uint32_t old_context;
    rt_thread_t current = rt_thread_self();
    if (!thread)
        thread = current;
    if (!thread)
        return -RT_EINVAL;

    level = rt_hw_interrupt_disable();
    if (thread != current && (thread->stat & RT_THREAD_STAT_MASK) != RT_THREAD_INIT)
    {
        rt_hw_interrupt_enable(level);
        return -RT_EBUSY;
    }
    epd_thread_slot_t *slot = slot_find_locked(thread);
    old_context = slot ? slot->mem_context : 0;
    if (old_context != context)
    {
        if (!slot)
            slot = slot_alloc_locked(thread);
        if (slot)
            slot->mem_context = context;
        rt_thread_mem_context_changed(thread, RT_THREAD_MEM_CONTEXT_SET,
                                      old_context, context);
    }
    rt_hw_interrupt_enable(level);
    if (old_context != context)
        rt_thread_mem_context_post_change();
    return RT_EOK;
}
/* Resident ownership bridge; not a module export. */

static void cleanup_slot_locked(rt_thread_t thread)
{
    epd_thread_slot_t *slot = slot_find_locked(thread);
    if (!slot)
        return;
    rt_uint32_t old_context = slot->mem_context;
    slot->mem_context = 0;
#ifdef RT_USING_MODULE_OBJECT_CONTEXT
    slot->global_scope = RT_NULL;
#endif
    rt_thread_mem_context_changed(thread, RT_THREAD_MEM_CONTEXT_CLEANUP,
                                  old_context, 0);
    slot_free_locked(slot);
}

void rt_thread_mem_context_cleanup(rt_thread_t thread)
{
    if (!thread)
        return;
    rt_base_t level = rt_hw_interrupt_disable();
    cleanup_slot_locked(thread);
    rt_hw_interrupt_enable(level);
    rt_thread_mem_context_post_change();
}

static void epd_thread_cleanup_trampoline(rt_thread_t thread);

static void sync_cleanup_ptr_locked(rt_thread_t thread, epd_thread_slot_t *slot)
{
    if (!thread || !slot)
        return;
    if (thread->cleanup != RT_NULL && thread->cleanup != epd_thread_cleanup_trampoline)
    {
        slot->user_cleanup = thread->cleanup;
        thread->cleanup = epd_thread_cleanup_trampoline;
    }
}

static void epd_thread_cleanup_trampoline(rt_thread_t thread)
{
    void (*user_cb)(rt_thread_t) = RT_NULL;
    rt_base_t level = rt_hw_interrupt_disable();
    epd_thread_slot_t *slot = slot_find_locked(thread);
    if (slot)
    {
        user_cb = slot->user_cleanup;
        slot->user_cleanup = RT_NULL;
    }
    rt_hw_interrupt_enable(level);

    if (user_cb)
        rt_thread_mem_context_invoke(thread, user_cb);

    level = rt_hw_interrupt_disable();
    cleanup_slot_locked(thread);
    s_post_change_pending = RT_TRUE;
    rt_hw_interrupt_enable(level);
}

static void epd_thread_entry_trampoline(void *parameter)
{
    rt_thread_t self = rt_thread_self();
    void (*orig_entry)(void *) = RT_NULL;
    rt_base_t level = rt_hw_interrupt_disable();
    epd_thread_slot_t *slot = slot_find_locked(self);
    if (slot)
        orig_entry = slot->orig_entry;
    rt_hw_interrupt_enable(level);

    if (orig_entry)
        orig_entry(parameter);

    /* Right before returning into SDK rt_thread_exit():
     * If this is a static thread with no user cleanup, clean up the slot
     * synchronously and clear self->cleanup so rt_thread_exit() detaches it
     * immediately without routing through rt_thread_defunct. */
    rt_bool_t sync_cleaned = RT_FALSE;
    level = rt_hw_interrupt_disable();
    slot = slot_find_locked(self);
    sync_cleanup_ptr_locked(self, slot);
    if (self && rt_object_is_systemobject((rt_object_t)self) == RT_TRUE &&
        (!slot || slot->user_cleanup == RT_NULL))
    {
        self->cleanup = RT_NULL;
        cleanup_slot_locked(self);
        sync_cleaned = RT_TRUE;
    }
    else if (self && slot && self->cleanup == RT_NULL)
    {
        self->cleanup = epd_thread_cleanup_trampoline;
    }
    rt_hw_interrupt_enable(level);

    if (sync_cleaned)
        rt_thread_mem_context_post_change();
}

static void register_new_thread(rt_thread_t thread, void (*orig_entry)(void *))
{
    rt_base_t level = rt_hw_interrupt_disable();
    rt_thread_t current = rt_thread_self();
    epd_thread_slot_t *cur_slot = slot_find_locked(current);
    rt_uint32_t inherited = cur_slot ? cur_slot->mem_context : 0;
    epd_thread_slot_t *slot = slot_alloc_locked(thread);
    if (slot)
    {
        slot->orig_entry = orig_entry;
        slot->user_cleanup = RT_NULL;
        slot->mem_context = inherited;
#ifdef RT_USING_MODULE_OBJECT_CONTEXT
        slot->global_scope = RT_NULL;
#endif
        rt_thread_mem_context_changed(thread, RT_THREAD_MEM_CONTEXT_INIT,
                                      0, slot->mem_context);
    }
    thread->cleanup = epd_thread_cleanup_trampoline;
    rt_hw_interrupt_enable(level);
    rt_thread_mem_context_post_change();
}

extern rt_err_t __real_rt_thread_init(struct rt_thread *thread,
                                      const char       *name,
                                      void (*entry)(void *parameter),
                                      void             *parameter,
                                      void             *stack_start,
                                      rt_uint32_t       stack_size,
                                      rt_uint8_t        priority,
                                      rt_uint32_t       tick);

rt_err_t __wrap_rt_thread_init(struct rt_thread *thread,
                               const char       *name,
                               void (*entry)(void *parameter),
                               void             *parameter,
                               void             *stack_start,
                               rt_uint32_t       stack_size,
                               rt_uint8_t        priority,
                               rt_uint32_t       tick)
{
    rt_err_t err = __real_rt_thread_init(thread, name, epd_thread_entry_trampoline,
                                         parameter, stack_start, stack_size,
                                         priority, tick);
    if (err == RT_EOK)
        register_new_thread(thread, entry);
    return err;
}

#ifdef RT_USING_HEAP
extern rt_thread_t __real_rt_thread_create(const char *name,
                                           void (*entry)(void *parameter),
                                           void       *parameter,
                                           rt_uint32_t stack_size,
                                           rt_uint8_t  priority,
                                           rt_uint32_t tick);

rt_thread_t __wrap_rt_thread_create(const char *name,
                                    void (*entry)(void *parameter),
                                    void       *parameter,
                                    rt_uint32_t stack_size,
                                    rt_uint8_t  priority,
                                    rt_uint32_t tick)
{
    rt_thread_t tid = __real_rt_thread_create(name, epd_thread_entry_trampoline,
                                              parameter, stack_size, priority, tick);
    if (tid != RT_NULL)
        register_new_thread(tid, entry);
    return tid;
}

extern rt_err_t __real_rt_thread_delete(rt_thread_t thread);

rt_err_t __wrap_rt_thread_delete(rt_thread_t thread)
{
    if (thread)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        epd_thread_slot_t *slot = slot_find_locked(thread);
        sync_cleanup_ptr_locked(thread, slot);
        if (slot && thread->cleanup == RT_NULL)
            thread->cleanup = epd_thread_cleanup_trampoline;
        rt_hw_interrupt_enable(level);
    }
    return __real_rt_thread_delete(thread);
}
#endif /* RT_USING_HEAP */

extern rt_err_t __real_rt_thread_startup(rt_thread_t thread);

rt_err_t __wrap_rt_thread_startup(rt_thread_t thread)
{
    if (thread)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        epd_thread_slot_t *slot = slot_find_locked(thread);
        sync_cleanup_ptr_locked(thread, slot);
        rt_hw_interrupt_enable(level);
    }
    return __real_rt_thread_startup(thread);
}

extern rt_err_t __real_rt_thread_detach(rt_thread_t thread);

rt_err_t __wrap_rt_thread_detach(rt_thread_t thread)
{
    rt_bool_t sync_static = RT_FALSE;
    if (thread)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        epd_thread_slot_t *slot = slot_find_locked(thread);
        sync_cleanup_ptr_locked(thread, slot);
        if (rt_object_is_systemobject((rt_object_t)thread) == RT_TRUE &&
            (!slot || slot->user_cleanup == RT_NULL))
        {
            thread->cleanup = RT_NULL;
            sync_static = RT_TRUE;
        }
        else if (slot && thread->cleanup == RT_NULL)
        {
            thread->cleanup = epd_thread_cleanup_trampoline;
        }
        rt_hw_interrupt_enable(level);
    }
    rt_err_t err = __real_rt_thread_detach(thread);
    if (err == RT_EOK && sync_static)
        rt_thread_mem_context_cleanup(thread);
    return err;
}

extern void __real_rt_thread_exit(void);

void __wrap_rt_thread_exit(void)
{
    rt_thread_t self = rt_thread_self();
    rt_bool_t sync_cleaned = RT_FALSE;
    if (self)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        epd_thread_slot_t *slot = slot_find_locked(self);
        sync_cleanup_ptr_locked(self, slot);
        if (rt_object_is_systemobject((rt_object_t)self) == RT_TRUE &&
            (!slot || slot->user_cleanup == RT_NULL))
        {
            self->cleanup = RT_NULL;
            cleanup_slot_locked(self);
            sync_cleaned = RT_TRUE;
        }
        else if (slot && self->cleanup == RT_NULL)
        {
            self->cleanup = epd_thread_cleanup_trampoline;
        }
        rt_hw_interrupt_enable(level);
    }
    if (sync_cleaned)
        rt_thread_mem_context_post_change();
    __real_rt_thread_exit();
}

extern rt_err_t __real_rt_thread_control(rt_thread_t thread, int cmd, void *arg);

rt_err_t __wrap_rt_thread_control(rt_thread_t thread, int cmd, void *arg)
{
    if (cmd == RT_THREAD_CTRL_STARTUP)
        return __wrap_rt_thread_startup(thread);
#ifdef RT_USING_HEAP
    if (cmd == RT_THREAD_CTRL_CLOSE)
        return __wrap_rt_thread_delete(thread);
#endif
    return __real_rt_thread_control(thread, cmd, arg);
}

#endif /* RT_USING_THREAD_MEM_CONTEXT */

#ifdef RT_USING_MODULE_OBJECT_CONTEXT

rt_err_t rt_object_global_scope_enter(struct rt_object_global_scope *scope)
{
    rt_base_t level;
    rt_thread_t thread = rt_thread_self();
    if (!scope || !thread || rt_interrupt_get_nest())
        return -RT_EINVAL;
    level = rt_hw_interrupt_disable();
    if (scope->thread)
    {
        rt_hw_interrupt_enable(level);
        return -RT_EBUSY;
    }
    epd_thread_slot_t *slot = slot_alloc_locked(thread);
    if (!slot)
    {
        rt_hw_interrupt_enable(level);
        return -RT_ENOMEM;
    }
    scope->thread = thread;
    scope->previous = slot->global_scope;
    slot->global_scope = scope;
    rt_hw_interrupt_enable(level);
    return RT_EOK;
}
RTM_EXPORT(rt_object_global_scope_enter);

rt_err_t rt_object_global_scope_leave(struct rt_object_global_scope *scope)
{
    rt_base_t level;
    rt_thread_t thread = rt_thread_self();
    if (!scope || !thread || rt_interrupt_get_nest())
        return -RT_EINVAL;
    level = rt_hw_interrupt_disable();
    epd_thread_slot_t *slot = slot_find_locked(thread);
    if (!slot || scope->thread != thread || slot->global_scope != scope)
    {
        rt_hw_interrupt_enable(level);
        return -RT_EINVAL;
    }
    slot->global_scope = scope->previous;
    scope->thread = RT_NULL;
    scope->previous = RT_NULL;
    rt_hw_interrupt_enable(level);
    return RT_EOK;
}
RTM_EXPORT(rt_object_global_scope_leave);

static rt_bool_t in_global_object_scope_locked(void)
{
    if (rt_interrupt_get_nest())
        return RT_FALSE;
    rt_thread_t thread = rt_thread_self();
    epd_thread_slot_t *slot = slot_find_locked(thread);
    return (slot && slot->global_scope != RT_NULL) ? RT_TRUE : RT_FALSE;
}

extern void __real_rt_object_init(struct rt_object *object,
                                  enum rt_object_class_type type,
                                  const char *name);

void __wrap_rt_object_init(struct rt_object *object,
                           enum rt_object_class_type type,
                           const char *name)
{
    __real_rt_object_init(object, type, name);
    rt_base_t level = rt_hw_interrupt_disable();
    if (in_global_object_scope_locked())
    {
        if (object->module_id != RT_NULL)
        {
            rt_list_remove(&object->list);
            object->module_id = RT_NULL;
            struct rt_object_information *info = rt_object_get_information(type);
            if (info)
                rt_list_insert_after(&info->object_list, &object->list);
        }
    }
    else if (dlmodule_self() == RT_NULL)
    {
        object->module_id = RT_NULL;
    }
    rt_hw_interrupt_enable(level);
}

#ifdef RT_USING_HEAP
extern rt_object_t __real_rt_object_allocate(enum rt_object_class_type type,
                                             const char *name);

rt_object_t __wrap_rt_object_allocate(enum rt_object_class_type type,
                                      const char *name)
{
    rt_object_t obj = __real_rt_object_allocate(type, name);
    if (obj != RT_NULL)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        if (in_global_object_scope_locked() && obj->module_id != RT_NULL)
        {
            rt_list_remove(&obj->list);
            obj->module_id = RT_NULL;
            struct rt_object_information *info = rt_object_get_information(type);
            if (info)
                rt_list_insert_after(&info->object_list, &obj->list);
        }
        rt_hw_interrupt_enable(level);
    }
    return obj;
}
#endif /* RT_USING_HEAP */

#endif /* RT_USING_MODULE_OBJECT_CONTEXT */

#endif /* RT_USING_THREAD_MEM_CONTEXT || RT_USING_MODULE_OBJECT_CONTEXT */
