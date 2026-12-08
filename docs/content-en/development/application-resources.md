---
title: "Images, Icons & Reader Fonts"
description: "Manage Dynamic App icons (icon.ezip), bundled read-only assets, shared managed image caches, scaled UI fonts, and asynchronous reader fonts."
---

# Images, Icons & Reader Fonts

A Dynamic App's private launcher icon and read-only assets are packaged and installed inside its `.sap` archive, while platform system icons, MiSans UI fonts, and global reader fonts are centrally managed by the firmware and accessed via public APIs.

## 1. App Icons & Bundled Assets

Once asset files are placed in your app project, both `python tools/epd_dev.py build` (for standalone Portable App SDK (`epd-app-sdk`) and in-tree projects alike) and `scons -C modules APPS=<id>` package them according to unified rules:

- **App launcher icon**: Place `assets/icon.png` in your project; at build time, the SDK's `ezip.exe` automatically converts it into `icon.ezip` at the package root (validating both the LVGL 9 EZIP header and dimension consistency). In-tree `scons -C modules` builds strictly require companion `assets/icon.source.json` and `assets/icon.LICENSE.txt` files recording asset provenance and licensing; standalone SDK projects are likewise encouraged to keep them.
- **Other read-only assets**: Every file under `assets/` (except `icon.png`) and `res/` has its top-level directory name stripped and is merged into the package's `res/` directory (exact duplicate filenames and case-only filename collisions are prohibited; in-tree `native_apps.py` blocks them during packaging, and standalone projects built via `epd_dev.py build` should avoid filenames differing only in letter case).

Resolve bundled asset paths at runtime according to the installation volume:

```c
#include "services/storage_file.h"

static bool get_cover_path(char *out, size_t cap)
{
    return storage_app_path(out, cap, "myapp", STORAGE_APP_CODE, "res/cover.ezip");
}
```

## 2. Shared Managed Image Display (`platform/app_image.h`)

Bind compressed images to `lv_image` widgets on the **UI thread**; the platform's shared image component automatically manages pixel caching and cross-widget reference sharing without requiring a custom per-app image evictor:

```c
#include "platform/app_image.h"

/* Bind the image in GUI_APP_MSG_ONRESUME (falls back to default_cover_dsc when path is NULL) */
epd_app_image_set(page->cover_img, path, &default_cover_dsc);

/* Release the reference in GUI_APP_MSG_ONPAUSE and ONSTOP (also released automatically on widget deletion) */
epd_app_image_release(page->cover_img);
```

If an image resides on the TF Card Volume (`/sdcard`), the app must stop reading it and call `epd_app_image_release()` whenever card removal or USB card-reader Storage Handoff invalidates the card session (internal `/flash` images are cached by path revision and are not falsely invalidated by unrelated volume generation changes; when the shared image cache hits its capacity limit, the component automatically attempts to reclaim unreferenced entries before retrying).

### Hardware-Accelerated Image Primitives & JPEG Decoding (`platform/epd_image.h`)

Beyond managed `lv_image` widgets, `platform/epd_image.h` exports three groups of hardware-accelerated image primitives to Dynamic Apps (SVG decoding is provided internally on `ACPU` by the `epd/reader-image-svg` component and does not export `epd_svg` interfaces to `HCPU` Dynamic Apps):

- **Hardware JPEG decoding**: `epd_image_jpeg_layout()` and `epd_image_jpeg_decode()` synchronously decode baseline YCbCr 4:2:0 JPEGs on a worker thread (the input buffer must be 32-byte aligned and padded up to a 32-byte boundary; scratch and output buffers must be 64-byte aligned).
- **EPIC grayscale crop, scale, and dithering**: `epd_image_epic_gray_transform()` performs hardware crop-and-scale on L8 source buffers, outputting either L8 or packed 4bpp grayscale with optional Floyd-Steinberg dithering (`dst` must be 32-byte aligned with `dst_capacity >= RT_ALIGN(dst_h * dst_stride_bytes, 32)`, falling back automatically to the software path when hardware is unavailable or unaligned).
- **EZIP LZ4 hardware decompression**: `epd_image_ezip_lz4_decompress()` leverages SF32LB57X hardware to decompress 2 KiB sliding-window LZ4 blocks (`input` must be 4-byte aligned and prefixed with `uint32_t lz4_len`, while `output` must be 32-byte aligned).

