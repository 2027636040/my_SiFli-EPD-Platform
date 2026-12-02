---
title: "界面、输入与系统集成"
description: "掌握墨水屏页面模式、缩放控件、实体按键、平台拼音与语音键盘、通知、媒体会话与动态锁屏的标准接入方法。"
---

# 界面、输入与系统集成

平台统一托管状态栏、导航切换、拼音与语音输入键盘、通知中心、控制中心媒体控制与动态锁屏。所有界面、控件与输入 API 均须在 **UI 线程** 调用（完整签名见 [界面控件与刷新 API](../reference/api-ui-controls.md)）。

## 一、页面模式、安全区域与横屏

应用页面支持普通模式（带系统缩放页眉）与沉浸模式（全屏绘制，保留顶部下拉通知/控制中心手势），阅读类页面还可按需开启横屏与首帧暂缓：

```c
#include "platform/epd_app.h"

epd_app_object_init(screen);
epd_app_header(screen);                /* 普通页面：显示系统页眉 */
/* 或：epd_app_set_immersive(screen, true); 沉浸页面 */

lv_area_t area;
epd_ui_content_area(screen, &area);    /* 扣除顶部页眉、左右 32dp 边距与底部导航条的安全区域 */
```

- 页面模式与输入组随 `screen` 删除自动释放。
- 阅读类场景可通过 `epd_app_reader_landscape(screen, true)` 请求横屏（系统全局浮层仍保持竖屏），通过 `epd_app_defer_first_frame(screen, true)` 最多暂缓首帧提交 `100 ms` 以等待首屏就绪，通过 `epd_app_lut_load(screen, data, size)` 为当前页面加载自定义局部波形。
- 短时交互反馈可使用 `epd_app_toast(text, 2000)` 弹出底部胶囊轻提示；需要平滑滑块拖动或 42 Hz 短时交互动画时，用 `epd_app_animation_begin(screen)` / `epd_app_animation_end(screen)` 包裹动画周期，结束后系统自动执行 16 灰阶锐化定格。
- `GUI_APP_MSG_ONSTART` 中发生不可恢复初始化错误时，在返回前调用 `epd_app_page_start_failed(err)` 通知导航层安全回收。

## 二、控件创建、文本更新与文件/日期选择器

```c
/* 页面 GUI_APP_MSG_ONSTART 内的控件创建示意片段（on_click 为同文件内的按钮回调） */
const lv_font_t *body = epd_app_font_role(EPD_FONT_BODY);
lv_obj_t *label = epd_app_label(screen, "示例", epd_ui_px(24), epd_ui_px(96), epd_ui_px(600), body);
lv_obj_t *btn = epd_app_button(screen, epd_ui_px(24), epd_ui_px(180), epd_ui_px(240), epd_ui_touch(72),
                               "确认", on_click, page_ctx);
lv_obj_t *back = epd_app_back_button(screen);
epd_app_input_back(screen, back);
```

- **统一用 `epd_app_text()` 更新标签**：该函数内部复制原文并检测变更，避免未变化时引发无效墨水屏刷新；同一标签不可混用 `lv_label_set_text()`。返回 `false` 表示复制缓冲不足，应保留脏标记下轮重试。
- **复用系统选择器**：需要选择文件或日期时，优先直接调用 `platform/epd_file_picker.h` 与 `platform/epd_date_picker.h`，保持全机交互一致。

## 三、实体按键与输入组

设备提供 `KEY1`（系统保留：锁屏与电源菜单）、`EPD_APP_KEY2` 与 `EPD_APP_KEY3`：

```c
/* 按键监听示意片段（my_page_t、turn_prev_page、open_menu 由业务页面定义） */
static void on_key_event(epd_app_key_t key, epd_app_key_event_t event, void *data)
{
    my_page_t *page = data;
    if (key == EPD_APP_KEY2 && event == EPD_APP_KEY_CLICKED) {
        turn_prev_page(page);
    } else if (key == EPD_APP_KEY3 && event == EPD_APP_KEY_LONG_PRESSED) {
        open_menu(page);
    }
}

lv_group_t *group = epd_app_input_group(screen);
(void)group; /* epd_app_button() 会自动加入最近受管输入组 */
epd_app_input_listen(screen, on_key_event, page);
```

- 按键仅分发给最上层可见输入作用域（全局浮层优先于当前屏幕）；长按 3 秒触发一次 `EPD_APP_KEY_LONG_PRESSED`，短按抬起依次触发 `RELEASED` 与 `CLICKED`。注意：系统处于触控关闭（防误触）态时，长按 `KEY2` 1.5 秒会被平台拦截用于恢复触控，不会派发 `EPD_APP_KEY_LONG_PRESSED`。
- `epd_app_input_back(screen, back_btn)` 将系统返回手势/按键绑定至返回按钮；当按钮处于隐藏或禁用态时，返回操作会被安全拦截。

