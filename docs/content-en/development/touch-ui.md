---
title: "UI, Input & System Integration"
description: "Master E-Ink page modes, scaled widgets, physical keys, platform Pinyin and voice keyboards, notifications, media sessions, and dynamic lockscreens."
---

# UI, Input & System Integration

The platform centrally manages the status bar, navigation transitions, Pinyin and voice input keyboards, Notification Center, Control Center media controls, and dynamic lockscreens. All UI, widget, and input APIs must be called on the **UI thread** (for complete signatures, see [UI Controls & Refresh API](../reference/api-ui-controls.md)).

## 1. Page Modes, Safe Area & Landscape Orientation

App pages support standard mode (with the scaled system header) and immersive mode (full-screen drawing while preserving the top swipe-down gesture for Notification Center / Control Center). Reader-style pages can additionally enable landscape orientation and first-frame deferral on demand:

```c
#include "platform/epd_app.h"

epd_app_object_init(screen);
epd_app_header(screen);                /* Standard page: display the system header */
/* Or: epd_app_set_immersive(screen, true); for an immersive page */

lv_area_t area;
epd_ui_content_area(screen, &area);    /* Safe area excluding top header, 32dp side margins, and bottom nav bar */
```

- Page mode and input group state are released automatically when `screen` is deleted.
- Reader scenarios can call `epd_app_reader_landscape(screen, true)` to request landscape orientation (system global overlays remain in portrait), `epd_app_defer_first_frame(screen, true)` to defer initial frame submission by up to `100 ms` until the first screen is ready, and `epd_app_lut_load(screen, data, size)` to load a custom partial waveform LUT for the current page.
- For transient interactive feedback, call `epd_app_toast(text, 2000)` to pop up a bottom pill toast; when smooth slider dragging or short 42 Hz interactive animations are needed, bracket the animation window with `epd_app_animation_begin(screen)` / `epd_app_animation_end(screen)`, after which the system automatically executes a crisp 16-grayscale sharpening pass.
- If an unrecoverable initialization error occurs inside `GUI_APP_MSG_ONSTART`, call `epd_app_page_start_failed(err)` before returning so the navigation layer reclaims the page safely.

## 2. Widget Creation, Text Updates & File/Date Pickers

```c
/* Illustrative widget creation snippet inside GUI_APP_MSG_ONSTART (on_click is a button callback in the same file) */
const lv_font_t *body = epd_app_font_role(EPD_FONT_BODY);
lv_obj_t *label = epd_app_label(screen, "Sample", epd_ui_px(24), epd_ui_px(96), epd_ui_px(600), body);
lv_obj_t *btn = epd_app_button(screen, epd_ui_px(24), epd_ui_px(180), epd_ui_px(240), epd_ui_touch(72),
                               "Confirm", on_click, page_ctx);
lv_obj_t *back = epd_app_back_button(screen);
epd_app_input_back(screen, back);
```

- **Always update labels via `epd_app_text()`**: This function copies the source string internally and detects content changes, avoiding redundant E-Ink refreshes when the text has not changed; never mix `lv_label_set_text()` on the same label. Returning `false` indicates insufficient copy buffer memory—keep your dirty flag set and retry on the next pass.
- **Reuse system pickers**: When selecting files or dates, prefer calling `platform/epd_file_picker.h` and `platform/epd_date_picker.h` directly to maintain consistent device-wide interaction.

## 3. Physical Keys & Input Groups

The device provides `KEY1` (reserved by the system for Screen Lock and the power menu), `EPD_APP_KEY2`, and `EPD_APP_KEY3`:

```c
/* Illustrative key listener snippet (my_page_t, turn_prev_page, and open_menu are defined by the app page) */
static void on_key_event(epd_app_key_t key, epd_app_key_event_t event, void *data)
{
    my_page_t *page = data;
    if (key == EPD_APP_KEY2 && event == EPD_APP_KEY_CLICKED) {
        turn_prev_page(page);
    } else if (key == EPD_APP_KEY3 && event == EPD_APP_KEY_LONG_PRESSED) {
        open_menu(page);
    }
}

lv_group_t *group = epd_app_input_group(screen);
(void)group; /* epd_app_button() automatically joins the nearest managed input group */
epd_app_input_listen(screen, on_key_event, page);
```

- Key events are dispatched exclusively to the topmost visible input scope (global overlays take precedence over the active screen); holding a key for 3 seconds fires `EPD_APP_KEY_LONG_PRESSED` once, while a short press-and-release fires `RELEASED` followed by `CLICKED`. Note: while touch input is disabled (anti-mistouch mode), holding `KEY2` for 1.5 seconds is intercepted by the platform to re-enable touch and does not dispatch `EPD_APP_KEY_LONG_PRESSED`.
- `epd_app_input_back(screen, back_btn)` binds system back gestures/keys to the back button; when the button is hidden or disabled, back navigation is safely intercepted.

