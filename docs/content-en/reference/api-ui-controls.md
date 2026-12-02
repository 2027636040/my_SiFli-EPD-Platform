---
title: "UI Controls & Refresh API"
description: "Page declaration, E-Ink UI controls, physical key listeners, UI scale metrics, and refresh scheduling interfaces provided by platform/epd_app.h and platform/epd_ui_scale.h."
---

# UI Controls & Refresh API

Header: `#include "platform/epd_app.h"` (source: [epd_app.h](../../../src/ui/platform/epd_app.h), which automatically includes `epd_ui_scale.h`, `epd_memory.h`, `services/app_background.h`, `epd_widget.h`, and the Managed Asynchronous Operation / Cold-State Checkpoint headers). Unless explicitly stated otherwise, all APIs on this page may only be called from the **UI thread**.

## Module Entry & Page Control

```c
#define EPD_APP_ABI 2u
EPD_APP_DEFINE("myapp");

typedef struct {
    uint32_t abi;
    const char *id;
} epd_app_info_t;

bool epd_app_ui_listen(lv_obj_t *screen, uint32_t events,
                       void (*notify)(uint32_t events, void *user), void *user);
void epd_app_page_start_failed(int error);
```

- `epd_app_ui_listen()` binds a UI-level event bitmask (defined in `services/app_service.h`, such as `EPD_SERVICE_UI_SETTINGS` covering UI scale and locale changes, combinable as needed with `EPD_SERVICE_UI_DISPLAY`, `EPD_SERVICE_UI_STORAGE`, etc.) to the given `screen`; pass `NULL` for `notify` (or `events = 0`) to unsubscribe, and bindings are automatically detached when `screen` is deleted.
- `epd_app_page_start_failed(error)` reports an unrecoverable error during `GUI_APP_MSG_ONSTART` so the navigation framework cleanly aborts the page launch without disrupting any resident Managed Background Service.

## Page Declaration & Display Orientation

```c
void epd_app_object_init(lv_obj_t *obj);
void epd_app_header(lv_obj_t *screen);
void epd_app_header_refresh(lv_obj_t *screen);
void epd_app_set_immersive(lv_obj_t *screen, bool immersive);
bool epd_app_reader_landscape(lv_obj_t *screen, bool enabled);
void epd_app_defer_first_frame(lv_obj_t *screen, bool defer);
```

| Function | Description |
| --- | --- |
| `epd_app_object_init(obj)` | Initializes baseline E-Ink styling on a screen or container (white background, no default scrollbars or borders). |
| `epd_app_header(screen)` | Declares a standard page and enables the scaled system status header; the registration is automatically released when `screen` is deleted. |
| `epd_app_header_refresh(screen)` | Explicitly refreshes the system status header display. |
| `epd_app_set_immersive(screen, immersive)` | Toggles full-bleed immersive mode (content renders beneath the status header area while preserving the top-edge swipe-down gesture for notifications and Control Center). |
| `epd_app_reader_landscape(screen, enabled)` | Requests landscape orientation (`LV_DISPLAY_ROTATION_270`) for the active reading page; global system overlays remain in portrait, and the call returns `false` when unsupported. |
| `epd_app_defer_first_frame(screen, defer)` | Defers initial frame submission by up to `100 ms` (without blocking input or timers; repeated calls do not extend the deadline) while preparing first-paint content asynchronously; call with `defer = false` once ready or when leaving the page. |

## Basic Controls & Text Updates

```c
lv_obj_t *epd_app_label(lv_obj_t *parent, const char *text,
                        int x, int y, int width, const lv_font_t *font);
lv_obj_t *epd_app_centered_label(lv_obj_t *parent, const char *text,
                                 int x, int y, int width, const lv_font_t *font);
lv_obj_t *epd_app_panel(lv_obj_t *parent, int x, int y, int width, int height);
lv_obj_t *epd_app_icon(lv_obj_t *parent, const lv_image_dsc_t *src, int x, int y);
lv_obj_t *epd_app_button(lv_obj_t *parent, int x, int y, int width, int height,
                         const char *text, lv_event_cb_t callback, void *data);
lv_obj_t *epd_app_back_button(lv_obj_t *screen);
lv_obj_t *epd_app_back_button_cb(lv_obj_t *parent, lv_event_cb_t callback, void *data);
void epd_app_back_button_layout(lv_obj_t *button, int32_t x, int32_t center_y);

bool epd_app_text(lv_obj_t *label, const char *text);
bool epd_app_status_text(lv_obj_t *label, const char *text);
void epd_app_status_begin(void);
void epd_app_status_end(void);
```

