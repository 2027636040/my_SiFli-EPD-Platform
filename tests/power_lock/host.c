/* SPDX-License-Identifier: Apache-2.0 */
#include "sleep_guard.h"
#include "epd_power_policy.h"
#include "platform/epd_lock_internal.h"
#include "epd_lock.h"
#include "ui_model.h"
#include "lvgl.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                              \
    do                                                                           \
    {                                                                            \
        if (!(cond))                                                             \
        {                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            exit(1);                                                             \
        }                                                                        \
    } while (0)

/* ---- Deterministic host stubs for sleep_guard.c & epd_lock.c ---- */
static uint32_t host_tick = 100;
static unsigned irq_depth;
static unsigned power_notifies;
static bool host_power_transitioning;
static bool host_storage_changing;
static uint32_t host_catalog_rev = 1;
static uint32_t host_volume_rev = 1;
static bool host_frontlight_locked;
static bool host_refresh_locked;
static unsigned host_refresh_full;
static unsigned host_refresh_interaction;
static unsigned host_refresh_unlock_fast;
static unsigned host_refresh_process_calls;
static unsigned host_shell_prepare_calls;
static unsigned host_nav_cancels;
static unsigned host_lv_activity_triggers;

static bool host_builtin_prepare_ok = true;
static bool host_builtin_ready_ok = true;
static unsigned host_builtin_cancels;
static int host_current_page = 0; /* 0 = HOME, 1 = UI_PAGE_LOCK */
static bool host_custom_available = true;
static char host_available_app[16] = "board";
static char host_active_app[16];
static bool host_intent_run_ok = true;
static bool host_custom_activates = true;
static bool host_exit_ok = true;
static char host_last_intent_key[32];
static char host_last_intent_val[32];

/* Simulated single-record storage for /flash/system/lockscreen.bin */
static bool saved_record_valid;
static uint32_t saved_record_magic;
static uint32_t saved_record_version;
static uint8_t saved_record_data[64];
static size_t saved_record_size;
static bool fail_record_save;

int rt_hw_interrupt_disable(void) { return (int)irq_depth++; }
void rt_hw_interrupt_enable(int level) { CHECK(irq_depth > 0 && (int)(irq_depth - 1) == level); --irq_depth; }
uint32_t rt_tick_get(void) { return host_tick; }

void epd_power_notify(void) { ++power_notifies; }
bool epd_power_transitioning(void) { return host_power_transitioning; }

bool storage_changing(void) { return host_storage_changing; }
uint32_t storage_revision(void) { return host_volume_rev; }

bool storage_record_load(const char *path, uint32_t magic, uint32_t version, void *out, size_t size)
{
    (void)path;
    if (!saved_record_valid || saved_record_magic != magic ||
        saved_record_version != version || saved_record_size != size)
        return false;
    memcpy(out, saved_record_data, size);
    return true;
}

bool storage_record_save(const char *path, uint32_t magic, uint32_t version, const void *data, size_t size)
{
    (void)path;
    if (fail_record_save || size > sizeof(saved_record_data)) return false;
    saved_record_valid = true;
    saved_record_magic = magic;
    saved_record_version = version;
    saved_record_size = size;
    memcpy(saved_record_data, data, size);
    return true;
}

bool app_catalog_lockscreen_available(const char *id)
{
    return host_custom_available && id && strcmp(id, host_available_app) == 0;
}
uint32_t app_catalog_revision(void) { return host_catalog_rev; }

void ui_navigation_cancel(void) { ++host_nav_cancels; }
bool ui_navigation_open(int page_id)
{
    if (!host_builtin_ready_ok) return false;
    host_current_page = page_id;
    return true;
}
int launcher_current_page(void) { return host_current_page; }
void ui_shell_prepare_lock(void) { ++host_shell_prepare_calls; }
void frontlight_set_locked(bool locked) { host_frontlight_locked = locked; }
void epd_refresh_set_locked(bool locked) { host_refresh_locked = locked; }
void epd_refresh_request_interaction(void) { ++host_refresh_interaction; }
void epd_refresh_request_full(void) { ++host_refresh_full; }
void epd_refresh_request_unlock_fast(void) { ++host_refresh_unlock_fast; }
void epd_refresh_process(void) { ++host_refresh_process_calls; }
void lv_display_trigger_activity(lv_display_t *disp) { (void)disp; ++host_lv_activity_triggers; }