## 4. Platform Input Keyboard & Voice Input

Use `platform/epd_keyboard.h` to create the unified Pinyin and voice keyboard bound to a standard `lv_textarea`:

```c
/* Illustrative keyboard attachment snippet (on_confirm / on_cancel are LVGL event callbacks) */
#include "platform/epd_keyboard.h"

lv_obj_t *ta = lv_textarea_create(parent);
lv_textarea_set_max_length(ta, 128);

epd_keyboard_config_t cfg = {
    .mode = EPD_KEYBOARD_TEXT,
    .chinese = true,
    .voice = true
};
lv_obj_t *kb = epd_keyboard_create(parent, ta, &cfg);
if (kb) {
    lv_obj_set_height(kb, epd_keyboard_preferred_height(kb));
    lv_obj_add_event_cb(kb, on_confirm, LV_EVENT_READY, page);
    lv_obj_add_event_cb(kb, on_cancel, LV_EVENT_CANCEL, page);
}
```

| Keyboard Mode | Chinese Pinyin | Voice Entry | Typical Use Cases |
| --- | --- | --- | --- |
| `EPD_KEYBOARD_TEXT` | Supported | Supported | Body text, search, chat input |
| `EPD_KEYBOARD_ASCII` | Disabled | Disabled | URLs, usernames, ASCII tags |
| `EPD_KEYBOARD_NUMBER` | Disabled | Disabled | Numbers, port numbers, dates |
| `EPD_KEYBOARD_PASSWORD` | Disabled | Disabled | Wi-Fi / Device Web Portal passwords |