- `epd_app_button()` creates a high-contrast E-Ink button and automatically adds it to the nearest managed input group.
- `epd_app_text()` caches the previous string internally and performs change detection to avoid redundant repaints when content is unchanged. **Returning `false` indicates that allocating the duplicate text buffer failed; keep your dirty flag set so the update retries on the next cycle.**
- `epd_app_status_text()` targets auto-updating status labels and is governed by the partial-refresh budget; to scope frequent status or progress widget updates (such as playback clocks and progress bars) to `CHANGE_STATUS` without incrementing the global periodic full-refresh counter, wrap them with a paired `epd_app_status_begin()` / `epd_app_status_end()` on the UI thread.
- Font lookup: `epd_app_font()` (body font), `epd_app_font_role(role)` (`epd_font_role_t` defines 7 distinct roles + 1 alias: `EPD_FONT_BODY`, `EPD_FONT_SMALL`, `EPD_FONT_TITLE`, `EPD_FONT_CAPTION`, `EPD_FONT_TEMPERATURE`, `EPD_FONT_HEADLINE`, `EPD_FONT_SUBTITLE`, plus the alias `EPD_FONT_DISPLAY = EPD_FONT_TEMPERATURE`), and `epd_app_font_style(role, flags)` (combining `EPD_FONT_STYLE_BOLD` / `EPD_FONT_STYLE_ITALIC`). Returned font pointers are owned by the platform — never destroy them manually.

## Toast, 42 Hz Interactive Animation & Sleep Cover

```c
/* Toast notification (UI thread): duration_ms == 0 defaults to 2000 ms; NULL or "" dismisses immediately */
void epd_app_toast(const char *text, uint32_t duration_ms);

/* 42 Hz zero-DC interactive animation pipeline (UI thread, ref-counted per screen) */
bool epd_app_animation_begin(lv_obj_t *screen);
void epd_app_animation_end(lv_obj_t *screen);
bool epd_app_animation_ready(void);

/* Sleep cover & Screen Lock wallpaper publishing protocol (requires "sleep_cover": true in app.json) */
bool epd_app_publish_cover_file(const char *app_id, const char *path);
bool epd_app_publish_cover_l8(const char *app_id, const uint8_t *pixels,
                              uint16_t width, uint16_t height);
bool epd_app_publish_cover_poster(const char *app_id, const char *eyebrow,
                                  const char *headline, const char *body,
                                  const char *footer);
bool epd_app_clear_cover(const char *app_id);
bool epd_app_set_lock_wallpaper(const char *path);
```

- `epd_app_toast()` displays a non-blocking pill toast above the bottom navigation bar on `lv_layer_top()`, automatically replacing any existing toast.
- `epd_app_animation_begin()` attaches short-lived interactive animations on the active screen to the 85.4 Hz Ring-LUT / 42 Hz zero-DC fast-refresh pipeline, automatically releasing the session and triggering a 16-grayscale crisp settle once the last holder calls `epd_app_animation_end()` (or upon page switch, screen deletion, Screen Lock, rotation, or full refresh).
- `epd_app_publish_cover_poster()` renders a 684×1216 L8 typographic poster on the UI thread via LVGL software rendering and saves it compressed to `/flash/system/covers/<app_id>.elz4`; `epd_app_publish_cover_file()` and `epd_app_set_lock_wallpaper()` import image files asynchronously through the wallpaper service.

## Home Screen Widgets (`platform/epd_widget.h`)

`epd_app.h` automatically includes [epd_widget.h](../../../src/ui/platform/epd_widget.h). After declaring `"widgets"` in `app.json`, an application can persist widget snapshots or L8 thumbnail canvases to `/flash/system/widgets/` with the interfaces below — the home screen renders them without ever loading the app's `.so`:

