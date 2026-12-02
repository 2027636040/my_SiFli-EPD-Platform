---
title: "界面控件与刷新 API"
description: "platform/epd_app.h 与 platform/epd_ui_scale.h 提供的页面声明、墨水屏控件、按键监听、缩放度量与刷新调度接口。"
---

# 界面控件与刷新 API

头文件：`#include "platform/epd_app.h"`（源码：[epd_app.h](../../../src/ui/platform/epd_app.h)，已自动包含 `epd_ui_scale.h`、`epd_memory.h`、`services/app_background.h`、`epd_widget.h` 与受管异步/冷状态头文件）。除特别说明外，本页接口仅限 **UI 线程** 调用。

## 模块入口与页面控制

```c
#define EPD_APP_ABI 2u
EPD_APP_DEFINE("myapp");

typedef struct {
    uint32_t abi;
    const char *id;
} epd_app_info_t;

bool epd_app_ui_listen(lv_obj_t *screen, uint32_t events,
                       void (*notify)(uint32_t events, void *user), void *user);
void epd_app_page_start_failed(int error);
```

- `epd_app_ui_listen()` 将界面级事件位掩码（定义于 `services/app_service.h`，如 `EPD_SERVICE_UI_SETTINGS` 覆盖界面缩放与语言切换，可按需组合 `EPD_SERVICE_UI_DISPLAY`、`EPD_SERVICE_UI_STORAGE` 等）绑定到当前屏幕；将 `notify` 传 `NULL`（或 `events = 0`）取消监听，屏幕销毁时自动解绑。
- `epd_app_page_start_failed(error)` 在 `GUI_APP_MSG_ONSTART` 发生不可恢复错误时上报，导航框架会安全退出本次启动而不影响常驻后台服务。

## 页面声明与显示方向

```c
void epd_app_object_init(lv_obj_t *obj);
void epd_app_header(lv_obj_t *screen);
void epd_app_header_refresh(lv_obj_t *screen);
void epd_app_set_immersive(lv_obj_t *screen, bool immersive);
bool epd_app_reader_landscape(lv_obj_t *screen, bool enabled);
void epd_app_defer_first_frame(lv_obj_t *screen, bool defer);
```

| 函数 | 说明 |
| --- | --- |
| `epd_app_object_init(obj)` | 为屏幕或容器初始化墨水屏基础样式（白底、无默认滚动条/边框）。 |
| `epd_app_header(screen)` | 声明普通页面并启用缩放后的系统状态页眉；声明随 `screen` 删除自动释放。 |
| `epd_app_header_refresh(screen)` | 主动刷新系统页眉状态显示。 |
| `epd_app_set_immersive(screen, immersive)` | 切换沉浸式页面（绘制在页眉下方，保留顶部下滑拉出通知/控制中心手势）。 |
| `epd_app_reader_landscape(screen, enabled)` | 为当前阅读页面请求横屏（`LV_DISPLAY_ROTATION_270`）；系统全局浮层仍保持竖屏，不支持时返回 `false`。 |
| `epd_app_defer_first_frame(screen, defer)` | 最多暂缓首帧提交 `100 ms`（不阻塞输入与定时器，重复调用不延长截止时间），用于异步准备首屏内容；准备好或离开页面时调用 `defer = false` 释放。 |

## 基础控件与文本更新

```c
lv_obj_t *epd_app_label(lv_obj_t *parent, const char *text,
                        int x, int y, int width, const lv_font_t *font);
lv_obj_t *epd_app_centered_label(lv_obj_t *parent, const char *text,
                                 int x, int y, int width, const lv_font_t *font);
lv_obj_t *epd_app_panel(lv_obj_t *parent, int x, int y, int width, int height);
lv_obj_t *epd_app_icon(lv_obj_t *parent, const lv_image_dsc_t *src, int x, int y);
lv_obj_t *epd_app_button(lv_obj_t *parent, int x, int y, int width, int height,
                         const char *text, lv_event_cb_t callback, void *data);
lv_obj_t *epd_app_back_button(lv_obj_t *screen);
lv_obj_t *epd_app_back_button_cb(lv_obj_t *parent, lv_event_cb_t callback, void *data);
void epd_app_back_button_layout(lv_obj_t *button, int32_t x, int32_t center_y);

bool epd_app_text(lv_obj_t *label, const char *text);
bool epd_app_status_text(lv_obj_t *label, const char *text);
void epd_app_status_begin(void);
void epd_app_status_end(void);
```

