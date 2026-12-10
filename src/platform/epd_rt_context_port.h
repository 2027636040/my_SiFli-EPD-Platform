/*
 * SPDX-FileCopyrightText: 2019-2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Platform-side RT-Thread memory context, module object global scope, and
 * memheap ownership declarations migrated out of SiFli-SDK headers.
 */
#ifndef EPD_RT_CONTEXT_PORT_H
#define EPD_RT_CONTEXT_PORT_H

#if !defined(__ASSEMBLER__)

#include <rtthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef RT_USING_MODULE_OBJECT_CONTEXT
#ifndef RT_USING_MODULE
#error "RT_USING_MODULE_OBJECT_CONTEXT requires RT_USING_MODULE"
#endif
struct rt_object_global_scope
{
    rt_thread_t thread;
    struct rt_object_global_scope *previous;
};
rt_err_t rt_object_global_scope_enter(struct rt_object_global_scope *scope);
rt_err_t rt_object_global_scope_leave(struct rt_object_global_scope *scope);
#endif

#ifdef RT_USING_THREAD_MEM_CONTEXT
enum rt_thread_mem_context_reason
{
    RT_THREAD_MEM_CONTEXT_INIT = 0,
    RT_THREAD_MEM_CONTEXT_SET,
    RT_THREAD_MEM_CONTEXT_CLEANUP
};

rt_uint32_t rt_thread_mem_context_get(rt_thread_t thread);
#if !defined(BUILD_DLMODULE) && !defined(RTT_IN_MODULE)
rt_err_t rt_thread_mem_context_set(rt_thread_t thread, rt_uint32_t context);
void epd_thread_mem_context_force_set_locked(rt_thread_t thread, rt_uint32_t context);
#endif
void rt_thread_mem_context_changed(rt_thread_t thread,
                                   enum rt_thread_mem_context_reason reason,
                                   rt_uint32_t old_context,
                                   rt_uint32_t new_context);
void rt_thread_mem_context_cleanup(rt_thread_t thread);
void rt_thread_mem_context_invoke(rt_thread_t thread, void (*callback)(rt_thread_t));
void rt_thread_mem_context_post_change(void);
#endif

#ifdef RT_USING_MEMHEAP
#ifndef RT_USING_MEMHEAP2
rt_bool_t rt_memheap_use_bounded_fit(const struct rt_memheap *heap);
void rt_memheap_alloc_no_fit(struct rt_memheap *heap, rt_size_t aligned);
#endif

#ifdef RT_USING_MEMHEAP_OWNER
#ifdef RT_USING_MEMHEAP2
#error "RT_USING_MEMHEAP_OWNER requires the original memheap implementation"
#endif
enum rt_memheap_owner_operation
{
    RT_MEMHEAP_OWNER_ALLOC = 0,
    RT_MEMHEAP_OWNER_REALLOC_INPLACE,
    RT_MEMHEAP_OWNER_REALLOC_ALLOC,
    RT_MEMHEAP_OWNER_FREE,
    RT_MEMHEAP_OWNER_TRANSFER
};

struct rt_memheap_owner_event
{
    enum rt_memheap_owner_operation operation;
    struct rt_memheap *heap;
    struct rt_memheap *old_heap;
    void *ptr;
    void *old_ptr;
    rt_uint32_t owner;
    rt_size_t requested;
    rt_size_t size;
    rt_size_t capacity;
    rt_size_t physical;
    rt_size_t old_size;
    rt_size_t old_capacity;
    rt_size_t old_physical;
    rt_size_t available_before;
    rt_size_t available_after;
};

rt_err_t rt_memheap_owner_resolve(rt_uint32_t *owner);
rt_err_t rt_memheap_owner_try_change(const struct rt_memheap_owner_event *event);
void rt_memheap_owner_notify(const struct rt_memheap_owner_event *event);
void rt_memheap_owner_post_change(void);
#if !defined(BUILD_DLMODULE) && !defined(RTT_IN_MODULE)
rt_err_t rt_memheap_owner_transfer(void *ptr, rt_uint32_t new_owner);
rt_err_t rt_memheap_owner_transfer_try(void *ptr, rt_uint32_t new_owner);
#endif
rt_err_t rt_memheap_owner_try_transfer(const struct rt_memheap_owner_event *event,
                                       rt_uint32_t new_owner);

/* Zero-ABI-diff owner storage: while RT_MEMHEAP_USED (0x01) is set in
 * item->magic, the block is unlinked from the free list so item->prev_free
 * is completely unused and holds the 32-bit owner token. */
static inline rt_bool_t epd_memheap_item_is_used(const struct rt_memheap_item *item)
{
    return (item != RT_NULL &&
            ((item->magic & 0xfffffffeu) == 0x1ea01ea0u) &&
            ((item->magic & 0x01u) != 0u)) ? RT_TRUE : RT_FALSE;
}

static inline rt_uint32_t epd_memheap_item_owner_get(const struct rt_memheap_item *item)
{
    return (rt_uint32_t)(uintptr_t)item->prev_free;
}

static inline void epd_memheap_item_owner_set(struct rt_memheap_item *item, rt_uint32_t owner)
{
    item->prev_free = (struct rt_memheap_item *)(uintptr_t)owner;
}
#endif /* RT_USING_MEMHEAP_OWNER */
#endif /* RT_USING_MEMHEAP */

#ifdef __cplusplus
}
#endif

#endif /* !__ASSEMBLER__ */
#endif /* EPD_RT_CONTEXT_PORT_H */