```c
typedef enum {
    EPD_WIDGET_TPL_METRIC = 0,  /* Large metric value + subtitle + badge */
    EPD_WIDGET_TPL_PROGRESS,    /* Title + subtitle + progress bar (0..100) + optional L8 thumbnail */
    EPD_WIDGET_TPL_LIST,        /* Title + up to 4 list items with right-aligned tags */
    EPD_WIDGET_TPL_MEDIA,       /* Track title + artist + playback controls */
    EPD_WIDGET_TPL_ACTIONS,     /* Title + quick-action pills */
    EPD_WIDGET_TPL_CANVAS       /* Custom L8 bitmap (<= EPD_WIDGET_CANVAS_MAX = 32 KiB) */
} epd_widget_template_t;

bool epd_widget_publish(const char *app_id, const char *widget_id,
                        const epd_widget_snapshot_t *snapshot);
bool epd_widget_publish_canvas(const char *app_id, const char *widget_id,
                               const uint8_t *pixels, uint16_t width, uint16_t height);
bool epd_widget_clear(const char *app_id, const char *widget_id);
```

- Grid span bitmasks: `EPD_WIDGET_SIZE_2X1`, `EPD_WIDGET_SIZE_2X2`, `EPD_WIDGET_SIZE_4X1`, `EPD_WIDGET_SIZE_4X2`; field limits: `EPD_WIDGET_ID_MAX` (24), `EPD_WIDGET_TITLE_MAX` (64), `EPD_WIDGET_PRIMARY_MAX` (48), `EPD_WIDGET_SECOND_MAX` (80), `EPD_WIDGET_BADGE_MAX` (32), `EPD_WIDGET_ITEM_COUNT` (4), `EPD_WIDGET_ITEM_MAX` (64), `EPD_WIDGET_TAG_MAX` (20), `EPD_WIDGET_PAGE_MAX` (32), `EPD_WIDGET_ARG_MAX` (160), `EPD_WIDGET_CANVAS_MAX` (32 KiB).
- In `epd_widget_publish_canvas()`, `width * height` must not exceed `EPD_WIDGET_CANVAS_MAX` (32,768 bytes); set `EPD_WIDGET_FLAG_HAS_THUMB` in `snapshot->flags` when a thumbnail canvas is present (media widgets use `EPD_WIDGET_FLAG_PLAYING` to indicate active playback).

## Physical Keys & Input Groups

```c
typedef enum { EPD_APP_KEY2 = 2, EPD_APP_KEY3 = 3 } epd_app_key_t;
typedef enum {
    EPD_APP_KEY_PRESSED,
    EPD_APP_KEY_RELEASED,
    EPD_APP_KEY_CLICKED,
    EPD_APP_KEY_LONG_PRESSED
} epd_app_key_event_t;
typedef void (*epd_app_key_callback_t)(epd_app_key_t key, epd_app_key_event_t event, void *data);

lv_group_t *epd_app_input_group(lv_obj_t *owner);
bool epd_app_input_listen(lv_obj_t *owner, epd_app_key_callback_t callback, void *data);
void epd_app_input_unlisten(lv_obj_t *owner);
void epd_app_input_back(lv_obj_t *owner, lv_obj_t *button);
```

- `KEY1` is permanently reserved by the system (Screen Lock / power); Dynamic Apps listen only to `EPD_APP_KEY2` and `EPD_APP_KEY3`.
- Key events route exclusively to the topmost visible input scope (global overlays take precedence over the active screen); holding a key for 3 seconds fires `EPD_APP_KEY_LONG_PRESSED` once, whereas releasing after a short press fires `RELEASED` followed by `CLICKED`. **Exception**: When the user disables touch in Control Center (touch-lock / anti-mistouch mode), holding `KEY2` for 1.5 seconds is intercepted by the system to restore touch input and display an unlock toast, so `EPD_APP_KEY_LONG_PRESSED` is not delivered to the app.
- `epd_app_input_group(owner)` is freed automatically when `owner` is destroyed; apps must never call `lv_group_delete()` on it directly.
- `epd_app_input_back(owner, button)` binds the back action to `button`; hiding or disabling `button` blocks back navigation within that scope.

