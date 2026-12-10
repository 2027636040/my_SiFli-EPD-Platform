---
title: "导出符号与头文件索引"
description: "由文档构建流水线直接从仓库公开头文件、src/ 与 components/ RTM 导出表自动生成的零漂移符号索引。"
---

# 导出符号与头文件索引

本页由 `docs/scripts/gen-api-index.mjs` 在构建阶段直接从平台公开头文件、`src/` 与 `components/` 的 `RTM_EXPORT` 声明及 `tools/check_app_imports.py` 自动生成，确保与固件真实导出契约零漂移。机器可读 JSON 版本同步发布于 `/api-index.json`。

::: info 与完整 `main.elf` 导出表的关系
本页统计仅扫描本仓库跟踪源码（`src/` + `components/`），以便在无 `SiFli-SDK` 固件构建产物的 CI 环境中可确定性复现。完整链接后的固件 `main.elf`（以及独立 `epd-app-sdk` 内的 `firmware/exports.json` 与文档受控基线 `docs/data/firmware-exports-baseline.json`）除本页符号外，还包含 RT-Thread 内核与 SiFli-SDK 导出的底层符号（当前目标板 `RTMSymTab` 总计 **1,596** 项）。其中 `src/ui/platform/epd_app.c` 导出的 `lv_log_add` 在 `RELEASE_SLIM=1` 变体中因关闭 `CONFIG_LV_USE_LOG` 而不可用；最终构建与 Stage B 预检均以配套固件的 `exports.json` / `main.elf` 为准。
:::

## 统计概览

| 指标 | 数量 | 说明 |
| --- | ---: | --- |
| 仓库 `RTM_EXPORT` 导出符号（`src/` + `components/`） | **1280** | `src/` 1234 项 + `components/` 46 项（其中 `epd_compute_pipe.h` 10 项，其余 36 项为仓内计算组件客户端导出；已排除未编译源与测试门控符号） |
| 平台公开头文件可调用 API | **472** | 分布于 **50** 个已镜像的公开 `.h` 头文件（含 `epd_compute_pipe.h` 与外部数据符号） |
| 运行库增量自动导出（`app_runtime_exports.c`） | **452** | cJSON 4 + libc/POSIX/math 22 + LVGL v9 426（其余核心 LVGL/cJSON 符号由平台其他 `.c` 导出） |
| 禁止导入的平台私有内存原语（`PRIVATE_MEMORY_IMPORTS`） | **32** | 平台内部记账结算与受信任上下文原语，构建期与 Stage B 预检强制拦截 |

## 平台公开头文件导出表

### 应用入口、界面控件、输入与显示

#### `platform/epd_app.h`（49）

源码：`src/ui/platform/epd_app.h`

`epd_app_animation_begin` · `epd_app_animation_end` · `epd_app_animation_ready` · `epd_app_back_button` · `epd_app_back_button_cb` · `epd_app_back_button_layout` · `epd_app_button` · `epd_app_centered_label` · `epd_app_clean_draw_buffer` · `epd_app_clear_cover` · `epd_app_defer_first_frame` · `epd_app_font` · `epd_app_font_role` · `epd_app_font_style` · `epd_app_header` · `epd_app_header_refresh` · `epd_app_icon` · `epd_app_input_back` · `epd_app_input_group` · `epd_app_input_listen` · `epd_app_input_unlisten` · `epd_app_label` · `epd_app_lut_load` · `epd_app_object_init` · `epd_app_open_font_install` · `epd_app_open_reading_fonts` · `epd_app_open_text_settings` · `epd_app_page_start_failed` · `epd_app_panel` · `epd_app_publish_cover_file` · `epd_app_publish_cover_l8` · `epd_app_publish_cover_poster` · `epd_app_reader_landscape` · `epd_app_refresh_can_prepare` · `epd_app_refresh_done` · `epd_app_refresh_submission` · `epd_app_request_clean_full_refresh` · `epd_app_request_full_refresh` · `epd_app_set_immersive` · `epd_app_set_lock_wallpaper` · `epd_app_set_recent_reading` · `epd_app_status` · `epd_app_status_begin` · `epd_app_status_end` · `epd_app_status_text` · `epd_app_text` · `epd_app_toast` · `epd_app_ui_available` · `epd_app_ui_listen`

#### `platform/epd_widget.h`（4）

源码：`src/ui/platform/epd_widget.h`

`epd_widget_clear` · `epd_widget_publish` · `epd_widget_publish_canvas` · `epd_widget_read`

#### `platform/epd_ui_scale.h`（6）

源码：`src/ui/platform/epd_ui_scale.h`

`epd_ui_content_area` · `epd_ui_font_at` · `epd_ui_px` · `epd_ui_scale_percent` · `epd_ui_scale_revision` · `epd_ui_touch`

#### `platform/epd_input.h`（2）

源码：`src/ui/platform/epd_input.h`

`epd_input_focusable` · `epd_input_set_ops`

#### `platform/epd_keyboard.h`（8）

源码：`src/ui/platform/epd_keyboard.h`

`epd_keyboard_create` · `epd_keyboard_get_textarea` · `epd_keyboard_open_voice` · `epd_keyboard_preferred_height` · `epd_keyboard_refresh` · `epd_keyboard_set_feedback_target` · `epd_keyboard_set_mode` · `epd_keyboard_set_textarea`

