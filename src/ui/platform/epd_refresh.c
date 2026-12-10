#include "epd_refresh.h"
#include "gui_app_int.h"
#include "epd_waveform.h"
#include "epd_display_chunks.h"
#include "app_service_internal.h"
#include "app_module.h"
#include "app_card.h"
#include "epd_power.h"
#include "ui_shell.h"
#ifdef LCD_USING_EPD_E0470A03_V10_57
#include "epd_panel_pm.h"
#endif
#ifdef EPD_LCD_COMPLETION_EVENT
#include <rtdevice.h>
#include "mem_section.h"
#endif
#include "src/display/lv_display_private.h"
#include "src/core/lv_refr_private.h"
#include "src/misc/lv_area_private.h"
#include "src/widgets/image/lv_image_private.h"
#if defined(DRV_EPIC_NEW_API) && defined(EPD_DISPLAY_CHUNKS)
#include "lv_draw_epic.h"
#endif
#include <string.h>
#include <rthw.h>
#include <rtm.h>
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>
#endif

/* SDK lv_lcd.c checks the LCD queue, framebuffer and GPU completion. */
extern bool lv_refreshing_done(void);
static lv_display_t *refresh_display;
#ifdef EPD_DISPLAY_CHUNKS
static lv_obj_t *landscape_screen;
#endif

#ifdef EPD_LCD_COMPLETION_EVENT
typedef rt_err_t (*lcd_tx_complete_t)(rt_device_t device, void *buffer);
L2_RET_BSS_SECT_BEGIN(lcd_completion)
static rt_device_t lcd_completion_dev L2_RET_BSS_SECT(lcd_completion);
static lcd_tx_complete_t lcd_tx_complete L2_RET_BSS_SECT(lcd_completion);
static volatile bool lcd_completion_pending L2_RET_BSS_SECT(lcd_completion);
L2_RET_BSS_SECT_END

static void drain_lcd_completion(void)
{
    rt_device_t lcd = lcd_completion_dev;
    if (!lcd) return;
    bool busy = false;
    rt_device_control(lcd, RTGRAPHIC_CTRL_GET_BUSY, &busy);
    if (busy)
    {
        /* TX completion runs with the SDK driver locked. A synchronous info
         * request waits behind queued commands and returns after unlock. */
        struct rt_device_graphic_info info;
        rt_device_control(lcd, RTGRAPHIC_CTRL_GET_INFO, &info);
    }
}

static rt_err_t display_tx_complete(rt_device_t lcd, void *buffer)
{
    rt_err_t result = lcd_tx_complete(lcd, buffer);
    /* Wake the UI thread directly instead of hopping through the low-priority
     * (prio 25) system workqueue, eliminating inter-frame scheduling jitter. */
    lcd_completion_pending = true;
    epd_power_notify_idle();
    return result;
}

rt_err_t __real_rt_device_set_tx_complete(rt_device_t device, lcd_tx_complete_t callback);

rt_err_t __wrap_rt_device_set_tx_complete(rt_device_t device, lcd_tx_complete_t callback)
{
    /* Keep the SDK's LVGL callback and the board's prepared-frame callback. */
    if (refresh_display && callback && device == lcd_completion_dev)
    {
        lcd_tx_complete = callback;
        callback = display_tx_complete;
    }
    return __real_rt_device_set_tx_complete(device, callback);
}
#endif

typedef enum
{
    CHANGE_NONE, CHANGE_STATUS, CHANGE_A2, CHANGE_FAST, CHANGE_INPUT,
    CHANGE_INPUT_STATUS, CHANGE_CONTENT, CHANGE_FULL, CHANGE_CLEAN_FULL
} change_t;

#ifdef EPD_DISPLAY_CHUNKS
typedef struct { unsigned count, references; uint8_t phases[]; } screen_lut_t;
L2_RET_BSS_SECT_BEGIN(epd_lut_submission)
static screen_lut_t *submitted_lut L2_RET_BSS_SECT(epd_lut_submission);
L2_RET_BSS_SECT_END

static void lut_release(screen_lut_t *lut)
{
    if (lut && --lut->references == 0) lv_free(lut);
}
#endif

typedef struct screen_region
{
    struct screen_region *next;
    lv_obj_t *screen;
    lv_area_t area;
    bool has_status;
    uint16_t anim_depth;
#ifdef EPD_DISPLAY_CHUNKS
    screen_lut_t *lut;
#endif
} screen_region_t;

static lv_display_flush_cb_t lcd_flush;
static lv_timer_t *handoff_timer;
static screen_region_t *screen_regions;
static lv_obj_t *foreground_screen;
static char foreground_app[GUI_APP_ID_MAX_LEN], submitted_app[GUI_APP_ID_MAX_LEN];
static lv_obj_t *current_screen;
static uint32_t page_generation;
static change_t pending_change, submitted_change;
static bool redraw_pending;
static bool locked, lock_hold, maintenance, interaction;
static bool completion_pending, completed_once;
static uint32_t dirty_generation, submitted_generation, retry_generation;
static bool retry_used, retry_pending;
static bool refresh_queued;
static uint32_t completed_at;
static uint32_t submission;
static bool synthetic_invalidate;
static unsigned status_update_depth;
#define UNLOCK_SETTLE_DELAY_MS 350u
#define UNLOCK_SETTLE_RETRY_MS 100u
static lv_timer_t *unlock_settle_timer;
static lv_obj_t *unlock_settle_screen;
static change_t unlock_settle_change = CHANGE_CONTENT;
static bool unlock_fast_pending, unlock_frame_fast, unlock_prepared_fast, unlock_submitted_fast;
static bool unlock_settle_pending, unlock_settling, unlock_frame_settle, unlock_prepared_settle;
static uint32_t last_input_at;
#ifdef EPD_DISPLAY_CHUNKS
#define L8_CRISP_SETTLE_MS 1150u
#define L8_CRISP_RETRY_MS 100u
#define L8_TURN_BURST_WINDOW_MS 1800u
#define L8_TURN_BURST_KEEPALIVE_MS 400u
#define L8_FLAG_TURN  1u
#define L8_FLAG_DU    2u
#define L8_FLAG_CRISP 4u
static bool prepare_enabled, prepared, prepared_interaction;
static change_t prepared_change;
static uint32_t prepared_generation;
static lv_timer_t *l8_crisp_timer;
static lv_obj_t *l8_burst_screen;
static uint32_t l8_last_input_at;
static uint32_t l8_last_turn_at;
static bool l8_last_turn_valid;
static uint8_t l8_frame_flags, l8_prepared_flags, l8_submitted_flags;
static bool l8_pending_crisp, l8_crisp_settling, l8_crisp_armed;
static uint32_t l8_stat_du_turns, l8_stat_gl_turns;
static uint32_t l8_stat_crisp_armed, l8_stat_crisp_fired, l8_stat_crisp_done;
static uint32_t l8_stat_crisp_deferred, l8_stat_crisp_retry, l8_stat_crisp_cancelled;
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static uint32_t l8_dbg_calls, l8_dbg_hits, l8_dbg_reject, l8_dbg_detail;
static lv_area_t l8_dbg_area;
#endif
#if defined(DRV_EPIC_NEW_API)
static struct rt_semaphore rl_done_sem;
static volatile uint32_t rl_inflight;
static lv_display_rotation_t rl_frame_rot;
static bool rl_frame_piped;
static bool rl_band_enabled;

static void epd_rl_band_cb(const EPIC_LayerConfigTypeDef *p_dst, lv_display_t *disp, uint32_t last)
{
    (void)disp;
    if (p_dst && p_dst->data && p_dst->width > 0 && p_dst->height > 0)
    {
        uint16_t x0 = (uint16_t)p_dst->x_offset;
        uint16_t y0 = (uint16_t)p_dst->y_offset;
        uint16_t x1 = (uint16_t)(p_dst->x_offset + p_dst->width - 1);
        uint16_t y1 = (uint16_t)(p_dst->y_offset + p_dst->height - 1);
        if (rl_frame_piped)
        {
            if (rl_frame_rot == LV_DISPLAY_ROTATION_270)
                epd_display_pipe_l8_landscape(p_dst->data, p_dst->total_width, x0, y0, x1, y1);
            else
                epd_display_pipe_l8_portrait(p_dst->data, p_dst->total_width, x0, y0, x1, y1);
        }
        else if (rl_frame_rot == LV_DISPLAY_ROTATION_270)
            epd_display_prepare_l8_landscape(p_dst->data, p_dst->total_width, x0, y0, x1, y1);
        else
            epd_display_prepare_l8_portrait(p_dst->data, p_dst->total_width, x0, y0, x1, y1);
    }
    if (last)
        rt_sem_release(&rl_done_sem);
}
#endif
#endif
typedef struct input_region {
    struct input_region *next;
    lv_obj_t *keyboard, *editor;
} input_region_t;
static input_region_t *input_regions;

void epd_refresh_input_objects(lv_obj_t *keyboard, lv_obj_t *editor, bool enabled)
{
    input_region_t **link = &input_regions;
    while (*link && (*link)->keyboard != keyboard) link = &(*link)->next;
    if (!enabled) {
        if (*link) { input_region_t *old = *link; *link = old->next; lv_free(old); }
        return;
    }
    if (!*link) {
        *link = lv_malloc(sizeof(**link));
        if (!*link) return;
        (*link)->keyboard = keyboard;
        (*link)->next = NULL;
    }
    (*link)->editor = editor;
}

static bool input_area(const lv_area_t *area)
{
    for (input_region_t *item = input_regions; item; item = item->next) {
        if (!lv_obj_is_visible(item->keyboard)) continue;
        lv_obj_t *objects[] = {item->keyboard, item->editor};
        for (unsigned i = 0; i < 2; ++i) {
            if (!objects[i] || !lv_obj_is_visible(objects[i])) continue;
            lv_area_t bounds;
            lv_obj_get_coords(objects[i], &bounds);
            /* Invalidation includes the border and cursor's draw extent. */
            lv_area_increase(&bounds, 2, 2);
            if (area->x1 >= bounds.x1 && area->y1 >= bounds.y1 &&
                area->x2 <= bounds.x2 && area->y2 <= bounds.y2) return true;
        }
    }
    return false;
}

static lv_obj_t *first_frame_screen;
static uint32_t first_frame_started;
static bool first_frame_waiting;
/* Intermediate native-slider values share one display budget. Input, hardware
 * preview and release callbacks still run at their normal rate. */
