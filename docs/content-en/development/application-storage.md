---
title: "App Storage & Persistence"
description: "Resolve per-volume app code, data, and cache directories, use atomic record and file replacement APIs, and maintain Card-Removal Session Guard safety across TF card hot-plugging and USB reader Storage Handoff."
---

# App Storage & Persistence

A Dynamic App's executable code, persistent data, and rebuildable caches are organized according to the volume on which the app is actually installed. Resolving paths uniformly through `storage_app_path()` allows a single codebase to work seamlessly across both the Internal Flash Volume (`4.375 MiB` LittleFS) and the TF Card Volume (`/sdcard`) (for full API signatures, see [Storage & File API](../reference/api-storage.md)).

## 1. Managed Directory Layout

| Area Enum | Purpose | Internal Flash Path (4.375 MiB Total) | TF Card Path | Behavior on Uninstall |
| --- | --- | --- | --- | --- |
| `STORAGE_APP_CODE` | Module binary & read-only assets | `/flash/apps/<id>/` | `/sdcard/.epd/apps/<id>/` | Deleted |
| `STORAGE_APP_DATA` | Settings, progress, records | `/flash/data/<id>/` | `/sdcard/.epd/data/<id>/` | **Retained** |
| `STORAGE_APP_CACHE` | Rebuildable caches | `/flash/cache/<id>/` | `/sdcard/.epd/cache/<id>/` | Deleted |

- `storage_app_path()` **does not create directories**, and its 5th parameter `relative` **must NOT be `NULL`** (pass `""` to obtain the directory root path); call `storage_mkdirs()` before writing for the first time.
- The Internal Flash Volume has a total capacity of **4.375 MiB** (`0x00460000`), so avoid storing large media files or bulky caches on Flash; user documents meant to be visible across apps (such as books, notes, and exported files) can be written to ordinary directories on the TF Card Volume (`/sdcard`) by convention.

## 2. Structured Configs & Atomic Whole-File Saves

- **Fixed-layout binary records**: Use `storage_record_load()` / `storage_record_save()` (with built-in magic, version, payload length, and CRC32 verification, handling temporary files, sync, and atomic rename internally). See the Managed Asynchronous Operation wrapper in [modules/cfgdemo/config_io.c](../../../modules/cfgdemo/config_io.c), or call them synchronously inside a managed worker thread:

```c
#include "services/storage_file.h"

typedef struct {
    uint32_t presses;
} saved_config_t;

static bool load_config(saved_config_t *config)
{
    char path[STORAGE_PATH_MAX];
    saved_config_t loaded;
    config->presses = 0;
    if (!storage_app_path(path, sizeof(path), "cfgdemo",
                          STORAGE_APP_DATA, "settings.bin") ||
        !storage_record_load(path, 0x43464731u, 1u, &loaded, sizeof(loaded))) {
        return false;
    }
    *config = loaded;
    return true;
}

static bool save_config(const saved_config_t *config)
{
    char dir[STORAGE_PATH_MAX];
    char path[STORAGE_PATH_MAX];
    if (storage_changing() ||
        !storage_app_path(dir, sizeof(dir), "cfgdemo", STORAGE_APP_DATA, "") ||
        !storage_mkdirs(dir) ||
        !storage_app_path(path, sizeof(path), "cfgdemo", STORAGE_APP_DATA, "settings.bin")) {
        return false;
    }
    return storage_record_save(path, 0x43464731u, 1u, config, sizeof(*config));
}
```

- **Whole text or JSON files**: Use `storage_file_replace()` (for background chunked writes to the TF card, use `storage_file_replace_session()`, holding the storage lock for at most 4 KiB per chunk while verifying the card session) or `storage_file_import()` / `storage_file_import_session()`.
- **Custom temporary files**: Once writing completes, publish atomically with `storage_file_commit(tmp_path, final_path)`; before reading a FAT file directly via POSIX `open` / `fopen` that might have suffered an interrupted replacement, call `storage_file_recover(path)` first to restore any leftover backup.
- **All of the functions above return `bool`** (`true` on success)—never compare their return values against `RT_EOK`; never persist raw pointers or uninitialized struct padding bytes directly inside structs.

## 3. Card-Removal Session Guard & Managed File Handles

Because the TF card can be ejected by the user or handed off to the USB card reader at any time, every background task accessing `/sdcard` must obey the following Card-Removal Session Guard rules:

1. **Check availability before starting new I/O**: Call `storage_card_io_available()` and `storage_path_available(path)`.
2. **Bind the card session ID**: Capture `uint32_t session = storage_card_session();` before starting a job, and verify `storage_session_valid(STORAGE_SD, session)` before every chunked read or write; as soon as the session becomes invalid, stop the job immediately, close open handles, and report an error—never write stale job data onto a newly inserted card.
3. **Hold the storage lock briefly**: Serialize raw `open`/`read`/`write`/`close` calls against media Storage Handoff using same-thread paired `storage_lock()` / `storage_unlock()` calls; keep all network waits, UI waits, and heavy computation outside the lock.
4. **Managed file handles**: For files kept open across extended periods, prefer `storage_file_owned_open(path, flags, temporary)` and `storage_file_owned_close(fd)` to prevent handle leaks on surprise card removal (never retry closing the same `fd` even if `close` returns `false`). Note that the platform provides only **8 global managed slots** (`STORAGE_CLOSE_SLOTS = 8`, returning `-ENOMEM` when full) and prohibits concurrently reopening a path that is already owned (`-EBUSY`).
5. **Selective TF release (explicit opt-in protocol)**: When TF card USB reader Storage Handoff begins, the platform stops and unloads all Dynamic Apps by default (including apps installed on the Internal Flash Volume); an app may remain running **only** when it is **installed on the Internal Flash Volume, has a single active root service (no auxiliary services)**, and exports **`bool epd_app_release_tf(epd_service_t *service, uint32_t release_id)`** in `exports.map`. The callback returns `false` while draining TF handles and returns `true` once all removable-media handles have been closed for the given `release_id` (see [modules/music/music_service.c](../../../modules/music/music_service.c)).

## 4. Cache Validation & Data Migration

- LittleFS in the current SDK does not record `mtime`; to verify whether an external file has changed, call `storage_file_signature(path, &sig)` (on a worker thread), or combine `storage_path_pin()` / `storage_path_unpin()` with `storage_path_revision()` to track in-memory change tokens.
- `STORAGE_APP_DATA` is retained after app uninstallation, so reinstalled apps should still validate the format version of historical data. Data migration during cross-volume reinstallation and power-loss recovery transactions are managed automatically by the installer (see [App Runtime & Installation Transactions](../architecture/application-runtime.md)).

## Related Documentation

- [Storage & File API](../reference/api-storage.md)
- [Memory Governance & Storage Architecture](../architecture/memory-storage.md)
- [Managed Asynchronous Operations & Cold State](managed-operations.md)