## Refresh Scheduling, Custom Waveforms & Status Queries

```c
typedef struct {
    int battery_percent;
    char clock[16];
} epd_app_status_t;

void epd_app_status(epd_app_status_t *status);
void epd_app_set_recent_reading(const char *title, int percent);
bool epd_app_open_text_settings(void);
bool epd_app_open_font_install(void);
bool epd_app_open_reading_fonts(void);

void epd_app_request_full_refresh(void);
uint32_t epd_app_refresh_submission(void);
bool epd_app_refresh_done(void);
bool epd_app_refresh_can_prepare(void);
void epd_app_clean_draw_buffer(lv_draw_buf_t *buffer);
size_t epd_app_ui_available(void);
rt_err_t epd_app_lut_load(lv_obj_t *screen, const void *data, size_t size);
```

- **Never busy-wait on `epd_app_refresh_done()` on the UI thread** (for example, `while (!epd_app_refresh_done()) rt_thread_mdelay(10);` stalls the LVGL main loop). Poll `epd_app_refresh_submission()` and `epd_app_refresh_done()` asynchronously via an `lv_timer_t` or `epd_service_ui_request()`.
- `epd_app_lut_load(screen, data, size)` lets the active screen owned by the calling app load a custom E0470A03 partial-refresh waveform table (header magic `EL57`, version `1`, phase count `1..64`, 64 bytes per phase encoding 2-bit drive codes indexed by `(old_gray << 4) | new_gray`: `0` hold, `1` darken, `2` lighten; drive code `3` is forbidden, and all stationary transitions `old == new` as well as the entire final phase must be `0` hold); pass `NULL, 0` to restore the default waveform.

## UI Scale Metrics (`platform/epd_ui_scale.h`)

```c
unsigned epd_ui_scale_percent(void);
uint32_t epd_ui_scale_revision(void);
int32_t epd_ui_px(int32_t base);
int32_t epd_ui_touch(int32_t base);
void epd_ui_content_area(lv_obj_t *screen, lv_area_t *area);
const lv_font_t *epd_ui_font_at(unsigned index, epd_font_role_t role);
```

- `epd_ui_px()` scales spacing and non-interactive dimensions according to the active 5-step global UI scale factor (90% / 95% / 100% / 110% / 120%); `epd_ui_touch()` returns `LV_MAX(56, epd_ui_px(base))`, guaranteeing touch targets never shrink below 56 px even at 90% or 95% scale.
- `epd_ui_content_area(screen, area)` populates the safe drawing rectangle after subtracting the top status header and title band (`y1 = epd_ui_px(174)`), horizontal safe margins (`epd_ui_px(32)` on each side), and the bottom system navigation / gesture bar (`ui_shell_content_bottom()`).

## Minimal Compliant Example

```c
#include "platform/epd_app.h"
#include "services/app_service.h"

typedef struct {
    lv_obj_t *screen;
    lv_obj_t *title;
    lv_obj_t *back;
    uint32_t scale_rev;
} demo_page_t;

static void layout_page(demo_page_t *p)
{
    lv_area_t area;
    epd_ui_content_area(p->screen, &area);
    int32_t m = epd_ui_px(24);
    int32_t header_h = epd_ui_touch(56);
    epd_app_back_button_layout(p->back, area.x1 + m, area.y1 + m + header_h / 2);
    lv_obj_set_pos(p->title, area.x1 + m + epd_ui_touch(64), area.y1 + m + epd_ui_px(8));
    lv_obj_set_width(p->title, lv_area_get_width(&area) - 2 * m - epd_ui_touch(64));
    lv_obj_set_style_text_font(p->title, epd_app_font_role(EPD_FONT_TITLE), 0);
    p->scale_rev = epd_ui_scale_revision();
}

static void on_ui_event(uint32_t events, void *user)
{
    demo_page_t *p = user;
    if ((events & (EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY)) &&
        p->scale_rev != epd_ui_scale_revision()) {
        layout_page(p);
    }
}
```

## Related Documentation

- [UI, Input & System Integration](../development/touch-ui.md)
- [Display Fast Path, Input & Scheduling](../architecture/display-input.md)
- [Platform API Overview & Export Rules](api-reference.md)
