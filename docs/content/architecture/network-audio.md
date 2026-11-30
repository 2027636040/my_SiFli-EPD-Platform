---
title: "网络、Portal 与音频"
---

# 网络、Portal 与音频

连接能力、局域网管理控制面与音频管线共同构成了平台的外部交互服务层。系统把底层连接仲裁、鉴权与混音复杂度封装在平台服务内部，使动态应用无需直接操作 lwIP、蓝牙协议栈或音频硬件驱动。

## 统一网络服务、WLAN 管理与 TLS

平台同时支持 Wi-Fi（AIC8800D40-N STA 与 AP 热点模式）和蓝牙网络共享（BT PAN），由 `src/services/net/network.c` 统一向上发布连接快照与状态变更事件：

- **默认选路策略**：当 WLAN（`w0`）已连接且具备可用上行（含网关）时优先使用 WLAN；仅当 WLAN 不可用且 BT PAN（`b0`）已连接时自动回落到 PAN。SoftAP（`w1`，`192.168.169.1/24`）专用于局域网 Portal，不提供 NAT 转发。
- **平台内部 WLAN 管理（`src/services/net/wlan_service.h`）**：仅供固件内部调用（不向动态应用导出），提供频段切换（`wlan_service_set_band`）、射频状态查询（`wlan_service_radio_state` / `wlan_service_radio_status`）、热点生命周期（`wlan_service_hotspot_start/start_ex/start_security/stop/deauth/clients`）与 STA+AP 共存控制（`wlan_service_concurrent_start/stop`），并在系统休眠时经 `bsp_wifi_power.h` 切断模组供电。
- **蓝牙设备与 PAN 解耦**：普通蓝牙配对/连接（如连接蓝牙耳机播放音乐）与 BT PAN 网络共享独立管理，普通音频设备连接不以 PAN 握手成功为前提。
- **TLS 安全边界**：mbedTLS 通过 `src/platform/epd_tls_config.h` 与 `epd_tls_time.c` 对接系统时间、PSRAM 分配器及 SF32LB57 HCPU 硬件 AES/SHA 加速，并结合平台内置根证书在 `modules/common/http/epd_http_core.c` 中强制执行证书链与 SNI 主机名校验。
- **能力与业务解耦**：网络服务只声明底层链路是否就绪；AI、天气、语音与网络校时各自负责远端可达性判断、凭据校验与业务错误处理。

动态应用接入详见[网络服务与状态订阅](../services/wifi.md)及[网络状态与事件 API](../reference/api-network.md)。

## 设备 Web Portal 控制面

平台内置轻量级 HTTP Web Portal（默认 AP 地址 `192.168.169.1`，或连接局域网后的 STA IP），既是终端用户的设备管理网页，也是 `epd_dev.py` 自动化开发工作流的设备控制面。

### 架构与安全边界

- **会话认证与 CSRF 保护**：网页端与 CLI 均先通过登录凭据建立带过期时间与限流保护的会话 Cookie；所有写操作（上传、删除、安装、恢复布局、改配置）均校验会话、同源 `Origin` 与 `X-CSRF-Token`，避免局域网未授权修改。
- **核心 REST 端点**：
  - `GET /api/info`：返回板型 `target`、`abi`、`build_id`、`boot_session`、双存储卷容量、Wi-Fi 与内存摘要，供 `epd_dev.py device-info` 核对配套环境（构建变体 `variant` 仅由串口 `epd_boot:` 横幅输出）。
  - `GET /api/apps`：返回已安装动态应用列表（每卷上限 32 个）、安装卷、版本号与清单能力标志（不含运行状态）。
  - `PUT /api/package` & `GET /api/package` 状态轮询：接收 `.sap` 原始字节流并触发 Stage B 预检安装事务；安装器忙时 `/api/info`、`/api/apps`、`/api/files`、`/api/file`、`/api/folders` 与并发 `PUT /api/package` 返回 `409 Conflict` 保护（`GET /api/package` 轮询持续可用）。完成后返回包含 `upload`、`reason_code`、`missing_symbol`、`code_committed`、`data_pending_recovery` 与 `cleanup_*` 的结构化结果；查询超出 8 条保留历史窗口的句柄时明确返回 `404` 及 `result_expired`。
  - `GET /api/layout/backup` & `POST /api/layout/restore`：导出与校验恢复桌面自由网格布局文件 `home_layout.bin`（`HML2` v2 + CRC32）。