#define SLIDER_FRAME_INTERVAL_MS 100u
static bool slider_dragging, slider_submitted, slider_a2_used, slider_pipe_want, slider_pipe_active;
static unsigned animation_depth;
static bool animation_a2_used, animation_pipe_used, pipe_aborting;
static uint32_t slider_submitted_at;
static lv_indev_t *slider_pointer;
static lv_obj_t *slider_obj;

/* Only synchronous refreshes consume LVGL's dirty list while submission is
 * blocked. Keep their joined regions until LVGL can take them back. */
static struct
{
    lv_area_t areas[LV_INV_BUF_SIZE];
    uint16_t count;
    uint32_t page_generation;
} deferred;

static struct
{
    uint32_t page_generation;
    uint32_t dirty_generation;
    change_t change;
    bool allowed;
    bool interaction;
    bool first_chunk;
    bool piped;
} frame;

static void schedule_handoff(void);
static void arm_refresh_timer(void);
static void select_screen(void);
static void observe_completion(void);

static bool pipe_wanted(void)
{
    return animation_depth > 0u || slider_pipe_want || slider_pipe_active;
}

static void sync_refr_timer_period(void)
{
    if (!refresh_display) return;
    bool fast = animation_depth > 0u || slider_pipe_active;
    lv_timer_set_period(lv_display_get_refr_timer(refresh_display), fast ? 22u : 100u);
}

static bool try_start_pipe(bool in_flush)
{
#ifdef EPD_DISPLAY_CHUNKS
    if (!prepare_enabled || (locked && !lock_hold) || maintenance) return false;
    if (epd_display_pipe_active())
    {
        if (animation_depth > 0u) animation_pipe_used = true;
        if (slider_pipe_want && !slider_pipe_active)
        {
            slider_pipe_active = true;
            sync_refr_timer_period();
        }
        return true;
    }
    if (in_flush)
    {
        observe_completion();
        if (completion_pending || (retry_pending && !maintenance) ||
            prepared || !lv_refreshing_done())
            return false;
    }
    else if (!epd_refresh_idle()) return false;
    epd_display_set_rail_keepalive_ms(1250u);
    epd_display_set_vcom_keepalive_ms(150u);
    /* Use DU_FAST-strength strictly zero-DC bipolar drive (12B / 2B+14W) so
     * GL16-drawn controls erase cleanly in-flight without leaving heavy ghosts. */
    if (epd_display_pipe_begin(12u, 14u, 2u))
    {
        pipe_aborting = false;
        if (animation_depth > 0u) animation_pipe_used = true;
        if (slider_pipe_want)
        {
            slider_pipe_active = true;
            sync_refr_timer_period();
        }
        return true;
    }
#else
    (void)in_flush;
#endif
    return false;
}

static void cancel_animation(void)
{
#ifdef EPD_DISPLAY_CHUNKS
    if (epd_display_pipe_active())
    {
        if (!pipe_aborting)
            epd_display_pipe_end(false);
    }
    else
        pipe_aborting = false;
#endif
    bool had_fast = animation_depth > 0u || slider_pipe_active;
    animation_depth = 0u;
    animation_a2_used = false;
    animation_pipe_used = false;
    slider_pipe_want = false;
    slider_pipe_active = false;
    for (screen_region_t *r = screen_regions; r; r = r->next)
        r->anim_depth = 0u;
    if (had_fast) sync_refr_timer_period();
}

void epd_refresh_abort_animation(void)
{
    lock_hold = false;
#ifdef EPD_DISPLAY_CHUNKS
    if (epd_display_pipe_active())
    {
        pipe_aborting = true;
        epd_display_pipe_abort();
    }
    else
        pipe_aborting = false;
#endif
    bool had_fast = animation_depth > 0u || slider_pipe_active;
    animation_depth = 0u;
    animation_a2_used = false;
    animation_pipe_used = false;
    slider_pipe_want = false;
    slider_pipe_active = false;
    for (screen_region_t *r = screen_regions; r; r = r->next)
        r->anim_depth = 0u;
    if (had_fast) sync_refr_timer_period();
    schedule_handoff();
}

void epd_refresh_clear_fast_polish(void)
{
#ifdef EPD_DISPLAY_CHUNKS
    epd_display_clear_fast_polish();
#endif
}

static void finish_slider_drag(bool allow_settle)
{
    lv_obj_t *released_slider = slider_obj;
    bool was_slider_pipe = slider_pipe_active;
    bool settle = allow_settle && (slider_a2_used || was_slider_pipe) && released_slider &&
                  lv_obj_is_valid(released_slider) &&
                  lv_obj_get_screen(released_slider) == current_screen;
    slider_dragging = false;
    slider_a2_used = false;
    slider_pipe_want = false;
    slider_pipe_active = false;
    slider_obj = NULL;
    slider_pointer = NULL;
    if (was_slider_pipe && animation_depth == 0u)
    {
        sync_refr_timer_period();
#ifdef EPD_DISPLAY_CHUNKS
        if (epd_display_pipe_active())
            epd_display_pipe_end(settle && !locked && !maintenance);
#endif
    }
    if (settle && !locked && !maintenance) lv_obj_invalidate(released_slider);
}

static uint32_t first_frame_delay(void)
{
    if (first_frame_screen != lv_display_get_screen_active(refresh_display)) {
        first_frame_screen = NULL;
        first_frame_waiting = false;
    }
    if (!first_frame_waiting) return 0;
    uint32_t elapsed = lv_tick_elaps(first_frame_started);
    if (elapsed < 100u) return 100u - elapsed;
    first_frame_waiting = false;
    return 0;
}

static void pointer_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED)
    {
        epd_refresh_note_activity();
        first_frame_waiting = false;
        lv_obj_t *object = lv_event_get_param(event);
        slider_dragging = object && lv_obj_check_type(object, &lv_slider_class);
        slider_obj = slider_dragging ? object : NULL;
        slider_pointer = slider_dragging ? lv_event_get_target(event) : NULL;
        slider_submitted = false;
        slider_a2_used = false;
        slider_pipe_want = slider_dragging && !locked && !maintenance;
        slider_pipe_active = false;
        if (slider_pipe_want) (void)try_start_pipe(false);
    }
    else if (code == LV_EVENT_RELEASED || code == LV_EVENT_INDEV_RESET ||
             code == LV_EVENT_DELETE)
    {
        if (code == LV_EVENT_RELEASED) epd_refresh_note_activity();
        if (slider_pointer == lv_event_get_target(event))
            finish_slider_drag(true);
    }
    else return;
    schedule_handoff();
}

static uint32_t slider_delay(void)
{
    /* Cancelled and disabled controls need not emit an indev RELEASED event.
     * The input state still reports the physical release. */
    if (slider_dragging && (!slider_pointer ||
        lv_indev_get_state(slider_pointer) != LV_INDEV_STATE_PRESSED))
        finish_slider_drag(true);
#ifdef EPD_DISPLAY_CHUNKS
    if (slider_pipe_active && epd_display_pipe_active()) return 0;
#endif
    if (locked || !slider_dragging || !slider_submitted || pending_change >= CHANGE_FULL ||
        lv_display_get_screen_active(refresh_display) != current_screen) return 0;
    uint32_t elapsed = lv_tick_elaps(slider_submitted_at);
    return elapsed < SLIDER_FRAME_INTERVAL_MS ? SLIDER_FRAME_INTERVAL_MS - elapsed : 0;
}

static change_t merge_change(change_t left, change_t right)
{
    bool l_bin = (left == CHANGE_INPUT || left == CHANGE_FAST || left == CHANGE_A2);
    bool r_bin = (right == CHANGE_INPUT || right == CHANGE_FAST || right == CHANGE_A2);
    if ((l_bin && right == CHANGE_STATUS) || (left == CHANGE_STATUS && r_bin))
        return CHANGE_INPUT_STATUS;
    return left > right ? left : right;
}

#ifdef EPD_DISPLAY_CHUNKS
static void l8_arm_crisp_timer(uint32_t delay_ms)
{
    if (!l8_crisp_timer) return;
    if (!delay_ms) delay_ms = 1u;
    lv_timer_set_period(l8_crisp_timer, delay_ms);
    lv_timer_reset(l8_crisp_timer);
    lv_timer_resume(l8_crisp_timer);
    l8_crisp_armed = true;
    ++l8_stat_crisp_armed;
}

static void l8_burst_pause_crisp(void)
{
    if (l8_pending_crisp) ++l8_stat_crisp_cancelled;
    if (l8_crisp_timer) lv_timer_pause(l8_crisp_timer);
    l8_crisp_armed = false;
    l8_pending_crisp = l8_crisp_settling = false;
}

static void l8_burst_reset(void)
{
    l8_burst_pause_crisp();
    l8_burst_screen = NULL;
    l8_frame_flags = l8_prepared_flags = l8_submitted_flags = 0;
    l8_last_turn_valid = false;
}

static void discard_prepared(bool redraw)
{
    if (!prepared) return;
    epd_display_discard_prepared();
    prepared = false;
    l8_prepared_flags = 0;
    if (redraw)
    {
        if (unlock_prepared_fast) unlock_fast_pending = true;
        if (unlock_prepared_settle) unlock_settling = true;
        pending_change = merge_change(pending_change, prepared_change);
        redraw_pending = true;
    }
    unlock_prepared_fast = false;
    unlock_prepared_settle = false;
}
#endif

static void unlock_settle_cancel(void)
{
    if (unlock_settle_timer) lv_timer_pause(unlock_settle_timer);
    unlock_fast_pending = false;
    unlock_frame_fast = false;
    unlock_prepared_fast = false;
    unlock_submitted_fast = false;
    unlock_settle_pending = false;
    unlock_settling = false;
    unlock_frame_settle = false;
    unlock_prepared_settle = false;
    unlock_settle_screen = NULL;
    unlock_settle_change = CHANGE_CONTENT;
}

static void forget_screen(lv_obj_t *screen)
{
#ifdef EPD_DISPLAY_CHUNKS
    if (landscape_screen == screen) landscape_screen = NULL;
    if (l8_burst_screen == screen) l8_burst_reset();
#endif
    if (unlock_settle_screen == screen || current_screen == screen)
        unlock_settle_cancel();
    if (first_frame_screen == screen) {
        first_frame_screen = NULL;
        first_frame_waiting = false;
    }
    if (foreground_screen == screen) foreground_screen = NULL;
    if (current_screen == screen)
    {
        cancel_animation();
#ifdef EPD_DISPLAY_CHUNKS
        discard_prepared(false);
#endif
        current_screen = NULL;
        slider_dragging = false;
        slider_a2_used = false;
        slider_obj = NULL;
        slider_pointer = NULL;
        ++page_generation;
        ++dirty_generation;
        retry_pending = false;
        pending_change = CHANGE_NONE;
        redraw_pending = true;
        deferred.count = 0;
    }
    schedule_handoff();
}

