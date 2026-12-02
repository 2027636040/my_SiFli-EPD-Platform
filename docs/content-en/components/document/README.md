---
title: "Document Conversion Component"
description: "ACPU streaming document decompression and parsing component (epd/reader-document v6) for EPUB, MOBI/AZW/AZW3, Markdown, TXT, and standalone HTML/XHTML, covering cross-core Wire v6 protocol, source-anchor recovery, 1 MiB quota accounting, and HCPU host scheduling."
---

# Document Conversion Component (`epd/reader-document`)

`epd/reader-document` (with both component and wire protocol at version `6`) streams, decompresses, and parses **EPUB, MOBI/AZW/AZW3, Markdown, TXT, and standalone HTML/XHTML** documents on the ACPU. It pulls source file chunks on demand from the HCPU over the compute pipe and emits structured body text, table of contents (TOC), source location anchors, inline notes, and packed GRAY4 illustrations.

- **Core Headers**: `book_compute.h` (synchronous conversion API), `document_wire.h` (cross-core Wire v6 protocol), `book_entry.h` (EPUB package entry metadata reuse), and `book_timing.h` (mutually exclusive stage timing).
- **HCPU Cover Extraction Fast Path**: Body parsing always executes on the ACPU. For batch bookshelf scanning of EPUB titles and covers, `modules/books/document/document_cover_fast.inc` provides an HCPU hardware-accelerated fast path (miniz + SF32LB57X hardware JPEGD / TJpgDec + hardware EPIC L8 scaling) that automatically and losslessly falls back to an ACPU `BOOK_DOCUMENT_METADATA_ONLY` session when encountering non-baseline formats or resource limits.

## 1. Synchronous Conversion API Contract

```c
int book_compute_convert_at(const char *path, const book_sink_t *sink,
    const book_allocator_t *allocator,
    const book_compute_resource_ops_t *resources, void *resource_user,
    const book_compute_selection_t *selection,
    const book_compute_observer_t *observer,
    char *error, size_t error_capacity);
```

- **Selection Control (`book_compute_selection_t`)**: Contains `spine`, `anchor_byte`, `flags`, `slice_bytes`, `context_bytes`, `skip_utf8`, `format_hint`, `note_target`, and an optional `entry` (`book_entry_t *`). Specifically, `SELECT_CHAPTER` selects a target EPUB `spine` or TXT byte slice, `CONTEXT` requests preceding context before the target point, `NOTE` extracts inline notes matching `note_target` (`resource#fragment`), and `format_hint = 6` explicitly specifies standalone HTML/XHTML (`.xhtml`/`.html`/`.htm`/`.xht` are also auto-detected, with chapter index `0`). `book_compute_convert()` retains the full-book conversion entry point.
- **Observer Callbacks (`book_compute_observer_t`)**: Emits chapter mappings (`chapter`), TOC entries (`toc`), source location anchors (`location`), and optional EPUB entry cache write-backs (`entry_buffer` / `entry_ready`). String pointers passed into callbacks remain valid only within the active synchronous call stack.
- **Resource I/O and Cancellation Semantics (`book_compute_resource_ops_t`)**: Provides `stat / open / read_at / close / dir_open / dir_next / dir_close`. `read_at` permits short reads and returns `0` strictly upon reaching EOF; when data is unavailable, the callback may suspend the current cooperative fiber and resume execution along the same call stack once data is supplied. Cancellation is triggered by `sink.cancelled` or a resource callback returning `BOOK_CANCELLED`. Concurrent reentrancy on a single instance is prohibited (reentry prior to I/O immediately returns `BOOK_COMPUTE_BUSY = -7`), and all exit paths guarantee releasing parser memory and closing opened resources.

## 2. Multi-Format Chapter Selection and Source Location Recovery

To guarantee that the reading position does not drift after adjusting font size, line spacing, typeface, or screen orientation, the converter emits layout-independent source anchors `{spine, source_offset, unit, skip_utf8}` (the converter itself does not perform pagination):

