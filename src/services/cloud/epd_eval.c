/* SPDX-License-Identifier: Apache-2.0 */
#include "epd_eval.h"
#include "epd_device_id.h"
#include "epd_json.h"
#include "epd_memory.h"
#include "epd_memory_manager.h"
#include "storage.h"
#include "mem_section.h"
#include <cJSON.h>
#include <rtthread.h>
#include <rtm.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#define EVAL_CREDS_PATH "/flash/system/eval_creds.bin"
#define EVAL_PREFS_PATH "/flash/system/eval_prefs.json"
#define EVAL_SALT       "epd-eval-creds-v1"
#define EVAL_MAX_JSON   (12u * 1024u)

typedef struct
{
    uint32_t ai_count;
    epd_eval_ai_profile_t ai[EPD_EVAL_MAX_AI_PROFILES];
    char ai_bundle_default[32];

    epd_eval_speech_provider_t speech[4]; /* 1=tencent, 2=ali, 3=doubao */
    int speech_bundle_asr;
    int speech_bundle_tts;

    epd_eval_weather_t weather;
    epd_eval_prefs_t prefs;
} eval_payload_t;

typedef struct
{
    bool initialized;
    epd_eval_status_t status;
    bool active;
    uint32_t config_version;
    uint32_t revision;
    eval_payload_t *d;
    struct rt_mutex lock;
} eval_state_t;

L2_RET_BSS_SECT_BEGIN(epd_eval_state)
static eval_state_t s_eval L2_RET_BSS_SECT(epd_eval_state);
L2_RET_BSS_SECT_END
static bool s_eval_zeroed;

static eval_payload_t *ensure_payload_locked(void)
{
    if (!s_eval.d)
    {
        s_eval.d = epd_app_alloc(sizeof(eval_payload_t), EPD_APP_PSRAM);
        if (s_eval.d) memset(s_eval.d, 0, sizeof(eval_payload_t));
    }
    return s_eval.d;
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int speech_name_to_idx(const char *name)
{
    if (!name) return 0;
    if (strcmp(name, "tencent") == 0) return 1;
    if (strcmp(name, "ali") == 0) return 2;
    if (strcmp(name, "doubao") == 0) return 3;
    return 0;
}

static const char *speech_idx_to_name(int idx)
{
    switch (idx)
    {
    case 1: return "tencent";
    case 2: return "ali";
    case 3: return "doubao";
    default: return "";
    }
}

static const char *infer_preset(const char *id, const char *name, const char *endpoint)
{
    const char *s = endpoint && endpoint[0] ? endpoint : (id ? id : "");
    if (strstr(s, "deepseek") || (name && strstr(name, "DeepSeek"))) return "deepseek";
    if (strstr(s, "dashscope") || strstr(s, "aliyun") || (id && strstr(id, "qwen"))) return "qwen";
    if (strstr(s, "volces") || strstr(s, "ark.") || (id && strstr(id, "doubao"))) return "doubao";
    if (strstr(s, "moonshot") || (id && strstr(id, "kimi"))) return "kimi";
    if (strstr(s, "bigmodel") || (id && strstr(id, "zhipu"))) return "zhipu";
    if (strstr(s, "openai.com") || (id && strstr(id, "openai"))) return "openai";
    return "custom";
}

static const char *default_endpoint_for_preset(const char *preset, const char *api_format)
{
    bool is_resp = (api_format && (strcmp(api_format, "openai_responses") == 0 ||
                                   strcmp(api_format, "responses") == 0));
    if (!preset) return is_resp ? "https://api.deepseek.com/responses"
                                : "https://api.deepseek.com/chat/completions";
    if (strcmp(preset, "deepseek") == 0)
        return is_resp ? "https://api.deepseek.com/responses"
                       : "https://api.deepseek.com/chat/completions";
    if (strcmp(preset, "qwen") == 0)     return "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions";
    if (strcmp(preset, "doubao") == 0)   return "https://ark.cn-beijing.volces.com/api/v3/chat/completions";
    if (strcmp(preset, "kimi") == 0)     return "https://api.moonshot.cn/v1/chat/completions";
    if (strcmp(preset, "zhipu") == 0)    return "https://open.bigmodel.cn/api/paas/v4/chat/completions";
    if (strcmp(preset, "openai") == 0)
        return is_resp ? "https://api.openai.com/v1/responses"
                       : "https://api.openai.com/v1/chat/completions";
    return "";
}

static void ensure_eval_init_locked_guard(void)
{
    if (!s_eval_zeroed)
    {
        memset(&s_eval, 0, sizeof(s_eval));
        rt_mutex_init(&s_eval.lock, "epd_eval", RT_IPC_FLAG_PRIO);
        s_eval_zeroed = true;
    }
}

static void save_prefs_locked(void)
{
    eval_payload_t *d = s_eval.d;
    if (!d) return;
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root, "ai_default", d->prefs.ai_default_profile);
    cJSON *models = cJSON_AddObjectToObject(root, "ai_models");
    for (uint32_t i = 0; i < d->ai_count && i < EPD_EVAL_MAX_AI_PROFILES; ++i)
    {
        if (d->ai[i].id[0] && d->prefs.ai_selected_model[i][0])
            cJSON_AddStringToObject(models, d->ai[i].id, d->prefs.ai_selected_model[i]);
    }
    cJSON_AddStringToObject(root, "speech_asr", d->prefs.speech_default_asr);
    cJSON_AddStringToObject(root, "speech_tts", d->prefs.speech_default_tts);
    cJSON *voices = cJSON_AddObjectToObject(root, "speech_voices");
    cJSON *rates = cJSON_AddObjectToObject(root, "speech_rates");
    for (int i = 1; i <= 3; ++i)
    {
        const char *pn = speech_idx_to_name(i);
        if (d->prefs.speech_voice[i][0])
            cJSON_AddStringToObject(voices, pn, d->prefs.speech_voice[i]);
        if (d->prefs.speech_rate[i] >= 0.5f && d->prefs.speech_rate[i] <= 2.0f)
            cJSON_AddNumberToObject(rates, pn, (double)d->prefs.speech_rate[i]);
    }
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!txt) return;

    storage_lock();
    mkdir("/flash/system", 0755);
    int fd = open(EVAL_PREFS_PATH ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0)
    {
        size_t n = strlen(txt);
        ssize_t w = write(fd, txt, n);
        if (w == (ssize_t)n) fsync(fd);
        close(fd);
        if (w == (ssize_t)n)
        {
            unlink(EVAL_PREFS_PATH);
            rename(EVAL_PREFS_PATH ".tmp", EVAL_PREFS_PATH);
        }
        else unlink(EVAL_PREFS_PATH ".tmp");
    }
    storage_unlock();
    cJSON_free(txt);
}

