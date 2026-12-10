/*
 * SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "epd_lv_mem.h"
#include "epd_memory_manager.h"
#include <lvgl.h>
#include <rtthread.h>
#include <string.h>
#if defined(BSP_USING_PSRAM)
#include "bf0_hal.h"
#include "mem_section.h"
#endif

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM

#ifndef EPD_LV_PSRAM_HEAP_KB
#define EPD_LV_PSRAM_HEAP_KB 2040u
#endif
#define EPD_LV_PSRAM_HEAP_BYTES ((rt_ubase_t)EPD_LV_PSRAM_HEAP_KB * 1024u)
/* Reserve 128 KB of lv_psram exclusively for system UI (toasts, lock screen,
 * low-battery modal, power menu) so a misbehaving app can never starve it. */
#define EPD_LV_SYSTEM_RESERVE_BYTES (128u * 1024u)

#ifdef BSP_USING_PSRAM
L2_NON_RET_BSS_SECT_BEGIN(lvgl_heap)
L2_NON_RET_BSS_SECT(lvgl_heap, ALIGN(RT_ALIGN_SIZE) static uint8_t lv_psram_heap_buffer[EPD_LV_PSRAM_HEAP_BYTES]);
L2_NON_RET_BSS_SECT_END
#else
ALIGN(RT_ALIGN_SIZE) static uint8_t lv_psram_heap_buffer[EPD_LV_PSRAM_HEAP_BYTES];
#endif

static struct rt_memheap lv_psram_heap;
static rt_bool_t lv_psram_heap_ready = RT_FALSE;
static rt_ubase_t lv_psram_heap_begin;
static rt_ubase_t lv_psram_heap_end;
static uint32_t lv_psram_watermark_reject_cnt;
static uint32_t lv_psram_fallback_cnt;
static rt_bool_t lv_psram_fallback_logged = RT_FALSE;

static inline bool lv_ptr_in_psram(const void *p)
{
    rt_ubase_t addr = (rt_ubase_t)p;
    return lv_psram_heap_ready && addr >= lv_psram_heap_begin && addr < lv_psram_heap_end;
}

static inline epd_memory_owner_t lv_mem_caller_owner(void)
{
    return epd_memory_owner_current();
}

static inline epd_memory_owner_t lv_mem_enter_system(epd_memory_owner_t caller)
{
    if (caller == EPD_MEMORY_OWNER_SYSTEM || caller == EPD_MEMORY_OWNER_INVALID)
        return EPD_MEMORY_OWNER_INVALID;
    return epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
}

static inline void lv_mem_leave_system(epd_memory_owner_t prev)
{
    if (prev != EPD_MEMORY_OWNER_INVALID)
        epd_memory_owner_leave_trusted(prev);
}

static bool lv_mem_watermark_ok(epd_memory_owner_t caller, size_t size)
{
    if (caller == EPD_MEMORY_OWNER_SYSTEM) return true;
    size_t avail = lv_psram_heap.available_size;
    if (avail <= EPD_LV_SYSTEM_RESERVE_BYTES || size > avail - EPD_LV_SYSTEM_RESERVE_BYTES)
    {
        ++lv_psram_watermark_reject_cnt;
        return false;
    }
    return true;
}

void lv_mem_init(void)
{
    if (lv_psram_heap_ready) return;
    lv_psram_heap_begin = (rt_ubase_t)lv_psram_heap_buffer;
    lv_psram_heap_end = lv_psram_heap_begin + EPD_LV_PSRAM_HEAP_BYTES;
    if (rt_memheap_init(&lv_psram_heap, "lv_psram", lv_psram_heap_buffer, EPD_LV_PSRAM_HEAP_BYTES) == RT_EOK)
    {
        lv_psram_heap_ready = RT_TRUE;
        rt_kprintf("LV_MEM: psram heap enabled [%08x,%08x), size=%uKB reserve=%uKB\n",
                   (unsigned int)lv_psram_heap_begin, (unsigned int)lv_psram_heap_end,
                   (unsigned int)EPD_LV_PSRAM_HEAP_KB,
                   (unsigned int)(EPD_LV_SYSTEM_RESERVE_BYTES >> 10));
    }
}