| Document Format | Location Unit (`unit`) | Chapter Selection & Recovery Strategy |
| --- | --- | --- |
| **EPUB / Standalone XHTML** | `BOOK_SOURCE_BODY_UTF8` (`2`, UTF-8 byte offset across normalized chapter `TEXT` events; paragraph and image events do not accumulate) | The `BODY_ONLY` path parses only the target `spine` body and publishes the target chapter mapping (without decompressing unrelated chapters), supporting `ENTRY_CACHE` reuse of package entry metadata; the full-book TOC is populated in the background by a separate `NAV_ONLY` session. The stable chapter ID is the normalized `href` (`zip!href` for split-archive files); when `anchor_byte = UINT32_MAX` with `CONTEXT`, it automatically seeks to the end of the chapter and outputs preceding context |
| **TXT** | `BOOK_SOURCE_FILE_BYTE` (`1`, byte offset in the raw source file) | Reads the first 4,096 bytes for heuristic encoding detection (UTF-8 / UTF-16LE / UTF-16BE / GBK, where the read-only GBK code table occupies 47,880 B; invalid code units and NUL bytes are replaced with `U+FFFD`), scans backward up to `64 KiB` from the target offset to locate a paragraph boundary, and streams forward slices of default/maximum `64 KiB` (marking `FRAGMENT` if no paragraph boundary is found; advancing `skip_utf8` normalized text bytes upon recovery) |
| **Markdown / MOBI** | `DOCUMENT_SOURCE_SPOOL` (`3`, host-side converted record cursor) | MOBI/AZW/AZW3 performs full-book decompression and parsing via the resource callback port (encrypted or unsupported features return `UNSUPPORTED`). The host preferentially hits a local spool record matching the same source and `DOCUMENT_CONVERSION_VERSION`; on a miss, the ACPU reconverts the document and restores the position after the record is published |

Every selection `TEXT` event (up to `1,024` UTF-8 bytes while preserving complete UTF-8 characters) is immediately preceded by a `SOURCE_ANCHOR` carrying its true starting point; `context_bytes` defaults to `12 KiB` and is capped at `64 KiB`.

## 3. Cross-Core Wire v6 Protocol

The remote registration symbol is `epd_document_remote_ops` (`BOOK_DOCUMENT_VERSION = 6`, `BOOK_DOCUMENT_WIRE_VERSION = 6`).

### 1. `OPEN` Request Field Mapping

| Field | Meaning & Default Rules |
| --- | --- |
| `path` | NUL-terminated (`\0`) source file path |
| `values[0]` | `wire_version = 6` |
| `values[1]` | Session-private memory budget; `0` selects the default `1 MiB`, hard ceiling `1 MiB` (capped at `512 KiB` in `NOTE` mode, i.e., `BOOK_DOCUMENT_NOTE_BUDGET`) |
| `values[2..3]` | Maximum target illustration width and height; `0` defaults to `684` / `1216` |
| `values[4]` | Target `spine` (`0`-based) |
| `values[5]` | Requested `source_offset` / `anchor_byte` |
| `values[6]` | Mode control bitmask (see table below) |
| `values[7]` | TXT forward slice byte count; `0` defaults to `64 KiB` |
| `offset` | Preceding `context` byte budget; `0` defaults to `12 KiB` (capped at `64 KiB`) |
| `size` | `skip_utf8`; in `NAV_ONLY` mode, indicates the number of chapter/TOC events already received by the host |
| `flags` | `0` auto-detects by file extension; `6` (`BOOK_DOCUMENT_FORMAT_XHTML`) forces parsing as a standalone markup document |

### 2. `OPEN.values[6]` Mode Bitmask

| Flag Macro | Mask Value | Semantic Description |
| --- | --- | --- |
| `BOOK_DOCUMENT_SELECT_CHAPTER` | `1` | Select a specific EPUB `spine` or TXT source byte slice |
| `BOOK_DOCUMENT_CONTEXT` | `2` | Additionally emit preceding context text before the target anchor |
| `BOOK_DOCUMENT_FULL_SOURCE` | `4` | Preserve TXT source anchors and stream continuously through EOF without forward-slice truncation |
| `BOOK_DOCUMENT_NOTE` | `8` | Lightweight footnote/inline-note query mode (`OPEN.data` passes `resource#fragment`; can be interleaved at body session checkpoints, budget ≤ `512 KiB`, writes no cache) |
| `BOOK_DOCUMENT_METADATA_ONLY` | `16` | Extract only package metadata and declared cover, skipping body text and TOC |
| `BOOK_DOCUMENT_BODY_ONLY` | `32` | Parse only the target chapter body (requires `SELECT_CHAPTER`; mutually exclusive with `NAV_ONLY`) |
| `BOOK_DOCUMENT_NAV_ONLY` | `64` | Populate only TOC and chapter declarations, skipping any already-received prefix |
| `BOOK_DOCUMENT_FIRST_BODY` | `128` | Used with `BODY_ONLY` to automatically locate the package-declared first body chapter |
| `BOOK_DOCUMENT_ENTRY_CACHE` | `256` | EPUB `BODY_ONLY` entry cache reuse: `OPEN.data` supplies `book_entry_t`, and newly parsed entry metadata is returned via `OUTPUT.flags = BOOK_DOCUMENT_ENTRY_OUTPUT` (`0x31454e54`) |

