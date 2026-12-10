/* SPDX-License-Identifier: Apache-2.0 */
#include "weather.h"
#include "weather_ui.h"
#include "weather_store.h"
#include "weather_history.h"
#include "weather_http.h"
#include "weather_error.h"
#include "weather_json.h"
#include "epd_memory.h"
#include "network.h"
#include "app_service.h"
#include "system_time.h"
#include "platform/epd_i18n.h"
#include "services/cloud/epd_cloud.h"
#include "services/cloud/epd_eval.h"
#include <rthw.h>
#include <cJSON.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <math.h>

#define DBG_TAG "weather"
#define DBG_LVL DBG_INFO
#include <rtdbg.h>

#define UPDATE_INTERVAL_MS WEATHER_UPDATE_INTERVAL_MS
typedef struct
{
    weather_job_t job;
    uint32_t ticket;
    char city_id[WEATHER_CITY_ID_MAX];
} weather_request_t;

static rt_mutex_t lock;
static rt_mq_t requests;
static weather_config_t config;
static weather_info_t info;
static weather_result_t result;
static uint32_t next_ticket;
static epd_service_t *service;
static bool refresh(const weather_config_t *cfg);
static void publish(const weather_config_t *cfg, weather_info_t *data);
static bool summary_published;
static uint32_t summary_revision, summary_locale_revision;
/* Single-worker scratch; copied into the result together with its business code. */
static char server_detail[96];
static weather_failure_t request_failure;
static weather_retry_t retries[WEATHER_RETRY_COUNT];
static weather_config_t retry_owner;
static char user_api_host[128], user_api_key[128];
static rt_tick_t last_period;
static bool retry_initialized, retry_dirty;
static bool refresh_complete;

static void overlay_eval_creds(weather_config_t *cfg, char *fallback_city, size_t fallback_cap)
{
    if (fallback_city && fallback_cap) fallback_city[0] = '\0';
    if (!cfg || !epd_eval_is_weather_managed()) return;
    char host[128] = {0}, key[128] = {0}, fb[32] = {0};
    if (!epd_eval_get_weather_creds(host, sizeof(host), key, sizeof(key), fb, sizeof(fb))) return;
    const char *h = host;
    if (!strncmp(h, "https://", 8)) h += 8;
    rt_snprintf(cfg->api_host, sizeof(cfg->api_host), "%s", h);
    size_t n = strlen(cfg->api_host);
    if (n && cfg->api_host[n - 1] == '/') cfg->api_host[n - 1] = '\0';
    rt_snprintf(cfg->api_key, sizeof(cfg->api_key), "%s", key);
    if (fallback_city && fallback_cap) rt_snprintf(fallback_city, fallback_cap, "%s", fb);
    memset(key, 0, sizeof(key));
}

static bool store_save_safe(const weather_config_t *cfg, const weather_info_t *snap)
{
    if (!epd_eval_is_weather_managed())
        return weather_store_save(cfg, snap);
    /* Preserve user's original local QWeather credentials on flash while in eval mode. */
    weather_config_t to_save = *cfg;
    rt_snprintf(to_save.api_host, sizeof(to_save.api_host), "%s", user_api_host);
    rt_snprintf(to_save.api_key, sizeof(to_save.api_key), "%s", user_api_key);
    return weather_store_save(&to_save, snap);
}

static bool save_retries(void)
{
    bool saved = weather_store_retry_save(&retry_owner, retries, last_period);
    if (!saved && !retry_dirty) LOG_W("retry state save failed; runtime cooldown retained");
    retry_dirty = !saved;
    return !retry_dirty;
}

static void schedule_refresh(bool explicit_request)
{
    weather_config_t effective;
    weather_get_config(&effective);
    if (strcmp(retry_owner.api_host, effective.api_host) || strcmp(retry_owner.api_key, effective.api_key))
    {
        memset(retries, 0, sizeof(retries));
        retry_owner = effective;
        last_period = rt_tick_get();
    }
    retry_initialized = true;
    for (unsigned i = 0; i < WEATHER_RETRY_COUNT; ++i)
        weather_retry_start(&retries[i], rt_tick_get(), explicit_request);
    save_retries();
}

bool weather_cancelled(void) { return service && epd_service_cancelled(service); }

static void empty_info(weather_info_t *out, const weather_config_t *cfg)
{
    memset(out, 0, sizeof(*out));
    out->code = 999;
    out->temperature = out->feels_like = out->high = out->low = WEATHER_MISSING;
    out->humidity = out->wind_speed = out->visibility = out->pressure = out->cloud = WEATHER_MISSING;
    out->wind_scale = WEATHER_MISSING;
    out->aqi = -1;
    rt_snprintf(out->city, sizeof(out->city), "%s", cfg->city);
    rt_snprintf(out->city_id, sizeof(out->city_id), "%s", cfg->city_id);
    rt_snprintf(out->region, sizeof(out->region), "%s", cfg->region);
}

