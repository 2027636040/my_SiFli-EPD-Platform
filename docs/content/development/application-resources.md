---
title: "图像、图标与阅读字体"
description: "管理动态应用图标（icon.ezip）、随包资源文件、受管公共图片缓存、界面缩放字体与异步阅读字体。"
---

# 图像、图标与阅读字体

动态应用的私有图标与资源随 `.sap` 打包安装；平台系统图标、MiSans 界面字体与全局阅读字体由固件统一托管，通过公开接口访问。

## 一、应用图标与随包资源

在应用工程中放入资源后，无论使用 `python tools/epd_dev.py build`（独立 SDK / 仓内通用）还是 `scons -C modules APPS=<id>`，构建器均按统一规则打包：

- **应用入口图标**：放置在 `assets/icon.png`，构建时自动调用 SDK `ezip.exe` 转为包根目录的 `icon.ezip`（同时校验 LVGL 9 EZIP 头与尺寸一致性）。仓内 `scons -C modules` 强制要求配套 `assets/icon.source.json` 与 `assets/icon.LICENSE.txt` 记录来源与许可；独立 SDK 工程同样建议保留。
- **其他只读资源**：`assets/`（除 `icon.png`）与 `res/` 中的所有文件去除顶层目录名后合并到安装包的 `res/` 目录（禁止同名冲突或仅大小写不同的重名冲突；仓内 `native_apps.py` 会在打包期拦截，独立工程通过 `epd_dev.py build` 构建时请自行避免仅大小写不同的文件名）。

运行时按安装卷读取包内资源：

```c
#include "services/storage_file.h"

static bool get_cover_path(char *out, size_t cap)
{
    return storage_app_path(out, cap, "myapp", STORAGE_APP_CODE, "res/cover.ezip");
}
```

## 二、受管公共图片显示（`platform/app_image.h`）

在 **UI 线程**为 `lv_image` 控件绑定压缩图像，平台公共图片组件会自动处理像素缓存与跨控件引用共享，无需应用自建图片淘汰器：

```c
#include "platform/app_image.h"

/* 在 GUI_APP_MSG_ONRESUME 绑定图像（path 为 NULL 时使用 fallback 图像描述符） */
epd_app_image_set(page->cover_img, path, &default_cover_dsc);

/* 在 GUI_APP_MSG_ONPAUSE 与 ONSTOP 释放引用（删除控件时也会自动释放） */
epd_app_image_release(page->cover_img);
```

若图像位于 TF 卡，拔卡或交接 USB 读卡器使会话失效后，应用须停止读取并调用 `epd_app_image_release()`（内部 `/flash` 图像按路径修订号缓存，不受无关卷代数变化误失效；当共享图片缓存达到容量上限时，组件会自动尝试回收未引用条目后再重试）。

### 图像硬件加速与 JPEG 解码（`platform/epd_image.h`）

除受管 `lv_image` 控件外，`platform/epd_image.h` 向动态应用导出三组硬件加速图像原语（SVG 解码由 ACPU 组件 `epd/reader-image-svg` 内部提供，不向 HCPU 动态应用导出 `epd_svg` 接口）：

- **JPEG 硬件解码**：`epd_image_jpeg_layout()` 与 `epd_image_jpeg_decode()` 在工作线程同步解码 baseline YCbCr 4:2:0 JPEG（输入缓冲 32 字节对齐并向上填充至 32 字节边界，工作/输出缓冲 64 字节对齐）。
- **EPIC 灰度裁剪缩放与抖动**：`epd_image_epic_gray_transform()` 支持对 L8 源缓冲执行硬件裁剪缩放，输出 L8 或带可选 Floyd-Steinberg 抖动的打包 4bpp 灰度（`dst` 须 32 字节对齐且 `dst_capacity >= RT_ALIGN(dst_h * dst_stride_bytes, 32)`，硬件不可用或未对齐时自动回退软件路径）。
- **EZIP LZ4 硬件解压**：`epd_image_ezip_lz4_decompress()` 利用 SF32LB57X 硬件解压 2 KiB 滑窗 LZ4 块（`input` 须 4 字节对齐且前置 `uint32_t lz4_len`，`output` 须 32 字节对齐）。