static void load_prefs_locked(void)
{
    eval_payload_t *d = s_eval.d;
    if (!d) return;
    storage_lock();
    struct stat st;
    if (stat(EVAL_PREFS_PATH, &st) != 0 || st.st_size <= 0 || st.st_size > 4096)
    {
        storage_unlock();
        return;
    }
    size_t sz = (size_t)st.st_size;
    char *buf = epd_app_alloc(sz + 1u, EPD_APP_PSRAM);
    if (!buf) { storage_unlock(); return; }
    int fd = open(EVAL_PREFS_PATH, O_RDONLY);
    ssize_t r = (fd >= 0) ? read(fd, buf, sz) : -1;
    if (fd >= 0) close(fd);
    storage_unlock();

    if (r == (ssize_t)sz)
    {
        buf[sz] = '\0';
        cJSON *root = NULL;
        if (epd_json_parse(buf, sz, &root) == EPD_JSON_OK && cJSON_IsObject(root))
        {
            const cJSON *j = cJSON_GetObjectItemCaseSensitive(root, "ai_default");
            if (cJSON_IsString(j)) copy_str(d->prefs.ai_default_profile, sizeof(d->prefs.ai_default_profile), j->valuestring);
            const cJSON *m = cJSON_GetObjectItemCaseSensitive(root, "ai_models");
            if (cJSON_IsObject(m))
            {
                for (uint32_t i = 0; i < d->ai_count && i < EPD_EVAL_MAX_AI_PROFILES; ++i)
                {
                    const cJSON *mv = cJSON_GetObjectItemCaseSensitive(m, d->ai[i].id);
                    if (cJSON_IsString(mv))
                        copy_str(d->prefs.ai_selected_model[i], sizeof(d->prefs.ai_selected_model[i]), mv->valuestring);
                }
            }
            j = cJSON_GetObjectItemCaseSensitive(root, "speech_asr");
            if (cJSON_IsString(j)) copy_str(d->prefs.speech_default_asr, sizeof(d->prefs.speech_default_asr), j->valuestring);
            j = cJSON_GetObjectItemCaseSensitive(root, "speech_tts");
            if (cJSON_IsString(j)) copy_str(d->prefs.speech_default_tts, sizeof(d->prefs.speech_default_tts), j->valuestring);
            const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "speech_voices");
            const cJSON *rt = cJSON_GetObjectItemCaseSensitive(root, "speech_rates");
            for (int i = 1; i <= 3; ++i)
            {
                const char *pn = speech_idx_to_name(i);
                const cJSON *vv = cJSON_IsObject(v) ? cJSON_GetObjectItemCaseSensitive(v, pn) : NULL;
                if (cJSON_IsString(vv)) copy_str(d->prefs.speech_voice[i], sizeof(d->prefs.speech_voice[i]), vv->valuestring);
                const cJSON *rv = cJSON_IsObject(rt) ? cJSON_GetObjectItemCaseSensitive(rt, pn) : NULL;
                if (cJSON_IsNumber(rv) && rv->valuedouble >= 0.5 && rv->valuedouble <= 2.0)
                    d->prefs.speech_rate[i] = (float)rv->valuedouble;
            }
        }
        if (root) epd_json_delete(root);
    }
    epd_app_free(buf);
}

