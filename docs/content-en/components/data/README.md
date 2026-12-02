---
title: "Reading Data Component"
description: "ACPU incremental FNV-1a hashing, Reader Index v2 structural validation, and Document Cache v3 (dc4) metadata verification component (epd/reading-data v1), including cross-session deadlock prevention contracts."
---

# Reading Data Validation Component (`epd/reading-data`)

`epd/reading-data` (protocol version `1`) executes incremental FNV-1a hashing, reader layout index (v2) validation, and document cache metadata frame (v3 `dc4`) validation on the ACPU. The HCPU client handles only chunked input packing and response status verification, without providing an HCPU local computation fallback.

- **Per-Step Budget and Cancellation Granularity**: Each `STEP` processes at most `min(step_limit, 4096)` bytes (recommended board configuration: `step_limit = 4096`, `step_shared = true`), and the ACPU remote polls for cancellation every 64 processed bytes.
- **Fixed Session Overhead**: Each ACPU session maintains only fixed-length parser state; the HCPU client reuses a 4,160-byte input buffer and a 32-byte output buffer.
- **Build Partitioning**: [compute.json](compute.json) declares `hcpu_app`, `hcpu_firmware`, and `acpu` source lists separately (the HCPU does not compile `reading_data_remote.c`); the main firmware exports client symbols via `RTM_EXPORT`, while dynamic modules define `BUILD_DLMODULE` to consume those firmware symbols.

## 1. Incremental File Signature (FNV-1a)

The public header is the in-repository component header [include/epd_reading_data.h](include/epd_reading_data.h) (consumed by in-tree modules via `CPPPATH` pointing to `components/compute_reading_data/include`; this specialized header is not mirrored into the standalone `epd-app-sdk`). Calling `epd_reading_data_create()` does not block waiting for a compute slot; admission is requested lazily on the first non-empty hash operation via cancellable `epd_compute_open_wait()`, and the same client can sequentially process multiple storage chunks until explicitly closed:

```c
#include <stdbool.h>
#include <stdint.h>
#include "epd_reading_data.h"
#include "services/storage_file.h"

typedef struct {
    epd_reading_data_t client; /* Owned by a task context outliving single calls so close retries never lose the handle */
} book_sig_ctx_t;

static bool compute_book_signature(book_sig_ctx_t *ctx, const char *path, uint32_t *out_sig)
{
    if (!ctx->client &&
        epd_reading_data_create(EPD_COMPUTE_BACKGROUND, &ctx->client) != EPD_COMPUTE_OK) {
        return false;
    }
    /* Publish ctx->client to the task cancellation holder before hashing so it can invoke epd_reading_data_cancel(ctx->client) */
    return storage_file_signature_with(path, out_sig,
                                       epd_reading_data_signature_update, ctx->client);
}

static bool close_book_sig_ctx(book_sig_ctx_t *ctx)
{
    /* Call after both worker and cancellation callers exit: nulls ctx->client on success, or retains it on busy failure for retry */
    return epd_reading_data_close(&ctx->client) == EPD_COMPUTE_OK;
}
```

### API and Concurrency Rules

- **Signature Callback Compatibility**: `epd_reading_data_signature_update(void *, const void *, size_t, uint32_t *)` matches the exact `storage_signature_update_t` callback signature. The input `hash` supplies the previous FNV seed, and the updated digest is written back only after the entire call succeeds.
- **Status-Code Entry Points and Byte-Range Skipping**: `epd_reading_data_hash()` returns an `epd_compute_status_t` status code; `epd_reading_data_hash_skip()` skips a contiguous byte interval across `STEP` boundaries (used to exclude an embedded header `checksum` field itself).
- **Serial Execution and Sticky Cancellation**: A given `client` must be invoked serially from a single worker thread; cancellation holders may concurrently call `epd_reading_data_cancel(client)` (effective and sticky across admission queueing, `OPEN` handoff, and `STEP` execution).
- **Purpose Switching and Close Contract**: `epd_reading_data_set_purpose()` switches foreground/background scheduling priority without issuing a new `OPEN`; `epd_reading_data_close(&client)` nulls out the handle on success (passing an already-null handle succeeds idempotently), whereas if transport busyness causes failure, the original handle and shared buffers are preserved for subsequent retry and **must never be freed prematurely**.