### 3. `OUTPUT` Event Stream and `DONE` Settlement

`OUTPUT` records use little-endian 4-byte-aligned encoding with a fixed 32-byte header consisting of eight `uint32_t` fields (`type, bytes, a, b, c, d, length1, length2`), and string payloads are UTF-8 without trailing `\0`. The initial packet flushes immediately at roughly `2 KiB`, and subsequent packets flush upon reaching the `16 KiB` buffer capacity, time-slice boundary, or end of stream:

| Event Type | Scalar Fields & Dual-Payload Semantics |
| --- | --- |
| `TEXT = 1` | `a = BOOK_STYLE_*`, `payload1` = UTF-8 text (≤ 1024 B), `payload2` = `epd_paragraph_style_t` |
| `PARAGRAPH = 2` | `payload2` = `epd_paragraph_style_t` (carries paragraph leading and trailing spacing) |
| `ANCHOR = 3` | `a = level`, `b` = whether a title is present; `payload1 = id`, `payload2 = title` |
| `LINK = 4` | `a = begin` (`0`/`1`); `payload1 = target` |
| `METADATA = 5` (`a = 0`) | `payload1` = book title, `payload2` = author |
| `METADATA = 5` (`a = 1`) | `b = spine` (`UINT32_MAX` when unmatched), `c = level`, `d` = total chapters; `payload1` = target ID, `payload2` = TOC title |
| `IMAGE_BEGIN = 6` | `a` = image index (≥ 1), `b` = width, `c` = height, `d = stride`, `payload1` = resource ID, `payload2` = `book_picture_layout_t` |
| `IMAGE_DATA = 7` | `a` = image index, `b` = start row, `c` = row count, `d = stride` (`(width + 1) / 2`); `payload1` = high-nibble-left GRAY4 pixels (`0` black, `15` white; odd-width trailing low nibble padded with white) |
| `IMAGE_END = 8` | `a` = image index |
| `CHAPTER = 9` | `a = spine`, `b` = total count, `c` = upper 31 bits chapter byte length + bit 0 `selected`, `d = book_format_t`; `payload1` = stable ID, `payload2` = title or `href` |
| `SOURCE_ANCHOR = 10` | `a = spine` (`UINT32_MAX` for TXT), `b` = actual offset, `c` = requested offset, `d` = `unit` ORed with flag bits (`BEGIN=0x100`, `TARGET=0x200`, `END=0x400`, `CLAMPED=0x800`, `FRAGMENT=0x1000`, `TARGET_BEGIN=0x2000`); `payload1` = stable ID |
| `NOTE_END = 11` | `NOTE` query completion marker; `a` indicates whether content truncation occurred |

In the `DONE` message: `values[1]` reports the session peak memory usage, and `values[4..7]` return the selected `spine`, actual `target`, `unit`, and post-`END` next offset in order; if `values[2] == BOOK_DOCUMENT_TIMING_MAGIC` and `values[3] == 48`, the first 48 bytes of `path` carry `book_document_timing_t`. The HCPU session is responsible for uniformly reclaiming any still-open resource handles upon cancellation or close.

## 4. Hard Memory Quota, Image Streaming, and Stage Profiling

### 1. 1 MiB Hard Quota and Illustration Fault Tolerance

- **Unified Whole-Session Accounting**: Each session enforces a default and maximum ceiling of **1 MiB** (accounting for the 48 KiB fiber stack, 4 KiB control block reservation, 16 KiB output buffer, parser state, bounded stream buffers, `gray8`/`gray4` image workspaces, and allocator block headers; cross-core shared pipe buffers are owned by the HCPU).
- **Streaming Images and Corrupted-Asset Fallback**: Relies on `epd/reader-image-svg` to decode PNG/JPEG/SVG assets sized to the target reading viewport and remaining budget; after decoding completes, the converter drains the remainder of the raw entry and verifies container integrity. If the ZIP/container structure is intact while an individual image uses an unsupported encoding or is corrupted, body conversion continues and substitutes a `16 × 16` missing-image placeholder; if the container itself is corrupted, the workspace hits OOM, or the job is cancelled, conversion aborts and returns a precise error code.

### 2. Mutually Exclusive Stage Timing (`book_timing.c`)

The converter samples ACPU `rt_tick_get()` to accumulate five mutually exclusive elapsed-tick and entry-count buckets, and upon consuming `DONE`, the HCPU emits a single-line `[document] stages` log (formatted as `ticks/calls` alongside `acpu_hz`):

