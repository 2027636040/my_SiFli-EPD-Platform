---
title: "应用存储与持久化"
description: "按安装卷解析应用代码/数据/缓存目录，使用原子记录与文件替换接口，并在 TF 卡插拔及 USB 读卡器交接期间保持会话安全。"
---

# 应用存储与持久化

动态应用的代码、持久化数据与可重建缓存按应用实际安装卷组织。统一通过 `storage_app_path()` 获取路径，即可让同一套代码无缝兼容内部 Flash 与 TF 卡两种安装位置（完整 API 签名见 [存储与文件 API](../reference/api-storage.md)）。

## 一、受管目录布局

| 区域枚举 | 用途 | Flash 路径（总计 4.375 MiB） | TF 卡路径 | 卸载时行为 |
| --- | --- | --- | --- | --- |
| `STORAGE_APP_CODE` | 模块与只读资源 | `/flash/apps/<id>/` | `/sdcard/.epd/apps/<id>/` | 删除 |
| `STORAGE_APP_DATA` | 配置、进度、记录 | `/flash/data/<id>/` | `/sdcard/.epd/data/<id>/` | **保留** |
| `STORAGE_APP_CACHE` | 可重建缓存 | `/flash/cache/<id>/` | `/sdcard/.epd/cache/<id>/` | 删除 |

- `storage_app_path()` **不会创建目录**，且第 5 参数 `relative` **不可为 `NULL`**（获取目录根路径必须传入 `""`），首次写入前须调用 `storage_mkdirs()`。
- 内部 Flash 总容量为 **4.375 MiB**（`0x00460000`），请避免在 Flash 存放大型媒体或大体积缓存；需要跨应用可见的用户文档（如书籍、笔记、导出文件）可按业务约定写入 TF 卡普通目录。

## 二、结构化配置与整文件原子保存

- **固定结构记录**：使用 `storage_record_load()` / `storage_record_save()`（带 magic、version、长度与 CRC32 校验，内部自动处理临时文件、同步与原子重命名）。参考 [modules/cfgdemo/config_io.c](../../../modules/cfgdemo/config_io.c) 的受管异步封装，或直接在受管 worker 中同步调用：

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

- **整块文本或 JSON 文件**：使用 `storage_file_replace()`（后台分块写 TF 卡用 `storage_file_replace_session()`，每次持锁不超过 4 KiB 并校验卡会话）或 `storage_file_import()` / `storage_file_import_session()`。
- **手写临时文件**：写入完成后用 `storage_file_commit(tmp_path, final_path)` 原子发布；用 POSIX `open` / `fopen` 直接读取可能被中断替换的 FAT 文件前，先调用 `storage_file_recover(path)` 恢复残留备份。
- **所有上述函数均返回 `bool`**（`true` 成功），切勿与 `RT_EOK` 比较；不要在结构体中直接持久化指针或未初始化填充字节。

## 三、TF 卡会话保护与受管句柄

TF 卡随时可能被用户拔出或移交 USB 读卡器，任何访问 `/sdcard` 的后台任务都必须遵守以下规则：

1. **发起新 I/O 前检查可用性**：调用 `storage_card_io_available()` 与 `storage_path_available(path)`。
2. **绑定卡会话编号**：开始任务前读取 `uint32_t session = storage_card_session();`，每次分块读取/写入前校验 `storage_session_valid(STORAGE_SD, session)`；一旦失效立即停止任务、关闭句柄并报错，绝不将旧任务数据写到新插入的卡上。
3. **短时持锁**：原始 `open`/`read`/`write`/`close` 与介质交接通过同线程配对的 `storage_lock()` / `storage_unlock()` 串行化；网络等待、UI 等待与大计算一律放在锁外。
4. **受管文件句柄**：对可能跨长时间打开的文件优先使用 `storage_file_owned_open(path, flags, temporary)` 与 `storage_file_owned_close(fd)`，避免异常拔卡导致句柄泄漏（`close` 返回 `false` 后也不得重试同一 `fd`）。注意平台全局仅提供 **8 个受管槽位**（`STORAGE_CLOSE_SLOTS = 8`，满时返回 `-ENOMEM`），且禁止并发重复打开同一已持有路径（返回 `-EBUSY`）。
5. **选择性 TF 释放（显式 opt-in 协议）**：开启 TF 卡 USB 读卡器时，平台默认会停止并卸载所有动态应用（包括装在内部 Flash 的应用）；仅当应用满足**安装在内部 Flash、仅有单个活跃根服务（无辅助服务）**，并在 `exports.map` 中导出 **`bool epd_app_release_tf(epd_service_t *service, uint32_t release_id)`** 时方可保留运行。回调在排空所有 TF 句柄期间返回 `false`，针对本次 `release_id` 关闭全部可移除介质句柄后返回 `true`（参考 [modules/music/music_service.c](../../../modules/music/music_service.c)）。

## 四、缓存有效性检验与数据迁移

- LittleFS 在当前 SDK 中无 `mtime`，校验外部文件是否变更请使用 `storage_file_signature(path, &sig)`（在工作线程调用），或结合 `storage_path_pin()` / `storage_path_unpin()` 与 `storage_path_revision()` 追踪内存变更令牌。
- 卸载应用后 `STORAGE_APP_DATA` 保留，重新安装时应用仍应验证历史数据的格式版本。跨卷重装时的数据迁移与掉电恢复事务由安装器自动管理（见 [应用运行时与安装事务](../architecture/application-runtime.md)）。

## 相关文档

- [存储与文件 API](../reference/api-storage.md)
- [内存治理与存储体系](../architecture/memory-storage.md)
- [受管异步操作与冷状态](managed-operations.md)
