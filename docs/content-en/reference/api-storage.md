---
title: "Storage & File API"
description: "Volume queries, app path resolution, atomic commits, structured record persistence, and TF card session validation interfaces in services/storage.h and services/storage_file.h."
---

# Storage & File API

Headers:
- `#include "services/storage.h"` (source: [storage.h](../../../src/services/storage.h))
- `#include "services/storage_file.h"` (source: [storage_file.h](../../../src/services/storage_file.h), which automatically includes `storage.h`)

All APIs on this page must be called from thread context; never perform filesystem I/O from an interrupt context.

## Constants, Enums & Structs

```c
#define STORAGE_FLASH_ROOT "/flash"
#define STORAGE_SD_ROOT    "/sdcard"
#define STORAGE_PATH_MAX   512

typedef enum {
    STORAGE_FLASH,
    STORAGE_SD,
    STORAGE_COUNT
} storage_volume_t;

typedef struct {
    bool mounted;
    uint64_t total;
    uint64_t used;
} storage_info_t;

typedef enum {
    STORAGE_APP_CODE,
    STORAGE_APP_DATA,
    STORAGE_APP_CACHE
} storage_app_area_t;
```

::: warning Enum Naming & Free-Space Calculation
- Volume enums are `STORAGE_FLASH` (Internal Flash Volume) and `STORAGE_SD` (TF Card Volume); app storage area enums are `STORAGE_APP_CODE`, `STORAGE_APP_DATA`, and `STORAGE_APP_CACHE`.
- `storage_info_t` has no `available` field; compute free bytes as `info.total - info.used` after verifying `info.mounted && info.total >= info.used`.
:::

## Volume & Session Queries (`storage.h`)

```c
const char *storage_root(storage_volume_t volume);
const char *storage_path_root(const char *path);
const char *storage_relative_path(const char *path);

bool storage_info(storage_volume_t volume, storage_info_t *info);
bool storage_available(storage_volume_t volume);
bool storage_path_available(const char *path);
bool storage_card_io_available(void);

uint32_t storage_card_session(void);
bool storage_session_valid(storage_volume_t volume, uint32_t session);
uint32_t storage_revision(void);
bool storage_changing(void);

void storage_lock(void);
bool storage_try_lock(void);
void storage_unlock(void);
```