| Stage Field | Accounting Scope |
| --- | --- |
| `parse` | Format detection, character encoding conversion, XML/HTML/Markdown parsing, event assembly, and outer session bookkeeping |
| `inflate` | ZIP entry decompression/copy/CRC verification, plus LZ77/Huffman decompression of compressed MOBI records |
| `image` | Raster bitmap entry decoding, downscaling, and GRAY4 packing (excluding underlying ZIP reads and cross-core waits) |
| `svg` | SVG DOM parsing, rasterization, embedded bitmap decoding, and GRAY4 packing (counted mutually exclusively from `image`) |
| `wait` | Cross-core suspension waits during resource reads, `OUTPUT` flushes, and cooperative yields (excluded from total active ACPU ticks) |

## 5. HCPU Host Scheduling, Caching, and Cleanup Contract

- **Time-Sliced Progression and Suspend Awareness**: Each host worker turn advances at most 8 pipe interactions (checking a 4 ms time-slice budget between interactions); foreground target changes take priority over adjacent-chapter prefetching and can preemptively cancel unfinished stale sessions. Calling `document_prefetch_enable(d, false)` restricts fetching strictly to foreground read demand; while `epd_reader_suspended()` is true, conversion, reading, and prefetching pause, permitting only cancellation, close, and already-enqueued persistence saves.
- **Image Loading Separation of Concerns**: `document_image_load()` reads packed raw GRAY4 pixels directly from persisted conversion artifacts into `document_picture_t` without re-invoking conversion or composition inside `document.c`; display scaling is uniformly performed locally on the HCPU by `reader_view.c` via `epd/reader-render`.
- **Two-Tier Index and `dc4` Metadata Validation**: Outer index v3 uses a 24-byte header, while inner index v2 and document cache frame v3 (`dc4` prefix, capped at 64 KiB and at most 512 dependencies) are delegated to ACPU `epd/reading-data` for structural and FNV-1a verification; file persistence releases the storage lock every 4 KiB and invokes `storage_file_commit()` for atomic replacement after revalidating dual-volume generations and the TF card session.
- **Lifecycle Logging and Safe Shutdown**: Document lifecycle logs correlate `convert_open`, `first_readable`, `convert_done`, `restore_done`, `flow`, `cleanup_pending` (`kind = 1` indicates a pipe awaiting close retry), `cleanup_done`, and `terminal` by `id`. `document_worker_shutdown()` must not return until every document session and cache-compute client has completed `CLOSE` (retrying every 250 ms on failure while logging `shutdown_wait` / `shutdown_done`), preventing shared buffers still referenced by the remote core from being returned to the memory pool.

## 6. Build Manifest and Regression Tests

### 1. Build Composition (`modules/books/compute.json`)

The ACPU component comprises **48** C translation units (sharing the canonical source list in `modules/books/compute/sources.py`), compiled with `BOOK_FORMAT_ACPU` and `LIBXML_STATIC` (C translation units traversed by the SVG call chain must enable `-fexceptions`):

- **Core and Adaptation Layer**: `compute/book_compute.c`, `book_timing.c`, `book_fs_callbacks.c`, `book_compute_txt.c`, `book_compute_slice.c`, `book_compute_markup.c`, `book_compute_mobi.c`, `mobi_*.c`, `vendor_markup.c`, `vendor_xml_io.c`, and `document_remote.c`;
- **Formats and Third-Party Libraries**: `formats/{formats,book_stream,book_xml,book_markup,book_markdown,book_epub,book_note}.c`, `third_party/miniz/miniz.c`, and the trimmed `third_party/libxml2/*.c`.
- **HCPU Lightweight Probe**: The HCPU compiles only `formats/formats_info.c` (defining `BOOK_FORMAT_TARGET`) to provide parser-free format identification APIs.

### 2. Host Regression Suite

```bash
python3 -B tests/reader_document_compute/run.py
python3 -B tests/reader_document_compute/fixture_regression_run.py
python3 -B tests/reader_document_compute/epub_body_nav_hcpu_run.py
python3 -B tests/reader_document_compute/epub_body_nav_remote_run.py
python3 -B tests/reader_document_compute/epub_large_run.py
python3 -B tests/reader_document_compute/epub_toc_budget_run.py
python3 -B tests/reader_document_compute/epub_toc_title_run.py
python3 -B tests/reader_document_compute/near_flow_run.py
python3 -B tests/reader_document_compute/nearby_requeue_run.py
python3 -B tests/reader_document_compute/restore_gate_run.py
python3 -B tests/reader_document_compute/worker_idle_run.py
```

`run.py` covers full-format conversion, chapter-selection anchors, short reads, cancellation, reentrancy guards, and per-allocation-site fault injection; the remaining scripts verify HCPU `document.c` body/TOC split scheduling, large-book TOC budgets, nearby-page streaming prefetch, queue requeuing, cold-restore gating, and idle worker reclamation.