static void screen_deleted(lv_event_t *event)
{
    screen_region_t *region = lv_event_get_user_data(event);
    screen_region_t **link = &screen_regions;
    while (*link && *link != region) link = &(*link)->next;
    if (*link) *link = region->next;
    uint16_t held = region->anim_depth;
    region->anim_depth = 0u;
    if (region->screen != current_screen)
        while (held--) epd_refresh_set_animation(false);
    forget_screen(region->screen);
#ifdef EPD_DISPLAY_CHUNKS
    lut_release(region->lut);
#endif
    lv_free(region);
}

static screen_region_t *screen_region(lv_obj_t *screen)
{
    if (!screen) return NULL;
    for (screen_region_t *region = screen_regions; region; region = region->next)
        if (region->screen == screen) return region;
    screen_region_t *region = lv_malloc_zeroed(sizeof(*region));
    LV_ASSERT_MALLOC(region);
    if (!region) return NULL;
    region->screen = screen;
    region->has_status = false;
    if (!lv_obj_add_event_cb(screen, screen_deleted, LV_EVENT_DELETE, region))
    { lv_free(region); return NULL; }
    region->next = screen_regions;
    screen_regions = region;
    return region;
}

rt_err_t epd_app_lut_load(lv_obj_t *screen, const void *data, size_t size)
{
#ifdef EPD_DISPLAY_CHUNKS
    if (rt_thread_self() != rt_thread_find("main") || !screen || screen != lv_screen_active())
        return -RT_EINVAL;
    const subpage_node_t *page = app_schedule_get_this_page();
    if (!page || page->scr != (screen_t)screen) return -RT_EINVAL;
    epd_memory_owner_t account = app_module_owner_acquire(page->parent->id);
    if (account == EPD_MEMORY_OWNER_INVALID) return -RT_EINVAL;
    bool owner = epd_memory_owner_is_current_account(account);
    epd_memory_owner_release_trusted(account);
    if (!owner) return -RT_EINVAL;
    unsigned count = 0;
    screen_lut_t *copy = NULL;
    if (data)
    {
        const uint8_t *bytes = data;
        if (size < 8u || memcmp(bytes, "EL57", 4) || bytes[4] != 1u || bytes[6] || bytes[7])
            return -RT_EINVAL;
        count = bytes[5];
        if (!count || count > EPD_LUT_PHASES_MAX || size != 8u + count * EPD_LUT_PHASE_BYTES)
            return -RT_EINVAL;
        for (unsigned phase = 0; phase < count; ++phase)
        {
            const uint8_t *codes = bytes + 8u + phase * EPD_LUT_PHASE_BYTES;
            for (unsigned i = 0; i < 256; ++i)
            {
                unsigned code = (codes[i / 4u] >> (2u * (i % 4u))) & 3u;
                if (code && (code == 3u || i % 17u == 0u || phase == count - 1u)) return -RT_EINVAL;
            }
        }
        copy = lv_malloc(sizeof(*copy) + size - 8u);
        if (!copy) return -RT_ENOMEM;
        copy->count = count;
        copy->references = 1;
        memcpy(copy->phases, bytes + 8u, size - 8u);
    }
    else if (size) return -RT_EINVAL;
    screen_region_t *region = screen_region(screen);
    if (!region) { lv_free(copy); return -RT_ENOMEM; }
    if (!region->lut && !copy) return RT_EOK;
    lut_release(region->lut);
    region->lut = copy;
    epd_refresh_request_full();
    return RT_EOK;
#else
    (void)screen; (void)data; (void)size;
    return -RT_ENOSYS;
#endif
}
RTM_EXPORT(epd_app_lut_load);

void epd_refresh_status_area(lv_obj_t *screen, const lv_area_t *area)
{
    screen_region_t *region = screen_region(screen);
    if (!region || !area) return;
    region->area = *area;
    region->has_status = true;
}

void epd_refresh_status_begin(void) { ++status_update_depth; }
void epd_refresh_status_end(void) { --status_update_depth; }

void epd_refresh_set_animation(bool enabled)
{
    if (enabled)
    {
        if (animation_depth == 0u)
        {
            animation_a2_used = false;
            animation_pipe_used = false;
        }
        ++animation_depth;
        sync_refr_timer_period();
        (void)try_start_pipe(false);
        return;
    }
    if (animation_depth == 0u) return;
    --animation_depth;
    if (animation_depth > 0u) return;
    sync_refr_timer_period();
#ifdef EPD_DISPLAY_CHUNKS
    bool was_piped = epd_display_pipe_active();
    if (was_piped && !slider_pipe_active) epd_display_pipe_end(true);
#else
    bool was_piped = false;
#endif
    bool settle = (animation_a2_used || animation_pipe_used || was_piped) &&
                  current_screen && (!locked || lock_hold) && !maintenance;
    animation_a2_used = false;
    animation_pipe_used = false;
    if (settle)
    {
        if (locked && lock_hold) interaction = true;
        pending_change = merge_change(pending_change, CHANGE_CONTENT);
        redraw_pending = true;
        if (epd_refresh_can_prepare()) arm_refresh_timer();
    }
    schedule_handoff();
}

bool epd_app_animation_begin(lv_obj_t *screen)
{
    if (!refresh_display || !screen || screen != lv_display_get_screen_active(refresh_display))
        return false;
    select_screen();
    screen_region_t *region = screen_region(screen);
    if (!region || region->anim_depth == UINT16_MAX) return false;
    ++region->anim_depth;
    epd_refresh_set_animation(true);
    return true;
}
RTM_EXPORT(epd_app_animation_begin);

void epd_app_animation_end(lv_obj_t *screen)
{
    if (!screen) return;
    for (screen_region_t *region = screen_regions; region; region = region->next)
    {
        if (region->screen == screen)
        {
            if (region->anim_depth > 0u)
            {
                --region->anim_depth;
                epd_refresh_set_animation(false);
            }
            return;
        }
    }
}
RTM_EXPORT(epd_app_animation_end);

bool epd_app_animation_ready(void)
{
#ifdef EPD_DISPLAY_CHUNKS
    if (prepare_enabled) return animation_depth > 0u && epd_display_pipe_active();
#endif
    return animation_depth > 0u && epd_refresh_idle();
}
RTM_EXPORT(epd_app_animation_ready);

static void select_screen(void)
{
    lv_obj_t *screen = lv_display_get_screen_active(refresh_display);
    if (screen == current_screen) return;
    cancel_animation();
    unlock_settle_cancel();
#ifdef EPD_DISPLAY_CHUNKS
    discard_prepared(false);
    l8_burst_reset();
#endif
    screen_region(screen);
    current_screen = screen;
    slider_dragging = false;
    slider_a2_used = false;
    slider_obj = NULL;
    slider_pointer = NULL;
    ++page_generation;
    ++dirty_generation;
    retry_pending = false;
    /* Discard classifications belonging to the previous page, including when
     * LVGL or app_fwk reuses a deleted screen's address. */
    pending_change = screen ? CHANGE_CONTENT : CHANGE_NONE;
    redraw_pending = screen != NULL;
    deferred.count = 0;
}

static bool panel_frame_succeeded(void)
{
#ifdef LCD_USING_EPD_E0470A03_V10_57
    return epd_panel_last_frame_succeeded();
#else
    return true;
#endif
}

#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
static struct {
    lv_obj_t *screen;
    uint32_t start, submission;
    const char *reason;
    unsigned changes;
    bool submitted, checking_prepare;
} reader_timing;

void epd_reader_timing_wait_page(lv_obj_t *screen)
{
    reader_timing.screen = screen;
    reader_timing.start = lv_tick_get();
    reader_timing.reason = NULL;
    reader_timing.changes = 0;
    reader_timing.submission = 0;
    reader_timing.submitted = false;
    rt_kprintf("b45_refresh tick=%lu event=wait_mark screen=%p\n",
               (unsigned long)rt_tick_get(), (void *)screen);
}

static bool reader_timing_active(void)
{
    return reader_timing.screen &&
           lv_tick_elaps(reader_timing.start) < 5000u;
}

static bool reader_timing_gate(bool allowed, const char *reason)
{
    if (allowed) reason = "allow";
    if (reader_timing.checking_prepare && reader_timing_active() &&
        current_screen == reader_timing.screen && reader_timing.changes < 24u &&
        (!reader_timing.reason || strcmp(reader_timing.reason, reason))) {
        reader_timing.reason = reason;
        ++reader_timing.changes;
        rt_kprintf("b45_refresh tick=%lu event=gate reason=%s pending=%u\n",
                   (unsigned long)rt_tick_get(), reason, (unsigned)completion_pending);
    }
    return allowed;
}
#define TRACE_GATE(value, reason) reader_timing_gate((value), (reason))
#else
#define TRACE_GATE(value, reason) (value)
#endif