bool weather_city_id_valid(const char *text)
{
    if (!text || !text[0] || strlen(text) >= WEATHER_CITY_ID_MAX) return false;
    for (; *text; ++text) if (*text < '0' || *text > '9') return false;
    return true;
}

static bool copy_string(char *dst, size_t capacity, cJSON *object, const char *name)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!cJSON_IsString(item) || strlen(item->valuestring) >= capacity) return false;
    rt_snprintf(dst, capacity, "%s", item->valuestring);
    return dst[0] != '\0';
}

static int number(cJSON *object, const char *name, int min, int max)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    double value;
    if (cJSON_IsNumber(item)) value = item->valuedouble;
    else if (cJSON_IsString(item) && item->valuestring[0])
    {
        char *end;
        value = strtod(item->valuestring, &end);
        if (*end) return WEATHER_MISSING;
    }
    else return WEATHER_MISSING;
    if (!isfinite(value) || value < min || value > max) return WEATHER_MISSING;
    return (int)(value >= 0 ? value + 0.5 : value - 0.5);
}

static bool api_ok(cJSON *root)
{
    /* A transport failure already has its own diagnostic. */
    if (!root) return false;
    int code = weather_api_code(root), problem = weather_problem_status(root);
    bool ok = code == 200 && !cJSON_GetObjectItemCaseSensitive(root, "error");
    if (!ok)
    {
        request_failure.error = weather_classify_api(root);
        if (request_failure.error == WEATHER_ERROR_NONE) request_failure.error = WEATHER_ERROR_TRANSIENT;
        if (request_failure.error == WEATHER_ERROR_RATE_LIMIT && !request_failure.retry_after)
            request_failure.retry_after = 60;
        const char *type = weather_problem_type(root);
        LOG_W("stage=api-code API=%d problem=%d type=%s", code, problem, type);
        rt_snprintf(server_detail, sizeof(server_detail), "stage=api-code API=%d problem=%d type=%s",
                    code, problem, type);
    }
    return ok;
}

static cJSON *get_json(const weather_config_t *cfg, const char *path)
{
    request_failure = (weather_failure_t){WEATHER_ERROR_TRANSIENT, 0};
    server_detail[0] = '\0';
    if (weather_cancelled() || !network_ready())
    {
        if (weather_cancelled()) request_failure.error = WEATHER_ERROR_CANCELLED;
        rt_snprintf(server_detail, sizeof(server_detail), "stage=%s",
                    weather_cancelled() ? "cancelled" : "network");
        return NULL;
    }
    int http_status;
    char *json = weather_http_get(cfg, path, &http_status, server_detail, sizeof(server_detail),
                                  &request_failure);
    if (!json) return NULL;
    cJSON *root = cJSON_ParseWithOpts(json, NULL, 1);
    epd_app_free(json);
    if (!cJSON_IsObject(root))
    {
        cJSON_Delete(root);
        request_failure.error = WEATHER_ERROR_TRANSIENT;
        rt_snprintf(server_detail, sizeof(server_detail), "stage=json-parse");
        return NULL;
    }
    return root;
}

static bool wait_network(void)
{
    rt_tick_t start = rt_tick_get();
    rt_tick_t timeout = rt_tick_from_millisecond(15000);
    while (!weather_cancelled())
    {
        if (network_ready()) return true;
        rt_tick_t elapsed = rt_tick_get() - start;
        if (elapsed >= timeout) break;
        epd_service_wait(service, timeout - elapsed);
    }
    return false;
}

static bool parse_now(cJSON *root, weather_info_t *out)
{
    cJSON *now = cJSON_GetObjectItemCaseSensitive(root, "now");
    if (!api_ok(root) || !cJSON_IsObject(now)) return false;
    out->temperature = number(now, "temp", -100, 100);
    out->code = number(now, "icon", 100, 999);
    if (out->temperature == WEATHER_MISSING || out->code == WEATHER_MISSING ||
        !copy_string(out->text, sizeof(out->text), now, "text")) return false;
    if (!copy_string(out->parts[WEATHER_NOW].update_time,
                     sizeof(out->parts[WEATHER_NOW].update_time), root, "updateTime")) return false;
    out->wind_dir[0] = out->wind_scale_text[0] = '\0';
    out->feels_like = number(now, "feelsLike", -150, 150);
    out->humidity = number(now, "humidity", 0, 100);
    out->wind_speed = number(now, "windSpeed", 0, 1000);
    out->wind_scale = number(now, "windScale", 0, 18);
    out->visibility = number(now, "vis", 0, 1000);
    out->pressure = number(now, "pressure", 0, 2000);
    out->cloud = number(now, "cloud", 0, 100);
    copy_string(out->wind_dir, sizeof(out->wind_dir), now, "windDir");
    copy_string(out->wind_scale_text, sizeof(out->wind_scale_text), now, "windScale");
    return true;
}

