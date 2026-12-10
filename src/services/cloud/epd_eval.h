/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_EVAL_H
#define EPD_EVAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    EPD_EVAL_NONE     = 0,
    EPD_EVAL_PENDING  = 1,
    EPD_EVAL_APPROVED = 2,
    EPD_EVAL_REJECTED = 3,
    EPD_EVAL_REVOKED  = 4,
} epd_eval_status_t;

#define EPD_EVAL_MAX_AI_PROFILES 6u
#define EPD_EVAL_MAX_AI_MODELS   8u

typedef struct
{
    char id[32];
    char name[48];
    char preset[32];      /* e.g. "deepseek", "qwen", "doubao", "kimi", "zhipu", "openai", "custom" */
    char endpoint[256];
    char secret[256];
    char api_format[32];  /* "openai_chat" (default) / "openai_responses" / "anthropic" */
    uint8_t model_count;
    char models[EPD_EVAL_MAX_AI_MODELS][64];
} epd_eval_ai_profile_t;

typedef struct
{
    bool delivered;
    char app_id[64];
    char secret_id[128];
    char secret[256];
    char workspace[128];
    char default_voice[64];
    float default_rate;
} epd_eval_speech_provider_t;

typedef struct
{
    bool delivered;
    char api_host[128];
    char api_key[128];
    char fallback_city_id[32];
} epd_eval_weather_t;

typedef struct
{
    char ai_default_profile[32];
    char ai_selected_model[EPD_EVAL_MAX_AI_PROFILES][64];
    char speech_default_asr[24];   /* "tencent" / "ali" / "" */
    char speech_default_tts[24];   /* "tencent" / "ali" / "doubao" / "" */
    char speech_voice[4][64];      /* indexed by speech_provider_t (1..3) */
    float speech_rate[4];          /* 0.5 .. 2.0 */
} epd_eval_prefs_t;

typedef struct
{
    epd_eval_status_t status;
    bool active;
    uint32_t config_version;
    uint32_t ai_profile_count;
    bool has_speech;
    bool has_weather;
} epd_eval_snapshot_t;

/** Initialize eval state from encrypted /flash/system/eval_creds.bin + eval_prefs.json. */
void epd_eval_init(void);

/** True ONLY when approved AND valid encrypted bundle is active. */
bool epd_eval_is_active(void);

/** Thread-safe summary snapshot (no secrets). */
void epd_eval_get_snapshot(epd_eval_snapshot_t *out);

/** Update status observed from server (e.g. pending/rejected/revoked). */
void epd_eval_set_status(epd_eval_status_t status);

/** Apply newly fetched JSON bundle from GET /api/v1/eval/bundle (encrypts with eFuse UID). */
bool epd_eval_apply_bundle_json(const char *bundle_json, size_t json_len, uint32_t config_version);

/** Securely wipe eval_creds.bin & eval_prefs.json and restore original user configs. */
void epd_eval_clear(void);

/** Monotonic revision incremented on bundle apply / pref change / clear. */
uint32_t epd_eval_revision(void);

/* --- AI overlay helpers (firmware-internal only) --- */
size_t epd_eval_ai_profile_count(void);
bool epd_eval_ai_get_profile(size_t index, epd_eval_ai_profile_t *out);
bool epd_eval_ai_find_profile(const char *id, epd_eval_ai_profile_t *out);
bool epd_eval_ai_has_preset(const char *preset);
bool epd_eval_ai_get_default_id(char *out_id, size_t cap);
bool epd_eval_ai_set_default_id(const char *id);
bool epd_eval_ai_get_selected_model(const char *profile_id, char *out_model, size_t cap);
bool epd_eval_ai_set_selected_model(const char *profile_id, const char *model);

/* --- Speech overlay helpers (firmware-internal only) --- */
/* provider_idx: 1=tencent, 2=ali, 3=doubao (matches speech_provider_t). */
bool epd_eval_speech_has_provider(int provider_idx);
bool epd_eval_speech_get_provider(int provider_idx, epd_eval_speech_provider_t *out);
int epd_eval_speech_get_default_asr(void);
int epd_eval_speech_get_default_tts(void);
bool epd_eval_speech_set_default(bool is_tts, int provider_idx);
bool epd_eval_speech_get_voice_rate(int provider_idx, char *out_voice, size_t voice_cap, float *out_rate);
bool epd_eval_speech_set_voice_rate(int provider_idx, const char *voice, float rate);

/* --- Weather whitelisted RTM_EXPORT API (accessible only to "weather" .sap & SYSTEM) --- */
bool epd_eval_is_weather_managed(void);
bool epd_eval_get_weather_creds(char *host_out, size_t host_cap,
                                char *key_out, size_t key_cap,
                                char *fallback_city_out, size_t city_cap);

#ifdef __cplusplus
}
#endif

#endif /* EPD_EVAL_H */
