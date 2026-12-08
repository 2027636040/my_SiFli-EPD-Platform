---
title: "Verified Code Patterns"
description: "High-frequency Dynamic App code patterns verified against real C headers: scale-aware pages, i18n, atomic record persistence, Managed Background Services, synchronous HTTPS, Cold-State Checkpoints, and AI/speech integration."
---

# Verified Code Patterns

Every code pattern on this page has been verified directly against the repository's real C headers (`epd_app.h`, `storage_file.h`, `app_service.h`, `network.h`, `epd_http.h`, `epd_cold_runtime.h`) and platform constraints. For complete compilable projects, see the [Examples & Templates Source Index](/en/guides/examples/).

## 1. Minimal Compliant App & Responsive Layout

- Compliant `app.json` (ABI v2, positive integer `version` / `data_version`, standard `zh_cn` / `en_us` locale codes):

```json
{
  "abi": 2,
  "id": "myapp",
  "version": 1,
  "data_version": 1,
  "name": "示例应用",
  "default_locale": "zh_cn",
  "localized_names": {
    "zh_cn": "示例应用",
    "en_us": "My App"
  },
  "background": false
}
```

- Compliant `i18n/strings.json` (must contain the two-level `locales` and `strings` structure):

```json
{
  "locales": ["zh_cn", "en_us"],
  "strings": {
    "myapp_title": { "zh_cn": "示例应用", "en_us": "My App" },
    "myapp_count": { "zh_cn": "点击次数：%u", "en_us": "Taps: %u" },
    "myapp_tap": { "zh_cn": "点击计数", "en_us": "Tap" }
  }
}
```

- Page skeleton responding dynamically to UI scale and language changes:

```c
#define LOG_TAG "myapp"
#include <rtdbg.h>
#include <string.h>
#include "platform/epd_app.h"
#include "platform/epd_i18n.h"
#include "platform/epd_locale.h"
#include "services/app_service.h"

EPD_APP_DEFINE("myapp");
MODULE_INIT_DEF(NULL)
MODULE_CLEANUP_DEF(NULL)

typedef struct {
    lv_obj_t *screen;
    lv_obj_t *back_btn;
    lv_obj_t *title_label;
    lv_obj_t *count_label;
    lv_obj_t *action_btn;
    uint32_t  count;
    uint32_t  scale_rev;
    uint32_t  locale_rev;
} myapp_page_t;

static void update_texts(myapp_page_t *p)
{
    char buf[64];
    bool ok = epd_app_text(p->title_label, epd_get_str(myapp_title));
    EPD_FMT_myapp_count(buf, sizeof(buf), (unsigned)p->count);
    ok = epd_app_text(p->count_label, buf) && ok;
    lv_obj_t *btn_lbl = lv_obj_get_child(p->action_btn, 0);
    if (btn_lbl) {
        ok = epd_app_text(btn_lbl, epd_get_str(myapp_tap)) && ok;
    }
    if (ok) {
        p->locale_rev = epd_locale_revision();
    }
}

static void relayout(myapp_page_t *p)
{
    lv_area_t area;
    epd_ui_content_area(p->screen, &area);
    int32_t m = area.x1;
    int32_t gap = epd_ui_px(24);
    int32_t w = lv_area_get_width(&area);
    const lv_font_t *tf = epd_app_font_role(EPD_FONT_TITLE);
    const lv_font_t *bf = epd_app_font_role(EPD_FONT_BODY);

    epd_app_back_button_layout(p->back_btn, epd_ui_px(24), epd_ui_px(81) + tf->line_height / 2);
    int32_t title_x = m + epd_ui_touch(60) + epd_ui_px(16);
    lv_obj_set_pos(p->title_label, title_x, epd_ui_px(81));
    lv_obj_set_width(p->title_label, area.x2 + 1 - title_x);
    lv_obj_set_style_text_font(p->title_label, tf, 0);

    int32_t y = area.y1 + gap;
    lv_obj_set_pos(p->count_label, m, y);
    lv_obj_set_width(p->count_label, w);
    lv_obj_set_style_text_font(p->count_label, bf, 0);

    y += epd_ui_px(80);
    lv_obj_set_pos(p->action_btn, m, y);
    lv_obj_set_size(p->action_btn, w, epd_ui_touch(72));
    lv_obj_t *btn_lbl = lv_obj_get_child(p->action_btn, 0);
    if (btn_lbl) {
        lv_obj_set_style_text_font(btn_lbl, bf, 0);
        lv_obj_set_width(btn_lbl, w - epd_ui_px(24));
        lv_obj_center(btn_lbl);
    }
    p->scale_rev = epd_ui_scale_revision();
}

static void on_tap(lv_event_t *e)
{
    myapp_page_t *p = lv_event_get_user_data(e);
    p->count++;
    update_texts(p);
}

static void on_ui_event(uint32_t events, void *user)
{
    myapp_page_t *p = user;
    if (events & (EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY)) {
        if (p->scale_rev != epd_ui_scale_revision()) relayout(p);
        if (p->locale_rev != epd_locale_revision()) update_texts(p);
    }
}

static void page_handler(gui_app_msg_type_t type, void *param)
{
    (void)param;
    myapp_page_t *p = gui_app_this_page_memory();
    switch (type) {
    case GUI_APP_MSG_ONSTART:
        memset(p, 0, sizeof(*p));
        p->screen = lv_screen_active();
        epd_app_object_init(p->screen);
        epd_app_header(p->screen);
        epd_app_input_group(p->screen);
        p->back_btn = epd_app_back_button(p->screen); /* Automatically binds epd_app_input_back internally */
        p->title_label = epd_app_label(p->screen, "", 0, 0, 100, epd_app_font_role(EPD_FONT_TITLE));
        p->count_label = epd_app_label(p->screen, "", 0, 0, 100, epd_app_font_role(EPD_FONT_BODY));
        p->action_btn = epd_app_button(p->screen, 0, 0, 100, 60, "", on_tap, p);
        epd_app_ui_listen(p->screen, EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY, on_ui_event, p);
        relayout(p);
        update_texts(p);
        break;
    case GUI_APP_MSG_ONRESUME:
        if (p->scale_rev != epd_ui_scale_revision()) relayout(p);
        if (p->locale_rev != epd_locale_revision()) update_texts(p);
        break;
    case GUI_APP_MSG_ONSTOP:
        LOG_I("page closed count=%lu", (unsigned long)p->count);
        break;
    default:
        break;
    }
}

int app_main(intent_t intent)
{
    (void)intent;
    return gui_app_regist_msg_handler_ext("myapp", page_handler, NULL, sizeof(myapp_page_t));
}
```

