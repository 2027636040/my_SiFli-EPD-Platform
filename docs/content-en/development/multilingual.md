---
title: "Multilingual Localization"
description: "Build Dynamic Apps with live Simplified Chinese and English switching using i18n/strings.json, epd_get_str(), compile-time format checks, and epd_locale_revision()."
---

# Multilingual Localization

The system supports live switching between **Simplified Chinese (`zh_cn`)** and **English (`en_us`)** under "Settings → General & Time → Language" (subpage titled "More Settings"; the language preference is persisted at `/flash/system/language.bin`). Platform menus, launcher icon labels, and app UI text update immediately with the system language without rebooting or reloading modules.

## 1. Maintaining the Translation Source Table (`i18n/strings.json`)

Create `i18n/strings.json` in your app project directory as valid UTF-8 JSON containing two top-level keys, `locales` and `strings`:

```json
{
  "locales": ["zh_cn", "en_us"],
  "strings": {
    "notes_title": { "zh_cn": "笔记", "en_us": "Notes" },
    "notes_count": { "zh_cn": "共 %u 条", "en_us": "%u notes" }
  }
}
```

### Strict Validation Rules (Checked at Build Time by `tools/i18n.py`)

- Locale codes must match `^[a-z]{2,3}_[a-z]{2}$` (such as `zh_cn` and `en_us`).
- String keys must match `^[a-z][a-z0-9_]*$`, must not be C reserved keywords, and must not use raw Chinese source text; duplicate keys in JSON are rejected; every entry must provide a non-empty translation for every locale listed in `locales`.
- For entries containing format placeholders, the argument count, order, and types must match identically across all locales.
- You must also declare `default_locale` and `localized_names` in `app.json` (`localized_names` must include `default_locale`, its set of locale keys must match `locales` in `i18n/strings.json` exactly, and each entry must be 1–47 UTF-8 bytes):

```json
{
  "default_locale": "zh_cn",
  "localized_names": {
    "zh_cn": "笔记",
    "en_us": "Notes"
  }
}
```

## 2. Reading Translations & Compile-Time Format Checking

Include `platform/epd_i18n.h` on the UI thread:

```c
#include "platform/epd_app.h"
#include "platform/epd_i18n.h"

epd_app_text(title_label, epd_get_str(notes_title));

char buf[64];
EPD_FMT_notes_count(buf, sizeof(buf), (unsigned)count);
epd_app_text(count_label, buf);
```

- `epd_get_str(key)` queries the SDK language table bound to the current module; never manually free the returned pointer.
- `EPD_FMT_<key>(buf, cap, ...)` invokes `rt_snprintf()` while enforcing `-Wformat -Werror=format` compile-time type validation against the default locale's literal string, failing the build immediately on any format mismatch.
- Supported format specifiers: integers, characters, strings, fixed or `*` width/precision, `%%`, and `h`/`l` modifiers; `ll`, `hh`, `z`, positional arguments, `#`, and floating-point `%f` are **not supported** (convert floating-point numbers to strings first and splice them via `%s`). User input or remote text must only be passed as `%s` arguments, never as a format string.

## 3. Module Initialization, Live Locale Switching & Threading Rules

### 1. Module Init & Cleanup Macros

Dynamic Apps that use localized string tables must declare a single pair of SDK entry macros in their main module `.c` file (and export `module_init` and `module_cleanup` in `exports.map`):

```c
MODULE_INIT_DEF(NULL)
MODULE_CLEANUP_DEF(NULL)
```

- On initial load, the active translation table is selected automatically according to the current system language (falling back to `default_locale` when the target language is unavailable).
- When the user switches the system language, the platform walks all loaded modules and switches their active language tables directly—**without restarting Managed Background Services or resetting active reading or editing progress**.
- Pages should record `page->locale_rev = epd_locale_revision()` in `GUI_APP_MSG_ONSTART`, subscribe via `epd_app_ui_listen(..., EPD_SERVICE_UI_SETTINGS, ...)` (or combined with `EPD_SERVICE_UI_DISPLAY`), and invoke `epd_app_text()` again whenever a revision change is detected there or during `ONRESUME`.

### 2. Never Read Language Tables from Background Threads

::: danger Thread Isolation Rule
**Background worker threads must NEVER call `epd_get_str()` or manipulate LVGL widgets.** Background services should store only domain enum status codes, raw error codes, or data snapshots, leaving the UI thread (inside page refresh callbacks or `epd_app_background.ui_process`) to map them into localized strings for the active language. See the `aisum_status_kind_t` + `status_text_ui()` pattern in [docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c).
:::

## 4. Build Integration Notes

- Projects created with `epd_dev.py init` already come configured with `i18n.add_module_resources(objects, cwd)` in `SConscript`. Running `epd_dev.py check` or `epd_dev.py build` (as well as in-tree `scons -C modules APPS=<id>`) automatically validates the source table, generates `epd_strings.h` and `lang_pack.c` under `output/i18n/`, and compiles them into `<id>.so`.
- Raw `i18n/strings.json` is not bundled into the `.sap` archive; the generated build report is written to `output/i18n/i18n-report.json`.

## Related Documentation

- [App Manifest (app.json)](../reference/app-manifest.md)
- [UI, Input & System Integration](touch-ui.md)
- [Verifiable Code Patterns](code-examples.md)
