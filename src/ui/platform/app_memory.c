#include "app_memory.h"
#include "gui_app_context.h"
#include "epd_memory_manager.h"
#ifndef EPD_MEMORY_HOST
#include "epd_rt_context_port.h"
#if !defined(RT_USING_MEMHEAP_OWNER) || !defined(RT_USING_THREAD_MEM_CONTEXT) || !defined(RT_USING_MODULE_OBJECT_CONTEXT)
#error "Platform isolation requires RT_USING_MEMHEAP_OWNER, RT_USING_THREAD_MEM_CONTEXT, and RT_USING_MODULE_OBJECT_CONTEXT"
#endif
#endif
#include "epd_json.h"
#include "lvgl.h"
#include "src/draw/lv_draw_buf_private.h"
#include <mem_section.h>
#include <rthw.h>
#include <string.h>
#if !defined(EPD_MEMORY_HOST) && defined(RT_USING_DFS)
#include <dfs.h>
#endif

static app_memory_load_watch_t *load_watch;

void app_memory_load_begin(app_memory_load_watch_t *watch)
{
    memset(watch, 0, sizeof(*watch));
    watch->thread = rt_thread_self();
    rt_base_t level = rt_hw_interrupt_disable();
    watch->previous = load_watch;
    load_watch = watch;
    rt_hw_interrupt_enable(level);
}

void app_memory_load_end(app_memory_load_watch_t *watch)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (load_watch == watch) load_watch = watch->previous;
    rt_hw_interrupt_enable(level);
}

app_memory_load_watch_t *app_memory_load_current(void)
{
    if (rt_interrupt_get_nest()) return NULL;
    rt_base_t level = rt_hw_interrupt_disable();
    app_memory_load_watch_t *watch = load_watch;
    if (watch && watch->thread != rt_thread_self()) watch = NULL;
    rt_hw_interrupt_enable(level);
    return watch;
}

void app_memory_load_failed(size_t physical)
{
    app_memory_load_watch_t *watch = app_memory_load_current();
    if (watch && physical > watch->contiguous) watch->contiguous = physical;
}

void app_memory_load_busy(void)
{
    app_memory_load_watch_t *watch = app_memory_load_current();
    if (watch) watch->busy = true;
}

void gui_app_context_start_failed(const char *app_id, int error)
{
    app_memory_load_watch_t *watch = app_memory_load_current();
    if (watch && watch->target && !strcmp(watch->target, app_id) && !watch->start_error)
        watch->start_error = error;
}

#ifdef TINY_TTF_CACHE_IN_APP_PSRAM
L2_RET_BSS_SECT_BEGIN(font_cache_handlers)
static lv_draw_buf_handlers_t font_cache_handlers L2_RET_BSS_SECT(font_cache_handlers);
L2_RET_BSS_SECT_END

static void *font_pixels_alloc(size_t size, lv_color_format_t format)
{
    LV_UNUSED(format);
#if defined(LV_DRAW_BUF_ALIGN) && (LV_DRAW_BUF_ALIGN > 1)
    if (size > SIZE_MAX - 2u * (size_t)LV_DRAW_BUF_ALIGN) return NULL;
    size = ((size + (size_t)LV_DRAW_BUF_ALIGN - 1u) / (size_t)LV_DRAW_BUF_ALIGN) *
           (size_t)LV_DRAW_BUF_ALIGN + (size_t)LV_DRAW_BUF_ALIGN - 1u;
#endif
    return epd_app_alloc(size, EPD_APP_PSRAM);
}
#endif

const struct _lv_draw_buf_handlers_t *app_memory_font_cache_handlers(void)
{
#ifdef TINY_TTF_CACHE_IN_APP_PSRAM
    return &font_cache_handlers;
#else
    return lv_draw_buf_get_font_handlers();
#endif
}

epd_memory_result_t app_memory_init(void)
{
#ifdef RT_USING_MEMHEAP_OWNER
    epd_memory_result_t result = epd_memory_sdk_init();
    if (result != EPD_MEMORY_OK) return result;
#endif
    epd_json_init();
#if !defined(EPD_MEMORY_HOST) && defined(RT_USING_DFS)
    /* Pre-allocate the global DFS FD pointer table to DFS_FD_MAX under SYSTEM
     * context so runtime open() inside dynamic apps never grows _fdtab.fds. */
    {
        struct dfs_fdtable *fdt = dfs_fdtable_get();
        if (fdt && fdt->maxfd < DFS_FD_MAX)
        {
            epd_memory_owner_t prev = epd_memory_owner_enter_trusted(EPD_MEMORY_OWNER_SYSTEM);
            dfs_lock();
            if (fdt->maxfd < DFS_FD_MAX)
            {
                struct dfs_fd **fds = rt_realloc(fdt->fds, (size_t)DFS_FD_MAX * sizeof(struct dfs_fd *));
                if (fds)
                {
                    memset(&fds[fdt->maxfd], 0,
                           (size_t)(DFS_FD_MAX - fdt->maxfd) * sizeof(struct dfs_fd *));
                    fdt->fds = fds;
                    fdt->maxfd = DFS_FD_MAX;
                }
            }
            dfs_unlock();
            if (prev != EPD_MEMORY_OWNER_INVALID)
                epd_memory_owner_leave_trusted(prev);
        }
    }
#endif
#ifdef TINY_TTF_CACHE_IN_APP_PSRAM
    /* Preserve the display port's alignment and cache writeback callbacks. */
    font_cache_handlers = *lv_draw_buf_get_font_handlers();
    font_cache_handlers.buf_malloc_cb = font_pixels_alloc;
    font_cache_handlers.buf_free_cb = epd_app_free;
#endif
    return EPD_MEMORY_OK;
}