bool epd_lock_builtin_prepare(void) { return host_builtin_prepare_ok; }
void epd_lock_builtin_cancel(void) { ++host_builtin_cancels; }
bool epd_lock_builtin_ready(void) { return host_builtin_ready_ok && host_current_page == UI_PAGE_LOCK; }

struct host_intent
{
    char app[16];
};
typedef struct host_intent *intent_t;
static struct host_intent intent_storage;

intent_t intent_init(const char *app_id)
{
    snprintf(intent_storage.app, sizeof(intent_storage.app), "%s", app_id ? app_id : "");
    return &intent_storage;
}
int intent_set_string(intent_t intent, const char *k, const char *v)
{
    (void)intent;
    snprintf(host_last_intent_key, sizeof(host_last_intent_key), "%s", k);
    snprintf(host_last_intent_val, sizeof(host_last_intent_val), "%s", v);
    return 0;
}
int intent_runapp(intent_t intent)
{
    if (!host_intent_run_ok) return -1;
    if (host_custom_activates)
        snprintf(host_active_app, sizeof(host_active_app), "%s", intent->app);
    return 0;
}
void intent_deinit(intent_t intent) { (void)intent; }
bool gui_app_is_actived(const char *app_id)
{
    return app_id && app_id[0] && strcmp(host_active_app, app_id) == 0;
}
void gui_app_exec_now(void) {}
int gui_app_exit(const char *app_id)
{
    if (!host_exit_ok) return -1;
    if (app_id && strcmp(host_active_app, app_id) == 0) host_active_app[0] = 0;
    return 0;
}
int gui_app_goback(void)
{
    if (!host_exit_ok) return -1;
    host_current_page = 0;
    return 0;
}

static void test_sleep_guard_full_lifecycle(void)
{
    sleep_guard_snapshot_t snap = {0};
    sleep_guard_snapshot(&snap);
    CHECK(snap.state == SLEEP_GUARD_AWAKE && snap.held_count == 0 && snap.draining_count == 0);

    /* NULL safety */
    CHECK(!sleep_guard_acquire(NULL));
    CHECK(!sleep_guard_acquire_drain(NULL));
    sleep_guard_release(NULL);

    /* 1. Normal acquire blocks prepare; release allows prepare -> commit -> SLEEPING */
    sleep_guard_owner_t audio = { .id = "music.play" };
    unsigned notifies_before = power_notifies;
    host_tick = 200;
    CHECK(sleep_guard_acquire(&audio));
    CHECK(power_notifies == notifies_before + 1);
    /* Idempotent double acquire does not double-count */
    CHECK(sleep_guard_acquire(&audio));
    sleep_guard_snapshot(&snap);
    CHECK(snap.held_count == 1 && snap.draining_count == 0 && snap.changed_tick == 200);
    CHECK(!sleep_guard_prepare());
    CHECK(!sleep_guard_commit());

    /* Holders enumeration & truncation */
    sleep_guard_owner_t anon = { .id = NULL };
    CHECK(sleep_guard_acquire(&anon));
    char ids[1][SLEEP_GUARD_ID_MAX];
    size_t total = sleep_guard_holders(ids, 1, &snap);
    CHECK(total == 2 && snap.held_count == 2);
    CHECK(strcmp(ids[0], "platform") == 0); /* LIFO head is anon -> "platform" */
    CHECK(sleep_guard_holders(NULL, 0, NULL) == 2);

    sleep_guard_release(&anon);
    sleep_guard_release(&audio);
    sleep_guard_release(&audio); /* idempotent */
    sleep_guard_snapshot(&snap);
    CHECK(snap.held_count == 0 && snap.draining_count == 0);

    /* 2. Prepare -> drain allowed without cancelling PREPARING, but blocks commit */
    CHECK(sleep_guard_prepare());
    sleep_guard_snapshot(&snap);
    CHECK(snap.state == SLEEP_GUARD_PREPARING);

    sleep_guard_owner_t batch = { .id = "font.batch" };
    CHECK(sleep_guard_acquire_drain(&batch));
    sleep_guard_snapshot(&snap);
    CHECK(snap.state == SLEEP_GUARD_PREPARING && snap.held_count == 1 && snap.draining_count == 1);
    CHECK(!sleep_guard_commit());

    /* Upgrading draining owner to normal cancels PREPARING back to AWAKE */
    CHECK(sleep_guard_acquire(&batch));
    sleep_guard_snapshot(&snap);
    CHECK(snap.state == SLEEP_GUARD_AWAKE && snap.held_count == 1 && snap.draining_count == 0);
    sleep_guard_release(&batch);

    /* 3. Drain release in PREPARING notifies power coordinator and unblocks commit */
    CHECK(sleep_guard_prepare());
    CHECK(sleep_guard_acquire_drain(&batch));
    notifies_before = power_notifies;
    sleep_guard_release(&batch);
    CHECK(power_notifies == notifies_before + 1);
    CHECK(sleep_guard_commit());
    sleep_guard_snapshot(&snap);
    CHECK(snap.state == SLEEP_GUARD_SLEEPING && snap.held_count == 0);

    /* 4. Committed SLEEPING rejects BOTH normal and drain acquires until cancel */
    CHECK(!sleep_guard_acquire(&audio));
    CHECK(!sleep_guard_acquire_drain(&batch));
    CHECK(!sleep_guard_prepare());
    CHECK(!sleep_guard_commit());

    sleep_guard_cancel();
    sleep_guard_snapshot(&snap);
    CHECK(snap.state == SLEEP_GUARD_AWAKE && snap.held_count == 0);
    CHECK(sleep_guard_acquire(&audio));
    sleep_guard_release(&audio);
    CHECK(irq_depth == 0);
    puts("PASS sleep_guard full state machine (AWAKE/PREPARING/SLEEPING/drain/upgrade/holders)");
}