## 四、平台输入键盘与语音输入

使用 `platform/epd_keyboard.h` 创建统一拼音与语音键盘，绑定到标准 `lv_textarea`：

```c
/* 键盘挂载示意片段（on_confirm / on_cancel 为 LVGL 事件回调） */
#include "platform/epd_keyboard.h"

lv_obj_t *ta = lv_textarea_create(parent);
lv_textarea_set_max_length(ta, 128);

epd_keyboard_config_t cfg = {
    .mode = EPD_KEYBOARD_TEXT,
    .chinese = true,
    .voice = true
};
lv_obj_t *kb = epd_keyboard_create(parent, ta, &cfg);
if (kb) {
    lv_obj_set_height(kb, epd_keyboard_preferred_height(kb));
    lv_obj_add_event_cb(kb, on_confirm, LV_EVENT_READY, page);
    lv_obj_add_event_cb(kb, on_cancel, LV_EVENT_CANCEL, page);
}
```

| 键盘模式 | 中文拼音 | 语音入口 | 典型场景 |
| --- | --- | --- | --- |
| `EPD_KEYBOARD_TEXT` | 支持 | 支持 | 正文、搜索、聊天输入 |
| `EPD_KEYBOARD_ASCII` | 关闭 | 关闭 | 网址、账号、英文标签 |
| `EPD_KEYBOARD_NUMBER` | 关闭 | 关闭 | 数字、端口号、日期 |
| `EPD_KEYBOARD_PASSWORD` | 关闭 | 关闭 | Wi-Fi / Portal 密码 |