static bool parse_daily(cJSON *root, weather_info_t *out)
{
    cJSON *daily = cJSON_GetObjectItemCaseSensitive(root, "daily");
    if (!api_ok(root) || !cJSON_IsArray(daily) || cJSON_GetArraySize(daily) < 4) return false;
    out->forecast_count = 0;
    memset(out->forecast, 0, sizeof(out->forecast));
    out->sunrise[0] = out->sunset[0] = '\0';
    if (!copy_string(out->parts[WEATHER_DAILY].update_time,
                     sizeof(out->parts[WEATHER_DAILY].update_time), root, "updateTime")) return false;
    cJSON *today = cJSON_GetArrayItem(daily, 0);
    out->high = number(today, "tempMax", -100, 100);
    out->low = number(today, "tempMin", -100, 100);
    copy_string(out->sunrise, sizeof(out->sunrise), today, "sunrise");
    copy_string(out->sunset, sizeof(out->sunset), today, "sunset");
    if (out->high == WEATHER_MISSING || out->low == WEATHER_MISSING) return false;
    for (unsigned i = 0; i < WEATHER_FORECAST_MAX; ++i)
    {
        cJSON *day = cJSON_GetArrayItem(daily, i + 1);
        weather_forecast_t *forecast = &out->forecast[i];
        forecast->code = number(day, "iconDay", 100, 999);
        forecast->high = number(day, "tempMax", -100, 100);
        forecast->low = number(day, "tempMin", -100, 100);
        if (!copy_string(forecast->date, sizeof(forecast->date), day, "fxDate") ||
            !copy_string(forecast->text, sizeof(forecast->text), day, "textDay") ||
            forecast->code == WEATHER_MISSING || forecast->high == WEATHER_MISSING ||
            forecast->low == WEATHER_MISSING) return false;
        copy_string(forecast->wind_dir, sizeof(forecast->wind_dir), day, "windDirDay");
        copy_string(forecast->wind_scale_text, sizeof(forecast->wind_scale_text), day, "windScaleDay");
        forecast->wind_scale = number(day, "windScaleDay", 0, 18);
        ++out->forecast_count;
    }
    return true;
}

static bool parse_coordinate(cJSON *city, const char *name, int limit, int32_t *out)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(city, name);
    char *end;
    if (!cJSON_IsString(item) || !item->valuestring[0]) return false;
    double value = strtod(item->valuestring, &end);
    if (*end || !isfinite(value) || value < -limit || value > limit) return false;
    *out = (int32_t)(value * 100 + (value >= 0 ? 0.5 : -0.5));
    return true;
}

static bool lookup_city(weather_config_t *cfg, const char *location)
{
    weather_retry_t *retry = &retries[WEATHER_LOOKUP];
    weather_retry_start(retry, rt_tick_get(), true);
    if (!weather_retry_due(retry, rt_tick_get()))
    {
        rt_snprintf(server_detail, sizeof(server_detail), "stage=city-cooldown");
        return false;
    }
    bool is_coord = location && strchr(location, ',') != NULL;
    char path[128], returned_id[WEATHER_CITY_ID_MAX];
    rt_snprintf(path, sizeof(path), "/geo/v2/city/lookup?location=%s&number=1&lang=zh", location);
    cJSON *root = get_json(cfg, path);
    cJSON *cities = cJSON_GetObjectItemCaseSensitive(root, "location");
    cJSON *city = cJSON_GetArrayItem(cities, 0);
    bool ok = false;
    if (!api_ok(root)) goto finish;
    if (!cJSON_IsArray(cities) || !cJSON_IsObject(city))
    {
        LOG_W("stage=city-list no location object");
        rt_snprintf(server_detail, sizeof(server_detail), "stage=city-list");
        goto finish;
    }
    if (!copy_string(returned_id, sizeof(returned_id), city, "id") ||
        !weather_city_id_valid(returned_id) ||
        (!is_coord && strcmp(location, returned_id)))
    {
        LOG_W("stage=city-id missing or mismatched ID");
        rt_snprintf(server_detail, sizeof(server_detail), "stage=city-id");
        goto finish;
    }
    if (!copy_string(cfg->city, sizeof(cfg->city), city, "name") ||
        !parse_coordinate(city, "lat", 90, &cfg->latitude) ||
        !parse_coordinate(city, "lon", 180, &cfg->longitude))
    {
        LOG_W("stage=city-fields invalid name or coordinates");
        rt_snprintf(server_detail, sizeof(server_detail), "stage=city-fields");
        goto finish;
    }
    {
        char province[32] = "", country[32] = "";
        copy_string(province, sizeof(province), city, "adm1");
        copy_string(country, sizeof(country), city, "country");
        rt_snprintf(cfg->city_id, sizeof(cfg->city_id), "%s", returned_id);
        rt_snprintf(cfg->region, sizeof(cfg->region), "%s %s", country, province);
    }
    ok = true;
finish:
    cJSON_Delete(root);
    if (ok && !weather_cancelled()) request_failure = (weather_failure_t){WEATHER_ERROR_NONE, 0};
    else if (request_failure.error == WEATHER_ERROR_NONE) request_failure.error = WEATHER_ERROR_TRANSIENT;
    if (request_failure.error != WEATHER_ERROR_CANCELLED)
        weather_retry_finish(retry, rt_tick_get(), request_failure);
    save_retries();
    if (weather_cancelled()) return false;
    return ok;
}