static bool parse_bundle_locked(const char *json_text, size_t len, uint32_t fallback_ver)
{
    cJSON *root = NULL;
    if (epd_json_parse(json_text, len, &root) != EPD_JSON_OK || !cJSON_IsObject(root))
    {
        if (root) epd_json_delete(root);
        return false;
    }

    eval_payload_t *d = ensure_payload_locked();
    if (!d)
    {
        epd_json_delete(root);
        return false;
    }

    uint32_t ver = fallback_ver;
    const cJSON *jver = cJSON_GetObjectItemCaseSensitive(root, "config_version");
    if (cJSON_IsNumber(jver) && jver->valuedouble > 0) ver = (uint32_t)jver->valuedouble;

    const cJSON *bundle = cJSON_GetObjectItemCaseSensitive(root, "bundle");
    if (!cJSON_IsObject(bundle)) bundle = root;

    /* Clear credential fields while preserving user prefs across key rotations. */
    d->ai_count = 0;
    memset(d->ai, 0, sizeof(d->ai));
    d->ai_bundle_default[0] = '\0';
    memset(d->speech, 0, sizeof(d->speech));
    d->speech_bundle_asr = 0;
    d->speech_bundle_tts = 0;
    memset(&d->weather, 0, sizeof(d->weather));

    /* 1. AI profiles */
    const cJSON *jai = cJSON_GetObjectItemCaseSensitive(bundle, "ai");
    if (cJSON_IsObject(jai))
    {
        const cJSON *jdef = cJSON_GetObjectItemCaseSensitive(jai, "default_id");
        if (cJSON_IsString(jdef)) copy_str(d->ai_bundle_default, sizeof(d->ai_bundle_default), jdef->valuestring);
        const cJSON *jprofs = cJSON_GetObjectItemCaseSensitive(jai, "profiles");
        if (cJSON_IsArray(jprofs))
        {
            const cJSON *item = NULL;
            cJSON_ArrayForEach(item, jprofs)
            {
                if (!cJSON_IsObject(item) || d->ai_count >= EPD_EVAL_MAX_AI_PROFILES) break;
                epd_eval_ai_profile_t *p = &d->ai[d->ai_count];
                const cJSON *f = cJSON_GetObjectItemCaseSensitive(item, "id");
                if (cJSON_IsString(f)) copy_str(p->id, sizeof(p->id), f->valuestring);
                if (!p->id[0]) rt_snprintf(p->id, sizeof(p->id), "eval_%u", (unsigned)d->ai_count);

                f = cJSON_GetObjectItemCaseSensitive(item, "name");
                copy_str(p->name, sizeof(p->name), cJSON_IsString(f) ? f->valuestring : p->id);

                f = cJSON_GetObjectItemCaseSensitive(item, "secret");
                if (!cJSON_IsString(f)) f = cJSON_GetObjectItemCaseSensitive(item, "api_key");
                if (cJSON_IsString(f)) copy_str(p->secret, sizeof(p->secret), f->valuestring);
                if (!p->secret[0]) continue; /* Skip unconfigured provider */

                f = cJSON_GetObjectItemCaseSensitive(item, "preset");
                if (cJSON_IsString(f)) copy_str(p->preset, sizeof(p->preset), f->valuestring);

                f = cJSON_GetObjectItemCaseSensitive(item, "endpoint");
                if (cJSON_IsString(f) && f->valuestring[0])
                    copy_str(p->endpoint, sizeof(p->endpoint), f->valuestring);

                f = cJSON_GetObjectItemCaseSensitive(item, "api_format");
                if (cJSON_IsString(f) && f->valuestring[0])
                {
                    if (strcmp(f->valuestring, "responses") == 0)
                        copy_str(p->api_format, sizeof(p->api_format), "openai_responses");
                    else
                        copy_str(p->api_format, sizeof(p->api_format), f->valuestring);
                }
                else
                {
                    copy_str(p->api_format, sizeof(p->api_format), "openai_chat");
                }

                if (!p->preset[0])
                    copy_str(p->preset, sizeof(p->preset), infer_preset(p->id, p->name, p->endpoint));
                if (!p->endpoint[0])
                    copy_str(p->endpoint, sizeof(p->endpoint),
                             default_endpoint_for_preset(p->preset, p->api_format));

                /* Honor explicit default_model first so models[0] matches cloud configuration. */
                const cJSON *jdefm = cJSON_GetObjectItemCaseSensitive(item, "default_model");
                const char *def_model_str = (cJSON_IsString(jdefm) && jdefm->valuestring[0])
                                            ? jdefm->valuestring : NULL;
                if (def_model_str && p->model_count < EPD_EVAL_MAX_AI_MODELS)
                    copy_str(p->models[p->model_count++], sizeof(p->models[0]), def_model_str);

                const cJSON *jmodels = cJSON_GetObjectItemCaseSensitive(item, "models");
                if (cJSON_IsArray(jmodels))
                {
                    const cJSON *m = NULL;
                    cJSON_ArrayForEach(m, jmodels)
                    {
                        if (p->model_count >= EPD_EVAL_MAX_AI_MODELS) break;
                        if (cJSON_IsString(m) && m->valuestring[0])
                        {
                            if (def_model_str && strcmp(m->valuestring, def_model_str) == 0)
                                continue;
                            copy_str(p->models[p->model_count++], sizeof(p->models[0]), m->valuestring);
                        }
                    }
                }
                if (p->model_count == 0)
                {
                    bool ds_resp = (strcmp(p->preset, "deepseek") == 0 &&
                                    strcmp(p->api_format, "openai_responses") == 0);
                    copy_str(p->models[p->model_count++], sizeof(p->models[0]),
                             ds_resp ? "deepseek-v4-pro" : "deepseek-chat");
                }
                d->ai_count++;
            }
        }
    }

    /* 2. Speech providers */
    const cJSON *jsp = cJSON_GetObjectItemCaseSensitive(bundle, "speech");
    if (cJSON_IsObject(jsp))
    {
        const cJSON *ja = cJSON_GetObjectItemCaseSensitive(jsp, "default_asr");
        const cJSON *jt = cJSON_GetObjectItemCaseSensitive(jsp, "default_tts");
        if (cJSON_IsString(ja)) d->speech_bundle_asr = speech_name_to_idx(ja->valuestring);
        if (cJSON_IsString(jt)) d->speech_bundle_tts = speech_name_to_idx(jt->valuestring);

        const cJSON *jprov = cJSON_GetObjectItemCaseSensitive(jsp, "providers");
        if (cJSON_IsObject(jprov))
        {
            for (int i = 1; i <= 3; ++i)
            {
                const cJSON *po = cJSON_GetObjectItemCaseSensitive(jprov, speech_idx_to_name(i));
                if (!cJSON_IsObject(po)) continue;
                epd_eval_speech_provider_t *sp = &d->speech[i];
                const cJSON *f;
                f = cJSON_GetObjectItemCaseSensitive(po, "app_id");
                if (cJSON_IsString(f)) copy_str(sp->app_id, sizeof(sp->app_id), f->valuestring);
                f = cJSON_GetObjectItemCaseSensitive(po, "secret_id");
                if (cJSON_IsString(f)) copy_str(sp->secret_id, sizeof(sp->secret_id), f->valuestring);
                f = cJSON_GetObjectItemCaseSensitive(po, "secret");
                if (!cJSON_IsString(f)) f = cJSON_GetObjectItemCaseSensitive(po, "api_key");
                if (!cJSON_IsString(f)) f = cJSON_GetObjectItemCaseSensitive(po, "secret_key");
                if (!cJSON_IsString(f)) f = cJSON_GetObjectItemCaseSensitive(po, "token");
                if (cJSON_IsString(f)) copy_str(sp->secret, sizeof(sp->secret), f->valuestring);
                f = cJSON_GetObjectItemCaseSensitive(po, "workspace");
                if (cJSON_IsString(f)) copy_str(sp->workspace, sizeof(sp->workspace), f->valuestring);
                f = cJSON_GetObjectItemCaseSensitive(po, "voice");
                if (cJSON_IsString(f)) copy_str(sp->default_voice, sizeof(sp->default_voice), f->valuestring);
                f = cJSON_GetObjectItemCaseSensitive(po, "rate");
                sp->default_rate = (cJSON_IsNumber(f) && f->valuedouble >= 0.5 && f->valuedouble <= 2.0)
                                   ? (float)f->valuedouble : 1.0f;
                if (sp->secret[0] || sp->secret_id[0] || sp->app_id[0])
                    sp->delivered = true;
            }
        }
    }

    /* 3. Weather credentials */
    const cJSON *jw = cJSON_GetObjectItemCaseSensitive(bundle, "weather");
    if (cJSON_IsObject(jw))
    {
        const cJSON *jh = cJSON_GetObjectItemCaseSensitive(jw, "api_host");
        const cJSON *jk = cJSON_GetObjectItemCaseSensitive(jw, "api_key");
        const cJSON *jc = cJSON_GetObjectItemCaseSensitive(jw, "fallback_city_id");
        if (cJSON_IsString(jh)) copy_str(d->weather.api_host, sizeof(d->weather.api_host), jh->valuestring);
        if (cJSON_IsString(jk)) copy_str(d->weather.api_key, sizeof(d->weather.api_key), jk->valuestring);
        if (cJSON_IsString(jc)) copy_str(d->weather.fallback_city_id, sizeof(d->weather.fallback_city_id), jc->valuestring);
        if (d->weather.api_key[0])
        {
            if (!d->weather.api_host[0]) copy_str(d->weather.api_host, sizeof(d->weather.api_host), "devapi.qweather.com");
            d->weather.delivered = true;
        }
    }

    epd_json_delete(root);

    /* Ensure default AI profile still points to a delivered profile. */
    bool def_ok = false;
    for (uint32_t i = 0; i < d->ai_count; ++i)
        if (strcmp(d->ai[i].id, d->prefs.ai_default_profile) == 0) { def_ok = true; break; }
    if (!def_ok)
    {
        if (d->ai_bundle_default[0])
            copy_str(d->prefs.ai_default_profile, sizeof(d->prefs.ai_default_profile), d->ai_bundle_default);
        else if (d->ai_count > 0)
            copy_str(d->prefs.ai_default_profile, sizeof(d->prefs.ai_default_profile), d->ai[0].id);
        else
            d->prefs.ai_default_profile[0] = '\0';
    }

    s_eval.config_version = ver;
    s_eval.status = EPD_EVAL_APPROVED;
    s_eval.active = (d->ai_count > 0 || d->weather.delivered ||
                     d->speech[1].delivered || d->speech[2].delivered || d->speech[3].delivered);
    s_eval.revision++;
    return true;
}

