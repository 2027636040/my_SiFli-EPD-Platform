---
title: "应用清单（app.json）"
description: "动态应用 app.json 的源码声明字段、自动生成字段（含 target 与 build_id）、JSON Schema 约束与安装校验规则。"
---

# 应用清单（app.json）

每个动态应用工程根目录的 `app.json` 声明应用的身份、版本、多语言名称与系统能力。打包为 `.sap` 时，构建工具会校验全部源码字段并补充完整性与目标板元数据。

本规范源码字段同步发布为机器可读的 JSON Schema：`/schema/app.schema.json`（与便携式 `epd-app-sdk/docs/app.schema.json` 及仓库 `tools/app.schema.json` 一致；打包器自动注入字段见下方“打包自动生成字段”）。

## 完整源码示例

```json
{
  "abi": 2,
  "id": "myapp",
  "version": 1,
  "data_version": 1,
  "name": "演示应用",
  "default_locale": "zh_cn",
  "localized_names": {
    "zh_cn": "演示应用",
    "en_us": "Demo App"
  },
  "background": false,
  "settings": false,
  "lockscreen": false,
  "sleep_cover": false,
  "widgets": [
    {
      "id": "summary",
      "title": "概览",
      "template": "metric",
      "sizes": ["2x1", "4x1"]
    }
  ],
  "file_extensions": ["txt", "md"],
  "file_volume": "sdcard"
}
```

## 源码声明字段

### 必需字段

| 字段 | 类型 | 约束与说明 |
| --- | --- | --- |
| `abi` | 整数 | **固定为 `2`**（对应 `EPD_APP_ABI`）。填写其他值在构建期与设备安装期均会被拒绝（`incompatible_abi`）。 |
| `id` | 字符串 | 匹配 `^[a-z0-9_]{1,7}$`（1～7 位小写字母、数字或下划线）。须与 `EPD_APP_DEFINE("<id>")`、主模块 `<id>.so` 保持一致；独立 `epd-app-sdk` 工程目录名无需与 `id` 一致，仓内 `modules/<id>/` 须与目录名一致。 |
| `version` | 整数 | 正整数 `1`～`4294967295`。原地更新时新包 `version` **必须严格大于**已安装版本，否则拒绝（`already_installed`）。 |
| `data_version` | 整数 | 正整数 `1`～`4294967295`，标识持久化数据格式版本。详见下方更新规则。 |
| `name` | 字符串 | 默认显示名称，底层校验按 UTF-8 编码 1～47 字节计数（JSON Schema `maxLength: 47` 按 Unicode 码点校验，中文多字节名称须相应控制在 47 字节内）。 |

::: danger 保留应用 ID
以下 ID 及固件内置页面 ID 禁止动态应用使用：`all`、`none`、`Main`、`settings`、`files`、`portal`。具体拦截层级：`tools/app.schema.json`、`tools/epd_dev.py`（`init` 与静态检查）及 `tools/check_community_sap.py` 离线校验均拒绝全部 6 个保留 ID；设备端 `app_sap.c` 拒绝含大写字母的 `Main`，而 `app_catalog.c` 拒绝与系统内置页冲突的 `Main`/`settings`/`files`/`portal`（`all`/`none` 由主机工具与 Schema 拦截）。
:::

### 可选能力字段

| 字段 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `default_locale` | 字符串 | — | 匹配 `^[a-z]{2,3}_[a-z]{2}$`（如 `"zh_cn"`、`"en_us"`）。存在 `i18n/*.json` 时必填，且必须与 `localized_names` 成对出现并覆盖翻译文件完整语言集合。 |
| `localized_names` | 对象 | — | 各语言显示名称映射，每项须为 1～47 字节 UTF-8 字符串，且键集合必须与 `i18n/*.json` 语言列表完全一致并包含 `default_locale`。 |
| `kind` | 字符串 | `"module"` | 规范预留 `"module"`（标准动态模块）与 `"resources"`（纯资源包：作者清单省略的 `settings`/`background` 在包内固定序列化为 `false`，且禁止声明 `settings: true`、`background: true`、`lockscreen: true`、`file_volume` 或非空 `file_extensions`，须带图标）。当前 `tools/package_app.py` 强制要求 `--module`，尚未开放 `"resources"` 打包。 |
| `background` | 布尔 | `false` | 设为 `true` 时模块必须导出 `epd_app_background`（`exports.map` 与 ELF `SHT_DYNSYM` 均须可见），否则 Stage B 预检报 `missing_import`。 |
| `settings` | 布尔 | `false` | 设为 `true` 时在“设置 → 应用与存储 → 应用设置”及桌面长按菜单注册设置入口，点击后以 `page=settings` 唤醒 `app_main()`。 |
| `lockscreen` | 布尔 | `false` | 设为 `true` 时用户可在“设置 → 桌面与锁屏 → 锁屏样式”中选择该交互式锁屏应用；锁屏启动时传入 `lockscreen=1`。 |
| `sleep_cover` | 布尔 | `false` | 设为 `true` 时应用出现在“设置 → 桌面与锁屏 → 墙纸 → 休眠封面来源”中，可通过 `epd_app_publish_cover_file()` / `epd_app_publish_cover_l8()` / `epd_app_publish_cover_poster()` 预发布休眠封面（休眠展示时无需加载 `.so`）。 |
| `widgets` | 对象数组 | `[]` | 声明应用提供的桌面小工具（每个应用最多生效 **2 个**，`EPD_APP_MAX_WIDGETS = 2`，超出部分会被设备截断；数组内每项都会接受结构校验）。每项支持 `id`（必填，1～23 字节，`[A-Za-z0-9_-]`）、`title`（可选，最长 31 字节，省略时回退至应用显示名）、`template`（可选，`"metric"` 默认 / `"progress"` / `"list"` / `"media"` / `"actions"` / `"canvas"`）与 `sizes`（可选字符串数组，取自 `"2x1"` / `"2x2"` / `"4x1"` / `"4x2"`，省略或无有效项时默认 `["2x1"]`）。运行时通过 `platform/epd_widget.h` 发布快照或 L8 画布，桌面渲染无需加载 `.so`。 |
| `file_extensions` | 字符串数组 | `[]` | 声明可打开的扩展名（纯小写字母或数字，不带前导点，不可重复），如 `["png", "jpg", "jpeg"]`。 |
| `file_volume` | 字符串 | 不限卷 | 可选 `"flash"` 或 `"sdcard"`，将文件关联严格限定在指定存储卷；不限卷时请**省略**此字段（不要填 `"any"`）。 |