static bool try_auto_locate(weather_config_t *cfg, bool fetch_if_uncached)
{
    if (!cfg || cfg->manual_city || !weather_config_valid(cfg)) return false;
    char fallback_city[32] = {0};
    overlay_eval_creds(cfg, fallback_city, sizeof(fallback_city));

    epd_cloud_geo_t geo;
    memset(&geo, 0, sizeof(geo));
    if (!epd_cloud_get_cached_geo(&geo) && fetch_if_uncached)
        (void)epd_cloud_fetch_geo_ip(&geo);

    if (geo.valid && (geo.lon != 0.0 || geo.lat != 0.0))
    {
        int32_t lon_e4 = (int32_t)(geo.lon * 10000.0 + (geo.lon >= 0.0 ? 0.5 : -0.5));
        int32_t lat_e4 = (int32_t)(geo.lat * 10000.0 + (geo.lat >= 0.0 ? 0.5 : -0.5));
        unsigned long lon_abs = (unsigned long)(lon_e4 < 0 ? -lon_e4 : lon_e4);
        unsigned long lat_abs = (unsigned long)(lat_e4 < 0 ? -lat_e4 : lat_e4);
        char coord[40];
        rt_snprintf(coord, sizeof(coord), "%s%lu.%04lu,%s%lu.%04lu",
                    lon_e4 < 0 ? "-" : "", lon_abs / 10000ul, lon_abs % 10000ul,
                    lat_e4 < 0 ? "-" : "", lat_abs / 10000ul, lat_abs % 10000ul);
        if (lookup_city(cfg, coord))
        {
            LOG_I("auto-located city=%s (%s) from %s", cfg->city, cfg->city_id, coord);
            return true;
        }
    }

    if (!weather_city_id_valid(cfg->city_id) && weather_city_id_valid(fallback_city))
    {
        if (lookup_city(cfg, fallback_city))
        {
            LOG_I("fallback-located city=%s (%s)", cfg->city, cfg->city_id);
            return true;
        }
    }
    return false;
}

static bool restore_city(weather_config_t *cfg, const char *id)
{
    weather_city_t city;
    if (!weather_history_find(id, &city)) return false;
    rt_snprintf(cfg->city_id, sizeof(cfg->city_id), "%s", city.city_id);
    rt_snprintf(cfg->city, sizeof(cfg->city), "%s", city.city);
    rt_snprintf(cfg->region, sizeof(cfg->region), "%s", city.region);
    cfg->latitude = city.latitude;
    cfg->longitude = city.longitude;
    return true;
}