void epd_eval_init(void)
{
    ensure_eval_init_locked_guard();
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    if (s_eval.initialized)
    {
        rt_mutex_release(&s_eval.lock);
        return;
    }
    s_eval.initialized = true;

    char *plain = epd_app_alloc(EVAL_MAX_JSON, EPD_APP_PSRAM);
    if (plain)
    {
        size_t len = 0;
        if (epd_device_decrypt_file(EVAL_CREDS_PATH, EVAL_SALT, plain, EVAL_MAX_JSON - 1u, &len) && len > 0)
        {
            plain[len] = '\0';
            if (parse_bundle_locked(plain, len, 1u))
                load_prefs_locked();
        }
        memset(plain, 0, EVAL_MAX_JSON);
        epd_app_free(plain);
    }
    rt_mutex_release(&s_eval.lock);
}

bool epd_eval_is_active(void)
{
    if (!s_eval_zeroed) return false;
    return s_eval.active;
}

void epd_eval_get_snapshot(epd_eval_snapshot_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s_eval_zeroed) return;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    out->status = s_eval.status;
    out->active = s_eval.active && s_eval.d != NULL;
    out->config_version = s_eval.config_version;
    if (s_eval.d)
    {
        out->ai_profile_count = s_eval.d->ai_count;
        out->has_speech = s_eval.d->speech[1].delivered || s_eval.d->speech[2].delivered || s_eval.d->speech[3].delivered;
        out->has_weather = s_eval.d->weather.delivered;
    }
    rt_mutex_release(&s_eval.lock);
}

