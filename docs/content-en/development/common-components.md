---
title: "Shared Source Components"
description: "Explore reusable in-tree source components for Markdown, e-book reading, image decoding, speech input, and HTTPS, alongside firmware-exported cross-core compute and PCM audio output APIs."
---

# Shared Source Components

Shared platform capabilities are delivered in two forms:
1. **Source Components (`modules/common/`)**: Compiled directly into the application's own `.so` via `SConscript` and updated alongside the Dynamic App (`http`, `markdown`, `input`, and the header-only helpers are self-contained and can be copied into standalone Portable App SDK (`epd-app-sdk`) projects; `reader` depends directly on in-tree `modules/books/` and `components/` sources and targets in-repository builds);
2. **Firmware-Exported Interfaces (`src/platform/`)**: Provided directly by resident firmware via `RTM_EXPORT`, so Dynamic Apps do not bundle their implementation.

| Capability | Delivery Form | Header Entry Point |
| --- | --- | --- |
| HTTPS synchronous / streaming client | Source component (`modules/common/http`) | `epd_http.h` / `epd_http_stream.h` (see [HTTPS Network Requests](http-client.md)) |
| Markdown parser | Source component (`modules/common/markdown`) | `modules/common/markdown/markdown.h` |
| PNG / JPEG raster decoding & budget | Source component (`modules/common/image`, with `epd/tjpgd` v1 integration) | `modules/common/image/raster.h`, `raster_budget.h` |
| Speech dictation input merge helper | Source component (`modules/common/input`) | `modules/common/input/speech_input.h` |
| Common e-book reader view | In-tree source component (`modules/common/reader`) | `modules/common/reader/reader.h` |
| Managed work cleanup & low-memory retry helpers | Header-only utilities (`modules/common/`) | `app_work.h`, `app_cleanup.h`, `memory_retry.h` |
| Cross-core compute client | Firmware export | `platform/epd_compute.h` |
| PCM audio output | Firmware export (5 core functions) | `platform/epd_pcm_output.h` |

## 1. Markdown Parser Component (`modules/common/markdown`)

Add `os.path.join(cwd, '..', 'common', 'markdown')` to `CPPPATH` in your application's `SConscript`, and pull in the sources using a dedicated `variant_dir` (preventing cross-app object directory pollution):

```python
CPPPATH += [os.path.join(cwd, '..', 'common', 'markdown')]
objects += SConscript(
    os.path.join(cwd, '..', 'common', 'markdown', 'SConscript'),
    variant_dir=os.path.join(cwd, 'output', 'markdown'),
    duplicate=0,
)
```

`md_document_parse()` parses UTF-8 Markdown text into structured block nodes and inline runs without directly instantiating LVGL widgets, enforcing a `64 KiB` input limit and a default `2 MiB` memory ceiling (tightenable via `md_limits_t`):

```c
#include "markdown.h"
#include "platform/epd_memory.h"

static void *md_alloc(void *ctx, size_t bytes) { (void)ctx; return epd_app_alloc(bytes, EPD_APP_PSRAM); }
static void  md_free(void *ctx, void *ptr)     { (void)ctx; epd_app_free(ptr); }

static bool parse_markdown(const char *text, size_t len)
{
    const md_allocator_t alloc = { NULL, md_alloc, md_free };
    md_doc_t doc = {0};
    md_status_t st = md_document_parse(text, len, &alloc, NULL, &doc);
    if (st == MD_OK) {
        /* Consume doc.nodes, doc.runs, and doc.text (sliced by offset + length, not NUL-terminated per item) */
    }
    md_document_free(&doc);
    return st == MD_OK;
}
```

In streaming scenarios, incomplete trailing UTF-8 code points are reported via `input_consumed`; retain any unconsumed trailing bytes and prepend them to the next input chunk.

## 2. Application Reader Component (`modules/common/reader`)

`modules/common/reader/SConscript` bundles the reading view, font management, document source, and render coordination layers (see `modules/books/SConscript` for a complete integration example):

