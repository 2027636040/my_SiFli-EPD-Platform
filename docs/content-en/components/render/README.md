---
title: "Page Composition Component"
description: "Pure L8 8-bit grayscale page raster composition engine (epd/reader-render, RR_VERSION = 5, EPD_READER_RENDER_VERSION = 4) supporting HCPU local direct-call fast path, A8 glyph blending, GRAY4 rational DDA scaling, and cross-core OPEN/STEP/CLOSE execution."
---

# Page Raster Composition Component (`epd/reader-render`)

`epd/reader-render` (kernel and wire struct version `RR_VERSION = 5`, component registration version `EPD_READER_RENDER_VERSION = 4`) provides pure **L8** (single-byte 8-bit grayscale) page frame composition, supporting light/dark background initialization, A8 glyph blending (black ink / white ink / binary monochrome thresholding), direct GRAY4 image blitting, exact division-free inner-loop rational DDA scaling, and solid/dotted rectangle drawing.

- **HCPU Local Direct-Call Fast Path**: In the SF32LB57 main firmware build (`SOC_SF32LB57X && !BUILD_DLMODULE`), `hcpu_firmware` compiles `render_kernel.c` directly (whole file at `-Oz`, with the 4 row-level hot functions `render_mono_row`, `render_l8_a8_row`, `render_gray4_row`, and `render_row` marked `RR_HOT`, i.e., `-O2`) and executes synchronously on the local HCPU. This eliminates 50+ cross-core IPC round-trips and cache-line synchronizations per page, stabilizing single-page rasterization time at roughly **15–25 ms**.
- **Cross-Core Protocol Compatibility**: Fully retains the standard `epd_compute` `OPEN → STEP → CLOSE` remote protocol (advancing at most 32 rows per `STEP` while checking cancellation on every row) for host cache-coherency simulation and cross-core verification.

## 1. File Organization and Build Integration

| File | Responsibility |
| --- | --- |
| `include/reader_render.h` | Zero-platform-dependency L8 frame descriptor, opcodes, control flags, and pure pixel kernel API (`RR_VERSION = 5`) |
| `include/render_wire.h` | Fixed-width little-endian wire structs (`rr_open_wire` 36 B / `rr_command_wire` 92 B) and `epd_reader_render_remote_ops` declaration (`EPD_READER_RENDER_VERSION = 4`) |
| `include/epd_reader_render.h` | Synchronous HCPU worker-thread client API (covering single commands, large shared image sources, and batched A8 glyph entry points) |
| `render_kernel.c` | Pixel composition kernel reading and writing borrowed L8 frame buffers directly (shared by HCPU local and ACPU remote paths) |
| `render_format.c` | Command initialization, geometric clipping, parameter boundary validation, and 32-byte-aligned cache synchronization window calculation |
| `render_remote.c` | ACPU remote entry point: `OPEN` binds the frame buffer; `STEP` validates progress and advances up to 32 rows |
| `render_client.c` | HCPU client: invokes `rr_kernel_step()` locally in main firmware builds, or manages shared windows, stepped submission, and sticky cancellation in remote mode |

`compute.json` supports both `foreground` and `background` scheduling purposes: the main firmware exports the client APIs alongside `rr_command_init`, while dynamic module builds define `BUILD_DLMODULE` to link directly against the firmware-exported symbols.

## 2. Target Frame Format, Blending Formulas, and Control Flags

### 1. Target Frame Constraints (`rr_frame`)

- **Sole Valid Pixel Format**: `rr_frame.format` must be explicitly set to `RR_FORMAT_L8 = 1` (single-byte opaque luminance, `0` pure black, `255` pure white); zero or any other enum value is immediately rejected with `RR_INVALID`.
- **Geometry and Alignment**: Width and height must fall within `1..8192`, row `stride` must satisfy `stride % 4 == 0` and `stride >= width` (commonly `(width + 3) & ~3u`), and total byte size must satisfy `stride * height <= 32 MiB`. The underlying shared buffer must be allocated via `epd_compute_buffer_alloc()` (32-byte aligned in both base address and capacity).