void epd_eval_set_status(epd_eval_status_t status)
{
    ensure_eval_init_locked_guard();
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    if (status != EPD_EVAL_APPROVED && s_eval.active)
    {
        rt_mutex_release(&s_eval.lock);
        epd_eval_clear();
        rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    }
    s_eval.status = status;
    s_eval.revision++;
    rt_mutex_release(&s_eval.lock);
}

bool epd_eval_apply_bundle_json(const char *bundle_json, size_t json_len, uint32_t config_version)
{
    if (!bundle_json || json_len == 0 || json_len >= EVAL_MAX_JSON - 64u) return false;
    ensure_eval_init_locked_guard();

    /* Wrap config_version alongside bundle so reboot restores exact config_version. */
    size_t wrap_cap = json_len + 64u;
    char *wrapped = epd_app_alloc(wrap_cap, EPD_APP_PSRAM);
    if (!wrapped) return false;
    int pn = rt_snprintf(wrapped, wrap_cap, "{\"config_version\":%lu,\"bundle\":",
                         (unsigned long)config_version);
    if (pn <= 0 || (size_t)pn + json_len + 2u >= wrap_cap)
    {
        epd_app_free(wrapped);
        return false;
    }
    memcpy(wrapped + pn, bundle_json, json_len);
    size_t wn = (size_t)pn + json_len;
    wrapped[wn++] = '}';
    wrapped[wn] = '\0';

    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = parse_bundle_locked(wrapped, wn, config_version);
    if (ok)
    {
        load_prefs_locked();
        storage_lock();
        mkdir("/flash/system", 0755);
        storage_unlock();
        (void)epd_device_encrypt_file(EVAL_CREDS_PATH, EVAL_SALT, wrapped, wn);
        save_prefs_locked();
    }
    rt_mutex_release(&s_eval.lock);

    memset(wrapped, 0, wrap_cap);
    epd_app_free(wrapped);
    return ok;
}

