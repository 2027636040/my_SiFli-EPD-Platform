---
title: "Reading Engine & Heterogeneous Compute"
---

# Reading Engine & Heterogeneous Compute

The reading engine is the most compute-intensive and memory-constrained subsystem on the platform. Under its Multi-Core Heterogeneous Architecture, the platform offloads **heavyweight document parsing and glyph rasterization** to `ACPU` while keeping **final page pixel composition** local to `HCPU`, eliminating high-frequency cross-core IPC overhead without stalling interactive responsiveness.

## Compute Component Division of Labor

All compute components are declared in `project/compute-components.json` and follow a unified architectural rule: "`HCPU` owns files and UI; `ACPU` executes bounded compute":

| Component ID | Protocol Version | Execution Core | Core Responsibilities | Memory Budget Cap |
| --- | --- | --- | --- | --- |
| `epd/reader-document` | v6 | ACPU | Decompresses and parses EPUB, MOBI, Markdown, TXT, and standalone XHTML, streaming body text, table of contents, source anchors, and Gray4 images | ≤ 1 MiB per session (including 48 KiB cooperative fiber stack) |
| `epd/reader-font` | v3 | ACPU | Reads TTF/TTC on demand (including FTZ1-compressed built-in fonts), performing kerning measurement and A8 glyph rasterization | ≤ 704 KiB per session (including 16 KiB cooperative fiber stack) |
| `epd/reader-layout` | v6 | ACPU | Computes chapter pagination and line layout against viewport dimensions, font size, line spacing, and paragraph styles | Governed by ACPU compute session budget |
| `epd/reader-image-svg` | v1 | ACPU | Provides callback-driven PNG, baseline/progressive JPEG, and SVG (ThorVG) decoding with OOM recovery for the document component | Governed by the document session's 1 MiB hard quota |
| `epd/reading-data` | v1 | ACPU | Executes incremental FNV-1a hashing and validates layout indices (v2) and document cache metadata frames (v3 `dc4-`) | Bounded session state |
| `epd/reader-render` | `RR_VERSION=5` (RR v5 / component registration v4) | **HCPU-local** (SF32LB57 firmware) | Executes pure-L8 frame initialization, A8 text blending (4 row-level hot functions compiled with `-O2`), Gray4 direct blitting / rational DDA scaling, and rectangle fills locally on HCPU | Zero ACPU state; HCPU allocates only a compact client context |

::: info Local Execution vs. Remote Fallback Boundaries
- `epd/reader-document`, `epd/reader-font`, `epd/reader-layout`, and `epd/reader-image-svg` are **ACPU-exclusive components** with no HCPU-local fallback for body parsing, pagination, or font rasterization, preventing multi-hundred-millisecond main-core stalls and duplicate code bloat. As a targeted exception, batch EPUB cover and title metadata scanning in Bookshelf provides an HCPU hardware-accelerated fast path (`modules/books/document/document_cover_fast.inc`, leveraging miniz + SF32LB57X hardware JPEGD / TJpgDec + hardware EPIC L8 scaling) that falls back seamlessly to the ACPU `METADATA_ONLY` path on unsupported formats or size limits.
- `epd/reader-render` (pure-L8 target format, kernel protocol `RR_VERSION=5` / component registration v4) compiles `render_kernel.c` directly into the firmware on the `SOC_SF32LB57X && !BUILD_DLMODULE` build path (whole-file `-Oz`, with the 4 hot functions `render_mono_row`, `render_l8_a8_row`, `render_gray4_row`, and `render_row` annotated `-O2`) and executes locally on HCPU, cutting single-page composition time from ~250–550 ms across cores down to ~15–25 ms; the component protocol retains the standard `epd_reader_render_*` client interface and remote test verification path.
:::

## Reading Pipeline

Rendering a book from file open to physical E-Ink update progresses through six coordinated stages, each of which can be actively cancelled by a newer page turn or page exit:

```text
1. Open & Locate (HCPU)
   Read book signature, bookmarks, and persistent source anchor {spine, source_offset, unit, skip_utf8}
        │
        ▼
2. Document Conversion (ACPU: epd/reader-document v6)
   Pull file chunks on demand (PIPE_READ) → parse target chapter (BODY_ONLY/SELECT_CHAPTER) →
   stream TEXT / PARAGRAPH / SOURCE_ANCHOR / IMAGE_DATA (Gray4)
        │
        ▼
3. Font Measurement & Glyph Generation (ACPU: epd/reader-font v3)
   Zero-copy direct read of built-in FTZ via CBUS→SBUS; external fonts supplied on demand via 4 KiB block cache →
   return batched metrics and A8 grayscale glyphs
        │
        ▼
4. Pagination & Layout Calculation (ACPU: epd/reader-layout v6 + HCPU layout cache)
   Compute page layout on ACPU using current viewport (portrait 684×1216 or landscape 1216×684), font size, line spacing, and paragraph styles
        │
        ▼
5. Page Rasterization & Composition (HCPU-local: epd/reader-render, RR_VERSION=5 / registration v4)
   Invoke local pure-L8 pixel kernel directly (4 row-level hot functions at -O2) to blend text, background fills, underlines, and Gray4 illustrations row by row;
   supports dark-mode flags (RR_INIT_BLACK / RR_A8_WHITE_INK), dashed lines, and monochrome thresholding (RR_A8_MONO);
   flushes D-Cache on RR_FINISH for display pipeline consumption
        │
        ▼
6. Zero-Copy Display Commit (HCPU: LVGL + epd_refresh)
   Unoccluded large L8 frames merge directly into the E-Ink driver mixed[] buffer via L8 Direct Bypass;
   automatically falls back to native L8 + EPIC Render-List band rendering when floating menus or popups are present
```