static bool run_request(const weather_request_t *request)
{
    weather_config_t candidate;
    weather_info_t snapshot;
    weather_result_t completed = {0};
    completed.ticket = request->ticket;
    completed.job = request->job;
    completed.code = WEATHER_RESULT_SYNC_FAILED;
    server_detail[0] = '\0';
    bool ok = false;
    weather_get_config(&candidate);
    weather_get_info(&snapshot);
    if (request->job == WEATHER_JOB_SYNC)
    {
        schedule_refresh(true);
        ok = refresh(&candidate);
        if (ok) completed.code = refresh_complete ? WEATHER_RESULT_SYNC_OK : WEATHER_RESULT_SYNC_PARTIAL;
    }
    else if (request->job == WEATHER_JOB_IMPORT)
    {
        if (epd_eval_is_weather_managed())
        {
            completed.code = WEATHER_RESULT_OPERATION_FAILED;
        }
        else if (weather_store_import(&candidate, &completed.code))
        {
            ok = weather_store_save(&candidate, &snapshot);
            if (ok)
            {
                rt_mutex_take(lock, RT_WAITING_FOREVER);
                config = candidate;
                rt_snprintf(user_api_host, sizeof(user_api_host), "%s", candidate.api_host);
                rt_snprintf(user_api_key, sizeof(user_api_key), "%s", candidate.api_key);
                rt_mutex_release(lock);
                completed.code = WEATHER_RESULT_IMPORT_OK;
            }
            else completed.code = WEATHER_RESULT_CONFIG_SAVE_FAILED;
        }
    }
    else if (request->job == WEATHER_JOB_AUTO_LOCATE)
    {
        if (!weather_config_valid(&candidate))
        {
            completed.code = WEATHER_RESULT_CONFIG_REQUIRED;
        }
        else if (!wait_network())
        {
            completed.code = WEATHER_RESULT_NETWORK_UNAVAILABLE;
        }
        else
        {
            candidate.manual_city = 0;
            if (!try_auto_locate(&candidate, true))
            {
                completed.code = WEATHER_RESULT_AUTO_LOCATE_FAILED;
            }
            else
            {
                (void)weather_history_record(&candidate, true);
                if (strcmp(candidate.city_id, snapshot.city_id)) empty_info(&snapshot, &candidate);
                rt_snprintf(snapshot.city, sizeof(snapshot.city), "%s", candidate.city);
                rt_snprintf(snapshot.region, sizeof(snapshot.region), "%s", candidate.region);
                ok = store_save_safe(&candidate, &snapshot);
                if (ok)
                {
                    publish(&candidate, &snapshot);
                    completed.code = WEATHER_RESULT_CITY_OK;
                    rt_snprintf(completed.city, sizeof(completed.city), "%s", candidate.city);
                }
                else
                {
                    completed.code = WEATHER_RESULT_CITY_SAVE_FAILED;
                }
            }
        }
    }
    else if (request->job == WEATHER_JOB_CITY || request->job == WEATHER_JOB_HISTORY_CITY)
    {
        bool from_history = request->job == WEATHER_JOB_HISTORY_CITY;
        if (from_history && !restore_city(&candidate, request->city_id))
            completed.code = WEATHER_RESULT_HISTORY_NOT_FOUND;
        else if (!from_history && !weather_config_valid(&candidate))
        {
            LOG_W("stage=city-config credentials not configured");
            completed.code = WEATHER_RESULT_CONFIG_REQUIRED;
        }
        else if (!from_history && !wait_network())
        {
            LOG_W("stage=city-network IP route not ready");
            completed.code = WEATHER_RESULT_NETWORK_UNAVAILABLE;
        }
        else if (!from_history && !lookup_city(&candidate, request->city_id))
            completed.code = WEATHER_RESULT_CITY_LOOKUP_FAILED;
        else if (!weather_history_record(&candidate, true))
            completed.code = WEATHER_RESULT_HISTORY_SAVE_FAILED;
        else
        {
            candidate.manual_city = 1;
            if (strcmp(candidate.city_id, snapshot.city_id)) empty_info(&snapshot, &candidate);
            rt_snprintf(snapshot.city, sizeof(snapshot.city), "%s", candidate.city);
            rt_snprintf(snapshot.region, sizeof(snapshot.region), "%s", candidate.region);
            ok = store_save_safe(&candidate, &snapshot);
            if (ok)
            {
                publish(&candidate, &snapshot);
                completed.code = WEATHER_RESULT_CITY_OK;
                rt_snprintf(completed.city, sizeof(completed.city), "%s", candidate.city);
            }
            else
            {
                LOG_W("stage=city-store save failed");
                completed.code = WEATHER_RESULT_CITY_SAVE_FAILED;
            }
        }
    }
    if (ok && (request->job == WEATHER_JOB_IMPORT || request->job == WEATHER_JOB_CITY ||
               request->job == WEATHER_JOB_HISTORY_CITY || request->job == WEATHER_JOB_AUTO_LOCATE))
        schedule_refresh(true);
    completed.success = ok;
    if (!ok) rt_snprintf(completed.detail, sizeof(completed.detail), "%s", server_detail);
    rt_mutex_take(lock, RT_WAITING_FOREVER);
    result = completed;
    rt_mutex_release(lock);
    epd_service_ui_request(service, 0);
    return ok;
}

static void schedule_next_refresh(epd_service_t *context)
{
    weather_config_t current;
    weather_get_config(&current);
    if (!weather_config_valid(&current) || (!weather_city_id_valid(current.city_id) && current.manual_city)) {
        (void)epd_service_schedule(context, -1, false);
        return;
    }
    rt_tick_t now = rt_tick_get();
    rt_tick_t interval = rt_tick_from_millisecond(UPDATE_INTERVAL_MS);
    rt_tick_t elapsed = now - last_period;
    rt_int32_t delay = elapsed >= interval ? 0 : (rt_int32_t)(interval - elapsed);
    for (unsigned i = 0; i < WEATHER_PART_COUNT; ++i) {
        if (weather_retry_due(&retries[i], now)) delay = 0;
        else if (retries[i].pending && !retries[i].blocked &&
                 retries[i].remaining < (uint64_t)delay) delay = (rt_int32_t)retries[i].remaining;
    }
    /* The resident trigger survives a default RELEASE without keeping this
     * worker or module alive. Offline due work waits for a network event. */
    (void)epd_service_schedule(context, delay, true);
}