void epd_eval_clear(void)
{
    ensure_eval_init_locked_guard();
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    s_eval.active = false;
    s_eval.status = EPD_EVAL_NONE;
    s_eval.config_version = 0;
    if (s_eval.d)
    {
        memset(s_eval.d, 0, sizeof(*s_eval.d));
        epd_app_free(s_eval.d);
        s_eval.d = NULL;
    }
    s_eval.revision++;
    rt_mutex_release(&s_eval.lock);

    epd_device_secure_delete_file(EVAL_CREDS_PATH);
    storage_lock();
    unlink(EVAL_PREFS_PATH);
    storage_unlock();
}

uint32_t epd_eval_revision(void)
{
    return s_eval_zeroed ? s_eval.revision : 0u;
}

/* ---------- AI overlay accessors ---------- */

size_t epd_eval_ai_profile_count(void)
{
    if (!s_eval_zeroed || !s_eval.active || !s_eval.d) return 0;
    return s_eval.d->ai_count;
}

bool epd_eval_ai_get_profile(size_t index, epd_eval_ai_profile_t *out)
{
    if (!out || !s_eval_zeroed) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = s_eval.active && s_eval.d && index < s_eval.d->ai_count;
    if (ok) *out = s_eval.d->ai[index];
    rt_mutex_release(&s_eval.lock);
    return ok;
}

bool epd_eval_ai_find_profile(const char *id, epd_eval_ai_profile_t *out)
{
    if (!id || !id[0] || !out || !s_eval_zeroed) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = false;
    if (s_eval.active && s_eval.d)
    {
        for (uint32_t i = 0; i < s_eval.d->ai_count; ++i)
        {
            if (strcmp(s_eval.d->ai[i].id, id) == 0)
            {
                *out = s_eval.d->ai[i];
                ok = true;
                break;
            }
        }
    }
    rt_mutex_release(&s_eval.lock);
    return ok;
}

bool epd_eval_ai_has_preset(const char *preset)
{
    if (!preset || !preset[0] || !s_eval_zeroed) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool found = false;
    if (s_eval.active && s_eval.d)
    {
        for (uint32_t i = 0; i < s_eval.d->ai_count; ++i)
        {
            if (strcmp(s_eval.d->ai[i].preset, preset) == 0) { found = true; break; }
        }
    }
    rt_mutex_release(&s_eval.lock);
    return found;
}

bool epd_eval_ai_get_default_id(char *out_id, size_t cap)
{
    if (!out_id || cap == 0 || !s_eval_zeroed) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = s_eval.active && s_eval.d && s_eval.d->ai_count > 0;
    if (ok)
    {
        const char *id = s_eval.d->prefs.ai_default_profile[0] ? s_eval.d->prefs.ai_default_profile : s_eval.d->ai[0].id;
        copy_str(out_id, cap, id);
    }
    rt_mutex_release(&s_eval.lock);
    return ok;
}

