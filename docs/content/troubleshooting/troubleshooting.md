---
title: "问题排查与安装错误码字典"
description: "按现象快速定位构建、安装、网络、存储、显示与内存问题，并查全设备安装器与 Portal 的 reason_code 错误码手册。"
---

# 问题排查与安装错误码字典

本页面向应用与固件开发者，提供**按现象速查表**与**完整的安装器 `reason_code` 错误码字典**，帮助快速定位构建、推送、安装与运行期故障。

## 一、按现象快速定位

| 现象 | 常见根因 | 第一时间检查 |
| --- | --- | --- |
| `epd_dev.py push` 或网页安装失败 | 目标板不匹配、缺失导出符号、版本号未递增、`data_version` 变更、卷冲突或空间不足 | 查看返回的 `reason_code` 与 `missing_symbol`，对照下方错误码字典处理 |
| 后台服务不启动且无明显崩溃 | `epd_app_background.priority < 20`、`stack_size` 超出 `2048`～`32768`、`exports.map` 未导出 `epd_app_background` 或 `app.json` 未设 `"background": true` | 检查 `app_service.c` 约束与 `epd_dev.py check` 输出 |
| 应用图标存在但点击无法打开或闪退 | `GUI_APP_MSG_ONSTART` 中内存分配失败、访问越界、LVGL 控件在后台线程被修改或读到已释放对象 | 用 `epd_dev.py logs` 查看日志；硬故障走 [崩溃取证与符号还原](dynamic-app-debugging.md) |
| 安装成功但桌面找不到应用 | 安装在 TF 卡且尚未在设备端确认加载 TF 应用，或 TF 卡正交给 USB 读卡器 | 关闭 USB 读卡器，在设备上完成 TF 卡应用加载确认，再用 `epd_dev.py device-info` 核对 `/api/apps` |
| 文件写完掉电丢失或配置读写失败 | 未先调 `storage_mkdirs()` 创建目录、用 `== RT_EOK` 误判返回 `bool` 的存储接口，或 TF 卡会话失效 | 按 [存储与文件 API](../reference/api-storage.md) 检查 `bool` 返回值与 `storage_card_session()` |
| HTTPS / AI / 语音请求失败 | 网络未就绪、设备系统时间偏差导致 TLS 证书校验失败、AI 未显式授权、请求超出体积预算或未持休眠锁 | 打印 `resp.stage` / `resp.detail` / `resp.verify_flags` 或 `epd_ai_error_name()` / `epd_speech_error_name()` |
| 串口无交互响应或丢字符 | 刷入了默认 `release`（空闲自动进入 `LIGHT` 睡眠会屏蔽 UART RX）或 `RELEASE_SLIM=1`（无 FinSH） | 通过 `epd_boot:` 核对 `variant`，交互调试改用 `TEST_DEBUG=1` |
| 界面文字重叠或按钮偏小 | 未使用 `epd_ui_px()` / `epd_ui_touch()` 或未监听 `EPD_SERVICE_UI_SETTINGS` 重排 | 参考 [界面控件与刷新 API](../reference/api-ui-controls.md) |
| 墨水屏局部残影明显或闪烁过多 | 反复触发全刷、未使用 `epd_app_text()` 脏检查，或连续更新未节流 | 使用 `epd_app_text()` / `epd_service_ui_request()` 合并刷新，仅在必要时调用 `epd_app_request_full_refresh()` |

## 二、安装错误码字典（`reason_code`）

通过 Portal `GET /api/package?upload=<id>` 或 `epd_dev.py push` 推送 `.sap` 时，安装器在每个阶段都会返回稳定的 ASCII `reason_code`（源码：[app_installer.c](../../../src/ui/platform/app_installer.c)、[portal_package.c](../../../src/services/portal/portal_package.c)）。

### 成功终态

| `reason_code` | 含义 |
| --- | --- |
| `installed` | 新应用安装成功并已提交至目标卷。 |
| `updated` | 既有应用原地更新成功并已提交。 |
| `removed` | 应用卸载完成。 |
| `committed_cleanup_failed` | **代码已提交成功**（`code_committed: true`），但旧包备份 `.app-old` 或缓存清理失败；设备下次启动或重新扫描时会自动重试清理。 |

### 预检与兼容性拒绝（旧应用未被中断）

以下错误均在停旧之前触发，设备原安装版本保持完好：