### 2. Source Pixel Encoding and Blending Formulas

- **A8 Glyph Source**: Row-major 8-bit coverage (`0` fully transparent, `255` full coverage), requiring `src_stride >= src_width` and `src_stride * src_height <= 16 KiB`. By default, blends over existing L8 frame pixels using the exact 8-bit formula `(t + (t >> 8)) >> 8`, where `t = old * (255 - a) + (white_ink ? 255 * a : 0) + 128`; the standard black-ink-on-white path incorporates 4-byte packed fast-skipping over fully transparent and fully opaque spans.
- **GRAY4 Image Source**: High nibble encodes the left pixel (`0` black, `15` white), mapped to 8-bit grayscale via multiplication by `17` when written into the L8 destination. Laid out row-by-row by default (`src_stride >= ceil(src_width / 2)`); setting `RR_GRAY4_CONTIGUOUS` indicates whole-image contiguous nibble packing with `src_stride = 0` (pixel index `y * src_width + x`, matching the document image cache layout).

### 3. Command Control Flags (`rr_command.flags`)

| Flag Macro | Mask Value | Applicable Commands & Semantics |
| --- | --- | --- |
| `RR_A8_WHITE_BG` | `1` | `RR_BLIT_A8`: forces every pixel inside the glyph rectangle to blend against pure white (`255`) as the backdrop |
| `RR_GRAY4_CONTIGUOUS` | `2` | `RR_BLIT_GRAY4` / `RR_SCALE_GRAY4`: source image uses whole-image contiguous nibble packing (permitting `src_stride = 0`) |
| `RR_A8_WHITE_INK` | `4` | `RR_BLIT_A8`: blends A8 glyphs with white ink (`255`) for dark reading mode |
| `RR_INIT_BLACK` | `8` | `RR_INIT`: clears the entire frame background (including row-tail padding bytes) to pure black (`0x00`) |
| `RR_FILL_DOTTED` | `16` | `RR_FILLRECT`: fills the destination rectangle with a dotted pattern (drawing the first 3 pixels of every 8-pixel period) |
| `RR_A8_MONO` | `32` | `RR_BLIT_A8`: binary monochrome thresholding (coverage `>= 128` writes opaque ink directly) |

## 3. Opcodes and State Machine Semantics

Call `rr_command_init(&cmd, operation, frame)` to initialize the command version, struct byte size (68 B), and default full-frame clip box; the effective draw region is the intersection of the destination rectangle, custom `clip_*` bounds, and frame boundaries:

| Opcode | ID | Behavior |
| --- | --- | --- |
| `RR_INIT` | `1` | Initializes all frame bytes row by row (default `0xff` white background, or `0x00` black background with `RR_INIT_BLACK`), ignoring destination rectangle and clip box |
| `RR_BLIT_A8` | `2` | Blends a `width × height` region from the top-left corner of the A8 source onto the destination coordinates by coverage (dimensions must not exceed source width/height) |
| `RR_BLIT_GRAY4` | `3` | Writes a `width × height` region from the top-left corner of the GRAY4 source into the L8 destination as 8-bit grayscale |
| `RR_FINISH` | `4` | Verifies that `RR_INIT` has completed and seals the current frame (executing target-frame `mpu_dcache_clean()` synchronously in local mode); once sealed, only a fresh `RR_INIT` is accepted |
| `RR_SCALE_GRAY4` | `5` | Scales the entire GRAY4 source onto the destination rectangle using rational DDA bit-identical to `floor((x - dst_x) * src_width / dst_width)` |
| `RR_FILLRECT` | `6` | Fills the destination rectangle with `fill_l8` (`0..255`) for drawing underlines, strikethroughs, or leader lines |
| `RR_BATCH_A8` | `7` | Remote-mode-only A8 glyph batching opcode (up to 8 glyphs of height ≤ 64 rows per batch, with the first 544 B holding 8 command slots) |