static void observe_completion(void)
{
    /* With a framebuffer, flushing clears when the draw-buffer copy finishes.
     * The SDK display path must also be idle before starting the lock interval.
     * Observe completion in the UI thread; FLUSH_FINISH is only submission. */
    if (completion_pending && !refresh_display->flushing &&
#ifdef EPD_DISPLAY_CHUNKS
        !epd_display_prepared_in_flight() &&
#endif
        lv_refreshing_done())
    {
        completion_pending = false;
#ifdef EPD_DISPLAY_CHUNKS
        lut_release(submitted_lut);
        submitted_lut = NULL;
        uint8_t l8_flags = l8_submitted_flags;
        l8_submitted_flags = 0;
#endif
        const bool succeeded = panel_frame_succeeded();
        bool was_unlock_fast = unlock_submitted_fast;
        unlock_submitted_fast = false;
        app_service_ui_signal(EPD_SERVICE_UI_DISPLAY);
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
        if (reader_timing_active() && reader_timing.submitted &&
            reader_timing.submission == submission) {
            rt_kprintf("b45_refresh tick=%lu event=wait_complete submission=%lu ok=%u\n",
                       (unsigned long)rt_tick_get(), (unsigned long)submission, (unsigned)succeeded);
            reader_timing.submitted = false;
        }
#endif
        if (succeeded)
        {
            completed_once = true;
            completed_at = lv_tick_get();
            if (was_unlock_fast && !locked && !maintenance && current_screen && unlock_settle_timer)
            {
                unlock_settle_screen = current_screen;
                unlock_settle_pending = true;
                lv_timer_set_period(unlock_settle_timer, UNLOCK_SETTLE_DELAY_MS);
                lv_timer_reset(unlock_settle_timer);
                lv_timer_resume(unlock_settle_timer);
            }
#ifdef EPD_DISPLAY_CHUNKS
            if (l8_flags & L8_FLAG_TURN)
            {
                l8_pending_crisp = (l8_flags & L8_FLAG_DU) != 0;
                if (l8_flags & L8_FLAG_DU) ++l8_stat_du_turns;
                else ++l8_stat_gl_turns;
            }
            else if (l8_flags & L8_FLAG_CRISP)
            {
                l8_pending_crisp = false;
                ++l8_stat_crisp_done;
            }
            if (l8_pending_crisp && !prepared && l8_crisp_timer && !locked && !maintenance &&
                current_screen == l8_burst_screen && ((l8_flags & L8_FLAG_DU) || !l8_crisp_armed))
            {
                l8_arm_crisp_timer(L8_CRISP_SETTLE_MS);
            }
            if (pipe_wanted() && !prepared && pending_change < CHANGE_FULL &&
                (!locked || lock_hold) && !maintenance && current_screen)
            {
                (void)try_start_pipe(false);
            }
#endif
        }
        else if (!maintenance && current_screen &&
                 current_screen == lv_display_get_screen_active(refresh_display) &&
                 submitted_generation == dirty_generation &&
                 (!retry_used || retry_generation != submitted_generation))
        {
            /* One recovery redraw per external dirty generation. Synthetic
             * invalidation does not replenish the retry budget. Newer dirty
             * content already owns its next request and must not be discarded. */
            retry_used = true;
            retry_generation = submitted_generation;
            retry_pending = true;
#ifdef EPD_DISPLAY_CHUNKS
            discard_prepared(false);
#endif
            pending_change = submitted_change >= CHANGE_FULL ? submitted_change : CHANGE_FULL;
            redraw_pending = true;
        }
    }
}

static bool lock_status_deferred(void)
{
    return locked && lock_hold && !redraw_pending && pending_change == CHANGE_STATUS;
}

bool epd_refresh_update_due(void)
{
    if (!refresh_display || maintenance ||
        !lv_display_get_screen_active(refresh_display)) return TRACE_GATE(false, "display");
    observe_completion();
    /* Physical submission waits for the preceding panel refresh or aborting pipe. */
    if (completion_pending) return TRACE_GATE(false, "panel_pending");
#ifdef EPD_DISPLAY_CHUNKS
    if (epd_display_pipe_active())
    {
        if (!(animation_depth > 0u || slider_pipe_active))
            return TRACE_GATE(false, "pipe_pending");
    }
    else
        pipe_aborting = false;
#endif
    if (lock_status_deferred()) return TRACE_GATE(false, "status_hold");
    if (first_frame_delay()) return TRACE_GATE(false, "first_frame");
    if (slider_delay()) return TRACE_GATE(false, "slider");
    if (!locked || (lock_hold && animation_depth > 0u)) return TRACE_GATE(true, "allow");
    if (lv_display_get_screen_active(refresh_display) != foreground_screen) return TRACE_GATE(false, "foreground_screen");
    return TRACE_GATE(retry_pending || interaction || !completed_once ||
                      lv_tick_elaps(completed_at) >= EPD_REFRESH_LOCK_INTERVAL_MS, "lock_interval");
}

static bool refresh_can_prepare(void)
{
#ifdef EPD_DISPLAY_CHUNKS
    if (prepare_enabled)
    {
        if ((animation_depth > 0u || slider_pipe_active) && epd_display_pipe_active() &&
            (!locked || lock_hold) && !maintenance && current_screen)
            return TRACE_GATE(true, "pipe");
        observe_completion();
        if (prepared) return TRACE_GATE(false, "prepared");
        if (!epd_display_can_prepare()) return TRACE_GATE(false, "display_prepare");
        if (completion_pending || epd_display_pipe_active()) {
            if (pipe_wanted()) return TRACE_GATE(false, "wait_pipe");
            if (locked) return TRACE_GATE(false, "locked");
            if (maintenance || !current_screen) return TRACE_GATE(false, "display");
            if (first_frame_delay()) return TRACE_GATE(false, "first_frame");
            if (slider_delay()) return TRACE_GATE(false, "slider");
            return TRACE_GATE(true, "allow");
        }
    }
#endif
    return epd_refresh_update_due();
}

bool epd_refresh_can_prepare(void)
{
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
    reader_timing.checking_prepare = true;
#endif
    bool allowed = refresh_can_prepare();
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
    reader_timing.checking_prepare = false;
#endif
    return allowed;
}

#undef TRACE_GATE

static EpdDrawMode draw_mode(change_t change)
{
    if (change >= CHANGE_FULL) return EPD_DRAW_MODE_FULL;
    if (change == CHANGE_A2) return EPD_DRAW_MODE_A2;
    if (change == CHANGE_FAST) return EPD_DRAW_MODE_FAST;
    if (change == CHANGE_INPUT) return EPD_DRAW_MODE_INPUT;
    if (animation_depth > 0u && (change == CHANGE_INPUT_STATUS || change == CHANGE_STATUS))
        return EPD_DRAW_MODE_A2;
    /* INPUT/FAST/A2 quantize every dirty span. Mixed status/input frames retain
     * gray targets with PARTIAL while remaining outside the AUTO full cadence. */
    return change == CHANGE_STATUS || change == CHANGE_INPUT_STATUS ?
           EPD_DRAW_MODE_PARTIAL : EPD_DRAW_MODE_AUTO;
}

static void record_submission(bool used_interaction, uint32_t generation, change_t change)
{
    submitted_change = change;
#ifdef EPD_DISPLAY_CHUNKS
    screen_region_t *region = NULL;
    if (change == CHANGE_CONTENT && current_screen == foreground_screen && foreground_app[0] &&
        !locked && !lock_hold && !maintenance && !ui_shell_modal_visible())
        region = screen_region(current_screen);
    RT_ASSERT(!submitted_lut);
    submitted_lut = region ? region->lut : NULL;
    if (submitted_lut) ++submitted_lut->references;
    epd_frame_transition_t transition = EPD_FRAME_NORMAL;
    if (change == CHANGE_CLEAN_FULL) transition = EPD_FRAME_CLEAR_FIRST;
    epd_display_stage_frame(submitted_lut ? submitted_lut->phases : NULL,
                            submitted_lut ? submitted_lut->count : 0, transition);
#endif
    if (current_screen == foreground_screen && foreground_app[0])
        memcpy(submitted_app, foreground_app, sizeof(submitted_app));
    if (used_interaction) interaction = false;
    completion_pending = true;
    submitted_generation = generation;
    retry_pending = false;
    ++submission;
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
    if (reader_timing_active() && current_screen == reader_timing.screen &&
        !reader_timing.submitted && !reader_timing.submission) {
        reader_timing.submission = submission;
        reader_timing.submitted = true;
        rt_kprintf("b45_refresh tick=%lu event=wait_submit submission=%lu\n",
                   (unsigned long)rt_tick_get(), (unsigned long)submission);
    }
#endif
    if (slider_dragging)
    {
        slider_submitted = true;
        slider_submitted_at = lv_tick_get();
    }
}

#ifdef EPD_DISPLAY_CHUNKS
static void submit_prepared(void)
{
    if (!prepared || !epd_refresh_update_due()) return;
    prepared = false;
    uint8_t flags = l8_prepared_flags;
    l8_prepared_flags = 0;
    bool is_unlock_fast = unlock_prepared_fast;
    bool is_unlock_settle = unlock_prepared_settle;
    unlock_prepared_fast = false;
    unlock_prepared_settle = false;
    bool fast_burst = (flags & L8_FLAG_DU) || prepared_change == CHANGE_FAST ||
                      prepared_change == CHANGE_A2 || prepared_change == CHANGE_INPUT;
    bool reader_turn = (flags & L8_FLAG_TURN) != 0;
    bool reader_burst = false;
    if (reader_turn)
    {
        uint32_t now = lv_tick_get();
        reader_burst = l8_last_turn_valid && lv_tick_elaps(l8_last_turn_at) < L8_TURN_BURST_WINDOW_MS;
        l8_last_turn_at = now;
        l8_last_turn_valid = true;
    }
    /* Single reader page turns power down HV rails immediately so TPS65185
     * does not burn ~30-50 mA and hold PM_SLEEP_MODE_IDLE for 1.25 s; rapid
     * consecutive flips within L8_TURN_BURST_WINDOW_MS keep a short warm rail. */
    uint32_t keepalive_ms = fast_burst ? 1250u :
        reader_burst ? L8_TURN_BURST_KEEPALIVE_MS :
        (reader_turn || (flags & L8_FLAG_CRISP) || is_unlock_settle ||
         prepared_change >= CHANGE_FULL || locked || maintenance) ? 0u : 250u;
    uint32_t vcom_keepalive_ms = (fast_burst || reader_burst) && !locked && !maintenance ? 150u : 0u;
    epd_display_set_rail_keepalive_ms(keepalive_ms);
    epd_display_set_vcom_keepalive_ms(vcom_keepalive_ms);
    record_submission(prepared_interaction, prepared_generation, prepared_change);
    l8_submitted_flags = flags;
    unlock_submitted_fast = is_unlock_fast;
    epd_display_submit_prepared(draw_mode(prepared_change));
}
#endif

bool epd_refresh_completed_once(void)
{
    if (!refresh_display) return false;
#ifdef EPD_LCD_COMPLETION_EVENT
    rt_base_t level = rt_hw_interrupt_disable();
    bool completed = lcd_completion_pending;
    lcd_completion_pending = false;
    rt_hw_interrupt_enable(level);
    if (completed)
    {
        drain_lcd_completion();
        epd_refresh_process();
    }
    else
#endif
        observe_completion();
    return completed_once;
}

uint32_t epd_refresh_submission(void) { return submission; }

bool epd_refresh_idle(void)
{
    if (!refresh_display) return false;
    observe_completion();
    return !completion_pending && (!retry_pending || maintenance) && !refresh_display->flushing &&
#ifdef EPD_DISPLAY_CHUNKS
           !prepared && !epd_display_pipe_active() &&
#endif
           lv_refreshing_done();
}