#### `platform/epd_locale.h`（2）

源码：`src/ui/platform/epd_locale.h`

`epd_locale_get` · `epd_locale_revision`

#### `platform/epd_lock.h`（4）

源码：`src/ui/platform/epd_lock.h`

`epd_lock_active` · `epd_lock_select` · `epd_lock_selected` · `epd_lock_unlock`

#### `platform/epd_system.h`（13）

源码：`src/ui/platform/epd_system.h`

`epd_media_intent_settled` · `epd_media_note_intent` · `epd_media_poll` · `epd_media_publish` · `epd_media_publish_state` · `epd_media_read` · `epd_media_send` · `epd_notification_app_ids` · `epd_notification_dismiss` · `epd_notification_find` · `epd_notification_publish` · `epd_notification_read` · `epd_notification_revision`

#### `platform/epd_sound.h`（11）

源码：`src/ui/platform/epd_sound.h`

`epd_sound_get_tone` · `epd_sound_notify` · `epd_sound_preview` · `epd_sound_preview_stop` · `epd_sound_read` · `epd_sound_save_status` · `epd_sound_set_muted` · `epd_sound_set_tone` · `epd_sound_set_volume` · `epd_sound_tone_valid` · `epd_sound_touch`

#### `platform/epd_render_profile.h`（2）

源码：`src/ui/platform/epd_render_profile.h`

`epd_render_profile_snapshot` · `epd_render_profile_window`

#### `platform/app_content.h`（4）

源码：`src/ui/platform/app_content.h`

`app_content_error` · `app_content_open` · `app_content_query` · `app_content_receive`

#### `platform/app_image.h`（2）

源码：`src/ui/platform/app_image.h`

`epd_app_image_release` · `epd_app_image_set`

#### `platform/epd_app_library.h`（3）

源码：`src/ui/platform/epd_app_library.h`

`epd_app_library_close` · `epd_app_library_open` · `epd_app_library_symbol`

#### `platform/epd_file_picker.h`（2）

源码：`src/platform/epd_file_picker.h`

`epd_file_picker_cancel` · `epd_file_picker_open`

#### `platform/epd_date_picker.h`（4）

源码：`src/platform/epd_date_picker.h`

`epd_date_picker_create` · `epd_date_picker_get` · `epd_date_picker_height` · `epd_date_picker_set`

#### `platform/epd_calendar.h`（13）

源码：`src/platform/epd_calendar.h`

`epd_calendar_last` · `epd_calendar_next` · `epd_calendar_rule_valid` · `epd_date_day` · `epd_date_from_day` · `epd_date_from_lunar` · `epd_date_label` · `epd_date_lunar_text` · `epd_date_month_days` · `epd_date_to_lunar` · `epd_date_utc_day` · `epd_date_valid` · `epd_date_weekday`

#### `platform/epd_image.h`（4）

源码：`src/platform/epd_image.h`

`epd_image_epic_gray_transform` · `epd_image_ezip_lz4_decompress` · `epd_image_jpeg_decode` · `epd_image_jpeg_layout`

#### `ui_settings.h`（5）

源码：`src/ui/ui_settings.h`

`ui_settings_cycle` · `ui_settings_enabled` · `ui_settings_index` · `ui_settings_set` · `ui_settings_value`

### 字体与阅读模型

#### `platform/epd_app_font.h`（34）

源码：`src/ui/platform/epd_app_font.h`

`epd_app_builtin_font_data` · `epd_app_font_cache_stats` · `epd_app_font_cancel` · `epd_app_font_create` · `epd_app_font_derived_acquire` · `epd_app_font_derived_drop` · `epd_app_font_derived_release` · `epd_app_font_derived_store` · `epd_app_font_destroy` · `epd_app_font_drive_profile` · `epd_app_font_glyph_acquire` · `epd_app_font_glyph_ready` · `epd_app_font_glyph_release` · `epd_app_font_metrics` · `epd_app_font_oblique` · `epd_app_font_page_create` · `epd_app_font_page_pin` · `epd_app_font_page_release` · `epd_app_font_prepare` · `epd_app_font_prepare_text` · `epd_app_font_prepare_text_preview` · `epd_app_font_reclaim_pixels` · `epd_app_font_ref` · `epd_app_font_remote_profile` · `epd_app_font_remote_stats` · `epd_app_font_retry_memory` · `epd_app_font_set_purpose` · `epd_app_font_status` · `epd_app_font_step_profile` · `epd_app_reading_font_begin` · `epd_app_reading_font_can_create` · `epd_app_reading_font_create` · `epd_app_reading_font_id` · `epd_app_reading_font_revision`

#### `platform/epd_reader_font.h`（2）

源码：`src/ui/platform/epd_reader_font.h`

`epd_reader_font_begin` · `epd_reader_font_fingerprint`

#### `services/reading_font.h`（3）

源码：`src/services/reading_font.h`

`reading_font_job_status` · `reading_font_list` · `reading_font_select`

### 内存管理、资源准入、受管操作与冷状态

#### `platform/epd_memory.h`（6）

源码：`src/platform/epd_memory.h`

`epd_app_alloc` · `epd_app_free` · `epd_app_psram_available` · `epd_app_psram_capacity` · `epd_app_realloc` · `epd_thread_create_psram`