bool epd_eval_ai_set_default_id(const char *id)
{
    if (!id || !s_eval_zeroed) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = false;
    if (s_eval.active && s_eval.d)
    {
        if (!id[0])
        {
            s_eval.d->prefs.ai_default_profile[0] = '\0';
            save_prefs_locked();
            s_eval.revision++;
            ok = true;
        }
        else for (uint32_t i = 0; i < s_eval.d->ai_count; ++i)
        {
            if (strcmp(s_eval.d->ai[i].id, id) == 0)
            {
                copy_str(s_eval.d->prefs.ai_default_profile, sizeof(s_eval.d->prefs.ai_default_profile), id);
                save_prefs_locked();
                s_eval.revision++;
                ok = true;
                break;
            }
        }
    }
    rt_mutex_release(&s_eval.lock);
    return ok;
}

bool epd_eval_ai_get_selected_model(const char *profile_id, char *out_model, size_t cap)
{
    if (!profile_id || !out_model || cap == 0 || !s_eval_zeroed) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = false;
    if (s_eval.active && s_eval.d)
    {
        for (uint32_t i = 0; i < s_eval.d->ai_count; ++i)
        {
            if (strcmp(s_eval.d->ai[i].id, profile_id) == 0)
            {
                const char *m = s_eval.d->prefs.ai_selected_model[i][0]
                                ? s_eval.d->prefs.ai_selected_model[i]
                                : s_eval.d->ai[i].models[0];
                copy_str(out_model, cap, m);
                ok = true;
                break;
            }
        }
    }
    rt_mutex_release(&s_eval.lock);
    return ok;
}

bool epd_eval_ai_set_selected_model(const char *profile_id, const char *model)
{
    if (!profile_id || !model || !model[0] || !s_eval_zeroed) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = false;
    if (s_eval.active && s_eval.d)
    {
        for (uint32_t i = 0; i < s_eval.d->ai_count; ++i)
        {
            if (strcmp(s_eval.d->ai[i].id, profile_id) == 0)
            {
                copy_str(s_eval.d->prefs.ai_selected_model[i], sizeof(s_eval.d->prefs.ai_selected_model[i]), model);
                save_prefs_locked();
                s_eval.revision++;
                ok = true;
                break;
            }
        }
    }
    rt_mutex_release(&s_eval.lock);
    return ok;
}

/* ---------- Speech overlay accessors ---------- */

bool epd_eval_speech_has_provider(int provider_idx)
{
    if (!s_eval_zeroed || !s_eval.active || !s_eval.d || provider_idx < 1 || provider_idx > 3) return false;
    return s_eval.d->speech[provider_idx].delivered;
}

bool epd_eval_speech_get_provider(int provider_idx, epd_eval_speech_provider_t *out)
{
    if (!out || !s_eval_zeroed || provider_idx < 1 || provider_idx > 3) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = s_eval.active && s_eval.d && s_eval.d->speech[provider_idx].delivered;
    if (ok) *out = s_eval.d->speech[provider_idx];
    rt_mutex_release(&s_eval.lock);
    return ok;
}

int epd_eval_speech_get_default_asr(void)
{
    if (!s_eval_zeroed || !s_eval.active) return 0;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    int idx = 0;
    if (s_eval.d)
    {
        if (strcmp(s_eval.d->prefs.speech_default_asr, "none") == 0) idx = 0;
        else
        {
            idx = speech_name_to_idx(s_eval.d->prefs.speech_default_asr);
            if (idx < 1 || idx > 2 || !s_eval.d->speech[idx].delivered) idx = s_eval.d->speech_bundle_asr;
            if (idx < 1 || idx > 2 || !s_eval.d->speech[idx].delivered)
                idx = s_eval.d->speech[2].delivered ? 2 : (s_eval.d->speech[1].delivered ? 1 : 0);
        }
    }
    rt_mutex_release(&s_eval.lock);
    return idx;
}

int epd_eval_speech_get_default_tts(void)
{
    if (!s_eval_zeroed || !s_eval.active) return 0;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    int idx = 0;
    if (s_eval.d)
    {
        if (strcmp(s_eval.d->prefs.speech_default_tts, "none") == 0) idx = 0;
        else
        {
            idx = speech_name_to_idx(s_eval.d->prefs.speech_default_tts);
            if (idx < 1 || idx > 3 || !s_eval.d->speech[idx].delivered) idx = s_eval.d->speech_bundle_tts;
            if (idx < 1 || idx > 3 || !s_eval.d->speech[idx].delivered)
            {
                if (s_eval.d->speech[3].delivered) idx = 3;
                else if (s_eval.d->speech[2].delivered) idx = 2;
                else if (s_eval.d->speech[1].delivered) idx = 1;
                else idx = 0;
            }
        }
    }
    rt_mutex_release(&s_eval.lock);
    return idx;
}

