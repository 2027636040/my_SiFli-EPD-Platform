---
title: "设备 Portal HTTP API"
description: "设备端 Web Portal 提供给网页前端与 tools/epd_dev.py CLI 的认证、设备快照、应用查询、包上传安装与诊断 HTTP 协议参考。"
---

# 设备 Portal HTTP API

设备在连接局域网 WLAN 或开启设备热点（默认地址 `http://192.168.169.1`）后运行内建 HTTP Portal 服务（源码：[portal_http.c](../../../src/services/portal/portal_http.c)、[portal_package.c](../../../src/services/portal/portal_package.c)）。`tools/epd_dev.py` 的 `push`、`device-info` 与 `diag` 命令复用同一套认证与接口协议。

## 认证、会话与同源保护

- **全站边界校验**：所有请求均强制校验 `Host` 与同网段来源 IP，拒绝跨网段或主机头伪造访问。
- **登录与初始化例外**：静态资源、`GET /api/auth/status`、`POST /api/auth/setup` 与 `POST /api/session` 免携带会话 Cookie（未登录态同时免 `X-CSRF-Token`，仍校验同源 `Origin`；若请求已携带有效 `epd_session` Cookie，再次请求 `/api/session` 或 `/api/auth/setup` 时也须携带 `X-CSRF-Token`）；其余 `/api/*` 请求均须携带登录返回的 `epd_session` Cookie，所有非 `GET` 请求还须携带同源 `Origin` 与 `X-CSRF-Token`。
- **会话与限流约束**：
  - Cookie 标志为 `epd_session=<64-hex>; Path=/; HttpOnly; SameSite=Strict`；
  - 空闲过期 30 分钟（`1800 s`）、绝对过期 8 小时（`28800 s`），最多同时保留 16 个活跃会话；
  - `POST /api/auth/setup` 需传入 `{"username", "password", "code"}`，其中 `code` 为设备端生成的 8 位一次性初始化码（有效期 5 分钟）；
  - 登录与初始化接口受速率限制（单 IP 每分钟 5 次、全局每分钟 10 次），超限返回 HTTP `429` 与 `Retry-After` 头。

### `POST /api/session`

请求头：`Content-Type: application/json`，`Origin: http://<host>`

```json
{
  "username": "admin",
  "password": "your-portal-password"
}
```

成功返回 HTTP `200`，通过 `Set-Cookie: epd_session=...` 下发会话 Cookie，并在响应体返回 `csrf` 令牌供后续 `POST`/`PUT`/`DELETE` 写入 `X-CSRF-Token`。

## 设备快照与应用查询

::: info 并发互斥
当设备正在执行应用安装或卸载任务时（`app_installer_busy()`），`/api/info`、`/api/apps`、`/api/files`、`/api/file` 与 `/api/folders` 会返回 HTTP **`409 Conflict`**，以确保单工作线程优先服务 `/api/package` 状态轮询。
:::

### `GET /api/info`

返回设备身份、构建信息、硬件能力、双存储卷容量、Wi-Fi 与内存摘要（`variant` 仅在串口 `epd_boot:` 横幅输出，不在 `/api/info` 中返回）：

```json
{
  "name": "SiFli-EPD",
  "model": "sf32lb57-epd-gyd7n6",
  "target": "sf32lb57-epd-gyd7n6_hcpu",
  "build_id": "a1b2c3d4...",
  "abi": 2,
  "boot_session": "7f3a19c2",
  "sdk": "2.5",
  "version": "0.5.4-a1b2c3",
  "build_date": "2026-11-28",
  "mac": "AA:BB:CC:DD:EE:FF",
  "bluetooth": "AA:BB:CC:DD:EE:FE",
  "uptime": 42,
  "capabilities": ["wifi", "bt", "ai", "speech", "acpu_compute"],
  "display": { "width": 684, "height": 1216, "grays": 16 },
  "battery": { "percent": 86, "charging": false },
  "wifi": { "ssid": "Office-WiFi" },
  "storage": { "mounted": true, "total": 31914983424, "used": 104857600, "free": 31810125824, "busy": false },
  "volumes": {
    "flash": { "mounted": true, "total": 4587520, "used": 2105344, "free": 2482176, "busy": false },
    "sd": { "mounted": true, "total": 31914983424, "used": 104857600, "free": 31810125824, "busy": false }
  },
  "memory": [
    { "total": 456448, "available": 142336 },
    { "total": 14155776, "available": 8650752 }
  ],
  "addresses": ["192.168.169.1"]
}
```

