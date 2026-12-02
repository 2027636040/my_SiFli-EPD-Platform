---
title: "Your First Dynamic App"
description: "Create a Dynamic App from the hello template with epd_dev.py init, dissect app.json, page lifecycles, UI scaling, and Cold-State Checkpoint recovery file by file, and verify it on a live device."
---

# Your First Dynamic App

Built around the minimal official `hello` template, this tutorial walks you through scaffolding, dissecting, building, and running your first SiFli-EPD-Platform Dynamic App end to end. Every command works identically in both the standalone Portable App SDK (`epd-app-sdk`) and a full platform repository checkout.

## Prerequisites

- Matching `SiFli-SDK/export.ps1` activated in your current shell (providing `python`, `scons`, `arm-none-eabi-gcc`, and `arm-none-eabi-nm`).
- A Device Web Portal account enabled on your device, reachable over the same LAN Wi-Fi or the device hotspot (default `192.168.169.1`); see [Device Connectivity & Web Portal](../getting-started/device-management.md).

## Step 1: Initialize the Project

From the `epd-app-sdk` directory (or the platform repository root), run:

```powershell
python tools/epd_dev.py init demo --template hello --name "Demo App" --dir "C:/work/epd-demo"
```

The generated project layout looks like this:

```text
C:/work/epd-demo/
├── app.json           # App manifest (ABI, ID, versions, localized display names)
├── exports.map        # Linker symbol export script (app_main, epd_app_info, module init/cleanup)
├── SConstruct         # Portable build entry (supports both EPD_SDK and in-tree modes)
├── SConscript         # Source file and i18n asset collection script
├── rtconfig.py        # Inherited firmware compiler configuration
├── i18n/strings.json  # Bilingual Chinese/English UI string table
├── assets/            # App icon and license provenance (icon.png, icon.svg, icon.source.json, icon.LICENSE.txt)
├── hello.c            # Main page, detail subpage, scale reflow, and touch interaction
└── hello_state.c/.h   # Optional tap-counter persistence (Cold-State Checkpoint)
```

## Step 2: Understand the Core Files

### 1. App Manifest (`app.json`)

```json
{
  "abi": 2,
  "id": "demo",
  "version": 1,
  "data_version": 1,
  "name": "Demo App",
  "default_locale": "zh_cn",
  "localized_names": {
    "zh_cn": "演示应用",
    "en_us": "Demo App"
  },
  "background": false
}
```

- `abi` is fixed at `2`, and `id` must match `^[a-z0-9_]{1,7}$` and agree exactly with `EPD_APP_DEFINE("demo")`.
- Both `version` and `data_version` are positive integers; incrementing `version` on subsequent releases while keeping `data_version` unchanged performs a seamless in-place update. (Note: `epd_dev.py init` preserves the template's original `version` and initializes every locale in `localized_names` to `--name`; after scaffolding, set `version` to `1` and customize `"zh_cn"` / `"en_us"` display names as needed.)

### 2. Symbol Export Script (`exports.map`)

```text
{
    global:
        app_main;
        epd_app_info;
        module_init;
        module_cleanup;
    local:
        *;
};
```

Every internal symbol omitted from `global` is hidden as module-local, preventing symbol collisions with the main firmware or other Dynamic Apps. If you enable a Managed Background Service (`"background": true`), add `epd_app_background` to `global` as well.

### 3. Page Entry & Lifecycle (Minimal Skeleton)

The skeleton below condenses the standard Dynamic App page message loop and entry point (the template's full `hello.c` uses the default page header paired with `epd_app_back_button()` and calls `hello_state_open(&model)` inside `app_main()` before registering the page to restore its Cold-State Checkpoint):

```c
#include <stdint.h>
#include "platform/epd_app.h"
#include "platform/epd_i18n.h"
#include "services/app_service.h"

typedef struct {
    uint32_t scale_rev;
    uint32_t locale_rev;
} demo_page_t;

EPD_APP_DEFINE("demo");
MODULE_INIT_DEF(NULL)
MODULE_CLEANUP_DEF(NULL)

static void main_page_msg(gui_app_msg_type_t type, void *param)
{
    (void)param;
    switch (type) {
    case GUI_APP_MSG_ONSTART:
        /* 1. Declare page chrome (e.g. epd_app_header or default header) and create managed widgets */
        /* 2. Lay out content with epd_ui_px() / epd_ui_touch() and epd_ui_content_area() */
        /* 3. Subscribe via epd_app_ui_listen() to react to UI scale and locale changes */
        break;
    case GUI_APP_MSG_ONRESUME:
        /* Page became visible again: check scale/locale revisions and refresh display */
        break;
    case GUI_APP_MSG_ONPAUSE:
        /* Page moved to background: pause transient page polling or release page image refs */
        break;
    case GUI_APP_MSG_ONSTOP:
        /* Free page-allocated business memory; the framework cleans up the LVGL screen object */
        break;
    default:
        break;
    }
}

int app_main(intent_t intent)
{
    (void)intent;
    /* When using a persistent checkpoint, call hello_state_open(&model) here first */
    return gui_app_regist_msg_handler_ext("demo", main_page_msg, NULL, sizeof(demo_page_t));
}
```

## Step 3: Customize Copy, Build & Validate

Open `i18n/strings.json` and edit the main title copy (update both `zh_cn` and `en_us` entries together and keep format specifiers identical across locales), then build the package and generate the IDE compilation database:

```powershell
python tools/epd_dev.py build --dir "C:/work/epd-demo" --compile-commands
```

The build pipeline automatically performs five steps:
1. Validates `app.json` and `i18n/strings.json` and generates C translation tables;
2. Converts `assets/icon.png` into `icon.ezip`;
3. Compiles `output/demo.so` and `output/demo.so.nostrip`;
4. Verifies all imported symbols against `firmware/exports.json` and confirms zero private-symbol violations;
5. Packages `output/demo.sap` (populating `target`, `build_id`, `files_sha256`, and `load_bytes` automatically).

## Step 4: Push, Install & Verify on Hardware

```powershell
python tools/epd_dev.py push "C:/work/epd-demo/output/demo.sap" `
  --host 192.168.169.1 `
  --volume sd `
  --user admin
```

On-device verification checklist:
- Confirm the **Demo App** icon appears on the home screen and tap it to enter the main page;
- Tap **Count a tap** (**点击计数**) to verify immediate counter refreshes, and tap **Open detail page** (**进入子页面**) plus the top-left back button to verify multi-page navigation;
- Change the UI scale under **Settings → Display & Frontlight → UI Scale** or switch between Chinese and English under **Settings → General & Time → Language**, return to the app, and confirm non-overlapping layout reflow and live language switching;
- Exit and reopen the app to confirm the tap count is restored via its Cold-State Checkpoint (for the full checkpoint protocol, see [Managed Async Operations & Cold State](managed-operations.md)).

## Next Steps

- [Project Structure & Workflow](application-development.md): Explore dual-track builds, the public header map, and firmware exported-symbol boundaries.
- [App Lifecycle & Background Services](application-lifecycle.md): Add a Managed Background Service thread and UI step callbacks to your app.
- [Verified Code Patterns](code-examples.md): Copy header-verified snippets for storage, networking, AI, and custom UI controls.