- **管理功能整合**：除应用安装与布局备份外，Portal 还统一托管 TF 卡文件管理、外置字体导入、平台设置与 AI/语音服务凭据配置（密钥保存在平台受保护配置中，动态应用零密钥调用）。

完整接口定义见[设备 Portal HTTP API](../reference/portal-api.md)。

## 音频架构、混音与媒体租约

音频子系统负责扬声器播放、蓝牙音频输出（通过 **A2DP** 输出音频，**HFP** 仅用于同步耳机电量等状态指示，不承载通话/SCO 语音输出）、PDM 麦克风录音以及媒体播放会话管理：

### 扬声器软件混音与语音媒体租约

项目板级配置（`project/sf32lb57-epd-gyd7n6_hcpu/proj.conf`）开启了 `CONFIG_SOFTWARE_TX_MIX_ENABLE=y`（配套 `MULTI_CLIENTS_AT_WORKING=1`），但平台严格区分“提示音叠加”与“语音会话抢占”两类行为：

- **提示音混音（扬声器）**：在扬声器输出路径上，后台播放 MP3/WAV/FLAC 音乐时，前台触摸提示音与通知提示音（`AUDIO_TYPE_LOCAL_RING` / `AUDIO_TYPE_NOTIFY`）可通过软件混音叠加输出而无需中断音乐（注意当前未启用 `TWS_MIX_ENABLE`，蓝牙 A2DP 路径不混音）。
- **语音会话媒体租约（TTS / ASR）**：在线 TTS 朗读与 ASR 语音识别**不与音乐混音**，而是通过 `epd_media_lease_begin()` / `epd_media_lease_end()` 向当前媒体应用投递 `EPD_MEDIA_PAUSE` 优雅暂停音乐（ASR 期间同时抑制系统提示音），语音会话结束后自动恢复原音乐播放。
- **四通道音量与全局静音**：平台维护 **4 路音量通道**（`EPD_SOUND_MASTER` 主音量及按主音量缩放的 `MEDIA`、`NOTIFICATION`、`TOUCH` 通道）与**单一全局静音开关**（`epd_sound_set_muted()`）；通知与触摸提示音可通过选择 `EPD_TONE_NONE` 或将对应通道音量置 `0` 单独关闭。输出设备切换（扬声器 ↔ 蓝牙 A2DP）由音频服务统一路由。

### 麦克风采集、计算组件边界与 AI / 语音托管

- **PDM1 16 kHz 单声道采集**：板级麦克风驱动（`boards/sf32lb57-epd-gyd7n6/bsp_microphone.c`、`bsp_speech_profile.h`）经 PDM1 以 16 kHz 采样并提取单声道通道 `0`（`MIC1`）供在线 ASR 与录音使用。
- **音频计算组件策略**：当前目标板 `project/sf32lb57-epd-gyd7n6_hcpu/compute.json` 已启用 `epd/helix-mp3`、`epd/flac` 与 `epd/pcm`（v1）；**未启用** `epd/anyka-3a`（`allow_unvalidated: false`，对应 `EPD_SPEECH_USE_ANYKA = 0`），且未接入 `epd/opus`，以将 ACPU 算力与 2.5 MiB PSRAM 优先保障给电子书文档与字体渲染。
- **在线 AI 与语音服务托管**：AI 服务（`platform/epd_ai.h`）与语音服务（`platform/epd_speech.h`、`platform/epd_record.h`）的凭据均由平台集中加密/受保护存储；其中 **AI 服务**强制执行按应用显式授权与请求预算/能力预检，**语音服务**由已注册受管服务通过能力与忙闲探针（`epd_speech_capability()`）接入，系统全局语音输入面板则集成于 UI 外壳（`src/ui/ui_voice_input.c`）。

## 相关文档

- [设备 Portal HTTP API](../reference/portal-api.md)
- [网络服务与状态订阅](../services/wifi.md)
- [AI 服务](../services/ai-services.md)
- [语音服务](../services/speech-services.md)
- [HTTPS 网络请求](../development/http-client.md)
