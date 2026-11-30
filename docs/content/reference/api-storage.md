---
title: "存储与文件 API"
description: "services/storage.h 与 services/storage_file.h 的存储卷查询、应用路径拼接、原子提交、记录持久化与 TF 卡会话校验接口。"
---

# 存储与文件 API

头文件：
- `#include "services/storage.h"`（源码：[storage.h](../../../src/services/storage.h)）
- `#include "services/storage_file.h"`（源码：[storage_file.h](../../../src/services/storage_file.h)，自动包含 `storage.h`）

本页所有接口均在线程上下文调用；不要在中断上下文执行文件系统 I/O。

## 常量、枚举与结构体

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

::: warning 注意枚举命名与可用空间计算
- 存储卷枚举为 `STORAGE_FLASH` 和 `STORAGE_SD`，区域枚举为 `STORAGE_APP_CODE`、`STORAGE_APP_DATA`、`STORAGE_APP_CACHE`。
- `storage_info_t` 不包含 `available` 字段；可用字节数应在检查 `info.mounted && info.total >= info.used` 后由 `info.total - info.used` 计算。
:::

## 存储卷与会话查询（`storage.h`）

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

| 函数 | 返回值与契约 |
| --- | --- |
| `storage_root(volume)` | 返回静态根目录字符串（`"/flash"` 或 `"/sdcard"`），不可释放。 |
| `storage_path_root(path)` / `storage_relative_path(path)` | 解析路径所属根目录或相对路径（借用调用方 `path` 指针，不分配内存）。 |
| `storage_info(volume, info)` | 返回 `bool`；将挂载状态、总字节数与已用字节数写入 `info`。 |
| `storage_available(volume)` / `storage_path_available(path)` | 检查卷或路径当前是否可访问（USB 读卡器接管 TF 卡期间返回 `false`）。 |
| `storage_card_io_available()` | 判断 TF 卡是否处于本地可安全发起新 I/O 的状态（无插拔或 USB 交接请求）。 |
| `storage_card_session()` / `storage_session_valid(vol, session)` | 获取当前插卡会话号并校验是否失效；拔卡或 USB 交接会立即使旧会话失效。 |
| `storage_lock()` / `storage_try_lock()` / `storage_unlock()` | 与存储交接串行化的全局锁；`storage_try_lock()` 返回 `bool`（`true` 表示加锁成功），须在**同一线程**配对 `storage_unlock()`。 |

## 应用路径与受管文件操作（`storage_file.h`）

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

### 关键行为约束

1. **`storage_app_path()` 不自动创建目录且 `relative` 不可为 `NULL`**：它仅按应用实际安装卷拼接路径（Flash 为 `/flash/{apps,data,cache}/<id>/...`，TF 卡为 `/sdcard/.epd/{apps,data,cache}/<id>/...`）。获取区域根目录必须传入空串 `""`（传 `NULL` 会直接返回 `false`）；写入前须自行调用 `storage_mkdirs()` 确保父目录存在。
2. **所有文件提交、替换、导入与记录函数均返回 `bool`**（`true` 成功，`false` 失败），**切勿**与 `RT_EOK`（`0`）做相等判断。
3. **原子替换与中断恢复**：
   - 写入结构化固定大小配置时，优先使用 `storage_record_save()` / `storage_record_load()`（内置 magic、version、长度与 CRC32 校验及临时文件原子提交）。注意：`storage_record_load()` 先将载荷读入目标缓冲再校验 CRC32，若文件损坏可能覆盖目标缓冲，建议先读入局部临时结构体，确认返回 `true` 后再覆盖调用方默认值。
   - 写入整块字节流时，优先使用 `storage_file_replace()`（后台任务涉及 TF 卡时使用 `storage_file_replace_session()`，每次持锁至多写 4 KiB 并持续校验卡会话）。
   - 自行使用 POSIX `open`/`read`/`write`/`close` 或已导出的 `fopen`/`fgets`/`fwrite`/`fclose`（注意 `fread` 未导出）读写目标文件前，先调用 `storage_file_recover(path)` 恢复上次掉电可能中断的 FAT 备份重命名；写完临时文件后用 `storage_file_commit(tmp, path)` 原子发布。
4. **平台托管句柄（`storage_file_owned_open` / `close`）**：打开前预留句柄所有权，防止拔卡时遗留孤儿 fd；全局槽位上限为 **8**（`STORAGE_CLOSE_SLOTS = 8`，满返回 `-ENOMEM`），同一已持有路径禁止重复并发打开（返回 `-EBUSY`）。`storage_file_owned_close(fd)` 即使返回 `false` 也已接管并消费 `fd`（FatFS 关闭失败会退避重试，LittleFS 失败则隔离不重试），调用方不得再次关闭同一 `fd`。

## 变更令牌与内容签名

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

- LittleFS 在当前 SDK 中不提供 `mtime`，需要判断文件是否被修改时应使用 `storage_file_signature()`（FNV-1a 内容摘要；内部使用 4 KiB PSRAM 读缓冲与 64 项常驻缓存，且校验 `!storage_file_writers(path)`，若文件正被写入会返回 `false`）或结合 `storage_card_session()` 与 `storage_path_revision()`。
- `storage_path_pin()` 与 `storage_path_unpin()` 须严格配对，用于在跨 fd 生命周期保留内存变更令牌。

## 合规示例：读取并原子保存应用配置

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

## 相关文档

- [应用存储与持久化](../development/application-storage.md)
- [内存治理与存储体系](../architecture/memory-storage.md)
- [平台接口总览与导出规则](api-reference.md)