| `reason_code` | 触发条件 | 排查与修复方案 |
| --- | --- | --- |
| `wrong_target` | 包内 `app.json` 的 `target` 与设备固件 `EPD_APP_TARGET` 不一致 | 使用匹配当前板型（如 `sf32lb57-epd-gyd7n6_hcpu`）的 `epd-app-sdk` 重新打包。 |
| `incompatible_abi` | Stage A 检测到 `abi != 2` 或 `package_format != 1`（注：解包后二次清单校验遇到 `package_format != 1` 时会返回 `bad_package`） | 将 `app.json` 更新为 `"abi": 2` 并使用配套打包器重新生成 `.sap`。 |
| `missing_import` | Stage B 流式 ELF32 预检发现未导出符号、被拦截的 32 个私有内存符号或缺失 `app_main`/`epd_app_info`/`epd_app_background` | **优先查看响应中的 `missing_symbol` 字段**；在开发机运行 `python tools/check_community_sap.py <app.sap> --exports firmware/exports.json` 复现并移除违规/未导出调用或更新配套固件。 |
| `bad_package` | `.sap` 帧头/记录长度损坏、`app.json` 超过 64 KiB/深度超 16/字段非法，或路径不合规 | 用 `tools/check_community_sap.py` 校验归档完整性并重新通过 `epd_dev.py build` 打包。 |
| `verify_failed` | 文件 SHA-256 与记录头或 `files.sha256` 不一致，或 ELF `load_bytes` 不匹配 | 检查网络传输是否中断，重新打包并重新上传。 |
| `already_installed` | 同 ID 已安装更高或相同 `version` | 递增 `app.json` 中的正整数 `version` 后重新打包；降级须先卸载旧版本。 |
| `data_incompatible` | 原地更新的 `data_version` 与已安装非零 `data_version` 不一致 | 保持 `data_version` 不变并在应用内做数据兼容迁移；如确需升级格式，请先卸载旧版再安装。 |
| `kind_changed` | 尝试在 `module` 包与 `resources` 包之间直接覆盖更新（仅历史 `weather` v1 存在内置迁移特例） | 先卸载旧包，再安装新类型包。 |
| `volume_conflict` | 同 ID 已安装在另一存储卷（例如已装在 Flash 却推送到 `--volume sd`；由 Portal 层 `portal_package.c` 在提交安装任务前返回） | 在原安装卷原地更新，或先卸载后再安装到目标卷。 |

### 存储、资源与并发状态错误

| `reason_code` | 触发条件 | 排查与修复方案 |
| --- | --- | --- |
| `busy` | 设备正在安装/卸载其他应用、旧应用退出超过 35 秒，或正在进入关机/休眠 | 等待当前任务结束后重试；若旧应用停止超时，检查后台服务是否正确响应 `EPD_SERVICE_STOP` 与 `epd_service_on_stop()`。 |
| `storage_unavailable` | 目标存储卷未挂载、未就绪，或 TF 卡正交给 USB 读卡器 | 关闭 USB 读卡器并确认目标卷已挂载后再推送。 |
| `insert_card` | 选择安装到 TF 卡但未检测到有效插卡 | 重新插入 **FAT32** 格式的 TF 卡并等待挂载完成（主固件不支持 exFAT，会返回 `-RT_ENOSYS`）。 |
| `card_changed` | 安装期间发生拔卡、换卡或 USB 读卡器交接请求 | 保持 TF 卡稳定连接，重新发起安装。 |
| `flash_full` | 内部 Flash（总容量 4.375 MiB）剩余空间不足以容纳 `.sap` 上传与 `.app-install` 暂存 | 精简资源体积、卸载不需要的 Flash 应用，或改用 `--volume sd` 安装到 TF 卡。 |
| `card_full` | TF 卡剩余空间不足 | 清理 TF 卡空间后重试（安装需约 `2 × sap_bytes + 16 KiB` 临时空间）。 |
| `no_memory` | 校验缓冲或暂存解析申请 PSRAM 失败 | 关闭占用大内存的前台应用（如大型阅读文档）后重试。 |
| `read_failed` | 读取源 `.sap` 或暂存文件发生 I/O 错误 | 检查 TF 卡健康状态或通过 Portal 重新上传。 |
| `migration_failed` | 跨卷数据迁移失败 | 检查目标卷空间与卡稳定性；失败只限制当前应用，不影响其他正常应用。 |
| `install_failed` / `failed` | 暂存发布或底层文件系统操作失败 | 运行 `epd_dev.py diag` 收集状态，检查目标卷是否处于故障隔离或只读状态。 |
| `cleanup_failed` / `remove_failed` | 卸载或清理旧目录时删除失败 | 重启设备让启动恢复流程自动重试清理。 |

### 特殊字段：`code_committed` 与 `data_pending_recovery`

- 若响应出现 `code_committed: true` 且 `data_pending_recovery: true`，说明新版本代码已经原子提交，但跨卷业务数据发布未在本次事务中完成。**切勿手动删除 `.app-data` 目录**，重启设备或重新加载存储卷后，安装器会依据 `app-transaction.bin` 自动恢复数据。
- 若轮询 `GET /api/package?upload=<id>` 收到 HTTP `404`（`error: "result_expired"`），说明上传记录已滑出最近 8 条历史窗口或设备已重启；直接调用 `epd_dev.py device-info` 或 `GET /api/apps?id=<id>` 核对实际版本号即可。

## 三、诊断与上报信息清单

提交 Bug 或求助时，请附带以下信息（不含任何明文密钥）：
1. `python tools/epd_dev.py diag --host 192.168.169.1 --user admin --output diag.json`（或传入 `--port COM9`）生成的脱敏诊断报告；
2. 串口 `epd_boot:` 单行启动横幅；
3. 若涉及动态应用，附 `tools/check_community_sap.py` 输出与最小复现步骤；
4. 若涉及崩溃，按 [崩溃取证与符号还原](dynamic-app-debugging.md) 提供解析后的回溯栈。

## 相关文档

- [日常调试与构建变体](development-debugging.md)
- [设备 Portal HTTP API](../reference/portal-api.md)
- [崩溃取证与符号还原](dynamic-app-debugging.md)
- [应用恢复模式与故障隔离](recovery.md)
- [常见问题（FAQ）](faq.md)
