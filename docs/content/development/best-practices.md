---
title: "开发最佳实践"
description: "面向生产环境的 SiFli-EPD-Platform 动态应用设计清单：内存安全、墨水屏刷新、线程模型、存储可靠性、多语言与发布前验收。"
---

# 开发最佳实践

本清单汇总了将动态应用从原型打磨到生产可用的关键工程实践，帮助提前规避内存泄漏、界面错位、安装被拒或休眠异常等问题。

## 一、内存管理原则

1. **严格区分 SRAM 与 PSRAM**：HCPU 片内 SRAM 仅 **445.75 KiB**，PSRAM 有 **13.5 MiB**。所有业务数据结构、图片缓冲、解析文本与大数组一律通过 `epd_app_alloc(size, EPD_APP_PSRAM)` 分配，禁止调用未记账的原始堆分配或 `rt_malloc()` 挤占 SRAM。
2. **安全扩容与防泄漏**：
   - 使用 `epd_app_realloc(ptr, new_size, EPD_APP_PSRAM)` 时先用临时指针接收结果，成功后再覆盖原指针；
   - 每个 `epd_app_alloc()` 必须在 `GUI_APP_MSG_ONSTOP` 或任务收尾时配对 `epd_app_free()`；
   - `epd_http_response_clear()`、`epd_ai_result_clear()`、`epd_speech_event_release()`、`epd_app_font_glyph_release()` 在**成功和失败路径**均须配对调用。
3. **重型计算先申请资源准入**：自定义解码或大块缓存先通过 `epd_activity_work_queue()`（非阻塞队列）或 `epd_activity_work_open()`（同步工作线程）申报物理峰值，准入通过后再分配，避免与阅读器或图库争抢导致整机 OOM（详见 [应用内存与资源准入](application-memory.md)）。
4. **杜绝私有符号违规**：绝不绕过公开 API 调用 32 个平台内部记账结算与受信任上下文原语（会被构建与 Stage B 预检以 `missing_import` 拦截）。

## 二、墨水屏交互与刷新原则

1. **避免高频动画与无谓全刷**：不要在墨水屏上运行高频动画或逐帧进度条；文本更新统一走 `epd_app_text()`（内置变化检测），后台推送用 `epd_service_ui_request(service, delay_ms)` 合并刷新（例如流式 AI 输出按 `150`～`250 ms` 节流）。
2. **绝不在 UI 线程阻塞或忙等**：不要在 UI 回调中执行文件大读写、网络 I/O 或 `while (!epd_app_refresh_done()) rt_thread_mdelay(10);`；改用受管后台服务或 `lv_timer_t` 异步推进。
3. **全量适配界面缩放**：间距与坐标用 `epd_ui_px()`，可点击控件热区用 `epd_ui_touch()`，绘制区用 `epd_ui_content_area()`，并通过 `epd_app_ui_listen()` 响应 `EPD_SERVICE_UI_SETTINGS | EPD_SERVICE_UI_DISPLAY` 并在回调中比对 `epd_ui_scale_revision()` / `epd_locale_revision()` 重排。
4. **按需持有页面图片**：在 `GUI_APP_MSG_ONRESUME` 调用 `epd_app_image_set()`，在 `GUI_APP_MSG_ONPAUSE` / `ONSTOP` 调用 `epd_app_image_release()`，减少后台内存驻留。

## 三、线程与后台服务原则

1. **只使用受管后台服务**：通过 `epd_app_background` 托管后台线程，严禁裸调 `rt_thread_create()` 留下无法在卸载/拔卡时回收的孤儿线程。
2. **检查线程参数与超时单位**：
   - `.priority` 落在 `20`～`RT_THREAD_PRIORITY_MAX - 1`（推荐 `24`），`.stack_size` 落在 `2048`～`32768`；
   - `epd_service_wait(service, ticks)` 传入 RT-Thread **ticks**（使用 `RT_TICK_PER_SECOND` 或 `rt_tick_from_millisecond()`）。
3. **优雅响应停止信号**：注册 `epd_service_on_stop()`，循环中持续检查 `epd_service_cancelled(service)`，在 35 秒超时窗口内迅速取消在途请求、释放休眠锁并返回。
4. **严守 UI 线程隔离**：后台线程不操作任何 LVGL 控件，**也不调用 `epd_get_str()` 读取多语言表**；后台只写枚举状态码或原始数据副本，由 UI 线程负责翻译与绘制。

## 四、存储与网络可靠性原则

1. **正确判断 `bool` 返回值**：`storage_record_save/load()`、`storage_file_commit/replace()`、`storage_mkdirs()` 与 `epd_service_sleep_acquire()` 均返回 **`bool`**（`true` 成功），切勿与 `RT_EOK` 比较。
2. **写前建目录、写时用原子接口**：先通过 `storage_app_path(..., "")`（不可传 `NULL`）获取安装卷目录并调 `storage_mkdirs()`；固定结构用 `storage_record_save()`，整块文件用 `storage_file_replace()` / `storage_file_replace_session()`，用 POSIX `open`/`fopen` 直接打开原始文件前先调用 `storage_file_recover()`。
3. **TF 卡读写必校验卡会话**：在读写 `/sdcard` 前保存 `uint32_t session = storage_card_session();`，每次分块访问核对 `storage_session_valid(STORAGE_SD, session)`，会话失效立刻退出。
4. **零密钥集成 AI 与语音**：优先调用平台托管的 `epd_ai.h` 与 `epd_speech.h`，绝不在应用代码、资源或日志中硬编码或打印任何 API Key、密码或授权头。
5. **HTTPS 请求必须设上限与取消回调**：始终为 `epd_http_request_t` 设置合理的 `timeout_ms`、`body_limit` 与 `cancelled` 回调，并在 `epd_http_perform()` 返回后独立检查 `resp.status` 与调用 `epd_http_response_clear()`。

## 五、多语言与日志规范

- **标准 JSON 源表**：`i18n/strings.json` 须使用合法 JSON（严禁 `//` 注释）及 `{"locales": [...], "strings": {...}}` 结构，所有语言的格式占位符顺序与类型必须完全一致。
- **规范 `ulog` 日志**：文件顶部定义 `#define LOG_TAG "myapp"`，日志调用写成 `LOG_I("value=%d", v);`（切勿把 tag 当作第一参数传给 `LOG_I`），发布前关闭高频调试输出。

## 六、发布前自检清单

| 检查项 | 验证命令 / 方式 |
| --- | --- |
| 清单、多语言与导出符号 | `python tools/epd_dev.py check --dir <app-dir>` |
| 完整编译与 IDE 警告清零 | `python tools/epd_dev.py build --dir <app-dir> --compile-commands` |
| 零工具链离线验包 | `python tools/check_community_sap.py <app.sap> --exports firmware/exports.json --target sf32lb57-epd-gyd7n6_hcpu` |
| 缩放与中英文切换 | 真机切换界面大小与中/英文后验证无重叠、无乱码 |
| 卸载/原地升级与 TF 插拔 | 递增 `version`（保持 `data_version`）推送更新，验证数据不丢失且旧版流畅退出 |
| 调试符号归档 | 随 `.sap` 一并留存 `output/<id>.so.nostrip` |

## 相关文档

- [可验证代码模式集](code-examples.md)
- [应用生命周期与后台服务](application-lifecycle.md)
- [问题排查与安装错误码字典](../troubleshooting/troubleshooting.md)
- [参与贡献指南](../contributing/contributing.md)