static void test_power_policy(void)
{
    epd_power_policy_t p = {0};

    /* Disabled timeout (0) or ineligible never fires */
    CHECK(!epd_power_policy_update(&p, 1000, true, 1, 0));
    CHECK(epd_power_policy_delay(&p, 1000) == UINT32_MAX);
    CHECK(!epd_power_policy_update(&p, 1000, false, 1, 5000));
    CHECK(epd_power_policy_delay(&p, 1000) == UINT32_MAX);

    /* Normal countdown */
    CHECK(!epd_power_policy_update(&p, 1000, true, 1, 5000));
    CHECK(epd_power_policy_delay(&p, 1000) == 5000);
    CHECK(epd_power_policy_delay(&p, 4000) == 2000);
    CHECK(!epd_power_policy_update(&p, 5999, true, 1, 5000));
    CHECK(epd_power_policy_delay(&p, 5999) == 1);
    CHECK(epd_power_policy_update(&p, 6000, true, 1, 5000));
    CHECK(epd_power_policy_delay(&p, 6500) == 0);

    /* Revision change (e.g. last sleep guard released) restarts a full interval */
    CHECK(!epd_power_policy_update(&p, 6500, true, 2, 5000));
    CHECK(epd_power_policy_delay(&p, 6500) == 5000);
    CHECK(!epd_power_policy_update(&p, 11499, true, 2, 5000));
    CHECK(epd_power_policy_update(&p, 11500, true, 2, 5000));

    /* Activity resets countdown */
    epd_power_policy_activity(&p, 11500);
    CHECK(epd_power_policy_delay(&p, 12000) == 4500);

    /* Failed transition suppresses retries for same timeout until activity or timeout change */
    epd_power_policy_fail(&p, 5000);
    CHECK(epd_power_policy_delay(&p, 20000) == UINT32_MAX);
    CHECK(!epd_power_policy_update(&p, 30000, true, 3, 5000));
    /* Changing timeout clears failed state */
    CHECK(!epd_power_policy_update(&p, 30000, true, 3, 10000));
    CHECK(epd_power_policy_delay(&p, 30000) == 10000);
    /* Activity also clears failed state */
    epd_power_policy_fail(&p, 10000);
    epd_power_policy_activity(&p, 40000);
    CHECK(!epd_power_policy_update(&p, 40000, true, 4, 10000));
    CHECK(epd_power_policy_update(&p, 50000, true, 4, 10000));

    /* uint32_t monotonic wraparound across UINT32_MAX */
    epd_power_policy_t wrap = {0};
    uint32_t t0 = UINT32_MAX - 100u;
    CHECK(!epd_power_policy_update(&wrap, t0, true, 1, 300));
    CHECK(epd_power_policy_delay(&wrap, t0 + 150u) == 150u);
    CHECK(!epd_power_policy_update(&wrap, t0 + 299u, true, 1, 300));
    CHECK(epd_power_policy_update(&wrap, t0 + 300u, true, 1, 300));
    puts("PASS epd_power_policy (countdown, revision reset, fail suppression, activity, wraparound)");
}

