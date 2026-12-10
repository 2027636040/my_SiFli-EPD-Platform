---
title: "设备连接与网页管理"
description: "通过局域网或设备热点启用 Web Portal、创建管理账户，并使用网页前端或 tools/epd_dev.py CLI 完成应用推送、文件管理与诊断采集。"
---

# 设备连接与网页管理

设备内置 Web Portal 提供浏览器端文件管理、应用安装、字体导入、AI/语音服务配置及设备状态查看；同时，开发者命令行工具 `tools/epd_dev.py` 直接复用同一套 Portal HTTP 协议与账户认证，支持无插拔线缆的一键推包与诊断导出。

::: tip 区分终端日常操作与开发者管理
开关机、锁屏手势、显示与前光设置等设备端日常操作请见 [设备使用手册](../user/user-guide.md)；本页聚焦**网络连接、Portal 账户、网页管理与 CLI 联调**。
:::

## 一、建立网络连接

两种连接方式共用同一套网页管理服务与账户体系：

| 模式 | 开启方式 | 访问地址 | 说明 |
| --- | --- | --- | --- |
| **局域网 Wi-Fi** | 在“设置 → 无线与连接 → WLAN”连接路由器；在“无线传输 → 网页后台”查看 IP 或扫码 | `http://<设备局域网IP>/` | 路由器分配 IP，重连后可能变化；支持设备同时访问外网 AI / 语音 / 天气服务。 |
| **设备热点（SoftAP）** | 在“无线传输”开启热点，电脑连接屏幕显示的 SSID 与热点密码 | `http://192.168.169.1/` | 无路由器时使用；仅提供本地网页与 CLI 通信，不转发互联网流量。 |

## 二、创建与管理 Portal 账户

首次启用网页服务前，需在设备端完成一次性初始化：

1. 在设备进入 **“无线传输 → 网页账户管理”**，点击 **“开启首次账户初始化”**，记下屏幕显示的一次性初始化码（有效期 5 分钟）。
2. 在浏览器打开设备地址，按表单填写用户名、密码、确认密码与初始化码后提交：
   - 用户名：3～32 个英文字母、数字、`_`、`.` 或 `-`；
   - 密码：8～64 个 UTF-8 字节。
3. 后续可在设备账户管理页新增（最多 5 个）、改密或删除账户；已保存密码永不回显。删除账户会立即失效其现有登录会话。

## 三、开发者 CLI 工作流（`tools/epd_dev.py`）

建立 Portal 账户后，无需反复在浏览器选文件或切换 USB 读卡器，可直接在终端完成全套联调（底层协议见 [设备 Portal HTTP API](../reference/portal-api.md)）：

```powershell
# 1. 查询设备目标板、ABI、build_id、Flash/TF 剩余空间及全部已装应用
python tools/epd_dev.py device-info --host 192.168.169.1 --user admin

# 2. 推送并安装 .sap（自动预检 target/版本/空间，并实时显示 Stage B 预检与安装进度）
python tools/epd_dev.py push "C:/work/myapp/output/myapp.sap" `
  --host 192.168.169.1 `
  --volume sd `
  --user admin

# 3. 导出结构化脱敏诊断 JSON（按键名过滤 password/token/csrf/cookie/api_key 等结构化字段；自由文本与原始串口日志原样保留，公开分享前请人工复核）
python tools/epd_dev.py diag --host 192.168.169.1 --user admin --output diag.json
```

::: info 安装期间的并发提示
设备正在安装或卸载应用期间，Portal 会对 `/api/info`、`/api/apps` 和文件接口返回 HTTP `409`，优先保障安装进度轮询；待安装完成后即可恢复查询。
:::

## 四、浏览器端管理功能

### 文件与 `.sap` 应用管理

- **文件页**：浏览 TF 卡目录，支持拖拽上传、新建目录、单文件及批量下载与批量删除（TF 卡未挂载或处于 USB 读卡器模式时不可用）。
- **设置 → 应用安装**：上传 `.sap` 并选择安装到内部存储或 TF 卡。进度达 100% 后设备还会执行 SHA-256 校验、Stage B ELF32 符号预检与原子发布，最终以任务结果为准。若失败，可查看返回的原因说明并对照 [安装错误码字典](../troubleshooting/troubleshooting.md#二安装错误码字典reason_code)。

### 字体、桌面布局与平台服务配置

- **设置 → 阅读字体**：上传静态 TrueType（`.ttf`，单文件上限 32 MiB）到 TF 卡（推荐）或内部存储，并管理已导入的字体。上传后的字体可以直接在书架里设为阅读字体，也可以在系统设置里装成全局系统字体。
- **设置 → 桌面布局**：支持导出与恢复设备桌面自由网格、文件夹、小工具与底部 Dock 排布（`home_layout.bin`，恢复前强制校验魔数、版本与 CRC32）。
- **设置 → 平台 AI / 语音服务**：集中配置服务商、端点、密钥、模型、默认服务与应用授权。密钥由平台统一托管，第三方应用无需保存任何 API Key，详见 [AI 服务](../services/ai-services.md) 与 [语音服务](../services/speech-services.md)。

## 五、USB TF 卡读卡器与卡会话交接

当需要批量拷贝大体积书籍、音乐或备份文件时，可在设备 **“设置 → 无线与连接 → USB → TF 卡读卡器”** 开启 USB 大容量存储模式：

1. 开启共享前，平台安全停止占用 TF 卡的任务与句柄，再将 TF 卡交由电脑挂载；内部 Flash 继续归设备使用（默认会停止并卸载普通动态应用，仅安装在内部 Flash、单根后台服务且导出 `bool epd_app_release_tf(epd_service_t *, uint32_t)` 确认释放 TF 句柄的应用如音乐可保持运行）。
2. 电脑拷贝完成后**先安全弹出磁盘**，再在设备上关闭读卡器开关。
3. 设备重新挂载 TF 卡；出现加载卡上应用提示时确认加载，TF 卡应用入口即恢复可用。

拔卡与读卡器交接都会推进 `storage_card_session()`，应用开发层的会话校验规范见 [应用存储与持久化](../development/application-storage.md)。

## 相关文档

- [设备 Portal HTTP API](../reference/portal-api.md)
- [应用开发快速开始](quick-start.md)
- [日常调试与构建变体](../troubleshooting/development-debugging.md)
- [设备使用手册](../user/user-guide.md)
