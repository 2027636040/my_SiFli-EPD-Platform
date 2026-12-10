/* SPDX-License-Identifier: Apache-2.0 */
#include "epd_audio_activity.h"
#if defined(AUDIO_USING_MANAGER) && defined(RT_USING_THREAD_MEM_CONTEXT)
#include "epd_memory_manager.h"

rt_err_t audio_callback_context_capture(rt_uint32_t *context)
{
    epd_memory_owner_t token = rt_thread_mem_context_get(RT_NULL);
    if (!epd_memory_owner_retain_trusted(token)) return -RT_EINVAL;
    *context = token;
    return RT_EOK;
}
void audio_callback_context_release(rt_uint32_t context)
{
    epd_memory_owner_release_trusted(context);
}
int audio_callback_context_invoke(rt_uint32_t context, audio_server_callback_func callback,
                                  audio_server_callback_cmt_t command, void *data, uint32_t value)
{
    epd_memory_owner_t previous = epd_memory_owner_enter_trusted(context);
    if (previous == EPD_MEMORY_OWNER_INVALID) return 0;
    int result = callback(command, data, value);
    epd_memory_owner_leave_trusted(previous);
    return result;
}
#endif
#if defined(AUDIO_USING_MANAGER) && defined(RT_USING_MEMHEAP_OWNER) && defined(RT_USING_THREAD_MEM_CONTEXT)
#include "epd_activity_work.h"

typedef struct {
    epd_activity_work_t *work;
    epd_activity_guard_t guard;
} stream_activity_t;

void *audio_stream_memory_begin(void)
{
    epd_activity_work_t *work = epd_activity_work_open(576u * 1024u, 8192u);
    if (!work) return NULL;
    epd_activity_guard_t guard;
    if (!epd_activity_work_enter_trusted(work, &guard)) { epd_activity_work_close(work); return NULL; }
    stream_activity_t *stream = epd_app_alloc(sizeof(*stream), EPD_APP_PSRAM);
    if (!stream) {
        epd_activity_work_leave_trusted(&guard); epd_activity_work_close(work); return NULL;
    }
    stream->work = work; stream->guard = guard;
    return stream;
}
void audio_stream_memory_end(void *cookie)
{
    stream_activity_t *stream = cookie;
    epd_activity_work_leave_trusted(&stream->guard);
}
void audio_stream_memory_release(void *cookie)
{
    stream_activity_t *stream = cookie;
    epd_activity_work_t *work = stream->work;
    epd_app_free(stream);
    epd_activity_work_close(work);
}
rt_err_t audio_stream_memory_pause(void *cookie)
{
    stream_activity_t *stream = cookie;
    return stream && epd_activity_work_pause(stream->work) ? RT_EOK : -RT_EBUSY;
}
rt_err_t audio_stream_memory_resume(void *cookie)
{
    stream_activity_t *stream = cookie;
    return stream && epd_activity_work_resume(stream->work) ? RT_EOK : -RT_ENOMEM;
}
#endif