关键字段与校验分工说明：
- `target`：**上传前主机预检字段**。`epd_dev.py push` 在上传前对比 `/api/info.target` 与 `.sap` 内 `app.json.target`，不匹配时直接在主机侧终止上传；设备端安装器也会二次校验并在不匹配时返回 `wrong_target`。
- `abi`：**设备端解包校验字段**（当前固定为 `2`）。`epd_dev.py push` 上传前不拦截该字段；上传完成后由设备端 `app_sap.c` 校验，不兼容时返回 `reason_code: "incompatible_abi"`。
- `build_id`：**固件构建溯源标识**（用于崩溃符号还原与固件配套核对），安装兼容性**不要求**应用包的 `build_id` 与设备 `build_id` 字面相等。
- `GET /api/apps?id=<app_id>` 的 `version` 与 `volume`：**上传前主机预检字段**。若目标应用已安装，`epd_dev.py push` 要求本次目标卷与已安装卷一致且新包 `version` 严格大于已安装版本。
- `boot_session`：每次启动生成的 8 位十六进制随机标识，与串口 `epd_boot:` 横幅一一对应。
- `uptime`：单位为**分钟**；`battery.percent` 在电量暂不可读时可为 `null`。
- `memory`：当内存快照成功时返回 2 项数组（索引 `0` 为 SRAM、索引 `1` 为 PSRAM，字段为 `total` / `available`）；快照失败时省略该键，不会返回空数组 `[]`。
- `volumes.flash.free` / `volumes.sd.free`：预检目标卷是否有足够空间容纳上传和 `.app-install` 暂存（约需 `2 × sap_bytes + 16 KiB`；内部 Flash 总容量为 `4,587,520` 字节即 `4.375 MiB`）。

### `GET /api/apps` 与 `GET /api/apps?id=<app_id>`

- **全量查询 `GET /api/apps`**：枚举内部 Flash 与已启用 TF 卡上的已安装动态应用元信息（每卷最多枚举 32 个应用；不包含运行状态，也不含 `sleep_cover`/`widgets` 声明）：

```json
{
  "apps": [
    {
      "id": "books",
      "name": "书架",
      "version": 116,
      "data_version": 1,
      "volume": "sd",
      "build_id": "a1b2c3d4...",
      "background": false,
      "settings": false,
      "lockscreen": false
    }
  ]
}
```

- **单应用查询 `GET /api/apps?id=<app_id>`**：`app_id` 须匹配 `^[a-z0-9_]{1,7}$`（否则返回 `400`）。已安装返回 `{"installed": true, "id": ..., "name": ..., "version": ..., "data_version": ..., "volume": "flash"|"sd", "build_id": ...}`（不含 `background`/`settings`/`lockscreen`）；未安装返回 `{"installed": false, "id": "<app_id>"}`。

## `.sap` 上传与安装轮询

### `PUT /api/package?upload=<hex_id>&volume=<0|1>`

- `upload`：客户端生成的 32 位十六进制上传 ID（如 `secrets.token_hex(16)`）。
- `volume`：`0` 表示内部 Flash，`1` 表示 TF 卡。
- 请求体：`Content-Type: application/octet-stream`，必须带 `Content-Length`（上限 1 GiB，缺失返回 `400`，超限返回 `413`），直接发送原始 `.sap` 字节流。
- 新任务受理返回 HTTP `202`；以相同 `upload`、`volume` 与 `Content-Length` 幂等重放已有任务时返回 HTTP `200`（参数冲突或已有其他并发上传在途返回 `409`）。

### `GET /api/package?upload=<hex_id>`

轮询安装任务进度与终态结果（设备维护 **1 条当前任务 + 8 条保留 PSRAM 历史槽位**）：

```json
{
  "upload": "9f8e7d6c...",
  "state": "failed",
  "phase": "校验中",
  "reason_code": "missing_import",
  "missing_symbol": "epd_custom_helper",
  "code_committed": false,
  "data_pending_recovery": false,
  "message": "当前固件缺少应用所需接口",
  "completed_bytes": 0,
  "total_bytes": 0,
  "uploaded_bytes": 49152,
  "upload_bytes": 49152,
  "cleanup_pending": false,
  "cleanup_failed": false,
  "cleanup_error": "",
  "cleanup_errno": 0,
  "cleanup_path": "",
  "cleanup_volume": 1,
  "cleanup_session": 3
}
```