## 2. Safe Record Persistence (`storage_record_load/save`)

`storage_app_path()` does not create directories automatically, its 5th parameter `relative` **must never be `NULL`** (pass `""` to obtain the directory root path), and all record read/write functions return **`bool`** (never compare them against `RT_EOK`):

```c
#define LOG_TAG "cfg"
#include <rtdbg.h>
#include <string.h>
#include "services/storage_file.h"

#define CFG_MAGIC   0x4D594346u
#define CFG_VERSION 1u

typedef struct {
    uint32_t interval_min;
    uint8_t  auto_sync;
    uint8_t  reserved[3];
} app_cfg_t;

static bool load_cfg(app_cfg_t *out)
{
    char path[STORAGE_PATH_MAX];
    app_cfg_t loaded;
    memset(out, 0, sizeof(*out));
    out->interval_min = 30u;
    out->auto_sync = 1u;
    if (!storage_app_path(path, sizeof(path), "myapp", STORAGE_APP_DATA, "cfg.bin") ||
        !storage_record_load(path, CFG_MAGIC, CFG_VERSION, &loaded, sizeof(loaded))) {
        return false; /* Keep defaults in out on validation failure to avoid partial reads or bad-CRC corruption */
    }
    *out = loaded;
    return true;
}

static bool save_cfg(const app_cfg_t *cfg)
{
    char dir[STORAGE_PATH_MAX];
    char path[STORAGE_PATH_MAX];
    if (storage_changing() || !storage_app_available("myapp")) {
        return false;
    }
    if (!storage_app_path(dir, sizeof(dir), "myapp", STORAGE_APP_DATA, "") ||
        !storage_mkdirs(dir)) {
        LOG_E("mkdir failed");
        return false;
    }
    if (!storage_app_path(path, sizeof(path), "myapp", STORAGE_APP_DATA, "cfg.bin")) {
        return false;
    }
    return storage_record_save(path, CFG_MAGIC, CFG_VERSION, cfg, sizeof(*cfg));
}
```

## 3. Managed Background Service & Synchronous HTTPS Request

Issue synchronous HTTPS requests from a Managed Background Service worker thread using `modules/common/http/epd_http.h` (add `../common/http` to `CPPPATH` in `SConscript` and include `../common/http/SConscript` with `variant_dir` + `duplicate=0`; see [HTTPS Network Requests](http-client.md)), paired with a Sleep Lock (returning `bool`) and cancellation checks:

