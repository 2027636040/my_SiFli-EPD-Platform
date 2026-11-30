/* SPDX-License-Identifier: Apache-2.0
 * Minimal standalone Managed AI + Speech TTS Summary template.
 *
 * Demonstrates:
 *  - Background service ownership (epd_app_background) with clean cancellation
 *  - Platform-managed AI authorization (epd_ai_select_service, zero keys in app)
 *  - Request budget pre-check (epd_ai_request_measure) & streaming epd_ai_perform
 *  - Coalesced UI refresh via epd_service_ui_request (revision-checked, no UI calls on worker)
 *  - Publishing the generated summary to the Board dashboard (epd_service_publish_summary)
 *  - Bounded Speech TTS playback with mandatory EPD_SPEECH_EVENT_TERMINAL draining
 *  - Dynamic UI scale & locale re-layout via EPD_SERVICE_UI_SETTINGS
 */
#include <rtthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "gui_app_fwk.h"
#include "lvgl.h"
#include "platform/epd_app.h"
#include "epd_app_profile.h"
#include "platform/epd_ai.h"
#include "platform/epd_speech.h"
#include "services/app_service.h"
#include "platform/epd_ui_scale.h"
#include "platform/epd_locale.h"
#include "platform/epd_i18n.h"

EPD_APP_DEFINE("aisum");
MODULE_INIT_DEF(NULL)
MODULE_CLEANUP_DEF(NULL)

#define SUMMARY_CAP 1024u

static const char SAMPLE_ARTICLE[] =
    "SiFli-EPD-Platform separates hardware drivers, ACPU compute components, "
    "and dynamically installed HCPU .sap applications. Developers build .sap "
    "packages offline with epd-app-sdk and push them to devices over Portal or TF.";

typedef enum
{
    AISUM_STATUS_IDLE = 0,
    AISUM_STATUS_RUNNING,
    AISUM_STATUS_NO_AI,
    AISUM_STATUS_DONE,
    AISUM_STATUS_CANCELLED,
    AISUM_STATUS_NO_TTS,
    AISUM_STATUS_SPEAKING,
    AISUM_STATUS_TTS_DONE,
    AISUM_STATUS_CUSTOM
} aisum_status_kind_t;

typedef struct
{
    rt_mutex_t lock;
    epd_service_t *service;
    epd_ai_cancel_t cancel;
    bool run_requested;
    bool busy;
    uint32_t revision;
    uint32_t rendered_revision;
    epd_ai_error_t last_ai_error;
    aisum_status_kind_t status_kind;
    char status[128];
    char summary[SUMMARY_CAP];
    size_t summary_len;
    epd_speech_session_t tts_session;
    bool tts_active;
    bool tts_draining;
} aisum_state_t;

typedef struct
{
    lv_obj_t *screen;
    lv_obj_t *back;
    lv_obj_t *title_label;
    lv_obj_t *run_btn;
    lv_obj_t *speak_btn;
    lv_obj_t *auth_btn;
    lv_obj_t *status_label;
    lv_obj_t *body_label;
    uint32_t scale_revision;
    uint32_t locale_revision;
} aisum_page_t;

static aisum_state_t *volatile g_state;
static aisum_page_t *g_page;

static size_t utf8_fit_len(const char *src, size_t len, size_t max_bytes)
{
    if (!src || !len || !max_bytes) return 0u;
    size_t n = len < max_bytes ? len : max_bytes;
    if (n == len) return n;
    /* Back up past any trailing continuation bytes (10xxxxxx) and incomplete lead byte. */
    size_t lead = n;
    while (lead > 0u && (((uint8_t)src[lead]) & 0xC0u) == 0x80u) --lead;
    if (lead < n)
    {
        uint8_t c = (uint8_t)src[lead];
        size_t need = (c < 0x80u) ? 1u :
                      ((c & 0xE0u) == 0xC0u) ? 2u :
                      ((c & 0xF0u) == 0xE0u) ? 3u :
                      ((c & 0xF8u) == 0xF0u) ? 4u : 1u;
        if (lead + need > n) return lead;
    }
    return n;
}