- `epd_app_button()` 创建高对比度墨水屏按钮并自动加入最近的受管输入组。
- `epd_app_text()` 内部缓存原文并做变更比对，避免内容未变时触发无效重绘。**返回 `false` 表示复制文本缓冲分配失败，此时应保留脏标记待下次重试。**
- `epd_app_status_text()` 面向自动更新的状态标签，受局部刷新预算约束；若需批量更新高频状态/进度控件（如播放时钟与进度条）且不推进全局周期性全刷计数，可在 UI 线程成对包裹 `epd_app_status_begin()` 与 `epd_app_status_end()`。
- 字体获取：`epd_app_font()`（正文）、`epd_app_font_role(role)`（`epd_font_role_t` 共 7 个独立角色 + 1 个别名：`EPD_FONT_BODY`、`EPD_FONT_SMALL`、`EPD_FONT_TITLE`、`EPD_FONT_CAPTION`、`EPD_FONT_TEMPERATURE`、`EPD_FONT_HEADLINE`、`EPD_FONT_SUBTITLE`，以及别名 `EPD_FONT_DISPLAY = EPD_FONT_TEMPERATURE`）、`epd_app_font_style(role, flags)`（组合 `EPD_FONT_STYLE_BOLD` / `EPD_FONT_STYLE_ITALIC`）。返回字体均由平台持有，切勿手动销毁。

## 轻提示、42 Hz 交互动画与休眠封面

```c
/* 轻提示（UI 线程）：duration_ms == 0 默认 2000 ms，NULL/空串立即关闭 */
void epd_app_toast(const char *text, uint32_t duration_ms);

/* 42 Hz 零直流交互动画管线（UI 线程，按屏幕引用计数） */
bool epd_app_animation_begin(lv_obj_t *screen);
void epd_app_animation_end(lv_obj_t *screen);
bool epd_app_animation_ready(void);

/* 休眠封面与锁屏壁纸发布协议（需在 app.json 声明 "sleep_cover": true） */
bool epd_app_publish_cover_file(const char *app_id, const char *path);
bool epd_app_publish_cover_l8(const char *app_id, const uint8_t *pixels,
                              uint16_t width, uint16_t height);
bool epd_app_publish_cover_poster(const char *app_id, const char *eyebrow,
                                  const char *headline, const char *body,
                                  const char *footer);
bool epd_app_clear_cover(const char *app_id);
bool epd_app_set_lock_wallpaper(const char *path);
```

- `epd_app_toast()` 在顶层（`lv_layer_top()`）底部导航栏上方显示非阻塞胶囊提示，新提示自动替换旧提示。
- `epd_app_animation_begin()` 将当前活动屏幕的短时交互动画接入 85.4 Hz Ring-LUT / 42 Hz 零直流快刷管线，并在最后一个持有者调用 `epd_app_animation_end()`（或页面切换、删除、锁屏、旋转、全刷）时自动释放并触发 16 灰阶锐化定格。
- `epd_app_publish_cover_poster()` 在 UI 线程使用 LVGL 软件绘制生成 684×1216 L8 排版海报并压缩保存至 `/flash/system/covers/<app_id>.elz4`；`epd_app_publish_cover_file()` 与 `epd_app_set_lock_wallpaper()` 经壁纸服务异步导入图片文件。

## 桌面小工具（`platform/epd_widget.h`）

`epd_app.h` 已自动包含 [epd_widget.h](../../../src/ui/platform/epd_widget.h)。在 `app.json` 声明 `"widgets"` 后，应用可通过以下接口将快照或 L8 缩略画布持久化至 `/flash/system/widgets/`，桌面渲染全程无需加载应用 `.so`：