```c
#define LOG_TAG "sync"
#include <rtdbg.h>
#include "epd_http.h"
#include "services/app_service.h"
#include "services/net/network.h"

static bool http_is_cancelled(void *user)
{
    return epd_service_cancelled((epd_service_t *)user);
}

/* Truncate cleanly on a valid UTF-8 code-point boundary to <= 95 bytes so multi-byte characters are never split */
static void format_utf8_summary(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t max_len = cap - 1u;
    if (max_len > 95u) max_len = 95u;
    size_t n = 0;
    while (src[n] != '\0' && n < max_len) {
        n++;
    }
    if (src[n] != '\0' && ((unsigned char)src[n] & 0xC0u) == 0x80u) {
        while (n > 0 && ((unsigned char)src[n - 1] & 0xC0u) == 0x80u) {
            n--;
        }
        if (n > 0) n--; /* Back up past the leading byte of the split multi-byte sequence */
    }
    for (size_t i = 0; i < n; i++) {
        dst[i] = (src[i] == '\r' || src[i] == '\n') ? ' ' : src[i];
    }
    dst[n] = '\0';
}

static void fetch_remote_summary(epd_service_t *service)
{
    if (!network_ready()) {
        return;
    }
    if (!epd_service_sleep_acquire(service)) {
        return;
    }

    epd_http_request_t req = {
        .host = "api.example.com",
        .path = "/v1/summary",
        .method = "GET",
        .timeout_ms = 15000u,
        .body_limit = 32768u,
        .cancelled = http_is_cancelled,
        .user = service,
    };
    epd_http_response_t resp = {0};

    if (epd_http_perform(&req, &resp) && resp.status == 200 && resp.body) {
        char summary[96];
        format_utf8_summary(summary, sizeof(summary), resp.body);
        epd_service_publish_summary(service, summary);
        epd_service_ui_request(service, 0u);
    } else {
        LOG_W("request failed status=%d stage=%s detail=%d",
              resp.status, resp.stage ? resp.stage : "none", resp.detail);
    }

    epd_http_response_clear(&resp);
    epd_service_sleep_release(service);
}

static void sync_worker(epd_service_t *service)
{
    while (!epd_service_cancelled(service)) {
        uint32_t ev = epd_service_wait(service, RT_TICK_PER_SECOND * 60);
        if (ev & EPD_SERVICE_STOP) {
            break;
        }
        if (ev & (EPD_SERVICE_WAKE | EPD_SERVICE_NETWORK)) {
            fetch_remote_summary(service);
        }
    }
}

const epd_background_t epd_app_background = {
    .run = sync_worker,
    .stack_size = 8192u,
    .priority = 24u,
    .network = true,
};
```

## 4. Lightweight Cold-State Checkpoint (`epd_checkpoint_*`)

To restore compact business state across module unloads (up to 4,084 bytes), use `platform/epd_cold_runtime.h` (see `docs/examples/managed_app/demo_state.c` for a full reference implementation):

```c
#include <string.h>
#include "platform/epd_app.h"

typedef struct {
    uint32_t counter;
    epd_checkpoint_t handle;
} demo_model_t;

static bool capture_cb(void *user, void *bytes, size_t capacity, size_t *size)
{
    demo_model_t *m = user;
    if (!bytes || !size || capacity < sizeof(m->counter)) return false;
    memcpy(bytes, &m->counter, sizeof(m->counter));
    *size = sizeof(m->counter);
    return true;
}

static bool restore_cb(void *user, const void *buffer, size_t size)
{
    demo_model_t *m = user;
    if (size != sizeof(m->counter)) return false;
    memcpy(&m->counter, buffer, sizeof(m->counter));
    return true;
}

static void detach_cb(void *user)
{
    demo_model_t *m = user;
    m->handle = 0;
}

static bool init_checkpoint(demo_model_t *m)
{
    epd_checkpoint_spec_t spec = {
        .key = "counter",
        .format_version = 1u,
        .source_version = 1u,
        .maximum_bytes = sizeof(m->counter),
        .optional = true,
        .user = m,
        .capture = capture_cb,
        .restore = restore_cb,
        .detach = detach_cb,
    };
    if (!epd_checkpoint_register(&spec, &m->handle)) {
        return false;
    }
    epd_app_background_policy_t policy = {
        .mode = EPD_APP_BG_STATE,
        .group = EPD_APP_TASK_GROUP_NONE,
        .after_tasks = EPD_APP_BG_RELEASE,
    };
    if (epd_app_background_set(&policy, NULL) != EPD_MEMORY_OK) {
        epd_checkpoint_unregister(m->handle);
        m->handle = 0;
        return false;
    }
    return true;
}
```

Call `if (epd_checkpoint_changed(m->handle)) { m->counter++; }` to mark a dirty revision before every mutation to `m->counter`; the platform automatically invokes `capture_cb` and persists the Cold-State Checkpoint (`epd_checkpoint_*`) upon low-memory reclamation or exit.

## 5. More Complete Compilable Examples

- **AI Streaming Summary + Service Summary + TTS Read-Aloud**: [docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c)
- **Managed Asynchronous Operations + Quota Expansion + Shared Image Decoding**: [docs/examples/managed_app/README.md](../../examples/managed_app/README.md)
- **All Built-in & Official Application Source Code**: [Examples & Templates Source Index](/en/guides/examples/)