#### `platform/epd_memory_manager.h`（23）

源码：`src/platform/epd_memory_manager.h`

`epd_app_allocation_peak` · `epd_memory_account_snapshot` · `epd_memory_app_backend` · `epd_memory_block_get` · `epd_memory_block_transfer` · `epd_memory_block_transfer_try` · `epd_memory_capacity_epoch` · `epd_memory_owner_budget` · `epd_memory_owner_close` · `epd_memory_owner_current` · `epd_memory_owner_enter` · `epd_memory_owner_get` · `epd_memory_owner_leave` · `epd_memory_owner_release` · `epd_memory_owner_retain` · `epd_memory_recovery_begin` · `epd_memory_recovery_begin_allocation` · `epd_memory_recovery_continue` · `epd_memory_recovery_failed` · `epd_memory_recovery_failed_allocation` · `epd_memory_recovery_poll` · `epd_memory_scope_create` · `epd_memory_scope_snapshot`

#### `platform/app_memory_pressure.h`（6）

源码：`src/platform/app_memory_pressure.h`

`app_memory_pressure_allocation_failed` · `app_memory_pressure_allocation_failed_block` · `app_memory_pressure_allocation_span` · `app_memory_pressure_query` · `app_memory_pressure_query_generation` · `app_memory_pressure_request`

#### `platform/epd_resource.h`（24）

源码：`src/platform/epd_resource.h`

`epd_resource_acquire` · `epd_resource_activity_begin` · `epd_resource_activity_dispose` · `epd_resource_activity_end` · `epd_resource_activity_forget` · `epd_resource_activity_get` · `epd_resource_activity_pause` · `epd_resource_activity_update` · `epd_resource_adopt` · `epd_resource_get` · `epd_resource_invalidate` · `epd_resource_load_complete` · `epd_resource_mark_dirty` · `epd_resource_pin` · `epd_resource_provider_cache_complete` · `epd_resource_provider_cache_update` · `epd_resource_provider_register` · `epd_resource_provider_unregister` · `epd_resource_ref_get` · `epd_resource_release` · `epd_resource_saved` · `epd_resource_set_local_value` · `epd_resource_take` · `epd_resource_unpin`

#### `platform/epd_resource_runtime.h`（12）

源码：`src/platform/epd_resource_runtime.h`

`epd_resource_cache_adopt` · `epd_resource_cache_close` · `epd_resource_cache_open` · `epd_resource_cache_update` · `epd_resource_cache_update_region` · `epd_resource_context_begin` · `epd_resource_context_enter` · `epd_resource_context_leave` · `epd_resource_context_reserve` · `epd_resource_context_resume` · `epd_resource_context_update` · `epd_resource_file_io_peak`

#### `platform/epd_operation.h`（12）

源码：`src/platform/epd_operation.h`

`epd_operation_cancel` · `epd_operation_complete` · `epd_operation_get` · `epd_operation_owner_drained` · `epd_operation_release` · `epd_operation_retry_delivery` · `epd_operation_scope_close` · `epd_operation_scope_get` · `epd_operation_scope_open` · `epd_operation_scope_release` · `epd_operation_submit` · `epd_operation_yield`

#### `platform/epd_operation_runtime.h`（1）

源码：`src/platform/epd_operation_runtime.h`

`epd_operation_runtime_executors`

#### `platform/epd_activity_work.h`（18）

源码：`src/platform/epd_activity_work.h`

`epd_activity_work_activity` · `epd_activity_work_capacity` · `epd_activity_work_close` · `epd_activity_work_demand` · `epd_activity_work_enter` · `epd_activity_work_leave` · `epd_activity_work_open` · `epd_activity_work_pause` · `epd_activity_work_prepare` · `epd_activity_work_queue` · `epd_activity_work_ready` · `epd_activity_work_replenish` · `epd_activity_work_replenish_to` · `epd_activity_work_reserve` · `epd_activity_work_resume` · `epd_activity_work_retain` · `epd_activity_work_settle` · `epd_activity_work_trim`

#### `platform/epd_cold_runtime.h`（7）

源码：`src/platform/epd_cold_runtime.h`

`epd_checkpoint_changed` · `epd_checkpoint_get` · `epd_checkpoint_register` · `epd_checkpoint_register_edits` · `epd_checkpoint_restore` · `epd_checkpoint_retry` · `epd_checkpoint_unregister`

#### `platform/epd_cold_budget.h`（4）

源码：`src/platform/epd_cold_budget.h`

`epd_cold_budget_begin` · `epd_cold_budget_finish` · `epd_cold_budget_snapshot` · `epd_cold_budget_temporary`

### 后台服务、存储、时间与系统能力

#### `services/app_service.h`（26）

源码：`src/services/app_service.h`

`app_service_running` · `app_service_start` · `app_service_start_auxiliary` · `app_service_stop` · `epd_app_summary_read` · `epd_app_summary_revision` · `epd_service_background_cancelled` · `epd_service_cancelled` · `epd_service_cleanup_hold` · `epd_service_cleanup_release` · `epd_service_is_worker` · `epd_service_mark_dirty` · `epd_service_on_stop` · `epd_service_owner_acquire` · `epd_service_publish_summary` · `epd_service_reclaim_hold` · `epd_service_reclaim_release` · `epd_service_schedule` · `epd_service_set_reclaimable` · `epd_service_set_retain_idle` · `epd_service_sleep_acquire` · `epd_service_sleep_release` · `epd_service_ui_request` · `epd_service_ui_watch` · `epd_service_wait` · `epd_service_wake`