| 字段 | 含义 |
| --- | --- |
| `upload` | 请求查询的上传任务 ID。 |
| `state` | `"pending"`（进行中）、`"done"`（已提交成功）、`"failed"`（失败）。 |
| `phase` | 上传准备阶段为 `"uploading"` / `"preparing"`；移交安装器后由 `epd_get_str(...)` 输出本地化展示文案（如中文 `"检查中"`、`"校验中"`、`"复制中"`、`"清理中"` 等）。**仅用于界面展示，自动化脚本与程序分支必须依赖 `state` 与 `reason_code`**。 |
| `reason_code` | 稳定的 ASCII 机器可读原因码；完整清单与处理建议见 [安装错误码字典](../troubleshooting/troubleshooting.md#二安装错误码字典reason_code)。 |
| `missing_symbol` | 当 `reason_code == "missing_import"` 时返回具体缺失或被拦截的符号名（最长 47 字节）。 |
| `code_committed` | 布尔值；指示新版本应用代码是否已经原子提交到正式目录。 |
| `data_pending_recovery` | 布尔值；当 `code_committed == true` 但数据目录收尾发布未完成时为 `true`，设备将在下次扫描或重进应用时自动执行数据恢复。 |
| `uploaded_bytes` / `upload_bytes` | 已接收上传字节数与本次 `.sap` 上传总字节数。 |
| `cleanup_*` | 安装后临时 `.sap` 文件清理诊断字段（`cleanup_pending`、`cleanup_failed`、`cleanup_error` 取值 `""` / `"unlink_failed"` / `"worker_unavailable"` / `"storage_unavailable"` / `"session_changed"`，`cleanup_errno`、`cleanup_path`、`cleanup_volume`、`cleanup_session`）。 |

#### 历史记录过期（HTTP `404`）

若轮询记录已超出 8 条保留历史窗口或设备重启，返回 HTTP `404` 及明确提示 JSON：

```json
{
  "error": "result_expired",
  "message": "安装记录已过期或不存在，请通过 /api/apps 查询当前已安装版本。"
}
```

客户端（含 `epd_dev.py push`）收到 `404` 时应自动回查 `GET /api/apps?id=<app_id>`，通过版本号核对是否已安装成功。

## 桌面布局备份与恢复端点

### `GET /api/layout/backup`

导出当前持久化桌面网格、文件夹、小工具与 Dock 布局文件 `/flash/system/home_layout.bin`（需已登录会话 Cookie）：
- 成功返回 HTTP `200`、`Content-Type: application/octet-stream` 与 `Content-Disposition: attachment; filename="home_layout.bin"`；
- 若尚未保存自定义布局返回 HTTP `404`（`{"error":"not_found",...}`）；Flash 暂不可用返回 HTTP `503`。

### `POST /api/layout/restore`

上传原始二进制 `home_layout.bin` 备份并恢复桌面布局（需登录 Cookie、同源 `Origin` 与 `X-CSRF-Token`）：
- 请求体为原始二进制布局记录（长度须精确匹配记录头 + `ui_home_layout_t`，上限 16 KiB）；
- 服务端严格校验魔数 `0x324C4D48`（`"HML2"`）、版本号 `2`、长度、CRC32 与 `ui_home_layout_valid()` 后原子替换 `/flash/system/home_layout.bin` 并刷新桌面；
- 成功返回 HTTP `200` `{"restored": true, "bytes": <N>}`；格式非法返回 `400`（`invalid_request` / `invalid_layout`），写入失败返回 `500`（`storage_error`），存储不可用返回 `503`。

## 其他设备管理端点概览

| 路径 | 方法 | 用途 |
| --- | --- | --- |
| `/api/auth/status`、`/api/auth/setup` | `GET` / `POST` | 查询 Portal 账号初始化状态与首次设置管理员密码（需 8 位初始化码） |
| `/api/session`、`/api/logout` | `GET` / `POST` | 查询当前登录会话、登录获取 Cookie/CSRF 或退出登录 |
| `/api/files`、`/api/file`、`/api/folders` | `GET` / `PUT` / `POST` / `DELETE` | TF 卡目录浏览、文件上传下载、删除与新建文件夹 |
| `/api/fonts/status`、`/api/fonts/catalog` | `GET` | 查询字体服务状态、指定任务进度（支持 `?ticket=<N>`，过期返回 `404 font_job_unavailable`）与已安装字体目录 |
| `/api/font` | `PUT` | 流式上传 `.ttf` 字体（参数 `name=<basename.ttf>&storage=sd\|internal`，默认 `sd`，单文件上限 32 MiB） |
| `/api/fonts/select`、`/api/fonts/delete` | `POST` | 切换首选系统/阅读字体，或删除外置字体（删除当前生效/首选字体时须传 `"confirm_active": true`，否则返回 `409 font_confirmation_required`） |
| `/api/layout/backup`、`/api/layout/restore` | `GET` / `POST` | 导出与恢复桌面布局 `home_layout.bin`（`HML2` v2 + CRC32 校验） |
| `/api/ai/config`、`/api/ai/config/job` | `GET` / `POST` | 查询/更新平台托管 AI 服务配置与异步保存任务状态（密钥不明文回显） |
| `/api/speech/config`、`/api/speech/config/job` | `GET` / `POST` | 查询/更新平台托管语音服务配置与异步保存任务状态 |
| `/api/settings`、`/api/settings/job` | `GET` / `POST` | 读取/修改设备系统设置及查询异步应用任务状态 |

## 相关文档

- [设备连接与网页管理](../getting-started/device-management.md)
- [日常调试与构建变体](../troubleshooting/development-debugging.md)
- [问题排查与安装错误码字典](../troubleshooting/troubleshooting.md)