## 三、界面字体与阅读字体

### 1. 界面字体（同步、平台持有）

菜单、标题、按钮与正文说明优先使用随全局缩放自动调整的角色字体：

```c
const lv_font_t *title_f = epd_app_font_role(EPD_FONT_TITLE);
const lv_font_t *bold_f  = epd_app_font_style(EPD_FONT_BODY, EPD_FONT_STYLE_BOLD);
```

返回指针由平台持有，应用**不得销毁**。确需自定义字号的系统 MiSans 界面字体时，在 UI 线程调用 `epd_app_font_create(0, size, weight, &identity, &fallback)`（`identity` 与 `fallback` 指针均须非 `NULL`），并在移除控件引用后配对调用 `epd_app_font_destroy()`。

### 2. 异步阅读字体（`platform/epd_app_font.h` / `platform/epd_reader_font.h`）

阅读正文使用用户选定的内置 MiSans 或外置静态 TrueType（`.ttf`，上限 32 MiB，仅支持 `glyf` 轮廓，不支持 CFF）。完整接入步骤：

1. **新阅读会话初始化**（UI 线程）：调用一次 `epd_app_reading_font_begin()`（或辅助封装 `epd_reader_font_begin()`），随后读取 `epd_app_reading_font_id()`（稳定目录 ID）与 `epd_app_reading_font_revision()`（内容版本号），复用缓存前须同时比对两者（也可用 `epd_reader_font_fingerprint()` 生成联合指纹）。
2. **创建异步字体**（UI 线程）：先可选检查 `epd_app_reading_font_can_create()`（当平台正在执行协同内存压力回收时该函数会暂时返回 `false`，调用方应让出 UI 循环等待回收完成信号后再重试），再调用 `epd_app_reading_font_create(family_id, size, weight, &identity, &fallback)`（`identity` 与 `fallback` 须非 `NULL`）；创建成功不代表度量或字形已就绪，且 ACPU 端内存紧张时框架会自动淘汰空闲的远端字体源会话以腾出配额。
3. **等待就绪与准备字形**：在 UI 步进或定时器中检查 `epd_app_font_status(font)`（`-3` 即 `EPD_APP_FONT_NO_MEMORY` 内存不足，可配合 `epd_app_font_retry_memory()` 重试；`-2` 即 `EPD_APP_FONT_PIN_PENDING`；`-1` 失败；`0` 加载中；`1` 就绪，**切勿忙等**）；使用 `epd_app_font_prepare()` / `epd_app_font_prepare_text()` 排队准备所需字形并检查 `epd_app_font_glyph_ready()`，整页常驻锁定可使用 `epd_app_font_page_create()` / `epd_app_font_page_pin()` / `epd_app_font_page_release()`。
4. **排版、获取字形与销毁**：工作线程用 `epd_app_font_metrics()` 获取线程安全度量快照，合成时严格配对 `epd_app_font_glyph_acquire()` / `epd_app_font_glyph_release()`；退出阅读会话移除全部控件与绘制引用后调用 `epd_app_font_destroy(font)`。

## 四、平台维护者：从 SVG 批量重生成 PNG 图标

普通应用与固件构建直接使用已有 PNG，无需安装 Node.js。仅当修改仓库内 SVG 图标源文件（`assets/icons/` 或各应用 `assets/`）时，在仓库根目录安装 `sharp@0.34.4` 并执行生成脚本：

```powershell
npm install --no-save --package-lock=false sharp@0.34.4
node tools/generate_ui_icons.cjs
node tools/generate_app_icons.cjs --apps weather
```

## 相关文档

- [平台接口总览与导出规则](../reference/api-reference.md)
- [阅读引擎与异构计算](../architecture/reading-architecture.md)
- [阅读字体组件](../../../components/compute_reader_font/README.md)
