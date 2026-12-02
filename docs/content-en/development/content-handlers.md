---
title: "File Associations & Content Handoff"
description: "Declare file_extensions and file_volume in app.json and safely receive file paths passed from the File Manager via platform/app_content.h."
---

# File Associations & Content Handoff

The File Manager discovers file handlers from the `app.json` metadata of installed apps without loading module ELF binaries. When the user taps a file: if there is a single handler, it opens immediately; if multiple handlers match, a chooser list is shown; if no handler matches, only file details are displayed.

## 1. Declaring Associated Extensions & Volume Scope in `app.json`

```json
{
  "file_extensions": ["txt", "md", "markdown", "epub", "mobi"],
  "file_volume": "sdcard"
}
```

- `file_extensions`: Lowercase ASCII letters or digits only, with no leading dot and no duplicates (for example, `["png", "jpg", "jpeg"]`); pure resource packages (`"kind": "resources"`) are prohibited from declaring this field.
- `file_volume` (optional): Set to `"flash"` or `"sdcard"` to strictly restrict file associations to the specified storage volume (for example, `modules/gallery/app.json` declares `"file_volume": "sdcard"`); when omitted, ordinary files on both volumes match by default. **This field restricts the volume where the target file resides and is completely independent of whether the app itself is installed on the Internal Flash Volume or TF Card Volume.**
- Matching is case-insensitive on the extension, and hidden dotfiles (such as `.txt` containing only an extension) do not match.

## 2. Safely Receiving File Paths in `app_main()`

Include `platform/app_content.h` on the **UI thread** and call `app_content_receive()` to copy the incoming path in full into an app-owned buffer (**never retain the borrowed pointer returned by `intent_get_string()`**):

```c
#define LOG_TAG "viewer"
#include <errno.h>
#include <rtdbg.h>
#include "platform/epd_app.h"
#include "platform/app_content.h"
#include "services/storage.h"

static char g_pending_path[STORAGE_PATH_MAX];
static bool g_has_pending;

int app_main(intent_t intent)
{
    g_has_pending = false;
    int rc = app_content_receive(intent, g_pending_path, sizeof(g_pending_path));
    if (rc == RT_EOK) {
        g_has_pending = true;
    } else if (rc != -ENOENT) {
        /* -ENOENT indicates an ordinary launch from the home screen; other negative values indicate an invalidated file, changed card session, or overlong path */
        LOG_W("content receive failed: %s (%d)", app_content_error(rc), rc);
    }
    return gui_app_regist_msg_handler_ext("viewer", page_handler, NULL, sizeof(viewer_page_t));
}
```

### All Platform Content Handoff APIs (UI Thread)

| API | Description |
| --- | --- |
| `app_content_query(path, first, items, capacity, count)` | Paginates the list of installed handlers supporting the specified file (without loading ELF binaries). |
| `app_content_open(id, path)` | Re-validates installation status, handler declarations, file existence, and recovery mode; returns `RT_EOK` once the launch message is queued. |
| `app_content_receive(intent, path, size)` | Validates the file and Card-Removal Session Guard state and copies the full path into the caller's buffer; returns `-ENOENT` for an ordinary launch. |
| `app_content_error(error)` | Returns a human-readable error message string suitable for UI display. |

## 3. Capacity Limits, Reopening & Session Safety

- **Intent length limit**: The underlying SDK enforces `INTENT_MAX_LEN = 128` bytes total across the app ID, `path=`, UTF-8 path bytes, request sequence `r=`, and TF card session `s=`; paths exceeding this limit return `-ENAMETOOLONG` and are never truncated to force an open.
- **Reopening the same file**: Every platform invocation attaches an incrementing request sequence `r=`, ensuring that even when the app is already running or the user taps the exact same file repeatedly, it reliably triggers the standard `ONPAUSE` → `ONSTOP` → restart lifecycle.
- **Card-Removal Session Guard & recovery mode**: Opening a file on the TF Card Volume (`/sdcard`) records the card session active at dispatch time; if card removal, card replacement, or USB Storage Handoff occurs before reception or deferred opening, the request is rejected. Similarly, while in [App Recovery Mode](../troubleshooting/recovery.md), the platform rejects all dynamic content launches.

## Related Documentation

- [App Manifest (app.json)](../reference/app-manifest.md)
- [App Storage & Persistence](application-storage.md)
- [App Lifecycle & Background Services](application-lifecycle.md)