- Call `epd_keyboard_refresh(kb)` when UI scale changes to update keyboard fonts and layout; rebinding the textarea or switching keyboard modes discards uncommitted Pinyin composition.
- **Automatic voice input**: When `EPD_KEYBOARD_TEXT` + `voice = true` is configured and the textarea is visible, editable, not in password mode, and has not restricted its character set via `lv_textarea_set_accepted_chars()`, the system automatically hosts the microphone voice panel, inserts confirmed text at the cursor, and triggers `LV_EVENT_VALUE_CHANGED`, requiring zero speech-recognition code in the app. For voice panel operation and the 10-minute cap, see [Speech Services](../services/speech-services.md#2-system-voice-input-zero-code-lv_textarea-integration).

## 5. System Notifications (`platform/epd_system.h`)

A Managed Background Service can publish a notification copy from either a worker thread or the UI thread (at most one visible notification is retained per app; an event ID manually dismissed by the user will not be shown again, so new events must use a fresh `id`):

```c
#include <stdio.h>
#include <string.h>
#include "platform/epd_system.h"

static void publish_notice(epd_service_t *service, const char *event_id,
                           const char *title, const char *text, bool ongoing)
{
    epd_notification_t notice;
    memset(&notice, 0, sizeof(notice));
    snprintf(notice.id, sizeof(notice.id), "%s", event_id);
    snprintf(notice.title, sizeof(notice.title), "%s", title);
    snprintf(notice.text, sizeof(notice.text), "%s", text);
    snprintf(notice.page, sizeof(notice.page), "%s", "detail");
    notice.ongoing = ongoing;
    epd_notification_publish(service, &notice);
}
```

- `notice.app_id` is populated automatically by the platform from the registered `service`; all strings must be `\0`-terminated.
- When the user taps the notification, a non-empty `page` string is passed to `app_main()` via the `intent`'s `page` parameter; dismissing a notification does not automatically abort background tasks. For localized notification strings, generate a copy on the UI thread before publishing.

## 6. Media Session (`platform/epd_system.h`)

Audio playback apps publish their current media state through a Managed Background Service and consume track-skip, play, and pause commands dispatched by Control Center on their worker thread:

```c
#include <stdio.h>
#include <string.h>
#include <audio_server.h>
#include "platform/epd_system.h"

static void publish_media(epd_service_t *service, const char *title,
                          const char *artist, bool playing)
{
    epd_media_t media;
    memset(&media, 0, sizeof(media));
    snprintf(media.title, sizeof(media.title), "%s", title);
    snprintf(media.artist, sizeof(media.artist), "%s", artist);
    media.playing = playing;
    media.audio_type = AUDIO_TYPE_LOCAL_MUSIC;
    media.capabilities = EPD_MEDIA_CAN_PREVIOUS | EPD_MEDIA_CAN_PLAY |
                         EPD_MEDIA_CAN_PAUSE | EPD_MEDIA_CAN_NEXT;
    epd_media_publish(service, &media);
}

static void drain_media_commands(epd_service_t *service)
{
    epd_media_command_t cmd;
    while (epd_media_poll(service, &cmd)) {
        /* On success, epd_media_poll has already acquired this service's idempotent Sleep Lock */
        handle_player_command(cmd);
        /* Remember to call epd_service_sleep_release(service) once playback and teardown complete */
    }
}
```

- Pass `NULL` to `epd_media_publish(service, NULL)` to withdraw the session; the platform automatically flushes stale command queues when media ownership switches, the session is withdrawn, or the service stops.
- When coordinating audio ownership with system voice input or TTS read-aloud, use `epd_media_publish_state(service, &media, item, quiet)`, `epd_media_note_intent()`, and `epd_media_intent_settled()` (see [modules/music](../../../modules/music)).

## 7. Dynamic Lockscreen (`platform/epd_lock.h`)

1. Declare `"lockscreen": true` in `app.json`.
2. In `app_main(intent_t intent)`, read `intent_get_string(intent, "lockscreen")` to check whether the app was launched in Screen Lock mode (value `"1"`).
3. When the user triggers an unlock action, call `epd_lock_unlock()` on the UI thread to ask the system to exit Screen Lock; unlocking runs on the main loop after the current callback returns, after which the app exits cleanly through the standard `ONPAUSE` → `ONSTOP` page lifecycle.

```c
#include "lvgl.h"
#include "platform/epd_lock.h"

static void on_unlock_pressed(lv_event_t *e)
{
    (void)e;
    if (epd_lock_active()) {
        epd_lock_unlock();
    }
}
```

## 8. Home Screen Widgets (`platform/epd_widget.h`)

The home launcher allows each app to declare up to 2 zero-residency widgets (grid sizes `2x1`/`2x2`/`4x1`/`4x2`, across 6 templates: `metric`/`progress`/`list`/`media`/`actions`/`canvas`):

1. Declare the `"widgets"` array in `app.json` (see [App Manifest (app.json)](../reference/app-manifest.md#optional-capability-fields)).
2. Whenever foreground or background data updates, call `epd_widget_publish()` to write a snapshot (if a progress thumbnail or custom bitmap is needed, also call `epd_widget_publish_canvas()`, with an L8 canvas limit of 32 KiB), and call `epd_widget_clear()` when clearing:

```c
#include <stdio.h>
#include <string.h>
#include "platform/epd_app.h" /* Automatically includes platform/epd_widget.h */

static void publish_daily_widget(const char *headline, const char *sub)
{
    epd_widget_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.tpl = EPD_WIDGET_TPL_METRIC;
    snprintf(snap.title, sizeof(snap.title), "%s", "Daily Overview");
    snprintf(snap.primary, sizeof(snap.primary), "%s", headline);
    snprintf(snap.secondary, sizeof(snap.secondary), "%s", sub);
    snprintf(snap.action_page, sizeof(snap.action_page), "%s", "detail");
    epd_widget_publish("myapp", "summary", &snap);
}
```

Snapshots are persisted under `/flash/system/widgets/` with an incremented global revision, so the home launcher renders widgets without loading the app's `.so`.

## 9. Sleep Cover Publishing (`sleep_cover: true`)

Unlike an interactive Dynamic Lockscreen (`"lockscreen": true`), a sleep cover is designed for passive display during Wallpaper System Sleep (such as the current book cover, today's schedule, a lyrics poster, or word of the day), rendering a pre-published image directly upon entering sleep without loading the app's `.so`:

1. Declare `"sleep_cover": true` in `app.json`.
2. Publish a cover at the appropriate moment using any of the following APIs (call `epd_app_clear_cover("myapp")` to clear):
   - `epd_app_publish_cover_poster("myapp", eyebrow, headline, body, footer)` (renders a 684×1216 typographic poster on the UI thread);
   - `epd_app_publish_cover_l8("myapp", pixels, width, height)` (submits a pre-rendered L8 grayscale buffer directly);
   - `epd_app_publish_cover_file("myapp", "/sdcard/cover.jpg")` (asynchronously imports an image file via the wallpaper service).
3. Once the user selects the app under **"Settings → Home & Lockscreen → Wallpaper → Sleep Cover Source"**, the latest cover is displayed automatically upon entering Wallpaper System Sleep.

## Related Documentation

- [UI Controls & Refresh API](../reference/api-ui-controls.md)
- [Multilingual Localization](multilingual.md)
- [Speech Services](../services/speech-services.md)
- [Power Management & Sleep Locks](../services/power-management.md)
