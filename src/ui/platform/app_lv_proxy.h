/*
 * SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef APP_LV_PROXY_H
#define APP_LV_PROXY_H

#include "epd_memory_manager.h"
#include <stdbool.h>
#ifndef INSTALL_PERF_HOST_H
#include <lvgl.h>
#endif

/* Teardown entry point used by module and page lifecycles (no LVGL types required). */
void app_lv_proxy_cancel_owner(epd_memory_owner_t owner);

#ifdef LVGL_H
/* Owner/tree predicates implemented in app_memory_context.c (or host test stub). */
bool app_lv_owner_matches(epd_memory_owner_t owner, epd_memory_owner_t root);
bool app_lv_same_app(epd_memory_owner_t a, epd_memory_owner_t b);
bool app_lv_owner_is_open(epd_memory_owner_t owner);
epd_memory_owner_t app_lv_owner_of_obj(const lv_obj_t *obj);
bool app_lv_caller_owns_obj(epd_memory_owner_t caller, const lv_obj_t *obj);
lv_obj_t *app_lv_page_screen_for_owner(epd_memory_owner_t owner);
lv_obj_t *app_lv_page_overlay_for_owner(epd_memory_owner_t owner, bool create);
void app_lv_page_destroy_overlays_for_owner(epd_memory_owner_t owner);

/* Proxy entry point used by host UI builders. */
lv_event_dsc_t *app_lv_proxy_obj_add_event_cb(lv_obj_t *obj, lv_event_cb_t cb,
                                              lv_event_code_t filter, void *user_data);

#ifdef EPD_LV_PROXY_HOST
/* Direct proxy symbols exposed for host unit tests without RTMSymTab. */
lv_obj_t *epd_lv_proxy_layer_top(void);
lv_obj_t *epd_lv_proxy_display_get_layer_top(lv_display_t *disp);
lv_obj_t *epd_lv_proxy_screen_active(void);
lv_obj_t *epd_lv_proxy_display_get_screen_active(lv_display_t *disp);
lv_obj_t *epd_lv_proxy_obj_create(lv_obj_t *parent);
void epd_lv_proxy_obj_set_parent(lv_obj_t *obj, lv_obj_t *parent);
lv_event_dsc_t *epd_lv_proxy_obj_add_event_cb(lv_obj_t *obj, lv_event_cb_t cb,
                                              lv_event_code_t filter, void *user_data);
uint32_t epd_lv_proxy_obj_remove_event_cb(lv_obj_t *obj, lv_event_cb_t cb);
uint32_t epd_lv_proxy_obj_remove_event_cb_with_user_data(lv_obj_t *obj, lv_event_cb_t cb, void *user_data);
bool epd_lv_proxy_obj_remove_event(lv_obj_t *obj, uint32_t index);
bool epd_lv_proxy_obj_remove_event_dsc(lv_obj_t *obj, lv_event_dsc_t *dsc);
void *epd_lv_proxy_event_get_user_data(lv_event_t *e);
void epd_lv_proxy_display_add_event_cb(lv_display_t *disp, lv_event_cb_t cb,
                                       lv_event_code_t filter, void *user_data);
uint32_t epd_lv_proxy_display_remove_event_cb_with_user_data(lv_display_t *disp, lv_event_cb_t cb, void *user_data);
lv_timer_t *epd_lv_proxy_timer_create(lv_timer_cb_t cb, uint32_t period, void *user_data);
void epd_lv_proxy_timer_delete(lv_timer_t *timer);
void epd_lv_proxy_timer_set_cb(lv_timer_t *timer, lv_timer_cb_t cb);
void *epd_lv_proxy_timer_get_user_data(lv_timer_t *timer);
void epd_lv_proxy_timer_set_repeat_count(lv_timer_t *timer, int32_t repeat_count);
lv_result_t epd_lv_proxy_async_call(lv_async_cb_t async_xcb, void *user_data);
lv_result_t epd_lv_proxy_async_call_cancel(lv_async_cb_t async_xcb, void *user_data);
lv_anim_t *epd_lv_proxy_anim_start(const lv_anim_t *a);
bool epd_lv_proxy_anim_delete(void *var, lv_anim_exec_xcb_t exec_cb);
lv_anim_t *epd_lv_proxy_anim_get(void *var, lv_anim_exec_xcb_t exec_cb);
void epd_lv_proxy_anim_set_user_data(lv_anim_t *a, void *user_data);
void *epd_lv_proxy_anim_get_user_data(const lv_anim_t *a);
lv_anim_timeline_t *epd_lv_proxy_anim_timeline_create(void);
void epd_lv_proxy_anim_timeline_delete(lv_anim_timeline_t *at);
void epd_lv_proxy_anim_timeline_add(lv_anim_timeline_t *at, uint32_t start_time, const lv_anim_t *a);
lv_group_t *epd_lv_proxy_group_create(void);
void epd_lv_proxy_group_delete(lv_group_t *group);
void epd_lv_proxy_group_set_focus_cb(lv_group_t *group, lv_group_focus_cb_t focus_cb);
void epd_lv_proxy_group_set_edge_cb(lv_group_t *group, lv_group_edge_cb_t edge_cb);
void app_lv_proxy_reset_for_test(void);
void app_lv_proxy_stats_for_test(unsigned *scopes, unsigned *events, unsigned *timers,
                                 unsigned *anims, unsigned *timelines, unsigned *groups,
                                 unsigned *asyncs);
#endif /* EPD_LV_PROXY_HOST */
#endif /* LVGL_H */

#endif