static void schedule_handoff(void)
{
    if (!handoff_timer) return;
#ifdef EPD_DISPLAY_CHUNKS
    bool eligible = !locked || (current_screen == foreground_screen &&
        (retry_pending || interaction || !completed_once || (!completion_pending &&
         lv_tick_elaps(completed_at) >= EPD_REFRESH_LOCK_INTERVAL_MS)));
    epd_display_set_pending(!maintenance && current_screen && eligible && !lock_status_deferred() && !first_frame_delay() &&
        (pending_change != CHANGE_NONE || redraw_pending || deferred.count || prepared));
#endif
    uint32_t delay;
    if (completion_pending) {
#ifdef EPD_LCD_COMPLETION_EVENT
        if (lcd_completion_dev)
        {
            lv_timer_pause(handoff_timer);
            return;
        }
#endif
        delay = 1;
    }
    else if (maintenance || lock_status_deferred() || !lv_display_get_screen_active(refresh_display) ||
             (locked && lv_display_get_screen_active(refresh_display) != foreground_screen) ||
             (pending_change == CHANGE_NONE && !redraw_pending
#ifdef EPD_DISPLAY_CHUNKS
              && !prepared
#endif
             ))
    {
        lv_timer_pause(handoff_timer);
        return;
    }
    else if (first_frame_delay()) delay = first_frame_delay();
#ifdef EPD_DISPLAY_CHUNKS
    else if (epd_display_pipe_active() && !pipe_wanted()) delay = 1;
#endif
    else if (epd_refresh_update_due()) delay = 1;
    else if (!locked && slider_delay()) delay = slider_delay();
    else delay = EPD_REFRESH_LOCK_INTERVAL_MS - lv_tick_elaps(completed_at);
    lv_timer_set_period(handoff_timer, delay);
    lv_timer_reset(handoff_timer);
    lv_timer_resume(handoff_timer);
}

static void redraw_current(void)
{
    if (!current_screen || !redraw_pending ||
        !lv_display_is_invalidation_enabled(refresh_display)) return;
    const lv_area_t area = {0, 0,
        lv_display_get_horizontal_resolution(refresh_display) - 1,
        lv_display_get_vertical_resolution(refresh_display) - 1};
    redraw_pending = false;
    /* A display-wide invalidation redraws the active screen and bottom/top/sys
     * layers. Consume only this one event before other invalidation handlers:
     * a nested real invalidation must still enter the business classification. */
    synthetic_invalidate = true;
    lv_inv_area(refresh_display, &area);
    synthetic_invalidate = false;
}

static void restore_deferred(void)
{
    if (!deferred.count ||
        !lv_display_is_invalidation_enabled(refresh_display)) return;
    uint16_t count = deferred.count;
    uint32_t generation = deferred.page_generation;
    deferred.count = 0;
    for (uint16_t i = 0; i < count && generation == page_generation; ++i)
    {
        /* These aligned regions have already been classified. Let LVGL retain
         * and merge them with new changes, without reclassifying alignment. */
        synthetic_invalidate = true;
        lv_inv_area(refresh_display, &deferred.areas[i]);
        synthetic_invalidate = false;
    }
}

static void arm_refresh_timer(void)
{
    lv_timer_t *timer = lv_display_get_refr_timer(refresh_display);
    /* Arm once until the callback consumes the request, even if it defers. */
    if (!refresh_queued)
    {
        refresh_queued = true;
        lv_timer_ready(timer);
    }
    lv_timer_resume(timer);
}

void epd_refresh_process(void)
{
    if (!refresh_display) return;
    observe_completion();
    select_screen();
    restore_deferred();
#ifdef EPD_DISPLAY_CHUNKS
    if (prepared && prepared_change == CHANGE_STATUS && pending_change >= CHANGE_CONTENT)
        discard_prepared(true);
    submit_prepared();
#endif
    if (epd_refresh_can_prepare())
    {
        redraw_current();
        if (refresh_display->inv_p) arm_refresh_timer();
    }
    schedule_handoff();
}

static void handoff_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    epd_refresh_process();
}

static void refresh_timer_cb(lv_timer_t *timer)
{
    refresh_queued = false;
    /* Recheck before LVGL renders or waits for the preceding draw buffer.
     * Invalidations during layout can rearm a timer inside an allowed frame. */
    if (!epd_refresh_can_prepare())
    {
        lv_timer_pause(timer);
        schedule_handoff();
        return;
    }
    lv_display_refr_timer(timer);
}

void epd_refresh_defer_first_frame(lv_obj_t *screen, bool defer)
{
    if (!refresh_display || !screen) return;
    if (!defer) {
        if (first_frame_screen != screen || !first_frame_waiting) return;
        first_frame_waiting = false;
        epd_refresh_process();
        return;
    }
    if (screen != lv_display_get_screen_active(refresh_display) || first_frame_screen == screen) return;
    first_frame_screen = screen;
    first_frame_started = lv_tick_get();
    first_frame_waiting = true;
    refresh_queued = false;
    lv_timer_pause(lv_display_get_refr_timer(refresh_display));
    schedule_handoff();
}

void epd_refresh_set_locked(bool enabled)
{
    locked = enabled;
    if (!enabled) lock_hold = false;
    if (enabled)
    {
        cancel_animation();
        unlock_settle_cancel();
    }
#ifdef EPD_DISPLAY_CHUNKS
    if (enabled) { discard_prepared(true); l8_burst_reset(); }
#endif
    epd_refresh_update_orientation();
    schedule_handoff();
}

void epd_refresh_set_lock_hold(bool enabled)
{
    lock_hold = enabled;
    if (!enabled && locked && animation_depth > 0u) cancel_animation();
    schedule_handoff();
}

void epd_refresh_set_maintenance(bool enabled)
{
    maintenance = enabled;
    if (enabled)
    {
        interaction = false;
        pipe_aborting = false;
        cancel_animation();
        unlock_settle_cancel();
#ifdef EPD_DISPLAY_CHUNKS
        discard_prepared(true);
        l8_burst_reset();
#endif
    }
    epd_refresh_update_orientation();
    schedule_handoff();
}

void epd_refresh_note_activity(void)
{
    uint32_t now = lv_tick_get();
    last_input_at = now ? now : 1u;
#ifdef EPD_DISPLAY_CHUNKS
    l8_last_input_at = last_input_at;
#endif
}

void epd_refresh_request_interaction(void)
{
    epd_refresh_note_activity();
    first_frame_waiting = false;
    interaction = true;
    schedule_handoff();
}

static void request_full(change_t change)
{
    if (!refresh_display) return;
    select_screen();
    cancel_animation();
    if (change >= CHANGE_FULL) unlock_settle_cancel();
#ifdef EPD_DISPLAY_CHUNKS
    discard_prepared(true);
    l8_burst_pause_crisp();
#endif
    if (pending_change < change) pending_change = change;
    redraw_pending = true;
    ++dirty_generation;
    retry_pending = false;
    schedule_handoff();
}

void epd_refresh_request_full(void) { request_full(CHANGE_FULL); }
void epd_refresh_request_clean_full(void) { request_full(CHANGE_CLEAN_FULL); }

void epd_refresh_request_unlock_fast(void)
{
    if (!refresh_display || locked || maintenance) return;
    select_screen();
    if (!current_screen || pending_change == CHANGE_CLEAN_FULL) return;
    change_t saved = pending_change >= CHANGE_FULL ? pending_change : CHANGE_CONTENT;
    unlock_settle_cancel();
#ifdef EPD_DISPLAY_CHUNKS
    discard_prepared(false);
    l8_burst_pause_crisp();
#endif
    unlock_settle_change = saved;
    unlock_fast_pending = true;
    pending_change = CHANGE_FAST;
    redraw_pending = true;
    ++dirty_generation;
    retry_pending = false;
    schedule_handoff();
}

void epd_refresh_update_orientation(void)
{
#ifdef EPD_DISPLAY_CHUNKS
    if (!prepare_enabled || refresh_display->rendering_in_progress) return;
    lv_display_rotation_t before = lv_display_get_rotation(refresh_display);
    if (!landscape_screen && before == LV_DISPLAY_ROTATION_0) return;
    bool landscape = landscape_screen && lv_screen_active() == landscape_screen &&
        !maintenance && !locked && !ui_shell_modal_visible() && !app_card_prompt_visible();
    lv_display_rotation_t after = landscape ? LV_DISPLAY_ROTATION_270 : LV_DISPLAY_ROTATION_0;
    if (before == after) return;

    lv_draw_wait_for_finish();
    cancel_animation();
    discard_prepared(false);
    l8_burst_reset();
    deferred.count = 0;
    slider_dragging = false;
    slider_a2_used = false;
    slider_obj = NULL;
    slider_pointer = NULL;
    ++page_generation;
    for (lv_indev_t *indev = lv_indev_get_next(NULL); indev; indev = lv_indev_get_next(indev))
        if (lv_indev_get_display(indev) == refresh_display && lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER)
        {
            bool pressed = lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED;
            lv_indev_reset(indev, NULL);
            if (pressed) lv_indev_wait_release(indev);
        }
    lv_display_set_rotation(refresh_display, after);
    request_full(CHANGE_FULL);
#endif
}

bool epd_app_reader_landscape(lv_obj_t *screen, bool enabled)
{
#ifdef EPD_DISPLAY_CHUNKS
    if (enabled)
    {
        if (!prepare_enabled || !screen || screen != lv_screen_active() || !screen_region(screen))
            return false;
        landscape_screen = screen;
    }
    else if (screen == landscape_screen) landscape_screen = NULL;
    epd_refresh_update_orientation();
    return true;
#else
    (void)screen;
    return !enabled;
#endif
}
RTM_EXPORT(epd_app_reader_landscape);

static void page_lifecycle(const screen_t screen, gui_app_msg_type_t message)
{
    lv_obj_t *object = (lv_obj_t *)screen;
    if (message == GUI_APP_MSG_ONSTART || message == GUI_APP_MSG_ONRESUME)
        epd_refresh_update_orientation();
    if (message == GUI_APP_MSG_ONRESUME)
    {
        screen_region(object);
        foreground_screen = object;
        const gui_runing_app_t *app = gui_app_get_actived();
        foreground_app[0] = 0;
        if (app) {
            strncpy(foreground_app, app->id, sizeof(foreground_app) - 1);
            foreground_app[sizeof(foreground_app) - 1] = 0;
        }
        /* A transient screen can resume during a switch without reaching the panel.
         * Always use flashless AUTO/GL across app switches instead of forcing a
         * cross-app FULL refresh. */
        if (object == lv_display_get_screen_active(refresh_display) &&
            submitted_app[0] && foreground_app[0] && strcmp(submitted_app, foreground_app))
            request_full(CHANGE_CONTENT);
        else
            schedule_handoff();
    }
    else if (message == GUI_APP_MSG_ONSTOP)
    {
        forget_screen(object);
    }
}