#### `services/app_background.h`（8）

源码：`src/services/app_background.h`

`epd_app_background_get` · `epd_app_background_set` · `epd_app_background_subscribe` · `epd_app_background_unsubscribe` · `epd_app_task_begin` · `epd_app_task_end` · `epd_app_task_group_create` · `epd_app_task_group_release`

#### `services/storage.h`（15）

源码：`src/services/storage.h`

`storage_available` · `storage_card_io_available` · `storage_card_session` · `storage_changing` · `storage_info` · `storage_lock` · `storage_path_available` · `storage_path_root` · `storage_relative_path` · `storage_revision` · `storage_root` · `storage_session_preserved` · `storage_session_valid` · `storage_try_lock` · `storage_unlock`

#### `services/storage_file.h`（22）

源码：`src/services/storage_file.h`

`storage_app_available` · `storage_app_path` · `storage_crc32` · `storage_directory_revision` · `storage_file_commit` · `storage_file_import` · `storage_file_import_session` · `storage_file_owned_close` · `storage_file_owned_open` · `storage_file_recover` · `storage_file_replace` · `storage_file_replace_session` · `storage_file_signature` · `storage_file_signature_with` · `storage_file_writers` · `storage_mkdirs` · `storage_path_pin` · `storage_path_revision` · `storage_path_unpin` · `storage_record_load` · `storage_record_save` · `storage_volume_revision`

#### `services/system_time.h`（8）

源码：`src/services/system_time.h`

`system_time_format` · `system_time_get_local` · `system_time_get_settings` · `system_time_get_utc` · `system_time_local_day` · `system_time_local_from_utc` · `system_time_utc_valid` · `system_time_valid`

#### `services/frontlight.h`（5）

源码：`src/services/frontlight.h`

`frontlight_commit` · `frontlight_get` · `frontlight_preview` · `frontlight_save_status` · `frontlight_set_mode`

#### `platform/epd_reminder.h`（3）

源码：`src/platform/epd_reminder.h`

`epd_reminder_available` · `epd_reminder_commit` · `epd_reminder_load`

### 网络、AI、语音、音频与异构计算

#### `services/net/network.h`（5）

源码：`src/services/net/network.h`

`network_interface_snapshot` · `network_ready` · `network_snapshot` · `network_subscribe` · `network_unsubscribe`

#### `platform/epd_ai.h`（11）

源码：`src/platform/epd_ai.h`

`epd_ai_authorization_poll` · `epd_ai_authorize_service` · `epd_ai_cancel` · `epd_ai_cancel_init` · `epd_ai_error_name` · `epd_ai_perform` · `epd_ai_profile_get` · `epd_ai_profile_list` · `epd_ai_request_measure` · `epd_ai_result_clear` · `epd_ai_select_service`

#### `platform/epd_speech.h`（12）

源码：`src/platform/epd_speech.h`

`epd_speech_append` · `epd_speech_cancel` · `epd_speech_capability` · `epd_speech_error_name` · `epd_speech_event_release` · `epd_speech_finish` · `epd_speech_pause` · `epd_speech_poll` · `epd_speech_resume` · `epd_speech_snapshot` · `epd_speech_start` · `epd_speech_stop`

#### `platform/epd_record.h`（8）

源码：`src/platform/epd_record.h`

`epd_record_close` · `epd_record_open` · `epd_record_pause` · `epd_record_pump` · `epd_record_recover` · `epd_record_resume` · `epd_record_status` · `epd_record_transcribe`

#### `platform/epd_pcm_output.h`（7）

源码：`src/platform/epd_pcm_output.h`

`epd_audio_is_active` · `epd_pcm_output_cached_ms` · `epd_pcm_output_close` · `epd_pcm_output_open` · `epd_pcm_output_open_channels` · `epd_pcm_output_set_draining` · `epd_pcm_output_write`

#### `platform/epd_tls_config.h`（1）

源码：`src/platform/epd_tls_config.h`

`epd_tls_time`

#### `platform/epd_compute.h`（16）

源码：`src/platform/epd_compute.h`

`epd_compute_buffer_alloc` · `epd_compute_buffer_free` · `epd_compute_buffer_region` · `epd_compute_cancel` · `epd_compute_close` · `epd_compute_close_later` · `epd_compute_open` · `epd_compute_open_wait` · `epd_compute_query` · `epd_compute_reset` · `epd_compute_retry_cleanup` · `epd_compute_set_purpose` · `epd_compute_step` · `epd_compute_wait_cancel` · `epd_compute_wait_create` · `epd_compute_wait_destroy`

#### `epd_compute_pipe.h`（10）

源码：`components/compute/include/epd_compute_pipe.h`

`epd_compute_pipe_cancel` · `epd_compute_pipe_close` · `epd_compute_pipe_command` · `epd_compute_pipe_open` · `epd_compute_pipe_open_wait` · `epd_compute_pipe_payload` · `epd_compute_pipe_purpose` · `epd_compute_pipe_result` · `epd_compute_pipe_shutdown` · `epd_compute_pipe_step`