## 3. UI Fonts & Reader Fonts

### 1. UI Fonts (Synchronous, Platform-Owned)

For menus, headings, buttons, and body captions, prefer role-based fonts that scale automatically with the global UI scale setting:

```c
const lv_font_t *title_f = epd_app_font_role(EPD_FONT_TITLE);
const lv_font_t *bold_f  = epd_app_font_style(EPD_FONT_BODY, EPD_FONT_STYLE_BOLD);
```

Returned pointers are owned by the platform and **must never be destroyed** by the app. When a custom pixel size of the system MiSans UI font is genuinely needed, call `epd_app_font_create(0, size, weight, &identity, &fallback)` on the UI thread (both `identity` and `fallback` pointers must be non-`NULL`), and pair it with `epd_app_font_destroy()` after removing all widget references.

### 2. Asynchronous Reader Fonts (`platform/epd_app_font.h` / `platform/epd_reader_font.h`)

Reader body text uses the user-selected built-in MiSans font or an external static TrueType font (`.ttf`, up to 32 MiB, `glyf` outlines only—CFF outlines are unsupported). Complete integration steps:

1. **Initialize a new reading session** (UI thread): Call `epd_app_reading_font_begin()` once (or the helper wrapper `epd_reader_font_begin()`), then read `epd_app_reading_font_id()` (stable catalog ID) and `epd_app_reading_font_revision()` (content revision); both must be compared before reusing cached layouts (or combined into a single fingerprint via `epd_reader_font_fingerprint()`).
2. **Create an asynchronous font** (UI thread): Optionally check `epd_app_reading_font_can_create()` first (which temporarily returns `false` while the platform is executing cooperative memory-pressure reclamation—yield the UI loop and retry once reclamation finishes), then call `epd_app_reading_font_create(family_id, size, weight, &identity, &fallback)` (`identity` and `fallback` must be non-`NULL`). Successful creation does not mean metrics or glyphs are ready yet, and when `ACPU` memory is tight the framework automatically evicts idle remote font-source sessions to free quota.
3. **Wait for readiness & prepare glyphs**: In a UI step callback or timer, check `epd_app_font_status(font)` (`-3` i.e. `EPD_APP_FONT_NO_MEMORY` out of memory, retryable with `epd_app_font_retry_memory()`; `-2` i.e. `EPD_APP_FONT_PIN_PENDING`; `-1` failed; `0` loading; `1` ready—**never busy-wait**). Queue required glyphs via `epd_app_font_prepare()` / `epd_app_font_prepare_text()` and poll `epd_app_font_glyph_ready()`; for whole-page resident glyph pinning, use `epd_app_font_page_create()` / `epd_app_font_page_pin()` / `epd_app_font_page_release()`.
4. **Layout, acquire glyphs, and destroy**: On worker threads, obtain a thread-safe metrics snapshot with `epd_app_font_metrics()`, and strictly pair `epd_app_font_glyph_acquire()` / `epd_app_font_glyph_release()` during composition; upon exiting the reading session and removing all widget and draw references, call `epd_app_font_destroy(font)`.

## 4. Platform Maintainers: Batch-Regenerating PNG Icons from SVG

Ordinary app and firmware builds consume committed PNG files directly and do not require Node.js. Only when modifying repository SVG icon source files (`assets/icons/` or per-app `assets/`), install `sharp@0.34.4` at the repository root and run the generator scripts:

```powershell
npm install --no-save --package-lock=false sharp@0.34.4
node tools/generate_ui_icons.cjs
node tools/generate_app_icons.cjs --apps weather
```

## Related Documentation

- [Platform API Overview & Export Rules](../reference/api-reference.md)
- [Reading Engine & Heterogeneous Compute](../architecture/reading-architecture.md)
- [Reader Font Component](../../../components/compute_reader_font/README.md)
