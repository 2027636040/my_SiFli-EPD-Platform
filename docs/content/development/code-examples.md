---
title: "可验证代码模式集"
description: "经过真实 C 头文件核验的高频动态应用代码模式：缩放页面、多语言、配置记录保存、后台服务、同步 HTTPS、冷状态检查点与 AI/语音调用。"
---

# 可验证代码模式集

本页所有代码模式均对照仓库真实头文件（`epd_app.h`、`storage_file.h`、`app_service.h`、`network.h`、`epd_http.h`、`epd_cold_runtime.h`）与平台约束编写。完整可编译工程请直接参阅 [示例与模板源码索引](/guides/examples/)。

## 一、最小合规应用与响应式布局

- 规范 `app.json`（ABI v2、正整数 `version`/`data_version`、标准 `zh_cn`/`en_us` 地区码）：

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

- 规范 `i18n/strings.json`（必须包含 `locales` 与 `strings` 两层结构）：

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

- 响应界面缩放与语言切换的页面骨架：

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
        p->back_btn = epd_app_back_button(p->screen); /* 内部已自动绑定 epd_app_input_back */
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

## 二、安全的记录持久化（`storage_record_load/save`）

`storage_app_path()` 不自动创建目录，第 5 参数 `relative` **不可传 `NULL`**（取目录根路径须传 `""`），且全部记录读写函数返回 **`bool`**（切勿与 `RT_EOK` 比较）：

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
        return false; /* 校验失败时保留 out 中的默认值，避免被半读/坏 CRC 字节覆盖 */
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

## 三、受管后台服务与同步 HTTPS 请求

在工作线程中使用 `modules/common/http/epd_http.h` 发起同步 HTTPS 请求（须在 `SConscript` 中将 `../common/http` 加入 `CPPPATH` 并以 `variant_dir` + `duplicate=0` 引入 `../common/http/SConscript`，详见 [HTTPS 网络请求](http-client.md)），配合休眠锁（返回 `bool`）与取消检查：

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

/* 按完整 UTF-8 码点边界截断至 <= 95 字节有效文本，防止多字节中文在末尾被截成半个字符 */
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
        if (n > 0) n--; /* 退回被截断多字节字符的起始字节 */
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

## 四、轻量化冷状态检查点（`epd_checkpoint_*`）

跨模块卸载恢复小型业务状态（上限 4084 字节）时，使用 `platform/epd_cold_runtime.h`（完整实现参考 `docs/examples/managed_app/demo_state.c`）：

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

每次修改 `m->counter` 前调用 `if (epd_checkpoint_changed(m->handle)) { m->counter++; }` 标记脏修订，平台在低内存回收或退出时自动触发 `capture_cb` 并落盘。

## 五、更多完整可编译范例

- **AI 流式摘要 + 服务摘要发布 + TTS 朗读**：[docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c)
- **受管异步操作 + 容量扩容 + 公共图片**：[docs/examples/managed_app/README.md](../../examples/managed_app/README.md)
- **全部内置与官方应用源码**：[示例与模板源码索引](/guides/examples/)