## 2. Deadlock Prevention While Holding Another Compute Session

Whenever a caller **already holds an active `epd/reader-document` session** and needs to opportunistically hash dependent resources, it **must** use the non-blocking admission API `epd_reading_data_try_open(client)` and perform hashing only if `EPD_COMPUTE_OK` is returned:

- **Rationale**: An exclusive compute request at the head of the scheduler queue may already be waiting for the active `document` session to release its slot; blocking inside `open_wait` under those conditions would create a cross-session queueing deadlock.
- **Graceful Degradation**: Returning `EPD_COMPUTE_BUSY` from `epd_reading_data_try_open()` does not taint the client's error state; the document cache layer simply skips that optional persistent cache write while allowing active body conversion to finish normally.
- **Session Reuse and Short-Lived Locks**: All read chunks of a single file signature—as well as multiple resources inspected during a dependency observation window (prior to `observe_end`)—share a single `data` session; hashing of large dependency payloads runs outside `storage_lock()`, with resource generations revalidated immediately before commit.

## 3. Reader Layout Index Validation (Reader Index v2)

`epd_reading_data_index_check(client, blob, bytes, &spec)` streams structural validation of the reader v2 layout index on the ACPU (all fields are little-endian `uint32_t`):

| Region | Layout & Validation Rules |
| --- | --- |
| Header (36 bytes) | Verifies `magic`, `version`, `layout`, `end`, `page_max`, `text_limit`, and whole-blob `checksum` against `epd_reading_index_spec_t` |
| Pagination Cursor Table | `count + 1` entries of `{record, byte}`, checking cursor bounds and strictly monotonically increasing order (an empty document permits two zero cursors when `complete`, `count = 1`, and `end = 0`) |
| TOC Mapping Table | `toc_count` entries of `{record, level}`, validating `record` bounds and ordering |

When persisting an index, seed `hash` with `EPD_READING_DATA_FNV_SEED` and invoke `epd_reading_data_hash_skip(client, blob, bytes, offsetof(epd_reading_index_header_t, checksum), sizeof(uint32_t), &hash)` to compute the digest before writing back `checksum`.

## 4. Document Cache Metadata Frame Validation (Document Cache v3)

`epd_reading_data_cache_check(client, blob, bytes, &spec, &checksum)` (wire opcodes `RD_CACHE_BEGIN = 4` and `RD_CACHE_DATA = 5`) streams validation of the `dc4` document cache v3 metadata payload and returns the FNV-1a digest computed from `EPD_READING_DATA_FNV_SEED` (leaving `checksum` unmodified if the call fails):

| Constraint | Ceiling & Rules |
| --- | --- |
| Total metadata payload / dependency count | ≤ `64 KiB` / ≤ `512` entries |
| Fixed-length `source` / `title` fields | ≤ `256` bytes / ≤ `128` bytes (array capacities and explicit identity flags supplied via `spec`) |
| Per-dependency record | 5 little-endian `uint32_t` fields + NUL-terminated (`\0`) relative path (≤ `256` bytes); the ACPU validates total record length, field ranges, NUL termination, and legal path segments |

### Diagnostic Logging

Both index validation (`epd_reading_data_index_check()`) and document cache metadata validation (`epd_reading_data_cache_check()`) emit a single-line summary log `[reading-data] backend=ACPU op=...` upon completion (reporting `payload` byte count alongside aligned `tx`/`rx` byte counts). Routine incremental FNV hashing stays silent by default to avoid triggering synchronous UART output on every 4 KiB chunk; define the compile-time macro `EPD_READING_DATA_TRACE=1` during troubleshooting to enable per-hash tracing.