static void invalidated(lv_event_t *event)
{
    if (synthetic_invalidate)
    {
        synthetic_invalidate = false;
        return;
    }
    /* get_max_row() sends INVALIDATE_AREA to probe block alignment while
     * rendering. Real lv_inv_area() is forbidden in that phase by LVGL. */
    if (refresh_display->rendering_in_progress) return;
    const lv_area_t *area = lv_event_get_param(event);
    if (!area || area->x1 > area->x2 || area->y1 > area->y2) return;
    select_screen();
    ++dirty_generation;
    screen_region_t *region = screen_region(current_screen);
    change_t change = input_area(area) ? CHANGE_INPUT : CHANGE_CONTENT;
    if (change == CHANGE_CONTENT && slider_dragging && slider_obj &&
        lv_obj_is_valid(slider_obj) && lv_obj_is_visible(slider_obj))
    {
        lv_area_t sb;
        lv_obj_get_coords(slider_obj, &sb);
        lv_area_increase(&sb, 16, 16);
        if (area->x1 >= sb.x1 && area->y1 >= sb.y1 &&
            area->x2 <= sb.x2 && area->y2 <= sb.y2)
        {
            change = CHANGE_A2;
            slider_a2_used = true;
        }
    }
    if (status_update_depth ||
        (current_screen == foreground_screen && region && region->has_status &&
        area->x1 >= region->area.x1 && area->y1 >= region->area.y1 &&
         area->x2 <= region->area.x2 && area->y2 <= region->area.y2))
        change = CHANGE_STATUS;
    if (animation_depth > 0u && change < CHANGE_FULL)
    {
        change = CHANGE_A2;
        animation_a2_used = true;
    }
    if (unlock_fast_pending && change < CHANGE_FULL)
        pending_change = CHANGE_FAST;
    else
        pending_change = merge_change(pending_change, change);
}

#ifdef EPD_DISPLAY_CHUNKS
typedef struct
{
    const lv_image_dsc_t *dsc;
    lv_area_t area;
    bool found, obscured;
} l8_bypass_scan_t;

static bool l8_props_zero(lv_obj_t *o, const uint8_t *props, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if (lv_obj_get_style_prop(o, LV_PART_MAIN, (lv_style_prop_t)props[i]).num) return false;
    return true;
}

static bool l8_obj_transparent(lv_obj_t *o)
{
    static const uint8_t props[] = {
        LV_STYLE_BG_OPA, LV_STYLE_BORDER_WIDTH, LV_STYLE_OUTLINE_WIDTH, LV_STYLE_SHADOW_WIDTH
    };
    return lv_obj_get_class(o) == &lv_obj_class && l8_props_zero(o, props, sizeof(props));
}

static bool l8_subtree_obscures(lv_obj_t *root, const lv_area_t *area)
{
    if (!root || lv_obj_has_flag(root, LV_OBJ_FLAG_HIDDEN)) return false;
    uint32_t cnt = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < cnt; ++i)
    {
        lv_obj_t *c = lv_obj_get_child(root, (int32_t)i);
        lv_area_t inter;
        if (!c || lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) continue;
        if (lv_area_intersect(&inter, &c->coords, area) && !l8_obj_transparent(c)) return true;
        if (l8_subtree_obscures(c, area)) return true;
    }
    return false;
}

static void l8_scan_tree(lv_display_t *disp, lv_obj_t *obj, l8_bypass_scan_t *s)
{
    if (!obj || s->obscured || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return;
    if (!s->found && lv_obj_get_class(obj) == &lv_image_class)
    {
        static const uint8_t img_zero[] = {
            LV_STYLE_IMAGE_RECOLOR_OPA, LV_STYLE_RADIUS,
            LV_STYLE_BORDER_WIDTH, LV_STYLE_OUTLINE_WIDTH, LV_STYLE_SHADOW_WIDTH
        };
        const lv_image_t *im = (const lv_image_t *)obj;
        const lv_image_dsc_t *dsc = (const lv_image_dsc_t *)im->src;
        lv_area_t scr = {0, 0,
            lv_display_get_horizontal_resolution(disp) - 1,
            lv_display_get_vertical_resolution(disp) - 1};
        if (dsc && im->src_type == LV_IMAGE_SRC_VARIABLE &&
            dsc->header.cf == LV_COLOR_FORMAT_L8 &&
            !(dsc->header.flags & (LV_IMAGE_FLAGS_COMPRESSED | LV_IMAGE_FLAGS_USER_MASK)) &&
            dsc->data && (uint32_t)dsc->header.w * dsc->header.h >= 200000u &&
            dsc->header.stride >= dsc->header.w &&
            dsc->data_size >= (uint32_t)dsc->header.stride * dsc->header.h &&
            obj->coords.x2 - obj->coords.x1 + 1 == (int32_t)dsc->header.w &&
            obj->coords.y2 - obj->coords.y1 + 1 == (int32_t)dsc->header.h &&
            !im->bitmap_mask_src && im->blend_mode == LV_BLEND_MODE_NORMAL &&
            !im->rotation && im->scale_x == LV_SCALE_NONE && im->scale_y == LV_SCALE_NONE &&
            !im->offset.x && !im->offset.y &&
            lv_obj_get_style_prop(obj, LV_PART_MAIN, LV_STYLE_OPA).num >= LV_OPA_MAX &&
            lv_obj_get_style_prop(obj, LV_PART_MAIN, LV_STYLE_IMAGE_OPA).num >= LV_OPA_MAX &&
            l8_props_zero(obj, img_zero, sizeof(img_zero)) &&
            lv_area_is_in(&obj->coords, &scr, 0))
        {
            bool ok = true;
            for (lv_obj_t *p = obj->parent; p && ok; p = p->parent)
                if (lv_obj_has_flag(p, LV_OBJ_FLAG_HIDDEN) ||
                    lv_obj_get_style_prop(p, LV_PART_MAIN, LV_STYLE_OPA).num < LV_OPA_MAX ||
                    !lv_area_is_in(&obj->coords, &p->coords, 0))
                    ok = false;
            if (ok)
            {
                s->found = true;
                s->dsc = dsc;
                s->area = obj->coords;
                if (l8_subtree_obscures(obj, &s->area)) s->obscured = true;
                return;
            }
        }
    }
    else if (s->found)
    {
        lv_area_t inter;
        if (lv_area_intersect(&inter, &obj->coords, &s->area) && !l8_obj_transparent(obj))
        {
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
            l8_dbg_area = obj->coords;
            l8_dbg_detail = (uint32_t)lv_obj_get_style_prop(obj, LV_PART_MAIN, LV_STYLE_BG_OPA).num;
#endif
            s->obscured = true;
            return;
        }
    }
    uint32_t cnt = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < cnt && !s->obscured; ++i)
        l8_scan_tree(disp, lv_obj_get_child(obj, (int32_t)i), s);
}

static bool l8_find_bypass(lv_display_t *display, l8_bypass_scan_t *s)
{
    if (!display || !display->act_scr) return false;
    lv_display_rotation_t rot = lv_display_get_rotation(display);
    if (rot != LV_DISPLAY_ROTATION_0 && rot != LV_DISPLAY_ROTATION_270) return false;
    l8_scan_tree(display, display->act_scr, s);
    return s->found && !s->obscured &&
           !l8_subtree_obscures(display->top_layer, &s->area) &&
           !l8_subtree_obscures(display->sys_layer, &s->area);
}

static void l8_crisp_timer_cb(lv_timer_t *timer)
{
    lv_timer_pause(timer);
    l8_crisp_armed = false;
    if (!l8_pending_crisp || locked || maintenance || !refresh_display ||
        current_screen != l8_burst_screen ||
        lv_display_get_screen_active(refresh_display) != current_screen ||
        ui_shell_modal_visible() || app_card_prompt_visible())
    {
        if (l8_pending_crisp) ++l8_stat_crisp_cancelled;
        l8_pending_crisp = false;
        return;
    }
    if (!epd_refresh_idle() || animation_depth > 0u || slider_pipe_active ||
        !lv_display_is_invalidation_enabled(refresh_display))
    {
        ++l8_stat_crisp_retry;
        l8_arm_crisp_timer(L8_CRISP_RETRY_MS);
        return;
    }
    if (l8_last_input_at)
    {
        uint32_t since_input = lv_tick_elaps(l8_last_input_at);
        if (since_input < L8_CRISP_SETTLE_MS)
        {
            ++l8_stat_crisp_deferred;
            l8_arm_crisp_timer(L8_CRISP_SETTLE_MS - since_input);
            return;
        }
    }
    l8_bypass_scan_t s = {0};
    if (!l8_find_bypass(refresh_display, &s))
    {
        ++l8_stat_crisp_cancelled;
        l8_pending_crisp = false;
        return;
    }
    ++l8_stat_crisp_fired;
    l8_crisp_settling = true;
    const lv_area_t settle_area = {0, s.area.y1,
        lv_display_get_horizontal_resolution(refresh_display) - 1,
        lv_display_get_vertical_resolution(refresh_display) - 1};
    lv_inv_area(refresh_display, &settle_area);
    if (refresh_display->inv_p && epd_refresh_can_prepare()) arm_refresh_timer();
    schedule_handoff();
}