bool epd_eval_speech_set_default(bool is_tts, int provider_idx)
{
    if (!s_eval_zeroed || provider_idx < 0 || provider_idx > 3) return false;
    if (!is_tts && provider_idx == 3) return false; /* Doubao is TTS-only */
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = s_eval.active && s_eval.d && (provider_idx == 0 || s_eval.d->speech[provider_idx].delivered);
    if (ok)
    {
        const char *name = provider_idx == 0 ? "none" : speech_idx_to_name(provider_idx);
        if (is_tts)
            copy_str(s_eval.d->prefs.speech_default_tts, sizeof(s_eval.d->prefs.speech_default_tts), name);
        else
            copy_str(s_eval.d->prefs.speech_default_asr, sizeof(s_eval.d->prefs.speech_default_asr), name);
        save_prefs_locked();
        s_eval.revision++;
    }
    rt_mutex_release(&s_eval.lock);
    return ok;
}

bool epd_eval_speech_get_voice_rate(int provider_idx, char *out_voice, size_t voice_cap, float *out_rate)
{
    if (!s_eval_zeroed || provider_idx < 1 || provider_idx > 3) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = s_eval.active && s_eval.d && s_eval.d->speech[provider_idx].delivered;
    if (ok)
    {
        const char *v = s_eval.d->prefs.speech_voice[provider_idx][0]
                        ? s_eval.d->prefs.speech_voice[provider_idx]
                        : s_eval.d->speech[provider_idx].default_voice;
        if (out_voice && voice_cap > 0) copy_str(out_voice, voice_cap, v);
        if (out_rate)
        {
            float r = s_eval.d->prefs.speech_rate[provider_idx];
            if (r < 0.5f || r > 2.0f) r = s_eval.d->speech[provider_idx].default_rate;
            if (r < 0.5f || r > 2.0f) r = 1.0f;
            *out_rate = r;
        }
    }
    rt_mutex_release(&s_eval.lock);
    return ok;
}

bool epd_eval_speech_set_voice_rate(int provider_idx, const char *voice, float rate)
{
    if (!s_eval_zeroed || provider_idx < 1 || provider_idx > 3) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = s_eval.active && s_eval.d && s_eval.d->speech[provider_idx].delivered;
    if (ok)
    {
        if (voice && voice[0])
            copy_str(s_eval.d->prefs.speech_voice[provider_idx], sizeof(s_eval.d->prefs.speech_voice[provider_idx]), voice);
        if (rate >= 0.5f && rate <= 2.0f)
            s_eval.d->prefs.speech_rate[provider_idx] = rate;
        save_prefs_locked();
        s_eval.revision++;
    }
    rt_mutex_release(&s_eval.lock);
    return ok;
}

/* ---------- Whitelisted Weather RTM_EXPORT API ---------- */

static bool caller_is_weather_or_system(void)
{
    epd_memory_owner_t cur = epd_memory_owner_current();
    if (cur == EPD_MEMORY_OWNER_SYSTEM) return true;
    epd_memory_owner_snapshot_t snap;
    if (!epd_memory_owner_get(cur, &snap)) return false;
    return strcmp(snap.appid, "weather") == 0;
}

bool epd_eval_is_weather_managed(void)
{
    if (!s_eval_zeroed || !s_eval.active || !s_eval.d) return false;
    if (!caller_is_weather_or_system()) return false;
    return s_eval.d->weather.delivered;
}
RTM_EXPORT(epd_eval_is_weather_managed);

bool epd_eval_get_weather_creds(char *host_out, size_t host_cap,
                                char *key_out, size_t key_cap,
                                char *fallback_city_out, size_t city_cap)
{
    if (!s_eval_zeroed || !caller_is_weather_or_system()) return false;
    rt_mutex_take(&s_eval.lock, RT_WAITING_FOREVER);
    bool ok = s_eval.active && s_eval.d && s_eval.d->weather.delivered;
    if (ok)
    {
        if (host_out && host_cap > 0) copy_str(host_out, host_cap, s_eval.d->weather.api_host);
        if (key_out && key_cap > 0) copy_str(key_out, key_cap, s_eval.d->weather.api_key);
        if (fallback_city_out && city_cap > 0) copy_str(fallback_city_out, city_cap, s_eval.d->weather.fallback_city_id);
    }
    rt_mutex_release(&s_eval.lock);
    return ok;
}
RTM_EXPORT(epd_eval_get_weather_creds);
