---
title: "Reader Image Component"
description: "ACPU synchronous raster decoding, SVG vector rasterization, and scanline grayscale blending libraries (epd/reader-image and epd/reader-image-svg v1), featuring deterministic C++ exception-based OOM recovery and strict memory quota boundaries."
---

# Reader Image and SVG Compute Component (`epd/reader-image` / `epd/reader-image-svg`)

`epd/reader-image` and `epd/reader-image-svg` (protocol version `1`) provide synchronous raster bitmap decoding, SVG vector rasterization, and row-wise grayscale blending for the ACPU document parser:

- **Two-Tier Library Architecture**: Both manifests declare `acpu_library: true` (linked as internal ACPU compute libraries without exposing standalone cross-core RPC entry points). Specifically, `epd/reader-image` provides pure PNG/JPEG decoding and scanline blending (compiled at `-O2`), while `epd/reader-image-svg` depends on it and integrates the LVGL SVG frontend and ThorVG software rasterizer (compiled at `-Oz`).
- **Deterministic OOM Exception Recovery**: On allocation failure within the SVG decoding pipeline, execution exits cleanly via C++ exception unwinding (`ri_svg_oom`), bulk reclamation of the single-transaction allocation arena, and ThorVG static state reset; after returning `RI_NOMEM`, the same process can immediately continue decoding subsequent images.

## 1. Public API and Resource Callback Contract

The public header resides at `include/reader_image.h`:

| API | Description |
| --- | --- |
| `ri_decode()` | Identifies PNG / JPEG inputs by file-header signature, streams and decodes them with aspect-preserving downscaling to the target dimensions, and emits a white-backed tightly packed `gray8` bitmap |
| `ri_svg_init()` / `ri_svg_shutdown()` | Initializes and shuts down the serialized SVG backend (each decode independently constructs and tears down parser state) |
| `ri_svg_decode()` | Parses and rasterizes SVG documents (including embedded bitmaps), dynamically clamping canvas dimensions against live remaining quota to emit a `gray8` bitmap |
| `ri_bitmap_release()` | Releases a decoded output bitmap on the ACPU through the deallocation callback recorded at allocation time |
| `ri_blit()` | Blends `gray8` images or `A8` glyphs in specified row batches onto a `gray8` page buffer, supporting clipping, negative coordinates, and independent `stride` values |

### Callback, Quota, and Concurrency Rules

- **On-Demand Byte Reads (`ri_io.read`)**: `read(user, resource, offset, dst, capacity, actual)` requests at most `4,096` bytes per call and permits short reads; passing `dst = NULL`, `capacity = 0`, and `offset = 0` queries the total byte length of the resource. Internal SVG reference paths (`href`) are forwarded verbatim to the same callback for host resolution. When a block is unavailable, the callback may suspend the cooperative fiber and resume once data is supplied.
- **Dual-Channel Accounted Allocators**: `alloc` / `free` manage transient decoding workspaces, while the optional paired `output_alloc` / `output_free` callbacks manage final `gray8` outputs and embedded-image staging buffers (satisfying `max_align_t` alignment and accounting for ownership headers).
- **Live Remaining Budget Query (`available`)**: The optional `available(user)` callback returns the remaining document-session quota after deducting the fiber stack, control block, input caches, and live objects, helping SVG and progressive JPEG decoders estimate feasible target resolutions up front; hard ceilings remain strictly enforced by `alloc` / `output_alloc`.
- **Serial Execution and Cancellation**: The entire library requires a single serialized executor (reentrancy while suspended returns `RI_BUSY`); the `cancel` callback is polled across stream reads, PNG scanlines, JPEG output blocks, SVG stage boundaries, and `ri_blit` rows.

## 2. Image Format Support Matrix and Limits

The HCPU handles only underlying storage file access and final display submission; all raster and vector decoding executes independently on the ACPU without invoking any HCPU UI runtime interfaces:

| Format | Decoding Backend & Supported Features | Safety Limits & Fallback Rules |
| --- | --- | --- |
| **PNG** | `libpng` + `zlib` callback-driven streaming decode: supports RGBA, palette transparency, 1/2/4/8/16-bit grayscale, grayscale-alpha, `tRNS`, and Adam7 interlacing | Replays only the 8-byte signature probe header; large inputs are never rejected solely because total file length exceeds 1 MiB |
| **Baseline JPEG** | `TJpgDec` (symbols isolated under `ri_jd_*`): supports direct software grayscale output plus hardware-friendly `1/2`, `1/4`, and `1/8` integer downsampling | Streaming chunked reads with minimal memory footprint |
| **Progressive / CMYK JPEG** | `stb_image` (`STBI_ONLY_JPEG`, `STBI_NO_STDIO`) | Header replay buffer ≤ `64 KiB`, source dimensions ≤ `2048`, total source pixels ≤ `1,048,576`; when full-frame pixel/coefficient planes exceed remaining quota and a valid EXIF `IFD1` baseline thumbnail exists, automatically falls back to streaming that genuine thumbnail, otherwise returning `RI_NOMEM` |
| **SVG** | LVGL 9 SVG parser + ThorVG software rasterizer: supports paths, matrix transforms, percentage root viewports, linear/radial gradients, dashed strokes, and embedded PNG/JPEG images | Source text ≤ `256 KiB`, nodes ≤ `256`, nesting depth ≤ `32`, total path attribute length ≤ `32 KiB`, output ceiling `684 × 1216`; `<text>`, nested `<svg>`, `style`, `clip-path`, `mask`, and `filter` are unsupported (returning `RI_UNSUPPORTED`) |

