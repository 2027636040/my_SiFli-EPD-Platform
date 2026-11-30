---
title: "多语言本地化"
description: "通过 i18n/strings.json、epd_get_str()、格式编译检查与 epd_locale_revision() 实现支持中英文动态切换的应用。"
---

# 多语言本地化

系统在“设置 → 通用与时间 → 语言”（子页标题“更多设置”）中支持 **简体中文（`zh_cn`）** 与 **English（`en_us`）** 实时切换（语言偏好保存于 `/flash/system/language.bin`）。平台菜单、桌面图标名称与应用提示文本随系统语言即时更新，无需重启或重载模块。

## 一、维护翻译源表（`i18n/strings.json`）

在应用工程目录建立 `i18n/strings.json`，使用 UTF-8 合法 JSON，顶层包含 `locales` 与 `strings` 两个键：

```json
{
  "locales": ["zh_cn", "en_us"],
  "strings": {
    "notes_title": { "zh_cn": "笔记", "en_us": "Notes" },
    "notes_count": { "zh_cn": "共 %u 条", "en_us": "%u notes" }
  }
}
```

### 强校验规则（构建期 `tools/i18n.py` 检查）

- 语言代码须匹配 `^[a-z]{2,3}_[a-z]{2}$`（如 `zh_cn`、`en_us`）。
- 键名须匹配 `^[a-z][a-z0-9_]*$`、不得为 C 保留关键字且不得使用中文原文；JSON 中禁止重复键名；所有条目必须对 `locales` 中的每种语言提供非空译文。
- 含格式化占位符的条目，各语言版本的参数数量、顺序与类型必须完全一致。
- 同时须在 `app.json` 中填写 `default_locale` 与 `localized_names`（`localized_names` 须包含 `default_locale` 且其语言键集合须与 `i18n/strings.json` 的 `locales` 完全一致，每项 1～47 UTF-8 字节）：

```json
{
  "default_locale": "zh_cn",
  "localized_names": {
    "zh_cn": "笔记",
    "en_us": "Notes"
  }
}
```

## 二、读取译文与编译期格式检查

在 UI 线程包含 `platform/epd_i18n.h`：

```c
#include "platform/epd_app.h"
#include "platform/epd_i18n.h"

epd_app_text(title_label, epd_get_str(notes_title));

char buf[64];
EPD_FMT_notes_count(buf, sizeof(buf), (unsigned)count);
epd_app_text(count_label, buf);
```

- `epd_get_str(key)` 查询当前模块绑定的 SDK 语言表，无需手动释放返回指针。
- `EPD_FMT_<key>(buf, cap, ...)` 调用 `rt_snprintf()` 并在编译期启用 `-Wformat -Werror=format` 对默认译文字面量执行类型校验，格式不匹配直接阻断编译。
- 支持的格式化说明符：整数、字符、字符串、固定或 `*` 宽度/精度、`%%` 与 `h`/`l` 修饰符；**不支持** `ll`、`hh`、`z`、位置参数、`#` 与浮点 `%f`（需先转为字符串再以 `%s` 拼接）。用户输入或远端文本只能作为 `%s` 参数，不可作为格式字符串。

## 三、模块初始化、动态切语言与线程禁区

### 1. 模块初始化与清理宏

使用语言表的动态应用须在主模块 `.c` 中声明唯一一组 SDK 入口宏（并在 `exports.map` 导出 `module_init` 与 `module_cleanup`）：

```c
MODULE_INIT_DEF(NULL)
MODULE_CLEANUP_DEF(NULL)
```

- 首次加载时自动按系统语言选择译文表（目标语言缺失时回退 `default_locale`）。
- 用户切换系统语言时，平台遍历已加载模块直接切换其语言表，**不重启后台服务、不重置当前阅读或编辑进度**。
- 页面在 `GUI_APP_MSG_ONSTART` 记录 `page->locale_rev = epd_locale_revision()`，通过 `epd_app_ui_listen(..., EPD_SERVICE_UI_SETTINGS, ...)`（或组合 `EPD_SERVICE_UI_DISPLAY`）以及在 `ONRESUME` 检测到版本号变化时重新调用 `epd_app_text()` 刷新文字。

### 2. 后台线程严禁读取语言表

::: danger 线程隔离规则
**后台工作线程绝不能调用 `epd_get_str()` 或操作 LVGL 控件。** 后台服务只保存业务枚举状态码、原始错误码或数据快照，由 UI 线程（页面刷新回调或 `epd_app_background.ui_process`）按当前语言映射为最终提示文字。可参考 [docs/examples/ai_summary/app_main.c](../../examples/ai_summary/app_main.c) 中的 `aisum_status_kind_t` + `status_text_ui()` 模式。
:::

## 四、构建集成说明

- 使用 `epd_dev.py init` 创建的工程已自动配好 `SConscript` 中的 `i18n.add_module_resources(objects, cwd)`，执行 `epd_dev.py check` 或 `epd_dev.py build`（以及仓内 `scons -C modules APPS=<id>`）均会自动校验源表、在 `output/i18n/` 生成 `epd_strings.h` 与 `lang_pack.c` 并编入 `<id>.so`。
- `i18n/strings.json` 不会原样打入 `.sap` 归档，生成报告位于 `output/i18n/i18n-report.json`。

## 相关文档

- [应用清单（app.json）](../reference/app-manifest.md)
- [界面、输入与系统集成](touch-ui.md)
- [可验证代码模式集](code-examples.md)