void lv_mem_deinit(void)
{
    if (lv_psram_heap_ready)
    {
        rt_kprintf("LV_MEM: psram summary used=%u/%u rejects=%u\n",
                   (unsigned int)(lv_psram_heap.pool_size - lv_psram_heap.available_size),
                   (unsigned int)lv_psram_heap.pool_size,
                   (unsigned int)lv_psram_watermark_reject_cnt);
    }
}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    LV_UNUSED(mem);
    LV_UNUSED(bytes);
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
    LV_UNUSED(pool);
}

void *lv_malloc_core(size_t size)
{
    epd_memory_owner_t caller = lv_mem_caller_owner();
    if (lv_psram_heap_ready)
    {
        if (!lv_mem_watermark_ok(caller, size)) return NULL;
        /* Keep lv_psram allocations accounted under SYSTEM so LVGL internal
         * cache/style blocks can never pin per-app 128-slot memory owners;
         * deterministic cleanup is enforced by widget trees + app_lv_proxy. */
        epd_memory_owner_t prev = lv_mem_enter_system(caller);
        void *p = rt_memheap_alloc(&lv_psram_heap, (rt_size_t)size);
        lv_mem_leave_system(prev);
        if (p) return p;
        if (caller != EPD_MEMORY_OWNER_SYSTEM) return NULL;
        ++lv_psram_fallback_cnt;
        if (!lv_psram_fallback_logged)
        {
            rt_kprintf("LV_MEM: system psram alloc fallback to rt_malloc, req=%u\n", (unsigned int)size);
            lv_psram_fallback_logged = RT_TRUE;
        }
    }
    /* Dynamic apps are never permitted to silently fall back into HCPU SRAM. */
    return caller == EPD_MEMORY_OWNER_SYSTEM ? rt_malloc(size) : NULL;
}

void *lv_realloc_core(void *p, size_t new_size)
{
    if (p == RT_NULL) return lv_malloc_core(new_size);
    epd_memory_owner_t caller = lv_mem_caller_owner();
    if (lv_ptr_in_psram(p))
    {
        if (new_size > 0 && !lv_mem_watermark_ok(caller, new_size)) return NULL;
        epd_memory_owner_t prev = lv_mem_enter_system(caller);
        void *out = rt_memheap_realloc(&lv_psram_heap, p, (rt_size_t)new_size);
        lv_mem_leave_system(prev);
        return out;
    }
    return caller == EPD_MEMORY_OWNER_SYSTEM ? rt_realloc(p, new_size) : NULL;
}

void lv_free_core(void *p)
{
    if (p == RT_NULL) return;
    if (lv_ptr_in_psram(p))
    {
        epd_memory_owner_t prev = lv_mem_enter_system(lv_mem_caller_owner());
        rt_memheap_free(p);
        lv_mem_leave_system(prev);
        return;
    }
    rt_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p)
{
    if (!mon_p) return;
    memset(mon_p, 0, sizeof(*mon_p));
    if (!lv_psram_heap_ready) return;
    size_t total = lv_psram_heap.pool_size;
    size_t avail = lv_psram_heap.available_size;
    size_t used = total >= avail ? total - avail : 0u;
    mon_p->total_size = total;
    mon_p->free_size = avail;
    mon_p->free_biggest_size = avail;
    mon_p->max_used = lv_psram_heap.max_used_size;
    mon_p->used_pct = total ? (uint8_t)((used * 100u) / total) : 0u;
}

lv_result_t lv_mem_test_core(void)
{
    return lv_psram_heap_ready ? LV_RESULT_OK : LV_RESULT_INVALID;
}

size_t epd_lv_mem_used_bytes(void)
{
    if (!lv_psram_heap_ready) return 0u;
    return lv_psram_heap.pool_size >= lv_psram_heap.available_size
        ? lv_psram_heap.pool_size - lv_psram_heap.available_size : 0u;
}

size_t epd_lv_mem_available_bytes(void)
{
    return lv_psram_heap_ready ? lv_psram_heap.available_size : 0u;
}

size_t epd_lv_mem_total_bytes(void)
{
    return lv_psram_heap_ready ? lv_psram_heap.pool_size : 0u;
}

uint32_t epd_lv_mem_watermark_rejects(void)
{
    return lv_psram_watermark_reject_cnt;
}

#else

size_t epd_lv_mem_used_bytes(void) { return 0u; }
size_t epd_lv_mem_available_bytes(void) { return 0u; }
size_t epd_lv_mem_total_bytes(void) { return 0u; }
uint32_t epd_lv_mem_watermark_rejects(void) { return 0u; }

#endif