```c
typedef enum {
    EPD_WIDGET_TPL_METRIC = 0,  /* 大数值 + 副标题 + 角标 */
    EPD_WIDGET_TPL_PROGRESS,    /* 标题 + 副标题 + 进度条（0..100）+ 可选 L8 缩略图 */
    EPD_WIDGET_TPL_LIST,        /* 标题 + 最多 4 行条目与右侧标签 */
    EPD_WIDGET_TPL_MEDIA,       /* 曲目名 + 歌手 + 播放控制 */
    EPD_WIDGET_TPL_ACTIONS,     /* 标题 + 快捷动作胶囊 */
    EPD_WIDGET_TPL_CANVAS       /* 自定义 L8 位图（<= EPD_WIDGET_CANVAS_MAX = 32 KiB） */
} epd_widget_template_t;

bool epd_widget_publish(const char *app_id, const char *widget_id,
                        const epd_widget_snapshot_t *snapshot);
bool epd_widget_publish_canvas(const char *app_id, const char *widget_id,
                               const uint8_t *pixels, uint16_t width, uint16_t height);
bool epd_widget_clear(const char *app_id, const char *widget_id);
```

- 网格跨度掩码：`EPD_WIDGET_SIZE_2X1`、`EPD_WIDGET_SIZE_2X2`、`EPD_WIDGET_SIZE_4X1`、`EPD_WIDGET_SIZE_4X2`；字段上限：`EPD_WIDGET_ID_MAX`（24）、`EPD_WIDGET_TITLE_MAX`（64）、`EPD_WIDGET_PRIMARY_MAX`（48）、`EPD_WIDGET_SECOND_MAX`（80）、`EPD_WIDGET_BADGE_MAX`（32）、`EPD_WIDGET_ITEM_COUNT`（4）、`EPD_WIDGET_ITEM_MAX`（64）、`EPD_WIDGET_TAG_MAX`（20）、`EPD_WIDGET_PAGE_MAX`（32）、`EPD_WIDGET_ARG_MAX`（160）、`EPD_WIDGET_CANVAS_MAX`（32 KiB）。
- `epd_widget_publish_canvas()` 中 `width * height` 不得超过 `EPD_WIDGET_CANVAS_MAX`（32,768 字节）；需在 `snapshot->flags` 置 `EPD_WIDGET_FLAG_HAS_THUMB` 提示缩略图存在（媒体模板使用 `EPD_WIDGET_FLAG_PLAYING` 表示正在播放）。

## 实体按键与输入组

```c
typedef enum { EPD_APP_KEY2 = 2, EPD_APP_KEY3 = 3 } epd_app_key_t;
typedef enum {
    EPD_APP_KEY_PRESSED,
    EPD_APP_KEY_RELEASED,
    EPD_APP_KEY_CLICKED,
    EPD_APP_KEY_LONG_PRESSED
} epd_app_key_event_t;
typedef void (*epd_app_key_callback_t)(epd_app_key_t key, epd_app_key_event_t event, void *data);

lv_group_t *epd_app_input_group(lv_obj_t *owner);
bool epd_app_input_listen(lv_obj_t *owner, epd_app_key_callback_t callback, void *data);
void epd_app_input_unlisten(lv_obj_t *owner);
void epd_app_input_back(lv_obj_t *owner, lv_obj_t *button);
```

- `KEY1` 固定由系统保留（锁屏/电源）；应用仅监听 `EPD_APP_KEY2` 与 `EPD_APP_KEY3`。
- 按键仅路由到最上层可见输入作用域（全局浮层优先于活动屏幕）；长按 3 秒触发一次 `EPD_APP_KEY_LONG_PRESSED`，短按抬起依次触发 `RELEASED` 与 `CLICKED`。**例外**：当用户在控制中心关闭触控（防误触模式）时，长按 `KEY2` 1.5 秒会被系统拦截用于恢复触控并弹出解锁提示，不会向应用投递 `EPD_APP_KEY_LONG_PRESSED`。
- `epd_app_input_group(owner)` 由 `owner` 销毁时自动释放，应用不得手动调用 `lv_group_delete()`。
- `epd_app_input_back(owner, button)` 将返回动作绑定到指定按钮；按钮被隐藏或禁用时会阻止该作用域响应返回。

## 刷新调度、自定义波形与状态查询