1. The UI thread prepares `reader_options_t` and calls `epd_reader_open()` to enqueue the session; the document worker loops over `epd_reader_worker_step(service)` to feed data and run format conversion.
2. The view worker schedules document, font, and layout computation and composites page pixels; the UI thread calls `epd_reader_step()` and `epd_reader_bind()` to bind ready pages, and `epd_reader_turn()` / `epd_reader_seek()` to turn pages or jump to positions.
3. When font or typography settings change, call `epd_reader_settings_changed()` and `epd_reader_reflow()` to restore the reading position via stable source anchors; call `epd_reader_suspend(true)` when the page is suspended.
4. On exit, cancel in-flight conversions, invoke `epd_reader_worker_shutdown()` on the worker thread, wait for the worker to exit, and then call `epd_reader_close()` and `epd_reader_collect()` on the UI thread to close and reclaim the session.

## 3. Image Decoding & Speech Input Components (`modules/common/image` / `input`)

- **`modules/common/image`**: Provides unified PNG/JPEG raster decoding and Accounted Memory budgeting utilities (`raster.h`, `raster_budget.h`), coordinating internally with `epd/tjpgd` (v1) and hardware `epd_image_jpeg_decode()`. Already used by `gallery`, `music`, `notes`, and `books` (include via `variant_dir` + `duplicate=0`).
- **`modules/common/input`**: Provides `speech_input.h` to safely merge intermediate and final transcriptions from system online ASR into an edit buffer; see [Speech Services](../services/speech-services.md).
- **Lightweight Header-Only Helpers**: `app_work.h` (managed cleanup reference-count holding), `app_cleanup.h` (exit cleanup scope enter/leave), and `memory_retry.h` (low-memory backoff retry) can be reused directly via `#include`.

## 4. Cross-Core Compute Client (`platform/epd_compute.h`)

Under the Multi-Core Heterogeneous Architecture (`HCPU` / `ACPU` / `LCPU`), Dynamic Apps can invoke only compute components built into resident firmware (external `.sap` packages carry HCPU `.so` binaries only). Query component version and readiness via `epd_compute_query(name, version, &cap)`, allocate aligned shared buffers via `epd_compute_buffer_alloc()`, and manage sessions following `open → step / reset → close`.

- Queryable ACPU services enabled in the target board's `compute.json` currently include: document parsing (`epd/reader-document` v6), reader fonts (`epd/reader-font` v3), chapter layout (`epd/reader-layout` v6), reading index validation (`epd/reading-data` v1), JPEG decoding (`epd/tjpgd` v1), and audio decoding/conversion (`epd/helix-mp3`, `epd/flac`, `epd/pcm` v1); `epd/anyka-3a` (v1) is currently disabled.
- `epd/reader-image` (v1) and `epd/reader-image-svg` (v1) are ACPU-internal static libraries linked into `epd/reader-document` (`"acpu_library": true`) and are not queried as standalone endpoints via `epd_compute_query()`.
- Page raster composition (`epd/reader-render`, protocol kernel `RR_VERSION 5` / component registration v4) defaults on SF32LB57 to an **HCPU-local L8 `-O2` hot-row fast path** to eliminate 50+ IPC round-trips per page; see [Reading Engine & Heterogeneous Computing](../architecture/reading-architecture.md).

## 5. PCM Audio Output (`platform/epd_pcm_output.h`)

Five foundational functions are exported to Dynamic Apps: `epd_pcm_output_open()`, `epd_pcm_output_open_channels()`, `epd_pcm_output_write()`, `epd_pcm_output_cached_ms()`, and `epd_pcm_output_close()` (note: controlled variants in the header such as `epd_pcm_output_open_controlled()` are reserved for resident speech service internals and are not exported to dynamic modules):

- Call `open` (mono) or `open_channels` (`1` mono or `2` interleaved L/R stereo) / `write` / `close` serially from a single feeder thread, supplying signed 16-bit PCM samples at the requested sample rate.
- `epd_pcm_output_write()` returns the number of bytes accepted: `0` indicates the ring buffer is full (retain the unconsumed data and retry later), `-1` indicates output is suspended, and `-2` indicates invalid arguments or state.
- When sharing the audio path with system speech services, coordinate pause and resume via [Media Session](touch-ui.md#6-media-session-platformepd_systemh).

## Related Documentation

- [HTTPS Network Requests](http-client.md)
- [Reading Engine & Heterogeneous Computing](../architecture/reading-architecture.md)
- [Platform API Overview & Export Rules](../reference/api-reference.md)