### 其他公开头文件

#### `platform/epd_bt_hid.h`（12）

源码：`src/platform/epd_bt_hid.h`

`epd_bt_hid_acquire` · `epd_bt_hid_clear_bonds` · `epd_bt_hid_disconnect` · `epd_bt_hid_get_status` · `epd_bt_hid_release` · `epd_bt_hid_release_all` · `epd_bt_hid_send_consumer` · `epd_bt_hid_send_key` · `epd_bt_hid_send_keyboard` · `epd_bt_hid_set_device_name` · `epd_bt_hid_start_advertising` · `epd_bt_hid_stop_advertising`

#### `platform/epd_crash_capture.h`（1）

源码：`src/platform/epd_crash_capture.h`

`epd_error_report`

#### `platform/epd_rt_context_port.h`（3）

源码：`src/platform/epd_rt_context_port.h`

`rt_object_global_scope_enter` · `rt_object_global_scope_leave` · `rt_thread_mem_context_get`

#### `platform/epd_pkg_service.h`（9）

源码：`src/ui/platform/epd_pkg_service.h`

`epd_pkg_find_installed` · `epd_pkg_get_env` · `epd_pkg_install_submit` · `epd_pkg_job_poll` · `epd_pkg_launch` · `epd_pkg_list_installed` · `epd_pkg_repo_url_get` · `epd_pkg_repo_url_set` · `epd_pkg_uninstall_submit`

## 运行库增量自动导出表（`app_runtime_exports.c`）

以下符号由 `tools/gen_platform_exports.py` 自动维护，零代码膨胀复用主固件已链接地址。**注意**：本表仅列示增量自动导出的 452 项；常用核心接口（如 `lv_label_create`、`lv_obj_set_pos`、`cJSON_Delete`、`cJSON_GetObjectItemCaseSensitive` 等）已由 `src/ui/platform/epd_app.c` 等核心模块直接导出，完整运行库可用清单以 `epd-app-sdk/firmware/exports.json` 为准。

### cJSON 增量导出（4）

`cJSON_IsBool` · `cJSON_IsFalse` · `cJSON_IsTrue` · `cJSON_ParseWithLengthOpts`

### libc / POSIX / 数学库增量导出（22）

`abs` · `ceil` · `div` · `fabs` · `fabsf` · `fclose` · `fgets` · `floor` · `fopen` · `frexp` · `gmtime` · `gmtime_r` · `labs` · `pow` · `powf` · `sqrt` · `strcasecmp` · `strcspn` · `strncat` · `strnlen` · `strspn` · `strtok`

### LVGL v9 增量导出（426）

