---
title: "内容看板模板与配置"
description: "编写符合复杂度与布局硬限的内容看板 JSON 模板，使用设备端设置页导入导出，集成平台服务摘要并在 PC 同源预览 SVG。"
---

# 内容看板模板与配置

内容看板（应用 ID：`board`）通过声明式 JSON 描述页面标题与网格卡片，支持静态文本卡片与实时平台服务摘要卡片（如天气 `weather`、AI 摘要示例 `aisum` 等）。模板解析与几何布局由同一份 C 源码（`modules/board/board_model.c`）执行，既可在设备端渲染，也可在电脑端直接生成同源 SVG 预览。

## 一、设备端配置管理与休眠封面（`board` v6）

内容看板 v6 已声明 `"settings": true` 与 `"sleep_cover": true`。用户和开发者既可在看板右上角一键将当前看板发布为休眠封面海报（`epd_app_publish_cover_poster("board", ...)`），也可直接通过设备设置页管理模板：

1. 在桌面长按 **内容看板** 图标（或进入 **“设置 → 应用与存储 → 应用设置 → 内容看板”**）。
2. 可执行三项原子操作（对应实现 `board_store_import()` / `board_store_export()` / `board_store_reset_default()`）：
   - **从 TF 卡导入**：通过系统文件选择器选择 `.json` 文件，应用在覆盖前自动执行 JSON 语法、复杂度上限与屏幕边界全量校验，通过后原子生效；
   - **导出当前配置**：将当前生效配置原子导出至 TF 卡 `/sdcard/board-export.json`；
   - **恢复默认配置**：清除用户覆盖配置，回退至安装包内置的 `res/layout.json`。

### 配置文件存储路径

| 安装卷 | 安装包默认配置 | 用户覆盖配置（优先读取） |
| --- | --- | --- |
| 内部存储（Flash） | `/flash/apps/board/res/layout.json` | `/flash/data/board/layout.json` |
| TF 卡（SD） | `/sdcard/.epd/apps/board/res/layout.json` | `/sdcard/.epd/data/board/layout.json` |

## 二、JSON 模板结构与字段说明

```json
{
  "version": 1,
  "title": "我的看板",
  "layout": {
    "columns": 2,
    "margin": 24,
    "gap": 16,
    "padding": 20
  },
  "cards": [
    {
      "title": "今日重点",
      "text": "阅读二十页书。\n整理一条新笔记。",
      "height": 240,
      "span": 2
    },
    {
      "title": "天气摘要",
      "summary": "weather",
      "empty": "暂未获取天气",
      "height": 280
    },
    {
      "title": "AI 摘要",
      "summary": "aisum",
      "empty": "点击 AI 摘要应用生成",
      "height": 280
    }
  ]
}
```

| 字段 | 必填 | 类型与含义 |
| --- | --- | --- |
| `version` | 是 | 整数，当前固定为 `1`。 |
| `title` | 是 | 页面标题字符串。 |
| `layout` | 否 | 布局参数对象；省略时默认 `columns: 1, margin: 24, gap: 16, padding: 20`。 |
| `layout.columns` | 否 | 正整数列数。 |
| `layout.margin` / `gap` / `padding` | 否 | 非负整数像素值（外边距、行列间距、卡片内边距）。 |
| `cards` | 是 | 卡片数组（可为空数组）。 |
| `cards[].title` | 是 | 卡片标题字符串。 |
| `cards[].text` | 二选一 | 固定正文（支持 `\n` 换行）；与 `summary` 互斥且必选其一。 |
| `cards[].summary` | 二选一 | 平台摘要来源标识（`board_model.c` 解析器接受 `^[a-z0-9_]{1,32}$`；对接动态应用时按应用 ID 规范填写 1～7 位 ID）；仅读取摘要，不会自动启动或安装对应应用。 |
| `cards[].empty` | 否 | 摘要来源未安装或内容为空时的占位文字（上限 128 字节 UTF-8）；省略时设备端自动跟随当前系统语言显示本地化空状态文案，PC SVG 预览默认渲染 `"暂无摘要"`。 |
| `cards[].height` | 是 | 卡片总高度（像素），不得小于 `2 × padding + 72`。 |
| `cards[].span` | 否 | 跨列数，默认 `1`，须满足 `1 <= span <= columns`。 |

### 与自定义动态应用联动发布摘要

任何带受管后台服务的动态应用只需在工作完成时调用 `epd_service_publish_summary(service, text)`（参见 [AI 摘要与语音朗读示例](../../examples/ai_summary/README.md)），看板配置 `"summary": "<app_id>"` 即可自动订阅并展示最新内容（平台摘要缓冲区上限 95 字节有效正文）。

## 三、统一复杂度与几何硬限

为防止畸形或超大模板耗尽内存，设备端与 PC 预览在分配内存前统一强制执行以下硬限（源码：[modules/board/board_model.h](../../../modules/board/board_model.h#L10-L14)）：

| 约束项 | 宏常量 | 上限值 |
| --- | --- | --- |
| 单个模板 JSON 文件字节数 | `BOARD_JSON_MAX_BYTES` | **65,536 字节（64 KiB）** |
| 卡片最大数量 | `BOARD_MAX_CARDS` | **32 张** |
| JSON 最大嵌套深度 | `BOARD_MAX_DEPTH` | **16 层** |
| 标题最大字节数（UTF-8） | `BOARD_TITLE_MAX_BYTES` | **128 字节** |
| 单卡正文最大字节数（UTF-8） | `BOARD_TEXT_MAX_BYTES` | **2,048 字节** |

此外，解析器会直接拒绝**重复键、未知字段、负值/整数溢出**，以及任何超出屏幕几何边界的卡片（页面顶部固定预留 64 px 标题、返回与设封面按钮区，要求 `2 × margin < w`、`2 × margin + 64 <= h`、单卡宽度 `cw > 2 × padding`、每卡预留 44 px 标题与至少 28 px 正文区）。

## 四、内置参考模板与 PC 同源 SVG 预览

仓库内置两套参考布局：
- [modules/board/res/layout.json](../../../modules/board/res/layout.json)：两列日常看板（跨列重点、便笺、可选天气摘要、阅读摘记）。
- [modules/board/res/templates/reading.json](../../../modules/board/res/templates/reading.json)：单列阅读计划（阅读目标、可选天气摘要、随手记）。

在已安装 C 编译器（Visual Studio Native Tools / GCC / Clang）的终端中，可直接运行同源预览脚本，在导入设备前检查几何排布与超界报错：

```powershell
python tools/preview_board.py --data path/to/layout.json --output board-preview.svg --summary "weather=晴 22℃，微风"
```

脚本会编译真实 `board_model.c` 计算卡片矩形，默认使用 `684 × 1216` 视口（可通过 `--width` / `--height` 覆盖），生成的 SVG 用现代浏览器打开即可查看（注：浏览器字体栅格与设备端 MiSans 换行可能略有差异，几何边界完全一致）。

## 相关文档

- [内置与官方应用手册](../user/application-guide.md#内容看板board)
- [AI 摘要与语音朗读示例](../../examples/ai_summary/README.md)
- [平台接口总览与导出规则](../reference/api-reference.md)