static aisum_state_t *ensure_state(void)
{
    aisum_state_t *existing = g_state;
    if (existing) return existing;

    aisum_state_t *s = epd_app_alloc(sizeof(*s), EPD_APP_PSRAM);
    if (!s) return NULL;
    memset(s, 0, sizeof(*s));
    s->lock = rt_mutex_create("aisum", RT_IPC_FLAG_PRIO);
    if (!s->lock)
    {
        epd_app_free(s);
        return NULL;
    }
    epd_ai_cancel_init(&s->cancel);

    rt_enter_critical();
    if (!g_state)
    {
        g_state = s;
        existing = s;
        s = NULL;
    }
    else
    {
        existing = g_state;
    }
    rt_exit_critical();

    if (s)
    {
        rt_mutex_delete(s->lock);
        epd_app_free(s);
    }
    return existing;
}

static void destroy_state_on_stop(void)
{
    rt_enter_critical();
    aisum_state_t *s = g_state;
    g_state = NULL;
    rt_exit_critical();
    if (!s) return;
    if (s->lock) rt_mutex_delete(s->lock);
    epd_app_free(s);
}

static void state_set_status_kind_locked(aisum_state_t *s, aisum_status_kind_t kind)
{
    s->status_kind = kind;
    s->status[0] = '\0';
    ++s->revision;
}

static void state_set_custom_status_locked(aisum_state_t *s, const char *text)
{
    s->status_kind = AISUM_STATUS_CUSTOM;
    snprintf(s->status, sizeof(s->status), "%s", text ? text : "");
    ++s->revision;
}

static const char *status_text_ui(const aisum_state_t *s)
{
    switch (s->status_kind)
    {
    case AISUM_STATUS_RUNNING: return epd_get_str(aisum_running);
    case AISUM_STATUS_NO_AI: return epd_get_str(aisum_no_ai);
    case AISUM_STATUS_DONE: return epd_get_str(aisum_done);
    case AISUM_STATUS_CANCELLED: return epd_get_str(aisum_cancelled);
    case AISUM_STATUS_NO_TTS: return epd_get_str(aisum_no_tts);
    case AISUM_STATUS_SPEAKING: return epd_get_str(aisum_speaking);
    case AISUM_STATUS_TTS_DONE: return epd_get_str(aisum_tts_done);
    case AISUM_STATUS_CUSTOM: return s->status[0] ? s->status : epd_get_str(aisum_idle);
    case AISUM_STATUS_IDLE:
    default: return epd_get_str(aisum_idle);
    }
}

static void on_service_stop(void *context)
{
    aisum_state_t *s = context;
    if (s) epd_ai_cancel(&s->cancel);
}

static bool on_ai_event(const epd_ai_event_t *event, void *user)
{
    aisum_state_t *s = user;
    if (!s || !event) return false;
    epd_service_t *svc = NULL;
    if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) != RT_EOK) return true;
    svc = s->service;
    if (!svc || epd_service_cancelled(svc))
    {
        rt_mutex_release(s->lock);
        return false;
    }
    if (event->kind == EPD_AI_EVENT_TEXT && event->text && event->text_size)
    {
        size_t space = (SUMMARY_CAP - 1u) > s->summary_len ? (SUMMARY_CAP - 1u - s->summary_len) : 0u;
        size_t copy = utf8_fit_len(event->text, event->text_size, space);
        if (copy)
        {
            memcpy(s->summary + s->summary_len, event->text, copy);
            s->summary_len += copy;
            s->summary[s->summary_len] = '\0';
            ++s->revision;
        }
    }
    rt_mutex_release(s->lock);
    epd_service_ui_request(svc, 150u);
    return true;
}

static const epd_ai_profile_t *pick_ai_profile(const epd_ai_profile_t *profiles, size_t count)
{
    const epd_ai_profile_t *fallback = NULL;
    for (size_t i = 0; i < count; ++i)
    {
        if (!profiles[i].enabled || !profiles[i].model_count) continue;
        if (profiles[i].is_default) return &profiles[i];
        if (!fallback) fallback = &profiles[i];
    }
    return fallback;
}