static void worker_entry(epd_service_t *context)
{
    rt_tick_t interval = rt_tick_from_millisecond(UPDATE_INTERVAL_MS);
    if (!lock || !requests) return;
    rt_mutex_take(lock, RT_WAITING_FOREVER);
    service = context;
    rt_mutex_release(lock);
    epd_service_set_reclaimable(context, true);
    if (!retry_initialized)
    {
        last_period = rt_tick_get();
        schedule_refresh(false);
    }

    while (!weather_cancelled())
    {
        weather_request_t request;
        if (rt_mq_recv(requests, &request, sizeof(request), 0) == RT_EOK)
        {
            (void)epd_service_schedule(context, -1, false);
            run_request(&request);
            schedule_next_refresh(context);
            epd_service_reclaim_release(context);
            continue;
        }
        rt_tick_t now = rt_tick_get();
        if ((rt_tick_t)(now - last_period) >= interval)
        {
            last_period = now;
            schedule_refresh(false);
        }
        rt_int32_t wait = interval - (rt_tick_t)(now - last_period);
        bool due = false;
        for (unsigned i = 0; i < WEATHER_PART_COUNT; ++i)
        {
            due |= weather_retry_due(&retries[i], now);
            if (retries[i].pending && !retries[i].blocked && retries[i].remaining &&
                retries[i].remaining < (uint64_t)wait) wait = (rt_int32_t)retries[i].remaining;
        }
        weather_config_t current;
        weather_get_config(&current);
        if (due && network_ready() && weather_config_valid(&current) &&
            (weather_city_id_valid(current.city_id) || !current.manual_city))
        {
            /* Timed refresh is accepted work just like a queued user refresh. */
            if (epd_service_reclaim_hold(context)) {
                (void)epd_service_schedule(context, -1, false);
                refresh(&current);
                schedule_next_refresh(context);
                epd_service_reclaim_release(context);
                continue;
            }
        }
        schedule_next_refresh(context);
        epd_service_wait(service, wait);
    }
    weather_request_t abandoned;
    while (rt_mq_recv(requests, &abandoned, sizeof(abandoned), 0) == RT_EOK)
        epd_service_reclaim_release(context);
    /* Default quiesce may win before the first wait. Explicit stop rejects
     * this final registration through its resident trigger generation. */
    schedule_next_refresh(context);
    save_retries();
    rt_mutex_take(lock, RT_WAITING_FOREVER);
    service = NULL;
    result.busy = false;
    result.success = false;
    result.code = WEATHER_RESULT_CANCELLED;
    result.city[0] = result.detail[0] = '\0';
    rt_mutex_release(lock);
}

static rt_err_t weather_service_init(void)
{
    if (requests) return RT_EOK;
    if (!lock) lock = rt_mutex_create("wx_lock", RT_IPC_FLAG_PRIO);
    if (!lock) return -RT_ENOMEM;
    memset(&config, 0, sizeof(config));
    empty_info(&info, &config);
    if (weather_store_load(&config, &info))
    {
        rt_snprintf(user_api_host, sizeof(user_api_host), "%s", config.api_host);
        rt_snprintf(user_api_key, sizeof(user_api_key), "%s", config.api_key);
        weather_config_t eff = config;
        overlay_eval_creds(&eff, NULL, 0);
        if (!weather_config_valid(&eff) || strcmp(info.city_id, config.city_id) ||
            info.forecast_count < 0 || info.forecast_count > WEATHER_FORECAST_MAX)
            empty_info(&info, &config);
        info.state = info.valid ? WEATHER_STATE_CACHED : WEATHER_STATE_IDLE;
    }
    info.revision = 1;
    {
        weather_config_t eff = config;
        overlay_eval_creds(&eff, NULL, 0);
        retry_owner = eff;
        retry_initialized = weather_store_retry_load(&eff, retries, &last_period);
    }
    if (!weather_history_init())
    {
        rt_mutex_delete(lock);
        lock = RT_NULL;
        return -RT_ENOMEM;
    }
    /* Seed before pages can take their first history snapshot. */
    if (config.city[0] && weather_city_id_valid(config.city_id) &&
        !weather_history_record(&config, false)) LOG_W("city history seed failed");
    requests = rt_mq_create("wx_jobs", sizeof(weather_request_t), 2, RT_IPC_FLAG_FIFO);
    if (!requests)
    {
        weather_history_deinit();
        rt_mutex_delete(lock);
        lock = RT_NULL;
        return -RT_ENOMEM;
    }
    return RT_EOK;
}

bool weather_service_ready(void) { return lock && requests; }

/* dlopen initializes the model before either a page or the worker can use it. */
static void weather_module_init(void)
{
    weather_json_init();
    weather_service_init();
}

static void weather_module_cleanup(void)
{
    /* Both the UI reference and the cooperative worker reference are gone. */
    if (requests) rt_mq_delete(requests);
    weather_history_deinit();
    if (lock) rt_mutex_delete(lock);
    requests = NULL;
    lock = NULL;
    service = NULL;
    summary_published = false;
}

MODULE_INIT_DEF(weather_module_init)
MODULE_CLEANUP_DEF(weather_module_cleanup)

static bool weather_service_ui_process(epd_service_t *context, bool stopping)
{
    if (stopping)
    {
        if (retry_dirty) LOG_W("retry state not saved; stopping with memory-only cooldown");
        summary_published = false;
        summary_revision = summary_locale_revision = 0;
        return true;
    }
    epd_service_ui_watch(context, EPD_SERVICE_UI_DISPLAY | EPD_SERVICE_UI_SETTINGS);
    weather_ui_process();
    weather_info_t snapshot;
    /* The revision belongs to the same copy as the displayed business data. */
    weather_get_info(&snapshot);
    uint32_t locale_revision = epd_locale_revision();
    if (!summary_published || snapshot.revision != summary_revision ||
        locale_revision != summary_locale_revision)
    {
        char text[128];
        if (snapshot.parts[WEATHER_NOW].valid)
            EPD_FMT_weather_summary(text, sizeof(text), snapshot.city, snapshot.text, snapshot.temperature);
        else
            rt_snprintf(text, sizeof(text), "%s", epd_get_str(weather_no_data));
        epd_service_publish_summary(context, text);
        summary_revision = snapshot.revision;
        summary_locale_revision = locale_revision;
        summary_published = true;
    }
    return false;
}