```c
typedef struct {
    int battery_percent;
    char clock[16];
} epd_app_status_t;

void epd_app_status(epd_app_status_t *status);
void epd_app_set_recent_reading(const char *title, int percent);
bool epd_app_open_text_settings(void);
bool epd_app_open_font_install(void);
bool epd_app_open_reading_fonts(void);

void epd_app_request_full_refresh(void);
uint32_t epd_app_refresh_submission(void);
bool epd_app_refresh_done(void);
bool epd_app_refresh_can_prepare(void);
void epd_app_clean_draw_buffer(lv_draw_buf_t *buffer);
size_t epd_app_ui_available(void);
rt_err_t epd_app_lut_load(lv_obj_t *screen, const void *data, size_t size);
```

- **切勿在 UI 线程忙等 `epd_app_refresh_done()`**（如 `while (!epd_app_refresh_done()) rt_thread_mdelay(10);` 会阻塞 LVGL 主循环）。应使用 `lv_timer_t` 或 `epd_service_ui_request()` 异步轮询 `epd_app_refresh_submission()` 与 `epd_app_refresh_done()`。
- `epd_app_lut_load(screen, data, size)` 允许当前活动且归属本应用的屏幕加载自定义 E0470A03 局部刷新波形（头部 `EL57`、版本 `1`、相位数 `1..64`，每相位 64 字节按 `(old_gray << 4) | new_gray` 编码 2-bit 驱动码：`0` 保持、`1` 变暗、`2` 变亮，禁止驱动码 `3`，且所有未变化跃迁 `old == new` 及末相位必须全为 `0` 保持）；传入 `NULL, 0` 恢复默认波形。

## 界面缩放度量（`platform/epd_ui_scale.h`）

```c
unsigned epd_ui_scale_percent(void);
uint32_t epd_ui_scale_revision(void);
int32_t epd_ui_px(int32_t base);
int32_t epd_ui_touch(int32_t base);
void epd_ui_content_area(lv_obj_t *screen, lv_area_t *area);
const lv_font_t *epd_ui_font_at(unsigned index, epd_font_role_t role);
```

- `epd_ui_px()` 按当前 5 档全局缩放比例（90% / 95% / 100% / 110% / 120%）缩放间距与非触控尺寸；`epd_ui_touch()` 返回 `LV_MAX(56, epd_ui_px(base))`，确保在 90%/95% 等低缩放档位下触控目标也不低于 56 px。
- `epd_ui_content_area(screen, area)` 返回扣除顶部页眉与标题区（`y1 = epd_ui_px(174)`）、左右安全边距（各 `epd_ui_px(32)`）以及底部系统导航栏/手势条（`ui_shell_content_bottom()`）后的安全绘制区域。

## 最小合规示例

```c
#include "platform/epd_app.h"
#include "services/app_service.h"

typedef struct {
    lv_obj_t *screen;
    lv_obj_t *title;
    lv_obj_t *back;
    uint32_t scale_rev;
} demo_page_t;

static void layout_page(demo_page_t *p)
{
    lv_area_t area;
    epd_ui_content_area(p->screen, &area);
    int32_t m = epd_ui_px(24);
    int32_t header_h = epd_ui_touch(56);
    epd_app_back_button_layout(p->back, area.x1 + m, area.y1 + m + header_h / 2);
    lv_obj_set_pos(p->title, area.x1 + m + epd_ui_touch(64), area.y1 + m + epd_ui_px(8));
    lv_obj_set_width(p->title, lv_area_get_width(&area) - 2 * m - epd_ui_touch(64));
    lv_obj_set_style_text_font(p->title, epd_app_font_role(EPD_FONT_TITLE), 0);
    p->scale_rev = epd_ui_scale_revision();
}

static void on_ui_event(uint32_t events, void *user)
{
    demo_page_t *p = user;
    if ((events & (EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY)) &&
        p->scale_rev != epd_ui_scale_revision()) {
        layout_page(p);
    }
}
```

## 相关文档

- [界面、输入与系统集成](../development/touch-ui.md)
- [显示快路径、输入与调度](../architecture/display-input.md)
- [平台接口总览与导出规则](api-reference.md)