Undefined flag bits, overlapping source buffer and target frame addresses, byte-length mismatches, integer overflows, or mutating command parameters across `MORE` continuations immediately return `RR_INVALID` (or `RR_BAD_STATE` on state violations); cancellation transitions a partially rendered frame into an uncommittable `poisoned` state that must either be discarded or reinitialized via `RR_INIT` under a new command ID.

## 4. Client Lifecycle and Usage Patterns

### 1. Firmware Local Mode vs. Remote Pipe Mode

| Dimension | Firmware Local Mode (`SOC_SF32LB57X && !BUILD_DLMODULE`) | Remote Compute Mode (Cross-Core / Host Verification Path) |
| --- | --- | --- |
| **Queue Admission & Cancellation** | `epd_reader_render_open_wait()` honors sticky cancellation via `epd_compute_wait_begin_local()` with zero ACPU occupancy | Queues through the shared compute scheduler for a compute slot; ACPU session state is fixed at ≤ 256 bytes |
| **Glyph Enqueue & Flush** | `epd_reader_render_a8_enqueue()` writes zero-copy directly into the target frame; `a8_flush()` validates the handle and cancellation flag and returns immediately | Stages glyphs into a 16 KiB shared input buffer (returning `EPD_COMPUTE_MORE` when full); `a8_flush()` submits a single `RR_BATCH_A8` |
| **Large Shared Image Source** | `epd_reader_render_command_shared()` reads the caller's shared buffer directly (≤ 32 MiB) | Derives a 32-byte-aligned read-only sub-window covering the sampled rows of each step for cross-core handoff without copying the full image |
| **Session Shutdown** | `epd_reader_render_shutdown(&render)` immediately frees the client struct and nulls out the handle | Sends cancellation before executing `CLOSE`; on `BUSY` or transport errors, preserves both the handle and frame buffer for retry on a subsequent worker cycle |

### 2. Standard Queueing and Cancellation Sequence

1. **Publish Wait Handle**: Call `epd_compute_wait_create(&wait)` and store it inside locked task state before calling `epd_reader_render_open_wait(frame, format, purpose, wait, &render)` outside the lock (cancellation holders may invoke sticky `epd_compute_wait_cancel(wait)` at any time).
2. **Switch Cancellation Target**: Once `open_wait` returns success, switch the cancellation target to `render` under the task lock (immediately calling `epd_reader_render_cancel(render)` if cancellation already occurred), and call `epd_compute_wait_destroy(wait)` only after all external cancellation callers have exited.
3. **Sequential Drawing and Batch Flushing**: Execute `RR_INIT` → glyph / illustration / rectangle commands (always call `epd_reader_render_a8_flush()` prior to illustrations, rectangles, `RR_FINISH`, or yielding the worker thread; calling a single `epd_reader_render_command()` while unflushed glyphs remain returns `EPD_COMPUTE_BUSY`) → `RR_FINISH`.
4. **Safe Frame Buffer Release**: Once `RR_FINISH` succeeds, the display layer may consume the completed pixels read-only, **but the underlying shared frame storage must not be freed until `epd_reader_render_shutdown(&render)` returns `EPD_COMPUTE_OK` (`render == NULL`)**.

## 5. Display Pipeline Handoff and Regression Verification

The composed L8 frame is wrapped directly into an `lv_image_dsc_t` (`header.cf = LV_COLOR_FORMAT_L8`, `data_size = stride * height`) and referenced zero-copy via `lv_image_set_src()`:

- When the page is unobstructed by floating menus/popups and covers an area ≥ `200,000` pixels, `try_prepare_l8_bypass()` in `epd_refresh.c` merges the L8 frame directly into the EPD driver's `mixed[]` buffer;
- When overlay layers are present, rendering automatically routes through the native L8 + EPIC Render-List striped composition path.

### Host Regression Commands

`tests/reader_render_compute/cache_run.py` couples the production scheduler, remote implementation, and three-party (HCPU / shared RAM / ACPU) cache model to verify cache-line synchronization boundaries, concurrent cancellation, and the local fast path (`--local`):

```bash
python tests/reader_render_compute/cache_run.py
python tests/reader_render_compute/cache_run.py --local
```
