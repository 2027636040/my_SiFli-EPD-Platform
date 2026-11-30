---
title: "参与贡献指南"
description: "面向动态应用生态贡献者与平台固件贡献者的开发流程、提交前检查清单、安全规范与问题反馈模板。"
---

# 参与贡献指南

欢迎参与 SiFli-EPD-Platform 的开源建设！无论你是开发第三方动态应用，还是改进底层固件、计算组件与开发者文档，都可以按对应角色快速上手。

## 一、动态应用贡献者工作流

第三方或社区动态应用推荐使用独立 `epd-app-sdk` 开发，并在提交前完成离线零工具链验包：

1. 使用 `python tools/epd_dev.py init <id> --template <hello|cfgdemo|managed|ai> --dir <dir>` 初始化工程。
2. 遵循核心平台规范：
   - 应用 ID 为 1～7 位 `[a-z0-9_]` 且避开保留名（`all`、`none`、`Main`、`settings`、`files`、`portal`）；
   - 大块缓冲使用 `epd_app_alloc(..., EPD_APP_PSRAM)`，并在 `GUI_APP_MSG_ONSTOP` 或任务退出时配对释放；
   - 后台服务 `priority` 为 `20`～`RT_THREAD_PRIORITY_MAX - 1`、`stack_size` 为 `2048`～`32768`，正确响应 `EPD_SERVICE_STOP` 与休眠锁；
   - 多语言文本使用 `i18n/strings.json` 并仅在 UI 线程读取 `epd_get_str()`。
3. 提交前执行本地与离线校验：

```powershell
python tools/epd_dev.py build --dir "C:/work/myapp"
python tools/check_community_sap.py "C:/work/myapp/output/myapp.sap" `
  --exports "C:/work/epd-app-sdk/firmware/exports.json" `
  --target sf32lb57-epd-gyd7n6_hcpu
```

## 二、平台固件与文档贡献者工作流

### 目录职责

- `src/ui/`、`src/platform/`、`src/services/`、`src/boards/`：常驻平台框架、公开接口、后台服务与板级驱动；
- `components/`：跨核计算组件与存储/无线组件；
- `modules/`：官方动态应用与 `modules/common/` 公共源码组件；
- `tools/`：构建、打包、导出表生成与开发者 CLI；
- `docs/`：VitePress 开发者文档站源码与质量验证脚本。

### 提交前检查清单

| 变更范围 | 必做验证 |
| --- | --- |
| 平台固件与服务 | 至少验证默认 `release` 与 `RELEASE_SLIM=1` 两种变体编译通过；新增调试 MSH 命令已加 `#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)` 门控。 |
| 新增/修改公开 API | 同步头文件声明、`RTM_EXPORT`、`tools/app_profile.py`、`tools/build_app_sdk.py`、`docs/scripts/gen-api-index.mjs` 与调用方应用导入检查。 |
| 核心逻辑与回归 | 运行主机回归 `python tests/run.py quick`（涉及阅读器/刷新/存储时运行 `full`）；涉及真机行为变更时注明真机验证范围。 |
| 开发者文档 | 在 `docs/` 目录运行 `npm test && npm run build`，确保全部链接、JSON 代码块、围栏闭合、符号索引与搜索检查通过。 |

### 代码与仓库卫生要求

- 严禁提交任何明文 Wi-Fi 密码、AI/语音 API Key、Portal 凭据、测试用私人账号或个人本机绝对路径。
- 严禁提交未清理的临时串口调试插桩；调试信息按规范输出结构化状态与错误码。
- PR 描述请清晰说明：**解决的问题、改动方案、执行的验证命令与结果、是否涉及硬件验证限制**。

## 三、反馈问题（Issue）模板

提交 Bug 报告时，请尽量附带以下信息以加快定位：

1. **硬件与固件身份**：串口输出的 `epd_boot:` 单行横幅（含 `target`、`variant`、`abi`、`build_id`）。
2. **脱敏诊断包**：运行 `python tools/epd_dev.py diag --host <device-ip> --user <user> --output diag.json`（自动剔除全部敏感凭据）。
3. **复现步骤与预期/实际行为**：如涉及 `.sap` 安装失败，附 `reason_code`、`missing_symbol` 及 `check_community_sap.py` 输出；如涉及死机崩溃，附按 [崩溃取证与符号还原](../troubleshooting/dynamic-app-debugging.md) 还原后的回溯栈。

## 相关文档

- [扩展平台能力与导出规范](platform-development.md)
- [SDK 配套与板级适配](sdk-board.md)
- [固件与应用构建指南](../build/building.md)
- [开发最佳实践](../development/best-practices.md)