static void test_epd_lock(void)
{
    /* 1. Default empty selection (built-in) & validation */
    CHECK(strcmp(epd_lock_selected(), "") == 0);
    CHECK(!epd_lock_active());
    CHECK(!epd_lock_select(NULL));
    CHECK(!epd_lock_select("Board"));      /* uppercase rejected */
    CHECK(!epd_lock_select("../x"));       /* traversal rejected */
    CHECK(!epd_lock_select("toolongid"));  /* >= RT_NAME_MAX (8) rejected */
    CHECK(!epd_lock_select("unknown"));    /* unavailable in catalog */

    /* Save failure does not mutate selection */
    fail_record_save = true;
    CHECK(!epd_lock_select("board"));
    CHECK(strcmp(epd_lock_selected(), "") == 0);
    fail_record_save = false;

    /* Valid custom selection persists */
    CHECK(epd_lock_select("board"));
    CHECK(strcmp(epd_lock_selected(), "board") == 0);
    CHECK(saved_record_valid);

    /* 2. Storage handoff blocks lock entry */
    host_storage_changing = true;
    CHECK(!epd_lock_enter());
    CHECK(!epd_lock_active());
    host_storage_changing = false;

    /* 3. Enter custom lockscreen app via intent */
    CHECK(epd_lock_enter());
    CHECK(epd_lock_active());
    CHECK(host_frontlight_locked && host_refresh_locked);
    CHECK(strcmp(host_active_app, "board") == 0);
    CHECK(strcmp(host_last_intent_key, "lockscreen") == 0 && strcmp(host_last_intent_val, "1") == 0);

    /* 4. Catalog update making custom app unavailable falls back to built-in lock page */
    _Static_assert(UI_PAGE_LOCK == 5 && UI_PAGE_LOCK != UI_PAGE_FILES && UI_PAGE_LOCK != UI_PAGE_HOME,
                   "production UI_PAGE_LOCK enum must match ui_model.h");
    host_custom_available = false;
    ++host_catalog_rev;
    epd_lock_process();
    CHECK(epd_lock_active());
    CHECK(host_active_app[0] == 0);
    CHECK(host_current_page == UI_PAGE_LOCK);

    /* 5. Unlock blocked during power transition, succeeds once settled */
    host_power_transitioning = true;
    CHECK(!epd_lock_unlock());
    host_power_transitioning = false;
    CHECK(epd_lock_unlock());
    unsigned fast_before = host_refresh_unlock_fast;
    epd_lock_process();
    CHECK(!epd_lock_active());
    CHECK(!host_frontlight_locked && !host_refresh_locked);
    CHECK(host_refresh_unlock_fast == fast_before);
    CHECK(host_current_page == UI_PAGE_HOME);

    /* 6. Built-in lock prepare failure rolls back frontlight & refresh lock flags */
    CHECK(epd_lock_select(""));
    host_builtin_prepare_ok = false;
    CHECK(!epd_lock_enter());
    CHECK(!epd_lock_active());
    CHECK(!host_frontlight_locked && !host_refresh_locked);
    host_builtin_prepare_ok = true;

    /* 7. Built-in lock -> external removal of lock page re-enters built-in lock */
    CHECK(epd_lock_enter());
    CHECK(epd_lock_active() && host_current_page == UI_PAGE_LOCK);
    host_current_page = UI_PAGE_FILES; /* simulated teardown to non-lock page */
    epd_lock_process();
    CHECK(host_current_page == UI_PAGE_LOCK);
    CHECK(epd_lock_unlock());
    epd_lock_process();
    CHECK(!epd_lock_active());
    puts("PASS epd_lock (selection validation, custom app intent, catalog fallback, rollback, unlock)");
}

int main(void)
{
    test_sleep_guard_full_lifecycle();
    test_power_policy();
    test_epd_lock();
    return 0;
}