/* Bypass LVGL composition for large unobscured L8 images (e.g. reader body). */
static void try_prepare_l8_bypass(lv_display_t *display)
{
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    ++l8_dbg_calls;
#endif
    if (!prepare_enabled || !frame.allowed || !display || !display->act_scr ||
        display->prev_scr || (epd_display_pipe_active() && pipe_wanted()) || animation_depth > 0u ||
        slider_pipe_active ||
        (display->render_mode != LV_DISPLAY_RENDER_MODE_PARTIAL &&
         display->render_mode != LV_DISPLAY_RENDER_MODE_DIRECT) ||
        !display->inv_p || !epd_display_can_prepare())
    {
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
        l8_dbg_reject = 1u;
        l8_dbg_detail = (!prepare_enabled ? 1u : 0u) | (!frame.allowed ? 2u : 0u) |
            (display && display->prev_scr ? 4u : 0u) | (animation_depth ? 8u : 0u) |
            (display && !display->inv_p ? 16u : 0u) | (!epd_display_can_prepare() ? 32u : 0u);
#endif
        return;
    }
    lv_display_rotation_t rot = lv_display_get_rotation(display);
    l8_bypass_scan_t s = {0};
    if (!l8_find_bypass(display, &s))
    {
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
        if (!s.found) { l8_dbg_reject = 3u; l8_dbg_detail = (uint32_t)rot; }
        else if (s.obscured) { l8_dbg_reject = 4u; }
        else if (l8_subtree_obscures(display->top_layer, &s.area)) { l8_dbg_reject = 5u; l8_dbg_area = s.area; }
        else { l8_dbg_reject = 6u; l8_dbg_area = s.area; }
#endif
        return;
    }

    lv_area_t out[LV_INV_BUF_SIZE], hits[LV_INV_BUF_SIZE];
    uint16_t out_p = 0, hit_p = 0;
    for (uint16_t i = 0; i < display->inv_p; ++i)
    {
        if (display->inv_area_joined[i]) continue;
        const lv_area_t *a = &display->inv_areas[i];
        lv_area_t inter;
        if (lv_area_intersect(&inter, a, &s.area))
        {
            hits[hit_p++] = inter;
            lv_area_t r[4];
            uint16_t n = 0;
            if (inter.y1 > a->y1) r[n++] = (lv_area_t){a->x1, a->y1, a->x2, inter.y1 - 1};
            if (inter.y2 < a->y2) r[n++] = (lv_area_t){a->x1, inter.y2 + 1, a->x2, a->y2};
            if (inter.x1 > a->x1) r[n++] = (lv_area_t){a->x1, inter.y1, inter.x1 - 1, inter.y2};
            if (inter.x2 < a->x2) r[n++] = (lv_area_t){inter.x2 + 1, inter.y1, a->x2, inter.y2};
            if (out_p + n > LV_INV_BUF_SIZE) return;
            for (uint16_t k = 0; k < n; ++k) out[out_p++] = r[k];
        }
        else
        {
            if (out_p >= LV_INV_BUF_SIZE) return;
            out[out_p++] = *a;
        }
    }
    if (!hit_p)
    {
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
        l8_dbg_reject = 7u;
        l8_dbg_area = s.area;
#endif
        return;
    }
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    ++l8_dbg_hits;
    l8_dbg_reject = 0u;
    l8_dbg_detail = (uint32_t)out_p;
    l8_dbg_area = s.area;
#endif

    if (frame.first_chunk)
    {
        frame.first_chunk = false;
        frame.page_generation = page_generation;
        frame.dirty_generation = dirty_generation;
        frame.change = pending_change;
        frame.piped = false;
        pending_change = CHANGE_NONE;
        unlock_frame_fast = unlock_fast_pending && frame.change == CHANGE_FAST;
        unlock_fast_pending = false;
        unlock_frame_settle = unlock_settling && frame.change >= CHANGE_CONTENT;
        unlock_settling = false;
    }

    if (frame.change == CHANGE_CONTENT && !locked && !maintenance &&
        !ui_shell_modal_visible() && !app_card_prompt_visible())
    {
        bool is_crisp = l8_crisp_settling || unlock_frame_settle;
        l8_crisp_settling = false;
        if (l8_crisp_timer) lv_timer_pause(l8_crisp_timer);
        l8_crisp_armed = false;
        if (is_crisp)
        {
            l8_frame_flags = L8_FLAG_CRISP;
            l8_pending_crisp = false;
        }
        else
        {
            /* Keep L8 reader page turns on crisp 16-gray GL16_FAST instead of
             * downgrading rapid turns to binary DU_FAST + delayed crisp settle,
             * which caused fast_polish (18B/18W) to flash the previous page's
             * text back in solid black 1.15s after the turn had completed. */
            l8_burst_screen = current_screen;
            l8_frame_flags = L8_FLAG_TURN;
        }
    }
    else if (frame.change >= CHANGE_FULL)
        l8_burst_pause_crisp();

    bool direct = epd_display_can_direct() && epd_refresh_update_due();
    uint32_t stride = s.dsc->header.stride;
    for (uint16_t i = 0; i < hit_p; ++i)
    {
        const lv_area_t *c = &hits[i];
        const uint8_t *src = s.dsc->data +
            (uint32_t)(c->y1 - s.area.y1) * stride + (uint32_t)(c->x1 - s.area.x1);
        if (direct)
        {
            if (rot == LV_DISPLAY_ROTATION_270)
                epd_display_direct_l8_landscape(src, stride,
                    (uint16_t)c->x1, (uint16_t)c->y1, (uint16_t)c->x2, (uint16_t)c->y2);
            else
                epd_display_direct_l8_portrait(src, stride,
                    (uint16_t)c->x1, (uint16_t)c->y1, (uint16_t)c->x2, (uint16_t)c->y2);
        }
        else if (rot == LV_DISPLAY_ROTATION_270)
            epd_display_prepare_l8_landscape(src, stride,
                (uint16_t)c->x1, (uint16_t)c->y1, (uint16_t)c->x2, (uint16_t)c->y2);
        else
            epd_display_prepare_l8_portrait(src, stride,
                (uint16_t)c->x1, (uint16_t)c->y1, (uint16_t)c->x2, (uint16_t)c->y2);
    }

    memcpy(display->inv_areas, out, out_p * sizeof(lv_area_t));
    memset(display->inv_area_joined, 0, out_p);
    display->inv_p = out_p;

    if (out_p == 0)
    {
        if (frame.page_generation != page_generation)
            epd_display_discard_prepared();
        else
        {
            prepared = true;
            prepared_change = frame.change;
            prepared_generation = frame.dirty_generation;
            prepared_interaction = frame.interaction;
            l8_prepared_flags = l8_frame_flags;
            unlock_prepared_fast = unlock_frame_fast;
            unlock_prepared_settle = unlock_frame_settle;
            unlock_frame_fast = false;
            unlock_frame_settle = false;
            submit_prepared();
        }
    }
}
#endif

static void unlock_settle_timer_cb(lv_timer_t *timer)
{
    lv_timer_pause(timer);
    if (!unlock_settle_pending || locked || maintenance || !refresh_display ||
        current_screen != unlock_settle_screen ||
        lv_display_get_screen_active(refresh_display) != current_screen ||
        ui_shell_modal_visible() || app_card_prompt_visible())
    {
        unlock_settle_pending = false;
        unlock_settle_screen = NULL;
        return;
    }
    if (!epd_refresh_idle() || animation_depth > 0u || slider_pipe_active ||
        !lv_display_is_invalidation_enabled(refresh_display))
    {
        lv_timer_set_period(timer, UNLOCK_SETTLE_RETRY_MS);
        lv_timer_reset(timer);
        lv_timer_resume(timer);
        return;
    }
    if (last_input_at)
    {
        uint32_t since_input = lv_tick_elaps(last_input_at);
        if (since_input < UNLOCK_SETTLE_DELAY_MS)
        {
            uint32_t remain = UNLOCK_SETTLE_DELAY_MS - since_input;
            lv_timer_set_period(timer, remain ? remain : 1u);
            lv_timer_reset(timer);
            lv_timer_resume(timer);
            return;
        }
    }
    unlock_settle_pending = false;
    unlock_settle_screen = NULL;
    unlock_settling = true;
    pending_change = merge_change(pending_change, unlock_settle_change);
    unlock_settle_change = CHANGE_CONTENT;
    redraw_pending = true;
    epd_refresh_process();
}

static void display_event(lv_event_t *event)
{
    switch (lv_event_get_code(event))
    {
    case LV_EVENT_REFR_REQUEST:
        /* An eligible invalidation needs no handoff tick before rendering.
         * refresh_timer_cb rechecks the gates if state changes meanwhile. */
        if (epd_refresh_can_prepare()) arm_refresh_timer();
        else lv_timer_pause(lv_display_get_refr_timer(refresh_display));
        schedule_handoff();
        break;
    case LV_EVENT_REFR_START:
        /* A synchronous lv_refr_now also consumes an armed timer request. */
        refresh_queued = false;
        observe_completion();
        select_screen();
        restore_deferred();
        frame.allowed = epd_refresh_can_prepare();
        frame.interaction = interaction;
        frame.first_chunk = true;
        frame.piped = false;
#ifdef EPD_DISPLAY_CHUNKS
        l8_frame_flags = 0;
#endif
        if (frame.allowed) redraw_current();
        break;
    case LV_EVENT_RENDER_START:
#ifdef EPD_DISPLAY_CHUNKS
        try_prepare_l8_bypass(refresh_display);
#endif
        break;
    case LV_EVENT_REFR_READY:
        /* LVGL has cleared the just-rendered list. Requeue only the regions
         * whose chunks were discarded, including top/sys layer changes. */
        select_screen();
        restore_deferred();
        observe_completion();
        schedule_handoff();
        break;
    case LV_EVENT_FLUSH_WAIT_FINISH:
        observe_completion();
        schedule_handoff();
        break;
    default:
        break;
    }
}

static void display_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    bool last = lv_display_flush_is_last(display);
#ifdef EPD_DISPLAY_CHUNKS
    bool first = frame.first_chunk;
#endif
    if (frame.first_chunk)
    {
        /* Layout and RENDER_START handlers can still invalidate real content.
         * Snapshot after those handlers, before the first actual chunk. */
        frame.first_chunk = false;
        frame.page_generation = page_generation;
        frame.dirty_generation = dirty_generation;
        frame.change = pending_change;
        frame.piped = false;
        pending_change = CHANGE_NONE;
        if (!frame.allowed)
        {
            deferred.page_generation = page_generation;
            deferred.count = 0;
            for (uint16_t i = 0; i < display->inv_p; ++i)
                if (!display->inv_area_joined[i])
                    deferred.areas[deferred.count++] = display->inv_areas[i];
        }
        else
        {
            unlock_frame_fast = unlock_fast_pending && frame.change == CHANGE_FAST;
            unlock_fast_pending = false;
            unlock_frame_settle = unlock_settling && frame.change >= CHANGE_CONTENT;
            unlock_settling = false;
#ifdef EPD_DISPLAY_CHUNKS
            if (prepare_enabled)
            {
                if (pipe_wanted() && !epd_display_pipe_active() &&
                    frame.change < CHANGE_FULL)
                    (void)try_start_pipe(true);
                frame.piped = pipe_wanted() && epd_display_pipe_active();
                if (frame.piped)
                {
                    if (animation_depth > 0u) animation_pipe_used = true;
                    if (slider_dragging)
                    {
                        slider_submitted = true;
                        slider_submitted_at = lv_tick_get();
                        slider_a2_used = true;
                    }
                }
            }
#endif
        }
    }
    if (!frame.allowed)
    {
        if (frame.page_generation == page_generation)
        {
            pending_change = merge_change(pending_change, frame.change);
        }
#if defined(DRV_EPIC_NEW_API) && defined(EPD_DISPLAY_CHUNKS)
        if (rl_band_enabled)
            render_list_discard_main_frame();
#endif
        /* Nothing was sent: release each LVGL chunk exactly once, including
         * the last chunk. Never retain a draw buffer or touch the mode queue. */
        lv_display_flush_ready(display);
        return;
    }