int weather_command(int argc, char **argv);
const epd_background_t epd_app_background = {
    .run = worker_entry, .stack_size = 12288, .priority = 21, .network = true,
    .command = weather_command, .ui_process = weather_service_ui_process
};

rt_err_t weather_request_job(weather_job_t job, const char *city_id, uint32_t *ticket)
{
    weather_request_t request = {0};
    if (!requests) return -RT_ERROR;
    if (job <= WEATHER_JOB_NONE || job > WEATHER_JOB_AUTO_LOCATE ||
        ((job == WEATHER_JOB_CITY || job == WEATHER_JOB_HISTORY_CITY) &&
         !weather_city_id_valid(city_id))) return -RT_EINVAL;
    rt_mutex_take(lock, RT_WAITING_FOREVER);
    if (!requests || !service || weather_cancelled()) { rt_mutex_release(lock); return -RT_EBUSY; }
    if (result.busy) { rt_mutex_release(lock); return -RT_EBUSY; }
    if (!epd_service_reclaim_hold(service)) { rt_mutex_release(lock); return -RT_EBUSY; }
    weather_result_t previous = result;
    memset(&result, 0, sizeof(result));
    if (++next_ticket == 0) ++next_ticket;
    request.job = job;
    request.ticket = next_ticket;
    if (city_id) rt_snprintf(request.city_id, sizeof(request.city_id), "%s", city_id);
    result.job = job;
    result.ticket = request.ticket;
    result.busy = true;
    result.code = WEATHER_RESULT_WORKING;
    rt_err_t ret = rt_mq_send(requests, &request, sizeof(request));
    if (ret == RT_EOK) { if (ticket) *ticket = request.ticket; epd_service_wake(service); }
    else
    {
        result = previous;
        epd_service_reclaim_release(service);
    }
    rt_mutex_release(lock);
    return ret;
}

void weather_get_result(weather_result_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!lock) return;
    rt_mutex_take(lock, RT_WAITING_FOREVER);
    *out = result;
    rt_mutex_release(lock);
}

void weather_get_config(weather_config_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!lock) return;
    rt_mutex_take(lock, RT_WAITING_FOREVER);
    *out = config;
    rt_mutex_release(lock);
    overlay_eval_creds(out, NULL, 0);
}

bool weather_get_info(weather_info_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!lock) return false;
    rt_mutex_take(lock, RT_WAITING_FOREVER);
    *out = info;
    rt_mutex_release(lock);
    return out->valid;
}

weather_state_t weather_get_state(void)
{
    if (!lock) return WEATHER_STATE_IDLE;
    rt_mutex_take(lock, RT_WAITING_FOREVER);
    weather_state_t state = info.state;
    rt_mutex_release(lock);
    return state;
}

rt_err_t weather_request_refresh(void)
{
    return weather_request_job(WEATHER_JOB_SYNC, RT_NULL, RT_NULL);
}

rt_err_t weather_set_city(const char *city_id)
{
    return weather_request_job(WEATHER_JOB_CITY, city_id, RT_NULL);
}

static void coordinate_text(char *buffer, size_t capacity, int32_t coordinate)
{
    unsigned absolute = coordinate < 0 ? -coordinate : coordinate;
    rt_snprintf(buffer, capacity, "%s%u.%02u", coordinate < 0 ? "-" : "", absolute / 100, absolute % 100);
}

static bool fetch_air(const weather_config_t *cfg, weather_info_t *out)
{
    char path[128], latitude[16], longitude[16];
    coordinate_text(latitude, sizeof(latitude), cfg->latitude);
    coordinate_text(longitude, sizeof(longitude), cfg->longitude);
    rt_snprintf(path, sizeof(path), "/airquality/v1/current/%s/%s?lang=zh", latitude, longitude);
    cJSON *root = get_json(cfg, path);
    bool ok = false;
    if (!root) return false;
    if (cJSON_GetObjectItemCaseSensitive(root, "error"))
    {
        api_ok(root);
        cJSON_Delete(root);
        return false;
    }
    cJSON *indexes = cJSON_GetObjectItemCaseSensitive(root, "indexes"), *item;
    /* Keep China's AQI scale; do not substitute a different international index. */
    cJSON_ArrayForEach(item, indexes)
    {
        cJSON *code = cJSON_GetObjectItemCaseSensitive(item, "code");
        if (cJSON_IsString(code) && !strcmp(code->valuestring, "cn-mee"))
        {
            int value = number(item, "aqi", 0, 500);
            if (value != WEATHER_MISSING)
            {
                out->aqi = value;
                out->aqi_category[0] = '\0';
                struct tm received;
                out->parts[WEATHER_AIR].update_time[0] = '\0';
                /* Air v1 has no provider timestamp; record local receipt time. */
                if (system_time_get_local(&received))
                    strftime(out->parts[WEATHER_AIR].update_time,
                             sizeof(out->parts[WEATHER_AIR].update_time), "%Y-%m-%dT%H:%M:%S", &received);
                ok = true;
                copy_string(out->aqi_category, sizeof(out->aqi_category), item, "category");
            }
            break;
        }
    }
    cJSON_Delete(root);
    return ok;
}