### Landscape Reading Adaptation

The reader toggles landscape display (`LV_DISPLAY_ROTATION_270`) via `epd_app_reader_landscape(lv_obj_t *screen, bool enabled)`. When rotating into or out of landscape mode, the viewport dimensions change accordingly; the pagination engine preserves the **source-file anchor** rather than stale page numbers and re-paginates the active chapter against the new viewport width and height so the reading position never drifts.

## Position Persistence & Chapter Selection Recovery

Because page numbers shift whenever font size, typeface, margins, or screen orientation change, the canonical coordinate persisted by the platform is a **layout-independent source position**:

| Book Format | Source Coordinate Unit | Recovery Strategy |
| --- | --- | --- |
| **EPUB / Standalone XHTML** | `BODY_UTF8` (canonical chapter text byte offset) | Decompresses only the target chapter (`BODY_ONLY`) indexed by `spine` and stable `href`, reusing archive entry metadata via `ENTRY_CACHE`; the full table of contents is populated asynchronously by an independent background `NAV_ONLY` job |
| **TXT** | `FILE_BYTE` (raw file byte offset) | Detects character encoding (UTF-8 / UTF-16LE / UTF-16BE / GBK), scans backward up to 64 KiB to align on a clean paragraph boundary, and streams forward conversion in 64 KiB slices |
| **Markdown / MOBI** | `DOCUMENT_SOURCE_SPOOL` | Hits local spool cache records matching the current converter version first; on a cache miss, reconverts on ACPU and seeks accurately once the target record is published |

## Multi-Tier Caching & Resource Admission Headroom

To balance instant page-turn responsiveness against the 13.5 MiB HCPU PSRAM ceiling, the reader employs five independently budgeted cache tiers:

1. **Document Conversion Cache (Spool & Index Frame v3)**: Persists converted chapter streams on disk with `dc4` frame headers and ACPU `reading-data` verification, avoiding redundant decompression when reopening chapters.
2. **Pagination Layout Cache**: Stores page slices computed for the active viewport and typography settings (allocated on demand, capped at 2 MiB).
3. **Font Metrics & External Source Block Cache**: HCPU external font block caches are capped at 256 KiB per source and 512 KiB in total; ACPU sessions maintain bounded LRU input and metric caches.
4. **Glyph Bitmap & Gray4 Illustration Cache**: Book illustrations are cached on HCPU in compact Gray4 format (capped at 2 MiB) and scaled directly into L8 target frames during page composition.
5. **Completed Page Frame Cache (L8)**: Holds the visible page alongside pre-rendered neighboring L8 page frames (capped at 6 MiB); single-byte L8 pixels cut memory footprint by 50% compared to RGB565.

**Resource Admission Protection**: The reader classifies pre-rendering work in `epd_resource.h` into `EPD_RESOURCE_INTERACTIVE` (active interactive/displayed page), `EPD_RESOURCE_NEARBY` (immediately adjacent pages), and `EPD_RESOURCE_OPTIONAL` (distant pages and background prefetching). The platform memory adaptation layer (`src/platform/epd_memory_sdk.c`) enforces a uniform **1 MiB platform safety headroom** on non-interactive tiers—automatically throttling prefetch requests and evicting distant cached pages by distance whenever free PSRAM drops below threshold so current-page rendering and foreground UI interactions always succeed.

## Unified Compute Framework & Cancellation Semantics

`HCPU` and `ACPU` coordinate through `src/platform/epd_compute.h` and `epd_compute_pipe.h`, with every session adhering strictly to the following state contracts:

- **Explicit Admission Queuing**: Callers queue for compute slots via `epd_compute_wait_create()` and `*_open_wait()`; HCPU-local `epd/reader-render` sessions likewise honor sticky cancellation through `epd_compute_wait_begin_local()` and `epd_compute_wait_finish_local()`.
- **On-Demand Data Supply (Pipe READ)**: Whenever `ACPU` needs file or font bytes, it suspends its cooperative fiber and issues `EPD_PIPE_READ` to `HCPU`; `HCPU` reads storage in short-locked chunks, returns the payload, and resumes the `ACPU` fiber seamlessly from its exact call stack.
- **Strict Teardown Ordering**: Callers must wait for `CLOSE` / `shutdown` to return success before freeing shared buffers. If teardown fails transiently because transport is busy, the host worker thread must retain both handle and buffer and retry on subsequent cycles—never returning a buffer to the memory pool while remote references may still be active.

## Related Documentation

- [System Architecture Overview](architecture.md)
- [Display Fast Path, Input & Scheduling](display-input.md)
- [Memory Governance & Storage System](memory-storage.md)
- Compute component wire protocols: [Document Conversion Component](../../../modules/books/compute/README.md), [Reader Font Component](../../../components/compute_reader_font/README.md), [Reader Image Component](../../../components/compute_reader_image/README.md), [Page Composition Component](../../../components/compute_reader_render/README.md), [Reading Data Component](../../../components/compute_reading_data/README.md)