## 3. SVG Exception Unwinding and Memory Safety Mechanisms

1. **Ownership Chain and Single-Transaction Reclamation**: `image_api.c` tracks every dynamic allocation performed during an individual SVG decode; as soon as any allocation returns `NULL`, `ri_svg_oom` is thrown before dereferencing and caught by `svg_transaction.cpp`, which walks the ownership chain to free all partially constructed objects and resets the ThorVG loader, renderer pool, scheduler, and private `lv_global` state.
2. **Pre-Reserved Exception Slot**: Prior to entering the SVG allocation arena, `1,024` bytes of exception storage are reserved through the caller's allocator (never borrowing from the system-wide emergency pool); if reservation fails, `RI_NOMEM` is returned immediately.
3. **Compilation and Linking Invariants**: Every C and C++ translation unit traversed by the SVG call chain must enable `-fexceptions` (with C++ compiled as C++14 + `-fno-rtti`), link `libstdc++`, `libm`, `libgcc`, and `newlib`, and retain the `.ARM.extab` / `.ARM.exidx` unwind sections; compile-time `__EXCEPTIONS` static assertions reject misconfigured compiler flags.
4. **Numeric Boundary Guards**: Before numeric conversion, inputs are capped at ≤ 18 significant integer digits and ≤ 38 absolute exponent digits (returning `RI_INVALID` on overflow), and ThorVG's `strToFloat` is used to avoid big-integer heap allocations inside `newlib` `strtof`.

## 4. Measured Quota Baselines and Code Size Footprint

### 1. Document Session (1 MiB Hard Quota) Measured Peaks

The table below lists single-decode peak allocation baselines after deducting the 68 KiB fixed session overhead (48 KiB fiber stack + 4 KiB control block + 16 KiB input/output buffer):

| Test Input & Condition | Total Session Quota | Decode Outcome | Peak Allocation |
| --- | ---: | --- | ---: |
| `684 × 1216` rectangular SVG (`available` enabled) | `1 MiB` | Succeeds with `319 × 567` output | `980,368 B` |
| Same SVG (`available` omitted) | `1 MiB` | `RI_NOMEM`, output safely cleared | `79,583 B` |
| Complex SVG with 10 curve/dashed groups | `512 KiB` | `RI_NOMEM`, same process immediately continues decoding | `521,994 B` |
| Same complex curve SVG (subsequently succeeds when explicitly requested at `216 × 384`) | `1 MiB` | `RI_NOMEM`, no implicit downscale retry | `1,045,911 B` |

> **Large Progressive JPEG Working-Set Boundary**: Decoding progressive JPEGs in `stb_image` requires keeping both the full-frame pixel plane and the `short` DCT coefficient plane resident simultaneously (for example, a `684 × 1216` grayscale progressive image consumes roughly `2.39 MiB` across those two planes alone). Consequently, large thumbnail-less progressive JPEGs safely return `RI_NOMEM` under a `1–2 MiB` session quota, whereas standard PNGs, baseline JPEGs, and small progressive JPEGs remain unaffected.

### 2. ARM Cortex-M33 Code Size Baseline

`epd/reader-image` contains 22 C source files, and `epd/reader-image-svg` adds 62 C/C++ source files (84 translation units in total, using a local `reader_image_lv_conf.h` that retains only the `ARGB8888` software draw path and strips redundant loaders such as Lottie):

| Standalone Link Scope (GCC 14.2.1 Cortex-M33 hard-float) | `.text` | `.data` | `.bss` | `text + data` |
| --- | ---: | ---: | ---: | ---: |
| Raster-only (`epd/reader-image`: PNG + JPEG + `ri_blit`) | `56,508` | `1,368` | `392` | `57,876 B` |
| Raster + SVG (`epd/reader-image-svg` full manifest) | `188,532` | `2,104` | `976` | `190,636 B` |

## 5. Build Integration and Regression Verification

Both components participate automatically in the ACPU firmware build (see [project/compute-components.json](../../project/compute-components.json)); streaming image decoding, OOM recovery, cancellation semantics, and container integrity checks are jointly verified via full-device firmware builds and the document compute regression suite:

```bash
python3 -B tests/reader_document_compute/run.py
python3 -B tests/reader_document_compute/fixture_regression_run.py
```