static void publish(const weather_config_t *cfg, weather_info_t *data)
{
    rt_mutex_take(lock, RT_WAITING_FOREVER);
    data->revision = info.revision + 1;
    config = *cfg;
    if (epd_eval_is_weather_managed())
    {
        rt_snprintf(config.api_host, sizeof(config.api_host), "%s", user_api_host);
        rt_snprintf(config.api_key, sizeof(config.api_key), "%s", user_api_key);
    }
    info = *data;
    rt_mutex_release(lock);
    epd_service_ui_request(service, 0);
}

static bool refresh(const weather_config_t *cfg_in)
{
    weather_config_t active = *cfg_in;
    overlay_eval_creds(&active, NULL, 0);
    const weather_config_t *cfg = &active;
    weather_info_t fresh;
    bool updated = false;
    refresh_complete = false;
    if (!weather_config_valid(&active) || !wait_network())
        return false;
    if (!active.manual_city && !weather_city_id_valid(active.city_id))
    {
        if (try_auto_locate(&active, true))
        {
            weather_get_info(&fresh);
            if (strcmp(fresh.city_id, active.city_id)) empty_info(&fresh, &active);
            rt_snprintf(fresh.city, sizeof(fresh.city), "%s", active.city);
            rt_snprintf(fresh.region, sizeof(fresh.region), "%s", active.region);
            publish(&active, &fresh);
            (void)store_save_safe(&active, &fresh);
        }
    }
    weather_get_info(&fresh);
    if (strcmp(fresh.city_id, cfg->city_id)) empty_info(&fresh, cfg);
    if (!weather_config_valid(cfg) || !weather_city_id_valid(cfg->city_id))
        return false;
    fresh.state = WEATHER_STATE_REFRESHING;
    publish(cfg, &fresh);
    for (unsigned i = 0; i < WEATHER_PART_COUNT && !weather_cancelled(); ++i)
    {
        if (!weather_retry_due(&retries[i], rt_tick_get())) continue;
        weather_info_t candidate = fresh;
        char path[128];
        bool parsed;
        if (i == WEATHER_AIR) parsed = fetch_air(cfg, &candidate);
        else
        {
            rt_snprintf(path, sizeof(path), "/v7/weather/%s?location=%s&lang=zh",
                        i == WEATHER_NOW ? "now" : "7d", cfg->city_id);
            cJSON *root = get_json(cfg, path);
            parsed = i == WEATHER_NOW ? parse_now(root, &candidate) : parse_daily(root, &candidate);
            cJSON_Delete(root);
        }
        if (weather_cancelled())
        {
            if (request_failure.error == WEATHER_ERROR_RATE_LIMIT ||
                request_failure.error == WEATHER_ERROR_REJECTED || request_failure.retry_after)
            {
                weather_retry_finish(&retries[i], rt_tick_get(), request_failure);
                save_retries();
            }
            break;
        }
        if (parsed)
        {
            fresh = candidate;
            fresh.parts[i].valid = true;
            fresh.valid = true;
            updated = true;
            request_failure = (weather_failure_t){WEATHER_ERROR_NONE, 0};
        }
        else if (request_failure.error == WEATHER_ERROR_NONE)
            request_failure.error = WEATHER_ERROR_TRANSIENT;
        fresh.parts[i].error = request_failure.error;
        weather_retry_finish(&retries[i], rt_tick_get(), request_failure);
        save_retries();
        if (!parsed)
            LOG_W("part=%u error=%u attempts=%u blocked=%d", i, (unsigned)request_failure.error,
                  retries[i].attempts, retries[i].blocked);
        /* Each validated part becomes visible before the next request. */
        publish(cfg, &fresh);
        if (parsed && !store_save_safe(cfg, &fresh)) LOG_W("weather cache save failed");
    }
    refresh_complete = true;
    for (unsigned i = 0; i < WEATHER_PART_COUNT; ++i)
        if (!fresh.parts[i].valid || fresh.parts[i].error != WEATHER_ERROR_NONE || retries[i].pending)
            refresh_complete = false;
    fresh.state = updated ? WEATHER_STATE_UPDATED : fresh.valid ? WEATHER_STATE_CACHED : WEATHER_STATE_FAILED;
    rt_snprintf(fresh.status, sizeof(fresh.status), "%s",
                refresh_complete ? "updated" : updated ? "partial" : "sync_failed");
    publish(cfg, &fresh);
    if (updated)
    {
        if (!store_save_safe(cfg, &fresh)) LOG_W("weather cache save failed");
        if (!weather_history_record(cfg, false)) LOG_W("city history save failed");
    }
    return updated;
}
