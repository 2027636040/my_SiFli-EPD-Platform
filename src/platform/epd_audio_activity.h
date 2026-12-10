/*
 * SPDX-FileCopyrightText: 2019-2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Platform-side audio stream credit & callback context bridge for
 * src/platform/epd_audio_mp3ctrl.c (decoupled from SiFli-SDK audio_server.h).
 */
#ifndef EPD_AUDIO_ACTIVITY_H
#define EPD_AUDIO_ACTIVITY_H

#include <rtthread.h>
#include "epd_rt_context_port.h"
#ifdef AUDIO_USING_MANAGER
#include <audio_server.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if defined(AUDIO_USING_MANAGER) && defined(RT_USING_THREAD_MEM_CONTEXT)
rt_err_t audio_callback_context_capture(rt_uint32_t *context);
void audio_callback_context_release(rt_uint32_t context);
int audio_callback_context_invoke(rt_uint32_t context, audio_server_callback_func callback,
                                  audio_server_callback_cmt_t command, void *data, uint32_t value);
#endif

#if defined(AUDIO_USING_MANAGER) && defined(RT_USING_MEMHEAP_OWNER) && defined(RT_USING_THREAD_MEM_CONTEXT)
void *audio_stream_memory_begin(void);
void audio_stream_memory_end(void *cookie);
void audio_stream_memory_release(void *cookie);
rt_err_t audio_stream_memory_pause(void *cookie);
rt_err_t audio_stream_memory_resume(void *cookie);
#endif

#ifdef __cplusplus
}
#endif

#endif /* EPD_AUDIO_ACTIVITY_H */