### `data_version` 更新规则

- **数据结构兼容**：仅修复缺陷或新增兼容字段时，递增 `version` 并**保持 `data_version` 不变**，支持无缝原地更新。
- **数据结构破坏性变更**：已安装应用的 `data_version` 非零时，设备安装器**拒绝 `data_version` 不同的原地更新**（返回 `data_incompatible`），不会猜测迁移格式。如果确实需要更改 `data_version`，用户须先卸载再重装，或由应用在保持 `data_version` 不变的前提下通过记录内部版本号自行迁移。

### `background: true` 最小合法示例

```c
const epd_background_t epd_app_background = {
    .run = my_service_run,
    .stack_size = 8192u,   /* 允许范围：2048 ~ 32768 字节 */
    .priority = 24u,       /* 允许范围：20 ~ RT_THREAD_PRIORITY_MAX - 1 */
    .network = true,
};
```

## 打包自动生成字段

以下字段由 `tools/package_app.py` 打包写入最终 `.sap` 内的 `app.json`，请勿在源码 `app.json` 中手工维护：

| 字段 | 生成内容与校验行为 |
| --- | --- |
| `package_format` | 安装包格式版本，当前固定为 `1`。 |
| `target` | 目标板级标识（来自 `app-profile.json` 的 `board`，如 `"sf32lb57-epd-gyd7n6_hcpu"`，最长 47 字节）。设备安装时与固件 `EPD_APP_TARGET` 严格比对，不匹配返回 `wrong_target`。 |
| `build_id` | 64 位小写十六进制构建标识（由 `tools/app_profile.py` 对包含 `platform_commit`、`sdk_commit`、编译器、编译/链接参数、`rtconfig.h`/`cconfig.h`、全部公开平台 `.h` 头文件及计算组件接口的完整 profile JSON 计算 SHA-256，用于构建溯源；设备安装器校验 `abi`、`target` 与 Stage B 符号解析，不要求 `build_id` 逐字相等）。 |
| `files_sha256` | 包内 `files.sha256` 全部字节的小写十六进制 SHA-256。 |
| `load_bytes` | 主模块 `<id>.so` 可加载段从首段到末段的地址跨度（含段间间隙与 BSS，不等于 `.so` 文件大小，也不含运行期动态堆分配）。 |
| `icon` | 包含应用图标时自动写入 `"icon.ezip"`。 |
| `libraries` | 可选对象：记录每个私有库 `codecs/<name>.so` 的名称（1～7 位 `[a-z0-9_]` 且不可与主应用同名）及其 `load_bytes`。 |

## JSON 结构硬限与离线校验

设备解析器（[app_sap.c](../../../src/ui/platform/app_sap.c)）强制执行以下解析安全边界：
- 清单总大小不超过 **64 KiB**（65,536 字节）；
- 顶层键数量不超过 **64** 个、JSON 嵌套深度不超过 **16** 层；
- 禁止重复键名、禁止 `\u0000` 与非合法 UTF-8 字节、禁止注释语法。

本地开发或社区 CI 可通过两条命令在烧录前完成全部校验：

```powershell
# 开发工程静态检查（含 app.json、i18n 与 .so 导出符号）
python tools/epd_dev.py check --dir "C:/work/myapp"

# 零工具链离线验证最终 .sap 安装包（无需 ARM GCC）
python tools/check_community_sap.py "C:/work/myapp/output/myapp.sap" --exports firmware/exports.json --target sf32lb57-epd-gyd7n6_hcpu
```

## 相关文档

- [SAP 安装包格式与预检](sap-format.md)
- [问题排查与安装错误码字典](../troubleshooting/troubleshooting.md)
- [多语言本地化](../development/multilingual.md)
- [文件类型关联与内容交接](../development/content-handlers.md)