| 符号前缀 | 数量 | 导出符号 |
| --- | ---: | --- |
| `lv_anim_*` | 24 | `lv_anim_init` `lv_anim_path_custom_bezier3` `lv_anim_path_ease_out` `lv_anim_path_linear` `lv_anim_path_step` `lv_anim_refr_now` `lv_anim_resolve_speed` `lv_anim_set_bezier3_param` `lv_anim_set_completed_cb` `lv_anim_set_delay` `lv_anim_set_deleted_cb` `lv_anim_set_duration` `lv_anim_set_early_apply` `lv_anim_set_exec_cb` `lv_anim_set_path_cb` `lv_anim_set_repeat_count` `lv_anim_set_repeat_delay` `lv_anim_set_reverse_delay` `lv_anim_set_reverse_duration` `lv_anim_set_start_cb` `lv_anim_set_values` `lv_anim_set_var` `lv_anim_speed_clamped` `lv_anim_timeline_pause` |
| `lv_arc_*` | 11 | `lv_arc_class` `lv_arc_get_knob_offset` `lv_arc_get_value` `lv_arc_set_angles` `lv_arc_set_bg_angles` `lv_arc_set_bg_end_angle` `lv_arc_set_bg_start_angle` `lv_arc_set_end_angle` `lv_arc_set_rotation` `lv_arc_set_start_angle` `lv_arc_set_value` |
| `lv_area_*` | 9 | `lv_area_align` `lv_area_get_height` `lv_area_get_size` `lv_area_get_width` `lv_area_increase` `lv_area_move` `lv_area_set` `lv_area_set_height` `lv_area_set_width` |
| `lv_atan2` | 1 | `lv_atan2` |
| `lv_bar_*` | 8 | `lv_bar_class` `lv_bar_get_mode` `lv_bar_get_start_value` `lv_bar_get_value` `lv_bar_is_symmetrical` `lv_bar_set_range` `lv_bar_set_start_value` `lv_bar_set_value` |
| `lv_button_*` | 2 | `lv_button_class` `lv_button_create` |
| `lv_buttonmatrix_*` | 9 | `lv_buttonmatrix_class` `lv_buttonmatrix_clear_button_ctrl_all` `lv_buttonmatrix_create` `lv_buttonmatrix_get_map` `lv_buttonmatrix_has_button_ctrl` `lv_buttonmatrix_set_button_ctrl_all` `lv_buttonmatrix_set_ctrl_map` `lv_buttonmatrix_set_map` `lv_buttonmatrix_set_selected_button` |
| `lv_calendar_*` | 6 | `lv_calendar_class` `lv_calendar_get_showed_date` `lv_calendar_header_arrow_class` `lv_calendar_header_dropdown_class` `lv_calendar_set_month_shown` `lv_calendar_set_today_date` |
| `lv_canvas_*` | 4 | `lv_canvas_class` `lv_canvas_set_draw_buf` `lv_canvas_set_palette` `lv_canvas_set_px` |
| `lv_chart_*` | 3 | `lv_chart_class` `lv_chart_get_point_pos_by_id` `lv_chart_get_series_next` |
| `lv_checkbox_*` | 1 | `lv_checkbox_class` |
| `lv_color_*` | 16 | `lv_color_16_16_mix` `lv_color_brightness` `lv_color_format_get_bpp` `lv_color_format_get_size` `lv_color_format_has_alpha` `lv_color_luminance` `lv_color_make` `lv_color_mix` `lv_color_mix32` `lv_color_mix32_premultiplied` `lv_color_over32` `lv_color_premultiply` `lv_color_to_32` `lv_color_to_int` `lv_color_to_u16` `lv_color_to_u32` |
| `lv_color16_*` | 2 | `lv_color16_luminance` `lv_color16_premultiply` |
| `lv_color24_*` | 1 | `lv_color24_luminance` |
| `lv_color32_*` | 3 | `lv_color32_eq` `lv_color32_luminance` `lv_color32_make` |
| `lv_cubic_*` | 1 | `lv_cubic_bezier` |
| `lv_display_*` | 10 | `lv_display_get_color_format` `lv_display_get_dpi` `lv_display_get_horizontal_resolution` `lv_display_get_inactive_time` `lv_display_get_matrix_rotation` `lv_display_get_original_horizontal_resolution` `lv_display_get_original_vertical_resolution` `lv_display_get_rotation` `lv_display_get_theme` `lv_display_get_vertical_resolution` |
| `lv_dpx` | 1 | `lv_dpx` |
| `lv_draw_*` | 18 | `lv_draw_arc` `lv_draw_arc_dsc_init` `lv_draw_arc_get_area` `lv_draw_border_dsc_init` `lv_draw_buf_adjust_stride` `lv_draw_buf_align` `lv_draw_buf_align_ex` `lv_draw_buf_clear` `lv_draw_buf_copy` `lv_draw_buf_from_image` `lv_draw_buf_goto_xy` `lv_draw_buf_set_palette` `lv_draw_fill_dsc_init` `lv_draw_image` `lv_draw_image_dsc_init` `lv_draw_label_iterate_characters` `lv_draw_line` `lv_draw_line_dsc_init` |
| `lv_dropdown_*` | 11 | `lv_dropdown_class` `lv_dropdown_close` `lv_dropdown_create` `lv_dropdown_get_options` `lv_dropdown_get_selected` `lv_dropdown_get_selected_str` `lv_dropdown_is_open` `lv_dropdown_open` `lv_dropdown_set_options` `lv_dropdown_set_options_static` `lv_dropdown_set_selected` |
| `lv_dropdownlist_*` | 1 | `lv_dropdownlist_class` |
| `lv_event_*` | 7 | `lv_event_get_current_target` `lv_event_get_current_target_obj` `lv_event_get_draw_task` `lv_event_get_key` `lv_event_get_rotary_diff` `lv_event_get_target` `lv_event_set_ext_draw_size` |
| `lv_flex_*` | 1 | `lv_flex_init` |
| `lv_font_*` | 3 | `lv_font_get_glyph_static_bitmap` `lv_font_get_glyph_width` `lv_font_has_static_bitmap` |
| `lv_grid_*` | 1 | `lv_grid_init` |
| `lv_group_*` | 10 | `lv_group_focus_next` `lv_group_focus_prev` `lv_group_get_editing` `lv_group_get_obj_by_index` `lv_group_get_obj_count` `lv_group_remove_obj` `lv_group_send_data` `lv_group_set_editing` `lv_group_set_wrap` `lv_group_swap_obj` |
| `lv_image_*` | 6 | `lv_image_class` `lv_image_get_pivot` `lv_image_get_scale` `lv_image_set_pivot` `lv_image_set_rotation` `lv_image_set_scale` |
| `lv_indev_*` | 4 | `lv_indev_get_scroll_dir` `lv_indev_get_state` `lv_indev_get_type` `lv_indev_get_vect` |
| `lv_keyboard_*` | 1 | `lv_keyboard_def_event_cb` |
| `lv_label_*` | 7 | `lv_label_get_letter_on` `lv_label_get_letter_pos` `lv_label_get_long_mode` `lv_label_get_recolor` `lv_label_ins_text` `lv_label_is_char_under_pos` `lv_label_set_text_vfmt` |
| `lv_led_*` | 1 | `lv_led_class` |
| `lv_line_*` | 1 | `lv_line_class` |
| `lv_list_*` | 3 | `lv_list_button_class` `lv_list_class` `lv_list_text_class` |
| `lv_map` | 1 | `lv_map` |
| `lv_menu_*` | 14 | `lv_menu_back_button_is_root` `lv_menu_class` `lv_menu_clear_history` `lv_menu_cont_class` `lv_menu_get_cur_main_page` `lv_menu_get_cur_sidebar_page` `lv_menu_main_cont_class` `lv_menu_main_header_cont_class` `lv_menu_page_class` `lv_menu_section_class` `lv_menu_separator_class` `lv_menu_set_page` `lv_menu_sidebar_cont_class` `lv_menu_sidebar_header_cont_class` |
| `lv_msgbox_*` | 7 | `lv_msgbox_backdrop_class` `lv_msgbox_class` `lv_msgbox_content_class` `lv_msgbox_footer_button_class` `lv_msgbox_footer_class` `lv_msgbox_header_button_class` `lv_msgbox_header_class` |
| `lv_obj_*` | 96 | `lv_obj_add_style` `lv_obj_area_is_visible` `lv_obj_calculate_ext_draw_size` `lv_obj_calculate_style_text_align` `lv_obj_class` `lv_obj_enable_style_refresh` `lv_obj_get_child_by_type` `lv_obj_get_child_count_by_type` `lv_obj_get_class` `lv_obj_get_click_area` `lv_obj_get_content_coords` `lv_obj_get_content_height` `lv_obj_get_content_width` `lv_obj_get_display` `lv_obj_get_group` `lv_obj_get_index` `lv_obj_get_scroll_dir` `lv_obj_get_scroll_end` `lv_obj_get_scroll_left` `lv_obj_get_scroll_right` `lv_obj_get_scroll_snap_x` `lv_obj_get_scroll_snap_y` `lv_obj_get_scroll_top` `lv_obj_get_scroll_x` `lv_obj_get_scrollbar_area` `lv_obj_get_scrollbar_mode` `lv_obj_get_self_height` `lv_obj_get_self_width` `lv_obj_get_state` `lv_obj_get_style_opa_recursive` `lv_obj_get_style_recolor_recursive` `lv_obj_get_transformed_area` `lv_obj_get_user_data` `lv_obj_get_x` `lv_obj_get_y2` `lv_obj_get_y_aligned` `lv_obj_has_flag_any` `lv_obj_hit_test` `lv_obj_init_draw_arc_dsc` `lv_obj_init_draw_image_dsc` `lv_obj_init_draw_label_dsc` `lv_obj_init_draw_line_dsc` `lv_obj_init_draw_rect_dsc` `lv_obj_is_editable` `lv_obj_is_group_def` `lv_obj_is_layout_positioned` `lv_obj_is_valid` `lv_obj_is_visible` `lv_obj_mark_layout_as_dirty` `lv_obj_move_children_by` `lv_obj_move_to` `lv_obj_readjust_scroll` `lv_obj_redraw` `lv_obj_refr_pos` `lv_obj_refr_size` `lv_obj_refresh_ext_draw_size` `lv_obj_refresh_self_size` `lv_obj_refresh_style` `lv_obj_remove_local_style_prop` `lv_obj_remove_style` `lv_obj_report_style_change` `lv_obj_scroll_by` `lv_obj_scroll_by_bounded` `lv_obj_scroll_to` `lv_obj_scroll_to_view_recursive` `lv_obj_scroll_to_x` `lv_obj_scrollbar_invalidate` `lv_obj_set_flag` `lv_obj_set_local_style_prop` `lv_obj_set_scroll_snap_x` `lv_obj_set_scroll_snap_y` `lv_obj_set_state` `lv_obj_set_style_align` `lv_obj_set_style_base_dir` `lv_obj_set_style_bg_image_src` `lv_obj_set_style_flex_cross_place` `lv_obj_set_style_flex_flow` `lv_obj_set_style_flex_grow` `lv_obj_set_style_flex_main_place` `lv_obj_set_style_flex_track_place` `lv_obj_set_style_height` `lv_obj_set_style_image_opa` `lv_obj_set_style_layout` `lv_obj_set_style_min_width` `lv_obj_set_style_opa_layered` `lv_obj_set_style_outline_color` `lv_obj_set_style_outline_pad` `lv_obj_set_style_width` `lv_obj_set_style_x` `lv_obj_set_style_y` `lv_obj_set_user_data` `lv_obj_stop_scroll_anim` `lv_obj_style_apply_color_filter` `lv_obj_style_apply_recolor` `lv_obj_transform_point` `lv_obj_transform_point_array` |
| `lv_palette_*` | 3 | `lv_palette_darken` `lv_palette_lighten` `lv_palette_main` |
| `lv_pct_*` | 1 | `lv_pct_to_px` |
| `lv_point_*` | 6 | `lv_point_array_transform` `lv_point_from_precise` `lv_point_set` `lv_point_swap` `lv_point_to_precise` `lv_point_transform` |
| `lv_pow` | 1 | `lv_pow` |
| `lv_roller_*` | 1 | `lv_roller_class` |
| `lv_scale_*` | 1 | `lv_scale_class` |
| `lv_slider_*` | 2 | `lv_slider_class` `lv_slider_get_mode` |
| `lv_spangroup_*` | 6 | `lv_spangroup_class` `lv_spangroup_get_expand_height` `lv_spangroup_get_expand_width` `lv_spangroup_get_indent` `lv_spangroup_get_max_line_height` `lv_spangroup_get_mode` |
| `lv_spinbox_*` | 5 | `lv_spinbox_class` `lv_spinbox_decrement` `lv_spinbox_increment` `lv_spinbox_step_next` `lv_spinbox_step_prev` |
| `lv_spinner_*` | 2 | `lv_spinner_class` `lv_spinner_set_anim_params` |
| `lv_style_*` | 54 | `lv_style_init` `lv_style_is_empty` `lv_style_prop_get_default` `lv_style_prop_lookup_flags` `lv_style_remove_prop` `lv_style_reset` `lv_style_set_anim_duration` `lv_style_set_arc_color` `lv_style_set_arc_rounded` `lv_style_set_arc_width` `lv_style_set_bg_color` `lv_style_set_bg_grad` `lv_style_set_bg_grad_color` `lv_style_set_bg_grad_dir` `lv_style_set_bg_image_src` `lv_style_set_bg_opa` `lv_style_set_border_color` `lv_style_set_border_opa` `lv_style_set_border_post` `lv_style_set_border_side` `lv_style_set_border_width` `lv_style_set_clip_corner` `lv_style_set_height` `lv_style_set_length` `lv_style_set_line_color` `lv_style_set_line_width` `lv_style_set_max_height` `lv_style_set_outline_color` `lv_style_set_outline_opa` `lv_style_set_outline_pad` `lv_style_set_outline_width` `lv_style_set_pad_bottom` `lv_style_set_pad_column` `lv_style_set_pad_left` `lv_style_set_pad_right` `lv_style_set_pad_row` `lv_style_set_pad_top` `lv_style_set_prop` `lv_style_set_radius` `lv_style_set_recolor` `lv_style_set_recolor_opa` `lv_style_set_rotary_sensitivity` `lv_style_set_shadow_color` `lv_style_set_shadow_offset_y` `lv_style_set_shadow_opa` `lv_style_set_shadow_spread` `lv_style_set_shadow_width` `lv_style_set_text_align` `lv_style_set_text_line_space` `lv_style_set_transform_height` `lv_style_set_transform_width` `lv_style_set_transition` `lv_style_set_width` `lv_style_transition_dsc_init` |
| `lv_switch_*` | 1 | `lv_switch_class` |
| `lv_table_*` | 1 | `lv_table_class` |
| `lv_tabview_*` | 7 | `lv_tabview_class` `lv_tabview_get_content` `lv_tabview_get_tab_active` `lv_tabview_get_tab_bar` `lv_tabview_get_tab_count` `lv_tabview_set_active` `lv_tabview_set_tab_bar_position` |
| `lv_textarea_*` | 16 | `lv_textarea_add_char` `lv_textarea_add_text` `lv_textarea_class` `lv_textarea_cursor_down` `lv_textarea_cursor_left` `lv_textarea_cursor_right` `lv_textarea_cursor_up` `lv_textarea_delete_char` `lv_textarea_delete_char_forward` `lv_textarea_get_accepted_chars` `lv_textarea_get_max_length` `lv_textarea_get_password_bullet` `lv_textarea_get_password_mode` `lv_textarea_set_cursor_click_pos` `lv_textarea_set_password_mode` `lv_textarea_set_password_show_time` |
| `lv_theme_*` | 4 | `lv_theme_apply` `lv_theme_default_get` `lv_theme_get_color_primary` `lv_theme_get_from_obj` |
| `lv_tick_*` | 1 | `lv_tick_diff` |
| `lv_tileview_*` | 2 | `lv_tileview_class` `lv_tileview_tile_class` |
| `lv_timer_*` | 3 | `lv_timer_get_idle` `lv_timer_get_paused` `lv_timer_ready` |
| `lv_trigo_*` | 2 | `lv_trigo_cos` `lv_trigo_sin` |
| `lv_utils_*` | 1 | `lv_utils_bsearch` |
| `lv_win_*` | 1 | `lv_win_class` |