- 缩放变化时调用 `epd_keyboard_refresh(kb)` 更新键盘字体与布局；重新绑定输入框或切换模式会丢弃未提交拼音。
- **自动语音输入**：在 `EPD_KEYBOARD_TEXT` + `voice = true` 且输入框可见、可编辑、非密码模式且未通过 `lv_textarea_set_accepted_chars()` 限制字符集时，系统自动接管麦克风语音面板并将确认文字插入光标处触发 `LV_EVENT_VALUE_CHANGED`，无需应用重复编写识别代码。语音面板操作与 10 分钟限制见 [语音服务](../services/speech-services.md#二系统语音输入普通-lv_textarea-零代码接入)。

## 五、系统通知（`platform/epd_system.h`）

受管服务可在工作线程或 UI 线程发布通知副本（每应用最多保留一条可见通知，被用户手动清除的事件 ID 不会再次显示，新事件须更换 `id`）：

```c
#include <stdio.h>
#include <string.h>
#include "platform/epd_system.h"

static void publish_notice(epd_service_t *service, const char *event_id,
                           const char *title, const char *text, bool ongoing)
{
    epd_notification_t notice;
    memset(&notice, 0, sizeof(notice));
    snprintf(notice.id, sizeof(notice.id), "%s", event_id);
    snprintf(notice.title, sizeof(notice.title), "%s", title);
    snprintf(notice.text, sizeof(notice.text), "%s", text);
    snprintf(notice.page, sizeof(notice.page), "%s", "detail");
    notice.ongoing = ongoing;
    epd_notification_publish(service, &notice);
}
```

- `notice.app_id` 由平台自动按已注册 `service` 填充；字符串必须以 `\0` 结尾。
- 用户点击通知时，若 `page` 非空则通过 `intent` 的 `page` 参数传给 `app_main()`；用户清除通知不会自动中止后台任务。需要本地化的通知文本请在 UI 线程生成副本后发布。

## 六、媒体会话（`platform/epd_system.h`）

音频播放类应用通过受管后台服务发布当前媒体状态，并在工作线程消费控制中心下发的切歌/播放/暂停命令：

```c
#include <stdio.h>
#include <string.h>
#include <audio_server.h>
#include "platform/epd_system.h"

static void publish_media(epd_service_t *service, const char *title,
                          const char *artist, bool playing)
{
    epd_media_t media;
    memset(&media, 0, sizeof(media));
    snprintf(media.title, sizeof(media.title), "%s", title);
    snprintf(media.artist, sizeof(media.artist), "%s", artist);
    media.playing = playing;
    media.audio_type = AUDIO_TYPE_LOCAL_MUSIC;
    media.capabilities = EPD_MEDIA_CAN_PREVIOUS | EPD_MEDIA_CAN_PLAY |
                         EPD_MEDIA_CAN_PAUSE | EPD_MEDIA_CAN_NEXT;
    epd_media_publish(service, &media);
}

static void drain_media_commands(epd_service_t *service)
{
    epd_media_command_t cmd;
    while (epd_media_poll(service, &cmd)) {
        /* epd_media_poll 成功时已自动获取该服务的幂等休眠锁 */
        handle_player_command(cmd);
        /* 所有播放与收尾完成后记得调用 epd_service_sleep_release(service) */
    }
}
```

- 传 `NULL` 给 `epd_media_publish(service, NULL)` 撤回会话；切主、撤回或服务停止时平台自动清空旧命令队列。
- 需要与系统语音输入/朗读协调音频所有权时，使用 `epd_media_publish_state(service, &media, item, quiet)`、`epd_media_note_intent()` 与 `epd_media_intent_settled()`（参考 [modules/music](../../../modules/music)）。

## 七、动态锁屏（`platform/epd_lock.h`）

1. 在 `app.json` 中声明 `"lockscreen": true`。
2. 在 `app_main(intent_t intent)` 中读取 `intent_get_string(intent, "lockscreen")` 判断是否以锁屏模式启动（值为 `"1"`）。
3. 用户触发解锁动作时，在 UI 线程调用 `epd_lock_unlock()` 请求系统退出锁屏；解锁将在当前回调返回后的主循环中执行，随后应用按正常页面生命周期走 `ONPAUSE` → `ONSTOP`。

```c
#include "lvgl.h"
#include "platform/epd_lock.h"

static void on_unlock_pressed(lv_event_t *e)
{
    (void)e;
    if (epd_lock_active()) {
        epd_lock_unlock();
    }
}
```

## 八、桌面小工具（`platform/epd_widget.h`）

桌面支持应用声明最多 2 个零常驻小工具（网格尺寸 `2x1`/`2x2`/`4x1`/`4x2`，6 种模板：`metric`/`progress`/`list`/`media`/`actions`/`canvas`）：

1. 在 `app.json` 中声明 `"widgets"` 数组（详见 [应用清单（app.json）](../reference/app-manifest.md#可选能力字段)）。
2. 应用在前台或后台数据更新时调用 `epd_widget_publish()` 写入快照（如需进度缩略图或自定义位图，再调用 `epd_widget_publish_canvas()`，L8 画布不超过 32 KiB），清空时调用 `epd_widget_clear()`：

```c
#include <stdio.h>
#include <string.h>
#include "platform/epd_app.h" /* 已自动包含 platform/epd_widget.h */

static void publish_daily_widget(const char *headline, const char *sub)
{
    epd_widget_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.tpl = EPD_WIDGET_TPL_METRIC;
    snprintf(snap.title, sizeof(snap.title), "%s", "今日概览");
    snprintf(snap.primary, sizeof(snap.primary), "%s", headline);
    snprintf(snap.secondary, sizeof(snap.secondary), "%s", sub);
    snprintf(snap.action_page, sizeof(snap.action_page), "%s", "detail");
    epd_widget_publish("myapp", "summary", &snap);
}
```

数据落盘于 `/flash/system/widgets/` 并递增全局版本，桌面渲染无需加载应用 `.so`。

## 九、休眠封面发布（`sleep_cover: true`）

区别于交互式动态锁屏（`"lockscreen": true`），休眠封面面向被动展示（如当前书封、今日日程、歌词海报、每日一词），系统进入休眠时直接渲染预发布图像而无需加载应用 `.so`：

1. 在 `app.json` 中声明 `"sleep_cover": true`。
2. 在合适时机调用以下任一接口发布封面（清除时调用 `epd_app_clear_cover("myapp")`）：
   - `epd_app_publish_cover_poster("myapp", eyebrow, headline, body, footer)`（UI 线程渲染 684×1216 排版海报）；
   - `epd_app_publish_cover_l8("myapp", pixels, width, height)`（直接提交预渲染 L8 灰度缓冲）；
   - `epd_app_publish_cover_file("myapp", "/sdcard/cover.jpg")`（由壁纸服务异步导入图片文件）。
3. 用户在 **“设置 → 桌面与锁屏 → 墙纸 → 休眠封面来源”** 中选中该应用后，休眠时即自动展示最新封面。

## 相关文档

- [界面控件与刷新 API](../reference/api-ui-controls.md)
- [多语言本地化](multilingual.md)
- [语音服务](../services/speech-services.md)
- [电源管理与休眠锁](../services/power-management.md)