static void run_ai_summary(aisum_state_t *s, epd_service_t *service)
{
    epd_ai_profile_t profiles[EPD_AI_MAX_PROFILES];
    size_t count = 0;
    epd_ai_error_t err = epd_ai_profile_list(service, profiles, EPD_AI_MAX_PROFILES, &count);
    const epd_ai_profile_t *chosen = (err == EPD_AI_OK && count) ? pick_ai_profile(profiles, count) : NULL;
    if (!chosen)
    {
        if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
        {
            s->last_ai_error = err == EPD_AI_OK ? EPD_AI_UNAUTHORIZED : err;
            state_set_status_kind_locked(s, AISUM_STATUS_NO_AI);
            rt_mutex_release(s->lock);
        }
        return;
    }

    epd_ai_message_t msg = {
        .kind = EPD_AI_USER,
        .text = SAMPLE_ARTICLE,
        .text_size = sizeof(SAMPLE_ARTICLE) - 1u,
    };
    epd_ai_request_t req;
    memset(&req, 0, sizeof(req));
    req.struct_size = sizeof(req);
    req.version = EPD_AI_VERSION;
    req.profile_id = chosen->id;
    req.model = chosen->models[0].id;
    req.instructions = "Summarize the passage in 2 concise sentences.";
    req.messages = &msg;
    req.message_count = 1u;
    req.max_output_tokens = 256u;
    req.stream = true;
    req.format = EPD_AI_FORMAT_TEXT;

    size_t encoded_size = 0;
    err = epd_ai_request_measure(service, &req, 0u, &encoded_size);
    if (err != EPD_AI_OK)
    {
        if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
        {
            char msg_buf[128];
            s->last_ai_error = err;
            snprintf(msg_buf, sizeof(msg_buf), "AI measure: %s", epd_ai_error_name(err));
            state_set_custom_status_locked(s, msg_buf);
            rt_mutex_release(s->lock);
        }
        return;
    }

    if (epd_service_cancelled(service))
    {
        if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
        {
            s->last_ai_error = EPD_AI_CANCELLED;
            state_set_status_kind_locked(s, AISUM_STATUS_CANCELLED);
            rt_mutex_release(s->lock);
        }
        return;
    }

    epd_ai_result_t result;
    memset(&result, 0, sizeof(result));
    result.struct_size = sizeof(result);
    result.version = EPD_AI_VERSION;

    err = epd_ai_perform(service, &req, &s->cancel, on_ai_event, s, &result);

    char publish_copy[SUMMARY_CAP];
    bool should_publish = false;
    if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
    {
        s->last_ai_error = err;
        if (err == EPD_AI_OK)
        {
            if (!s->summary_len && result.text && result.text_size)
            {
                size_t copy = utf8_fit_len(result.text, result.text_size, SUMMARY_CAP - 1u);
                memcpy(s->summary, result.text, copy);
                s->summary_len = copy;
                s->summary[copy] = '\0';
            }
            state_set_status_kind_locked(s, AISUM_STATUS_DONE);
            if (s->summary_len)
            {
                memcpy(publish_copy, s->summary, s->summary_len + 1u);
                should_publish = true;
            }
        }
        else if (err == EPD_AI_CANCELLED)
        {
            state_set_status_kind_locked(s, AISUM_STATUS_CANCELLED);
        }
        else
        {
            char msg_buf[128];
            snprintf(msg_buf, sizeof(msg_buf), "AI: %s", epd_ai_error_name(err));
            state_set_custom_status_locked(s, msg_buf);
        }
        rt_mutex_release(s->lock);
    }
    epd_ai_result_clear(&result);
    if (should_publish) epd_service_publish_summary(service, publish_copy);
}

static void worker_run(epd_service_t *service)
{
    aisum_state_t *s = ensure_state();
    if (!s) return;
    if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
    {
        s->service = service;
        rt_mutex_release(s->lock);
    }
    epd_service_on_stop(service, on_service_stop, s);

    while (!epd_service_cancelled(service))
    {
        bool start = false;
        if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
        {
            if (s->run_requested && !s->busy)
            {
                s->run_requested = false;
                s->busy = true;
                epd_ai_cancel_init(&s->cancel);
                s->summary_len = 0;
                s->summary[0] = '\0';
                state_set_status_kind_locked(s, AISUM_STATUS_RUNNING);
                start = true;
            }
            rt_mutex_release(s->lock);
        }
        if (start)
        {
            epd_service_ui_request(service, 0u);
            if (epd_service_sleep_acquire(service))
            {
                run_ai_summary(s, service);
                epd_service_sleep_release(service);
            }
            else if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
            {
                state_set_custom_status_locked(s, "Sleep lock unavailable");
                rt_mutex_release(s->lock);
            }
            if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
            {
                s->busy = false;
                ++s->revision;
                rt_mutex_release(s->lock);
            }
            epd_service_ui_request(service, 0u);
            continue;
        }
        uint32_t ev = epd_service_wait(service, RT_TICK_PER_SECOND);
        if (ev & EPD_SERVICE_STOP) break;
    }

    epd_service_on_stop(service, NULL, NULL);
    bool stop_tts = false;
    epd_speech_session_t tts_session = 0;
    if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
    {
        if (s->tts_active || s->tts_draining)
        {
            stop_tts = true;
            tts_session = s->tts_session;
            s->tts_active = false;
            s->tts_draining = false;
        }
        s->service = NULL;
        rt_mutex_release(s->lock);
    }
    if (stop_tts) epd_speech_stop(service, tts_session);
}

