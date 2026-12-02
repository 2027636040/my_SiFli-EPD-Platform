---
title: "应用开发快速开始"
description: "使用便携式 epd-app-sdk 与 tools/epd_dev.py 在 5 分钟内完成动态应用初始化、编译、符号校验与真机推送。"
---

# 应用开发快速开始

本教程面向**动态应用开发者**。借助独立便携包 `epd-app-sdk-<board>.zip` 与统一 CLI `tools/epd_dev.py`，你无需克隆完整平台固件仓库或重新编译主固件，即可在电脑任意目录（支持含空格路径）完成创建、编译、校验与真机安装。

::: tip 需要修改底层驱动或编译主固件？
如果你的目标是编译/烧录平台固件或适配新硬件，请转到 [固件编译与首次烧录](getting-started.md)。
:::

## 前置条件

1. 一台已刷入配套 ABI v2 固件的 SiFli SF32LB57 墨水屏设备，并已通过 Wi-Fi 或设备热点（默认 `192.168.169.1`）启用网页管理账户（详见 [设备连接与网页管理](device-management.md)）。
2. 已安装并在当前终端激活匹配版本的 Windows 原生 `SiFli-SDK` 工具链（安装步骤见 [固件编译与首次烧录 — 一、准备开发环境](getting-started.md#一准备开发环境)；便携包根目录的 `sdk-manifest.json` 记录了配套固件锁定的 `sdk_commit` 与 `compiler` 版本供核对）：

```powershell
$SdkRoot = "C:/SiFli-SDK"
. "$SdkRoot/export.ps1"
Get-Command python,scons,arm-none-eabi-gcc,arm-none-eabi-nm
```

3. 准备与设备固件同版本的便携开发包 `epd-app-sdk-sf32lb57-epd-gyd7n6_hcpu.zip`：
   - **已发布固件版本（外部开发者推荐）**：从项目 [GitHub Releases](https://github.com/OpenSiFli/SiFli-EPD-Platform/releases)（或固件提供方随附的发布包）下载与设备 `target` 及 `build_id` 匹配的 `epd-app-sdk-sf32lb57-epd-gyd7n6_hcpu.zip`，解压到任意目录并核对 `sdk-manifest.json`；
   - **预发布分支或仓内本地固件**：若当前版本尚未切正式 Release 标签（或你在本地编译了主固件），请**先完成上方工具链激活**，确认 HCPU 固件产物已就绪（若尚未编译则先在 `project/` 下构建主固件），再从仓库根目录生成脱敏便携包（详见 [版本发布与配套打包](../build/release.md)），或直接在仓库根目录运行下文相同的 `epd_dev.py` 命令：

```powershell
# 核对配套 HCPU 固件产物；若返回 False，请先按《固件编译与首次烧录》在 project/ 目录执行 scons 编译
Test-Path project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf, project/build_sf32lb57-epd-gyd7n6_hcpu/app-profile.json

python tools/build_app_sdk.py `
  --firmware project/build_sf32lb57-epd-gyd7n6_hcpu `
  --output-zip outputs/epd-app-sdk-sf32lb57-epd-gyd7n6_hcpu.zip
```

## 第一步：从模板初始化应用工程

在解压后的 `epd-app-sdk` 目录（或平台仓库根目录）运行 `epd_dev.py init`，支持 4 套官方模板：

| `--template` | 模板内容 | 适用场景 |
| --- | --- | --- |
| `hello`（默认） | 页面缩放、触摸计数、子页返回、多语言与检查点恢复 | 首次上手、轻量交互应用 |
| `cfgdemo` | 受管异步操作与 `storage_record` 持久化 | 配置/数据读写类应用 |
| `managed` | 公共图片、受管异步任务、额度动态扩容与取消结算 | 重型异步计算与媒体类应用 |
| `ai` | 使用设备端托管凭据（应用不存 API Key）的 AI 流式摘要、看板摘要发布与 TTS 朗读 | AI 与语音集成类应用 |

创建一个 ID 为 `myapp` 的应用（ID 须为 1～7 位小写字母、数字或下划线，且不可使用保留名 `all` / `none` / `Main` / `settings` / `files` / `portal`）：

```powershell
python tools/epd_dev.py init myapp --template hello --name "我的应用" --dir "C:/work/my app"
```

命令会自动复制模板源码、同步修改 `app.json` 与 `EPD_APP_DEFINE("myapp")` 等标识符，并输出 JSON 结果。

## 第二步：静态检查、编译并打包 `.sap`

执行 `epd_dev.py build` 一次性完成三件事：静态校验 `app.json` / `i18n` / `exports.map`、编译 `<id>.so` 并按配套导出表核验全部导入符号、打包输出 `.sap`（加 `--compile-commands` 可同时为 VS Code / clangd 生成完整头文件与宏编译数据库）：

```powershell
python tools/epd_dev.py build --dir "C:/work/my app" --compile-commands
```

构建成功后会生成以下文件：
- `C:/work/my app/output/myapp.sap`：可直接安装到设备的标准应用包；
- `C:/work/my app/output/myapp.so` 与 `myapp.so.nostrip`：剥离后的模块及用于离线崩溃定位的带符号版本；
- `C:/work/my app/compile_commands.json`（位于工程根目录）：包含完整平台公开头与 `SiFli-SDK` 头文件搜索路径，供 IDE 代码补全使用。

如需在无 ARM 工具链环境（如社区 CI）中二次离线验包，按当前所在工作目录选择对应命令：

```powershell
# 方式 A：在解压后的独立 epd-app-sdk 目录（已内置 firmware/exports.json，零工具链）
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports firmware/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu

# 方式 B：在平台源码仓库根目录（先在构建机从 main.elf 导出 JSON，再传给零工具链验包器）
$ExportsJson = "outputs/exports.json"
python tools/check_app_imports.py export `
  --firmware project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf `
  --profile project/build_sf32lb57-epd-gyd7n6_hcpu/app-profile.json `
  --output $ExportsJson
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports $ExportsJson `
  --target sf32lb57-epd-gyd7n6_hcpu
```

## 第三步：一键推送并安装到设备

将电脑连接到与设备相同的 Wi-Fi，或连接设备开启的热点（默认地址 `192.168.169.1`），执行：

```powershell
python tools/epd_dev.py push "C:/work/my app/output/myapp.sap" `
  --host 192.168.169.1 `
  --volume sd `
  --user admin
```

- 交互输入网页管理密码后，工具会自动预检设备 `target`、目标卷剩余空间与已装版本号，随后上传 `.sap` 并实时轮询设备端 Stage B ELF32 符号预检与安装进度。
- 安装到内部存储使用 `--volume flash`（Flash LittleFS 总容量 4.375 MiB，大体积应用优先选 `--volume sd`）。
- 若安装失败，CLI 会直接打印结构化 `reason_code` 与 `missing_symbol`，可对照 [安装错误码字典](../troubleshooting/troubleshooting.md#二安装错误码字典reason_code) 定位。

## 第四步：真机验收与日志查看

1. 若安装到 TF 卡，首次插卡或交接后在设备屏幕确认启用 TF 卡应用，随后在桌面点击 **“我的应用”** 图标启动。
2. 点击界面按钮验证计数累加与刷新正常，点击进入子页面再点击左上角返回键验证页面栈切换正常。
3. 如需在不触发开发板串口复位的前提下读取运行日志，或查询设备当前已装应用版本：

```powershell
# 查询设备当前 target、ABI、build_id 与已安装应用列表
python tools/epd_dev.py device-info --host 192.168.169.1 --user admin

# 安全读取串口日志（不翻转 DTR/RTS，避免误复位芯片）
python tools/epd_dev.py logs --port COM9
```

## 下一步阅读

- [第一个动态应用](../development/first-application.md)：逐行拆解 `app.json`、页面消息循环、界面缩放与检查点保存。
- [平台核心概念](core-concepts.md)：理解 HCPU/ACPU 分工、存储卷隔离与受管生命周期。
- [平台接口总览与导出规则](../reference/api-reference.md)：查阅公开头文件与 [导出符号与头文件索引](../reference/api-index.md)。
- [示例与模板源码索引](/guides/examples/)：直接参考 `ai_summary`、`managed_app` 及 10 个完整官方应用源码。