## 禁止导入的私有内存符号（32）

以下符号属于平台内部记账结算与受信任上下文原语，动态应用禁止导入（构建期 `check_app_imports.py`、社区验包 `check_community_sap.py` 与设备端 Stage B 预检均会返回 `missing_import` 拒绝）：

`epd_activity_work_enter_trusted` · `epd_activity_work_leave_trusted` · `epd_memory_association_batch` · `epd_memory_association_change` · `epd_memory_block_transfer_try_trusted` · `epd_memory_credit_abort` · `epd_memory_credit_associate` · `epd_memory_credit_cancel` · `epd_memory_credit_commit` · `epd_memory_credit_current` · `epd_memory_credit_end` · `epd_memory_credit_expand` · `epd_memory_credit_get` · `epd_memory_credit_replace_prepare` · `epd_memory_credit_request` · `epd_memory_credit_resume_commit` · `epd_memory_credit_share_commit` · `epd_memory_credit_share_prepare` · `epd_memory_credit_suspend` · `epd_memory_credit_trim` · `epd_memory_init` · `epd_memory_owner_close_trusted` · `epd_memory_owner_create` · `epd_memory_owner_enter_trusted` · `epd_memory_owner_is_current_account` · `epd_memory_owner_leave_trusted` · `epd_memory_owner_release_trusted` · `epd_memory_owner_retain_trusted` · `epd_memory_scope_create_trusted` · `rt_memheap_owner_transfer` · `rt_memheap_owner_transfer_try` · `rt_thread_mem_context_set`

## 相关文档

- [平台接口总览与导出规则](api-reference.md)
- [SAP 安装包格式与预检](sap-format.md)
- [扩展平台能力与导出规范](../contributing/platform-development.md)