static void poll_tts_events(aisum_state_t *s, epd_service_t *svc)
{
    if (!s || !svc || (!s->tts_active && !s->tts_draining)) return;
    epd_speech_event_t ev;
    while (epd_speech_poll(svc, &ev) == EPD_SPEECH_OK)
    {
        if (ev.kind == EPD_SPEECH_EVENT_TERMINAL)
        {
            bool was_active = s->tts_active;
            s->tts_active = false;
            s->tts_draining = false;
            if (was_active)
            {
                if (ev.snapshot.error == EPD_SPEECH_OK)
                    state_set_status_kind_locked(s, AISUM_STATUS_TTS_DONE);
                else
                {
                    char msg_buf[128];
                    snprintf(msg_buf, sizeof(msg_buf), "TTS: %s", epd_speech_error_name(ev.snapshot.error));
                    state_set_custom_status_locked(s, msg_buf);
                }
            }
            else
            {
                ++s->revision;
            }
        }
        epd_speech_event_release(&ev);
    }
}

static void layout_page(aisum_page_t *p)
{
    lv_area_t area;
    epd_ui_content_area(p->screen, &area);
    int w = area.x2 - area.x1 + 1;
    int m = area.x1;
    int gap = epd_ui_px(16);
    int hdr = epd_ui_touch(64);
    const lv_font_t *tf = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *bf = epd_app_font_role(EPD_FONT_BODY);

    lv_obj_set_style_text_font(p->screen, bf, 0);
    epd_app_back_button_layout(p->back, epd_ui_px(24), epd_ui_px(81) + tf->line_height / 2);
    int title_x = m + epd_ui_touch(60) + gap;
    lv_obj_set_pos(p->title_label, title_x, epd_ui_px(81));
    lv_obj_set_size(p->title_label, area.x2 + 1 - title_x, lv_font_get_line_height(tf) + gap);
    lv_obj_set_style_text_font(p->title_label, tf, 0);
    lv_label_set_long_mode(p->title_label, LV_LABEL_LONG_DOT);

    int bw = (w - gap) / 2;
    int bh = epd_ui_touch(72);
    int y = area.y1 + epd_ui_px(12);
    lv_obj_set_pos(p->run_btn, m, y);
    lv_obj_set_size(p->run_btn, bw, bh);
    lv_obj_set_pos(p->speak_btn, m + bw + gap, y);
    lv_obj_set_size(p->speak_btn, bw, bh);
    y += bh + gap;
    lv_obj_set_pos(p->auth_btn, m, y);
    lv_obj_set_size(p->auth_btn, w, bh);
    y += bh + epd_ui_px(24);

    lv_obj_t *btns[] = {p->run_btn, p->speak_btn, p->auth_btn};
    for (unsigned i = 0; i < 3u; ++i)
    {
        lv_obj_t *lbl = lv_obj_get_child(btns[i], 0);
        if (lbl) { lv_obj_set_style_text_font(lbl, bf, 0); lv_obj_center(lbl); }
    }

    int status_h = LV_MAX(epd_ui_px(72), lv_font_get_line_height(bf) * 2 + epd_ui_px(12));
    lv_obj_set_pos(p->status_label, m, y);
    lv_obj_set_size(p->status_label, w, status_h);
    lv_obj_set_style_text_font(p->status_label, bf, 0);
    y += status_h + gap;

    lv_obj_set_pos(p->body_label, m, y);
    lv_obj_set_size(p->body_label, w, LV_MAX(hdr, area.y2 + 1 - y));
    lv_obj_set_style_text_font(p->body_label, bf, 0);

    p->scale_revision = epd_ui_scale_revision();
}