#ifdef EPD_DISPLAY_CHUNKS
    if (prepare_enabled)
    {
        bool piped = frame.piped;
#if defined(DRV_EPIC_NEW_API)
        if (render_list_get_current_frame_handle() != NULL)
        {
            rl_frame_rot = lv_display_get_rotation(display);
            rl_frame_piped = piped;
            ++rl_inflight;
            if (render_list_submit_main_frame_area(area) != 0)
                --rl_inflight;
        }
        lv_display_flush_ready(display);
        if (last)
        {
            while (rl_inflight > 0u)
            {
                rt_err_t wait_err = rt_sem_take(&rl_done_sem, rt_tick_from_millisecond(5000));
                RT_ASSERT(wait_err == RT_EOK);
                (void)wait_err;
                --rl_inflight;
            }
            lv_draw_epic_release_deferred_resources();
            if (piped)
            {
                epd_display_pipe_commit();
                ++submission;
            }
            else if (frame.page_generation != page_generation)
                epd_display_discard_prepared();
            else
            {
                if (!l8_frame_flags && frame.change >= CHANGE_CONTENT)
                {
                    l8_bypass_scan_t s = {0};
                    if (frame.change >= CHANGE_FULL || !l8_find_bypass(display, &s))
                        l8_burst_pause_crisp();
                }
                prepared = true;
                prepared_change = frame.change;
                prepared_generation = frame.dirty_generation;
                prepared_interaction = frame.interaction;
                l8_prepared_flags = l8_frame_flags;
                unlock_prepared_fast = unlock_frame_fast;
                unlock_prepared_settle = unlock_frame_settle;
                unlock_frame_fast = false;
                unlock_frame_settle = false;
                submit_prepared();
            }
        }
        return;
#else
        const lv_layer_t *layer = display->layer_head;
        uint32_t stride = layer->draw_buf->header.stride;
        unsigned x = area->x1 - display->offset_x - layer->buf_area.x1;
        unsigned y = area->y1 - display->offset_y - layer->buf_area.y1;
        const uint8_t *source = pixels + y * stride + x;
        if (piped)
        {
            if (lv_display_get_rotation(display) == LV_DISPLAY_ROTATION_270)
                epd_display_pipe_l8_landscape(source, stride, area->x1, area->y1, area->x2, area->y2);
            else
                epd_display_pipe_l8_portrait(source, stride, area->x1, area->y1, area->x2, area->y2);
            lv_display_flush_ready(display);
            if (last)
            {
                epd_display_pipe_commit();
                ++submission;
            }
            return;
        }
        if (lv_display_get_rotation(display) == LV_DISPLAY_ROTATION_270)
            epd_display_prepare_l8_landscape(source, stride, area->x1, area->y1, area->x2, area->y2);
        else
            epd_display_prepare_l8_portrait(source, stride, area->x1, area->y1, area->x2, area->y2);
        lv_display_flush_ready(display);
        if (last && frame.page_generation != page_generation)
            epd_display_discard_prepared();
        else if (last)
        {
            if (!l8_frame_flags && frame.change >= CHANGE_CONTENT)
            {
                l8_bypass_scan_t s = {0};
                if (frame.change >= CHANGE_FULL || !l8_find_bypass(display, &s))
                    l8_burst_pause_crisp();
            }
            prepared = true;
            prepared_change = frame.change;
            prepared_generation = frame.dirty_generation;
            prepared_interaction = frame.interaction;
            l8_prepared_flags = l8_frame_flags;
            unlock_prepared_fast = unlock_frame_fast;
            unlock_prepared_settle = unlock_frame_settle;
            unlock_frame_fast = false;
            unlock_frame_settle = false;
            submit_prepared();
        }
        return;
#endif
    }
#endif
    if (last)
    {
        epd_wave_submit_frame(draw_mode(frame.change));
        record_submission(frame.interaction, frame.dirty_generation, frame.change);
        unlock_submitted_fast = unlock_frame_fast;
        unlock_frame_fast = false;
        unlock_frame_settle = false;
    }
#ifdef EPD_DISPLAY_CHUNKS
    epd_display_queue_chunk(pixels, display->layer_head->draw_buf->header.stride,
                            first, last);
#endif
    lcd_flush(display, area, pixels);
    if (last) observe_completion();
}

void epd_refresh_init(void)
{
    if (refresh_display) return;
#ifdef EPD_DISPLAY_CHUNKS
    submitted_lut = NULL;
#endif
    lv_display_t *display = lv_display_get_default();
    if (!display || !display->flush_cb) return;
    handoff_timer = lv_timer_create(handoff_timer_cb, 1, NULL);
    if (!handoff_timer) return;
    lv_timer_pause(handoff_timer);
    unlock_settle_timer = lv_timer_create(unlock_settle_timer_cb, UNLOCK_SETTLE_DELAY_MS, NULL);
    if (unlock_settle_timer) lv_timer_pause(unlock_settle_timer);
#ifdef EPD_DISPLAY_CHUNKS
    l8_crisp_timer = lv_timer_create(l8_crisp_timer_cb, L8_CRISP_SETTLE_MS, NULL);
    if (l8_crisp_timer) lv_timer_pause(l8_crisp_timer);
#endif
#ifdef EPD_LCD_COMPLETION_EVENT
    lcd_completion_dev = rt_device_find("lcd");
#endif
    refresh_display = display;
    lv_color_format_t cf = lv_display_get_color_format(display);
    uint32_t hor = (uint32_t)lv_display_get_original_horizontal_resolution(display);
    uint32_t ver = (uint32_t)lv_display_get_original_vertical_resolution(display);
    uint32_t full_bytes = lv_draw_buf_width_to_stride(hor, cf) * ver;
    if (full_bytes > 0u && display->buf_1 && display->buf_1->data_size >= full_bytes &&
        (!display->buf_2 || display->buf_2->data_size >= full_bytes))
    {
        display->stride_is_auto = 1;
        lv_display_set_render_mode(display, LV_DISPLAY_RENDER_MODE_DIRECT);
    }
#ifdef EPD_DISPLAY_CHUNKS
    if (lv_display_get_color_format(display) == LV_COLOR_FORMAT_L8)
        prepare_enabled = epd_display_prepare_init();
#if defined(DRV_EPIC_NEW_API)
    if (prepare_enabled)
    {
        rt_sem_init(&rl_done_sem, "epd_rl", 0, RT_IPC_FLAG_FIFO);
        rl_inflight = 0;
        rl_band_enabled = true;
        lv_lcd_set_render_band_cb(epd_rl_band_cb);
    }
#endif
#endif
    for (lv_indev_t *indev = lv_indev_get_next(NULL); indev; indev = lv_indev_get_next(indev))
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER && lv_indev_get_display(indev) == display)
            lv_indev_add_event_cb(indev, pointer_event, LV_EVENT_ALL, NULL);
    /* LVGL has no getter for its installed callback. Use the same private
     * display interface as this SDK's lv_lcd.c, preserving its wait callback,
     * driver data and asynchronous hardware completion path. */
    lcd_flush = display->flush_cb;
    lv_display_set_flush_cb(display, display_flush);
    lv_timer_set_cb(lv_display_get_refr_timer(display), refresh_timer_cb);
    lv_timer_set_period(lv_display_get_refr_timer(display), 100);
    app_schedule_set_anim_hook(page_lifecycle);
    lv_display_add_event_cb(display, invalidated,
        (lv_event_code_t)(LV_EVENT_INVALIDATE_AREA | LV_EVENT_PREPROCESS), NULL);
    lv_display_add_event_cb(display, display_event, LV_EVENT_REFR_REQUEST, NULL);
    lv_display_add_event_cb(display, display_event, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(display, display_event, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(display, display_event, LV_EVENT_FLUSH_WAIT_FINISH, NULL);
    lv_display_add_event_cb(display, display_event, LV_EVENT_REFR_READY, NULL);
}

#if defined(EPD_DISPLAY_CHUNKS) && defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static void epd_l8_stats(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "reset"))
    {
        l8_stat_du_turns = l8_stat_gl_turns = 0;
        l8_stat_crisp_armed = l8_stat_crisp_fired = l8_stat_crisp_done = 0;
        l8_stat_crisp_deferred = l8_stat_crisp_retry = l8_stat_crisp_cancelled = 0;
        l8_dbg_calls = l8_dbg_hits = l8_dbg_reject = l8_dbg_detail = 0;
    }
    rt_kprintf("epd_l8 du=%lu gl=%lu armed=%lu fired=%lu done=%lu deferred=%lu retry=%lu cancelled=%lu pending=%u armed_now=%u paused=%u\n",
               (unsigned long)l8_stat_du_turns, (unsigned long)l8_stat_gl_turns,
               (unsigned long)l8_stat_crisp_armed, (unsigned long)l8_stat_crisp_fired,
               (unsigned long)l8_stat_crisp_done, (unsigned long)l8_stat_crisp_deferred,
               (unsigned long)l8_stat_crisp_retry, (unsigned long)l8_stat_crisp_cancelled,
               (unsigned)l8_pending_crisp, (unsigned)l8_crisp_armed,
               (unsigned)(l8_crisp_timer ? lv_timer_get_paused(l8_crisp_timer) : 1u));
    rt_kprintf("epd_l8_dbg calls=%lu hits=%lu rej=%lu detail=%lu area=(%ld,%ld,%ld,%ld)\n",
               (unsigned long)l8_dbg_calls, (unsigned long)l8_dbg_hits,
               (unsigned long)l8_dbg_reject, (unsigned long)l8_dbg_detail,
               (long)l8_dbg_area.x1, (long)l8_dbg_area.y1,
               (long)l8_dbg_area.x2, (long)l8_dbg_area.y2);
}
MSH_CMD_EXPORT(epd_l8_stats, read or reset L8 burst and crisp settle counters);
#endif