| Function | Return Value & Contract |
| --- | --- |
| `storage_root(volume)` | Returns a static volume root string (`"/flash"` or `"/sdcard"`); must never be freed. |
| `storage_path_root(path)` / `storage_relative_path(path)` | Resolves the owning root prefix or volume-relative subpath (borrows the caller's `path` pointer without allocating memory). |
| `storage_info(volume, info)` | Returns `bool`; populates mount state, total bytes, and used bytes into `info`. |
| `storage_available(volume)` / `storage_path_available(path)` | Checks whether the volume or path is currently accessible (returns `false` while USB mass-storage card reader mode owns the TF card). |
| `storage_card_io_available()` | Checks whether the TF Card Volume (`/sdcard`) can safely accept new local I/O (no card hotplug or USB handoff pending). |
| `storage_card_session()` / `storage_session_valid(vol, session)` | Reads the current card mount session ID and checks whether it remains valid; card removal or USB handoff immediately invalidates prior sessions. |
| `storage_lock()` / `storage_try_lock()` / `storage_unlock()` | Global lock serializing operations against storage handoff; `storage_try_lock()` returns `bool` (`true` when acquired) and must be paired with `storage_unlock()` on the **same thread**. |

## App Paths & Managed File Operations (`storage_file.h`)

```c
bool storage_app_path(char *out, size_t size, const char *id,
                      storage_app_area_t area, const char *relative);
bool storage_app_available(const char *id);
bool storage_mkdirs(const char *path);

int  storage_file_owned_open(const char *path, int flags, bool temporary);
bool storage_file_owned_close(int fd);

uint32_t storage_crc32(const void *data, size_t size);
bool storage_record_load(const char *path, uint32_t magic, uint32_t version,
                         void *data, size_t size);
bool storage_record_save(const char *path, uint32_t magic, uint32_t version,
                         const void *data, size_t size);

bool storage_file_recover(const char *path);
bool storage_file_commit(const char *temporary, const char *path);
bool storage_file_replace(const char *path, const void *data, size_t size);
bool storage_file_replace_session(const char *path, const void *data, size_t size,
                                  uint32_t session);
bool storage_file_import(const char *source, const char *destination);
bool storage_file_import_session(const char *source, const char *destination,
                                 storage_volume_t volume, uint32_t expected_session);
```

### Key Behavioral Constraints

1. **`storage_app_path()` does not create directories and `relative` must never be `NULL`**: It strictly formats the path on the volume where the app is installed (`/flash/{apps,data,cache}/<id>/...` on the Internal Flash Volume, or `/sdcard/.epd/{apps,data,cache}/<id>/...` on the TF Card Volume). Pass an empty string `""` to obtain the area root directory (passing `NULL` returns `false` immediately), and call `storage_mkdirs()` yourself before writing to ensure parent directories exist.
2. **All file commit, replace, import, and record functions return `bool`** (`true` on success, `false` on failure) — **never** compare their return values against `RT_EOK` (`0`).
3. **Atomic Replacement & Power-Loss Recovery**:
   - For fixed-size structured configuration blobs, prefer `storage_record_save()` / `storage_record_load()` (built-in magic, version, byte-length, and CRC32 verification with atomic temporary-file commit). Note: `storage_record_load()` reads the payload into the destination buffer before verifying the CRC32, so a corrupted file can overwrite the destination buffer; read into a stack-local staging struct first and copy over caller defaults only after confirming a `true` return.
   - For whole-buffer byte streams, prefer `storage_file_replace()` (or `storage_file_replace_session()` for background writes targeting the TF card, which writes at most 4 KiB per lock hold while continuously revalidating the card session).
   - When performing custom reads or writes with POSIX `open`/`read`/`write`/`close` or exported `fopen`/`fgets`/`fwrite`/`fclose` (note that `fread` is not exported), call `storage_file_recover(path)` first to recover any interrupted FAT backup rename from a prior power loss, write to a temporary file, and atomically publish it via `storage_file_commit(tmp, path)`.
4. **Platform-Owned File Descriptors (`storage_file_owned_open` / `close`)**: Reserves descriptor ownership before opening so abrupt card removal never leaves orphaned file descriptors; the global table holds at most **8** slots (`STORAGE_CLOSE_SLOTS = 8`, returning `-ENOMEM` when full) and rejects concurrent opens on an already-owned path (`-EBUSY`). Even when `storage_file_owned_close(fd)` returns `false`, ownership of `fd` has already been consumed by the platform (FatFS close failures retry with backoff, whereas LittleFS failures quarantine the slot without retrying) — callers must never close the same `fd` a second time.

## Revision Tokens & Content Signatures

```c
uint32_t storage_path_revision(const char *path);
uint32_t storage_directory_revision(const char *path);
uint32_t storage_volume_revision(storage_volume_t volume);
uint32_t storage_file_writers(const char *path);
bool     storage_path_pin(const char *path);
void     storage_path_unpin(const char *path);

bool storage_file_signature(const char *path, uint32_t *signature);
typedef bool (*storage_signature_update_t)(void *user, const void *data,
                                           size_t size, uint32_t *hash);
bool storage_file_signature_with(const char *path, uint32_t *signature,
                                 storage_signature_update_t update, void *user);
```

- LittleFS in the current SDK does not maintain `mtime`; to detect file modifications, use `storage_file_signature()` (an FNV-1a content digest backed by a 4 KiB PSRAM read buffer and a 64-entry resident cache that enforces `!storage_file_writers(path)`, returning `false` if the file has active writers) or combine `storage_card_session()` with `storage_path_revision()`.
- `storage_path_pin()` and `storage_path_unpin()` must be strictly paired to keep in-memory revision tokens alive across descriptor lifetimes.

## Compliant Example: Loading & Atomically Saving App Configuration

```c
#define LOG_TAG "cfg"
#include <rtdbg.h>
#include <string.h>
#include "services/storage_file.h"

#define MY_CFG_MAGIC   0x4D594346u
#define MY_CFG_VERSION 1u

typedef struct {
    uint32_t counter;
    uint8_t  mode;
    uint8_t  reserved[3];
} my_cfg_t;

bool save_my_config(const my_cfg_t *cfg)
{
    char dir[STORAGE_PATH_MAX];
    char path[STORAGE_PATH_MAX];

    if (!storage_app_available("myapp")) {
        LOG_W("app volume unavailable");
        return false;
    }
    if (!storage_app_path(dir, sizeof(dir), "myapp", STORAGE_APP_DATA, "") ||
        !storage_mkdirs(dir)) {
        LOG_E("failed to prepare data dir");
        return false;
    }
    if (!storage_app_path(path, sizeof(path), "myapp", STORAGE_APP_DATA, "config.bin")) {
        return false;
    }
    if (!storage_record_save(path, MY_CFG_MAGIC, MY_CFG_VERSION, cfg, sizeof(*cfg))) {
        LOG_E("storage_record_save failed");
        return false;
    }
    return true;
}

bool load_my_config(my_cfg_t *cfg)
{
    char path[STORAGE_PATH_MAX];
    my_cfg_t loaded;
    memset(cfg, 0, sizeof(*cfg));
    if (!storage_app_path(path, sizeof(path), "myapp", STORAGE_APP_DATA, "config.bin") ||
        !storage_record_load(path, MY_CFG_MAGIC, MY_CFG_VERSION, &loaded, sizeof(loaded))) {
        return false;
    }
    *cfg = loaded;
    return true;
}
```

## Related Documentation

- [App Storage & Persistence](../development/application-storage.md)
- [Memory Governance & Storage Architecture](../architecture/memory-storage.md)
- [Platform API Overview & Export Rules](api-reference.md)
