---
title: "文件类型关联与内容交接"
description: "在 app.json 声明 file_extensions 与 file_volume，并通过 platform/app_content.h 安全接收文件管理器传入的文件路径。"
---

# 文件类型关联与内容交接

文件管理器根据已安装应用的 `app.json` 元数据发现文件处理者（不会为此加载模块 ELF）。用户点击文件时：唯一处理者直接打开；多个处理者弹出选择列表；无处理者仅展示文件信息。

## 一、在 `app.json` 声明关联扩展名与卷范围

```json
{
  "file_extensions": ["txt", "md", "markdown", "epub", "mobi"],
  "file_volume": "sdcard"
}
```

- `file_extensions`：纯小写 ASCII 字母或数字，不带前导点，不可重复（例如 `["png", "jpg", "jpeg"]`）；纯资源包（`"kind": "resources"`）禁止声明。
- `file_volume`（可选）：取值为 `"flash"` 或 `"sdcard"`，将文件关联严格限定在指定存储卷（如 `modules/gallery/app.json` 声明 `"file_volume": "sdcard"`）；省略时默认允许匹配两卷上的普通文件。**该字段限定待打开文件所在卷，与应用本身安装在 Flash 还是 TF 卡相互独立。**
- 匹配规则忽略扩展名大小写，且隐藏文件（如仅含扩展名的 `.txt`）不匹配。

## 二、在 `app_main()` 中安全接收文件路径

在 **UI 线程** 包含 `platform/app_content.h`，通过 `app_content_receive()` 将传入路径完整复制到应用自有缓冲区（**切勿保存 `intent_get_string()` 返回的借用指针**）：

```c
#define LOG_TAG "viewer"
#include <errno.h>
#include <rtdbg.h>
#include "platform/epd_app.h"
#include "platform/app_content.h"
#include "services/storage.h"

static char g_pending_path[STORAGE_PATH_MAX];
static bool g_has_pending;

int app_main(intent_t intent)
{
    g_has_pending = false;
    int rc = app_content_receive(intent, g_pending_path, sizeof(g_pending_path));
    if (rc == RT_EOK) {
        g_has_pending = true;
    } else if (rc != -ENOENT) {
        /* -ENOENT 表示普通从桌面启动；其他负值表示文件已失效、卡会话变更或路径超长 */
        LOG_W("content receive failed: %s (%d)", app_content_error(rc), rc);
    }
    return gui_app_regist_msg_handler_ext("viewer", page_handler, NULL, sizeof(viewer_page_t));
}
```

### 全部平台内容交接接口（UI 线程）

| 接口 | 说明 |
| --- | --- |
| `app_content_query(path, first, items, capacity, count)` | 分页枚举支持指定文件的已安装处理者列表（不加载 ELF）。 |
| `app_content_open(id, path)` | 重新校验安装状态、处理者声明、文件存在性与恢复模式，返回 `RT_EOK` 表示启动消息已入队。 |
| `app_content_receive(intent, path, size)` | 校验文件与 TF 卡会话并将完整路径复制到调用方缓冲；普通启动返回 `-ENOENT`。 |
| `app_content_error(error)` | 返回可供界面展示的错误说明文本。 |

## 三、容量限制、重复打开与会话安全

- **Intent 长度上限**：底层 SDK `INTENT_MAX_LEN = 128` 字节，总占用含应用 ID、`path=`、UTF-8 路径字节、请求序号 `r=` 与 TF 卡会话 `s=`；超长返回 `-ENAMETOOLONG`，绝不截断路径继续打开。
- **重复打开同一文件**：平台每次调用均附带递增请求序号 `r=`，确保即使应用已在运行或重复点击同一文件，也能按标准 `ONPAUSE` → `ONSTOP` → 重启路径可靠触发。
- **TF 卡会话与恢复模式**：打开 TF 卡文件时会记录发起时的卡会话，接收或延迟打开前若发生拔卡/换卡/USB 交接，请求将被拒绝；处于 [应用恢复模式](../troubleshooting/recovery.md) 时平台同样拒绝一切动态内容启动。

## 相关文档

- [应用清单（app.json）](../reference/app-manifest.md)
- [应用存储与持久化](application-storage.md)
- [应用生命周期与后台服务](application-lifecycle.md)
