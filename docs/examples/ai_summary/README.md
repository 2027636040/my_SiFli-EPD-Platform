# AI 摘要与语音朗读示例（`aisum`）

最小化的独立动态应用模板，演示如何在应用内零密钥接入平台受管 AI 流式对话、向内容看板发布摘要以及执行受控的语音合成（TTS）朗读。

## 快速开始（独立 `epd-app-sdk` 或平台仓库）

激活匹配版本的 `SiFli-SDK/export.ps1` 后，可直接在任意目录（支持含空格路径）初始化、编译并推送到设备：

```powershell
# 1. 从 ai 模板创建应用工程
python tools/epd_dev.py init myai --template ai --dir "C:/work/my ai app"

# 2. 编译 .so、按 exports.json 核验导入符号并打包 .sap（可选 --compile-commands 生成 IDE 索引）
python tools/epd_dev.py build --dir "C:/work/my ai app" --compile-commands

# 3. 通过设备网页 Portal 推送安装（热点默认 IP 为 192.168.169.1，局域网填写设备实际 IP）
python tools/epd_dev.py push "C:/work/my ai app/output/myai.sap" --host 192.168.169.1 --volume sd --user admin
```

## 演示模式

1. **受管后台服务所有权**：在 `app.json` 声明 `"background": true` 并通过 `exports.map` 导出 `epd_app_background`，注册 `epd_service_on_stop()` 确保卸载或休眠时安全取消在途 AI / TTS 请求。
2. **零密钥 AI 调用**：使用 `epd_ai_select_service()` 引导用户完成显式授权、`epd_ai_request_measure()` 预检请求体积、`epd_ai_perform()` 执行流式生成，并通过 `epd_service_ui_request()` 在 UI 线程合并刷新（后台线程仅更新枚举状态码，不在后台读取多语言表或操作控件）。
3. **内容看板摘要联动**：生成完成后调用 `epd_service_publish_summary()`，内容看板的摘要卡片配置 `"summary": "<app_id>"` 即可展示最新摘要。
4. **受控 TTS 语音朗读**：调用 `epd_speech_capability(EPD_SPEECH_TTS, ...)` 检查配置和忙闲状态，通过 `epd_speech_start` / `append` / `finish` 提交按 UTF-8 字符边界截断的有限文本，由 UI 线程轮询并在停止或发送失败后持续排空 `EPD_SPEECH_EVENT_TERMINAL` 终态事件，防止占用全局语音会话。