static void refresh_ui(void)
{
    aisum_state_t *s = g_state;
    aisum_page_t *p = g_page;
    if (!s || !p || !p->screen) return;

    if (rt_mutex_take(s->lock, rt_tick_from_millisecond(20)) != RT_EOK)
    {
        rt_enter_critical();
        epd_service_t *retry_svc = s->service;
        rt_exit_critical();
        if (retry_svc) epd_service_ui_request(retry_svc, 50u);
        return;
    }

    epd_service_t *svc = s->service;
    poll_tts_events(s, svc);

    bool locale_changed = p->locale_revision != epd_locale_revision();
    bool scale_changed = p->scale_revision != epd_ui_scale_revision();
    if (locale_changed || scale_changed) layout_page(p);

    bool need_retry = false;
    if (locale_changed || s->rendered_revision != s->revision)
    {
        bool ok = true;
        ok &= epd_app_text(p->title_label, epd_get_str(aisum_title));
        ok &= epd_app_text(lv_obj_get_child(p->run_btn, 0),
                           s->busy ? epd_get_str(aisum_cancel) : epd_get_str(aisum_run));
        ok &= epd_app_text(lv_obj_get_child(p->speak_btn, 0),
                           s->tts_active ? epd_get_str(aisum_stop_speak) : epd_get_str(aisum_speak));
        ok &= epd_app_text(lv_obj_get_child(p->auth_btn, 0), epd_get_str(aisum_auth));
        ok &= epd_app_text(p->status_label, status_text_ui(s));
        ok &= epd_app_text(p->body_label, s->summary_len ? s->summary : SAMPLE_ARTICLE);
        if (ok)
        {
            s->rendered_revision = s->revision;
            p->locale_revision = epd_locale_revision();
        }
        else
        {
            need_retry = true;
        }
    }
    bool keep_polling = s->tts_active || s->tts_draining;
    rt_mutex_release(s->lock);

    if (svc && (keep_polling || need_retry))
        epd_service_ui_request(svc, need_retry ? 50u : 250u);
}

static void on_ui_settings_changed(uint32_t events, void *context)
{
    (void)events;
    (void)context;
    refresh_ui();
}

static bool ui_process(epd_service_t *service, bool stopping)
{
    (void)service;
    if (stopping)
    {
        destroy_state_on_stop();
        return true;
    }
    refresh_ui();
    return false;
}

const epd_background_t epd_app_background = {
    .run = worker_run,
    .stack_size = 12288u,
    .priority = 24u,
    .network = true,
    .ui_process = ui_process,
};

static void on_back(lv_event_t *e) { (void)e; gui_app_goback(); }

static void on_authorize(lv_event_t *e)
{
    (void)e;
    aisum_state_t *s = g_state;
    if (!s) return;
    epd_service_t *svc = NULL;
    if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
    {
        svc = s->service;
        rt_mutex_release(s->lock);
    }
    if (svc) epd_ai_select_service(svc);
}

static void on_summarize(lv_event_t *e)
{
    (void)e;
    aisum_state_t *s = g_state;
    if (!s) return;
    epd_service_t *svc = NULL;
    bool wake = false;
    if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
    {
        svc = s->service;
        if (svc)
        {
            if (s->busy) epd_ai_cancel(&s->cancel);
            else { s->run_requested = true; wake = true; }
        }
        rt_mutex_release(s->lock);
    }
    if (wake && svc) epd_service_wake(svc);
    refresh_ui();
}

