/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_STORE_SERVICE_H
#define EPD_STORE_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "store_model.h"
#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    STORE_ACT_IDLE = 0,
    STORE_ACT_REFRESHING,
    STORE_ACT_DOWNLOADING,
    STORE_ACT_VERIFYING,
    STORE_ACT_INSTALLING,
    STORE_ACT_UNINSTALLING,
} store_activity_t;

typedef struct
{
    char app_id[EPD_PKG_ID_MAX];
    char app_name[EPD_PKG_NAME_MAX];
    bool is_uninstall;
    storage_volume_t target_volume;
    store_app_t app_snapshot;
} store_task_t;

typedef struct
{
    store_activity_t activity;
    char app_id[EPD_PKG_ID_MAX];
    char app_name[EPD_PKG_NAME_MAX];
    uint64_t done_bytes;
    uint64_t total_bytes;
    char phase[EPD_PKG_PHASE_MAX];
    unsigned queue_count;
    char queued_ids[STORE_QUEUE_MAX][EPD_PKG_ID_MAX];
    bool refreshing;
    bool online;
    char last_error[128];
    uint32_t catalog_rev;
    uint32_t status_rev;
    uint32_t icon_rev;
    uint32_t toast_rev;
    char toast_text[128];
} store_status_t;

/* Lifecycle (called by module_init / module_cleanup / app_main) */
bool store_service_init(void);
void store_service_deinit(void);
bool store_service_ready(void);
void store_service_ensure_started(void);

/* UI thread queries & actions */
bool store_service_get_catalog(store_catalog_t *out);
void store_service_get_status(store_status_t *out);
bool store_service_is_queued_or_active(const char *app_id);

void store_service_request_refresh(bool force_ignore_etag);
void store_service_request_clear_cache(void);
bool store_service_enqueue_install(const store_app_t *app, storage_volume_t target_volume);
unsigned store_service_enqueue_update_all(void);
bool store_service_enqueue_uninstall(const char *app_id, const char *app_name, storage_volume_t volume);
bool store_service_cancel_task(const char *app_id);

/* Hint which app IDs are visible on the current UI page for lazy icon prefetch */
void store_service_want_icons(const char ids[][EPD_PKG_ID_MAX], unsigned count);

/* UI callback hook installed by store_ui.c */
void store_service_set_ui_notify(void (*notify)(void));

extern const epd_background_t epd_app_background;

#ifdef __cplusplus
}
#endif

#endif