static void on_speak(lv_event_t *e)
{
    (void)e;
    aisum_state_t *s = g_state;
    if (!s) return;
    if (rt_mutex_take(s->lock, RT_TICK_PER_SECOND) != RT_EOK) return;
    epd_service_t *svc = s->service;
    if (!svc)
    {
        rt_mutex_release(s->lock);
        return;
    }

    if (s->tts_active)
    {
        epd_speech_session_t session = s->tts_session;
        s->tts_active = false;
        /* Keep polling until EPD_SPEECH_EVENT_TERMINAL is consumed so TTS releases busy. */
        s->tts_draining = true;
        state_set_status_kind_locked(s, AISUM_STATUS_TTS_DONE);
        rt_mutex_release(s->lock);
        epd_speech_stop(svc, session);
        refresh_ui();
        epd_service_ui_request(svc, 100u);
        return;
    }
    if (s->tts_draining)
    {
        rt_mutex_release(s->lock);
        refresh_ui();
        return;
    }

    epd_speech_capability_t cap = {0};
    if (epd_speech_capability(EPD_SPEECH_TTS, &cap) != EPD_SPEECH_OK || !cap.configured || cap.busy)
    {
        state_set_status_kind_locked(s, AISUM_STATUS_NO_TTS);
        rt_mutex_release(s->lock);
        refresh_ui();
        return;
    }

    char text_copy[SUMMARY_CAP];
    size_t len = s->summary_len ? s->summary_len : (sizeof(SAMPLE_ARTICLE) - 1u);
    memcpy(text_copy, s->summary_len ? s->summary : SAMPLE_ARTICLE, len);
    text_copy[len] = '\0';

    epd_speech_request_t req = {
        .struct_size = sizeof(req),
        .version = EPD_SPEECH_VERSION,
        .language = EPD_SPEECH_ZH_EN,
        .background = false,
    };
    snprintf(req.title, sizeof(req.title), "%s", epd_get_str(aisum_title));

    epd_speech_session_t session = 0;
    epd_speech_error_t err = epd_speech_start(svc, EPD_SPEECH_TTS, &req, &session);
    if (err == EPD_SPEECH_OK)
    {
        int accepted = epd_speech_append(svc, session, text_copy, len);
        if (accepted == (int)len && epd_speech_finish(svc, session) == EPD_SPEECH_OK)
        {
            s->tts_session = session;
            s->tts_active = true;
            s->tts_draining = false;
            state_set_status_kind_locked(s, AISUM_STATUS_SPEAKING);
        }
        else
        {
            s->tts_session = session;
            s->tts_active = false;
            s->tts_draining = true;
            state_set_status_kind_locked(s, AISUM_STATUS_NO_TTS);
            rt_mutex_release(s->lock);
            epd_speech_stop(svc, session);
            refresh_ui();
            epd_service_ui_request(svc, 100u);
            return;
        }
    }
    else
    {
        char msg_buf[128];
        snprintf(msg_buf, sizeof(msg_buf), "TTS: %s", epd_speech_error_name(err));
        state_set_custom_status_locked(s, msg_buf);
    }
    rt_mutex_release(s->lock);
    refresh_ui();
    epd_service_ui_request(svc, 250u);
}

static void page_message(gui_app_msg_type_t type, void *parameter)
{
    (void)parameter;
    aisum_page_t *p = gui_app_this_page_memory();
    switch (type)
    {
    case GUI_APP_MSG_ONSTART:
    {
        memset(p, 0, sizeof(*p));
        aisum_state_t *s = ensure_state();
        gui_app_close_anim();
        lv_obj_t *screen = lv_screen_active();
        lv_obj_remove_style_all(screen);
        lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_color(screen, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(screen, lv_color_black(), 0);

        p->screen = screen;
        epd_app_header(screen);
        epd_app_input_group(screen);
        p->back = epd_app_back_button_cb(screen, on_back, NULL);
        epd_app_input_back(screen, p->back);

        p->title_label = epd_app_label(screen, epd_get_str(aisum_title), 0, 0, 1, epd_app_font_role(EPD_FONT_TITLE));
        p->run_btn = epd_app_button(screen, 0, 0, 1, 1, epd_get_str(aisum_run), on_summarize, NULL);
        p->speak_btn = epd_app_button(screen, 0, 0, 1, 1, epd_get_str(aisum_speak), on_speak, NULL);
        p->auth_btn = epd_app_button(screen, 0, 0, 1, 1, epd_get_str(aisum_auth), on_authorize, NULL);

        p->status_label = epd_app_label(screen, epd_get_str(aisum_idle), 0, 0, 1, epd_app_font());
        lv_label_set_long_mode(p->status_label, LV_LABEL_LONG_WRAP);
        p->body_label = epd_app_label(screen, SAMPLE_ARTICLE, 0, 0, 1, epd_app_font());
        lv_label_set_long_mode(p->body_label, LV_LABEL_LONG_WRAP);

        layout_page(p);
        epd_app_ui_listen(screen, EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY,
                          on_ui_settings_changed, p);

        g_page = p;
        if (s && rt_mutex_take(s->lock, RT_TICK_PER_SECOND) == RT_EOK)
        {
            s->rendered_revision = s->revision - 1u;
            rt_mutex_release(s->lock);
        }
        refresh_ui();
        break;
    }
    case GUI_APP_MSG_ONRESUME:
        refresh_ui();
        break;
    case GUI_APP_MSG_ONSTOP:
        if (p->screen) epd_app_ui_listen(p->screen, 0, NULL, NULL);
        g_page = NULL;
        p->screen = NULL;
        break;
    default: break;
    }
}

int app_main(intent_t intent)
{
    (void)intent;
    return gui_app_regist_msg_handler_ext("aisum", page_message, NULL, sizeof(aisum_page_t));
}
