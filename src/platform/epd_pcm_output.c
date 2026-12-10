#include <rtthread.h>
#include "epd_rt_context_port.h"

#ifdef AUDIO_USING_MANAGER
#include "epd_pcm_output.h"
#include "epd_audio_activity.h"
#include "epd_memory.h"
#include "epd_activity_work.h"
#include <sifli_resample.h>
#include <rtm.h>
#include <string.h>
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>
#include <rthw.h>
#endif

#ifndef SOFTWARE_TX_MIX_ENABLE
#define SOFTWARE_TX_MIX_ENABLE 0
#endif
#ifndef TWS_MIX_ENABLE
#define TWS_MIX_ENABLE 0
#endif
/* audio_server.c only resamples/mixes A2DP when both flags are enabled;
 * otherwise A2DP writes jump to put_raw expecting 44.1 kHz stereo PCM. */
#define SDK_A2DP_MIX_ENABLE (SOFTWARE_TX_MIX_ENABLE && TWS_MIX_ENABLE)

#define PCM_BLOCK_SAMPLES 512u
#define A2DP_RATE 44100u
#define PCM_CACHE_BYTES 8192u

struct epd_pcm_output
{
    audio_client_t client;
    epd_activity_work_t *memory_work;
#ifdef RT_USING_THREAD_MEM_CONTEXT
    rt_uint32_t callback_context;
#endif
    audio_type_t type;
    uint32_t rate;
    uint8_t channels;
    audio_server_callback_func callback;
    void *callback_data;
    volatile bool reopening;
    sifli_resample_t *resample;
    uint32_t input_bytes;
    uint32_t output_bytes;
    uint32_t output_offset;
    bool a2dp, convert_a2dp;
    bool controlled, wrote, draining_write;
    volatile bool suspended, lost;
    const void *pending_source;
    uint32_t pending_length;
    uint32_t drain_phase, silence_bytes, padding_bytes, settle_until;
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    rt_tick_t last_write_tick;
#endif
    int16_t pcm[PCM_BLOCK_SAMPLES * 2];
};

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
typedef struct
{
    uint32_t active;
    uint32_t opens;
    uint32_t closes;
    uint32_t writes;
    uint32_t bytes;
    uint32_t errs;
    uint32_t underrun;
    uint32_t underrun_raw;
    uint32_t half;
    uint32_t susp;
    uint32_t res;
    uint32_t closed;
    uint32_t max_gap_ms;
    uint32_t gap_gt50ms;
    uint32_t gap_gt100ms;
    uint32_t last_rate;
    uint32_t last_ch;
    uint32_t last_a2dp;
    uint32_t spk_ur_base;
} pcm_audio_stats_t;

static pcm_audio_stats_t pcm_audio_stats;

static void pcm_stats_on_callback(epd_pcm_output_t *output, audio_server_callback_cmt_t command)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (command == as_callback_cmd_cache_empty)
    {
        pcm_audio_stats.underrun_raw++;
        if (output && !output->draining_write && output->wrote && !output->reopening && !output->suspended)
            pcm_audio_stats.underrun++;
    }
    else if (command == as_callback_cmd_cache_half_empty) pcm_audio_stats.half++;
    else if (command == as_callback_cmd_suspended)
    {
        pcm_audio_stats.susp++;
        if (output) output->last_write_tick = 0;
    }
    else if (command == as_callback_cmd_resumed)
    {
        pcm_audio_stats.res++;
        if (output) output->last_write_tick = 0;
    }
    else if (command == as_callback_cmd_closed) pcm_audio_stats.closed++;
    rt_hw_interrupt_enable(level);
}

static void pcm_stats_on_write(epd_pcm_output_t *output, int result)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (result > 0)
    {
        pcm_audio_stats.writes++;
        pcm_audio_stats.bytes += (uint32_t)result;
        if (output && !output->draining_write)
        {
            rt_tick_t now = rt_tick_get();
            if (output->last_write_tick != 0)
            {
                uint32_t gap_ms = (uint32_t)(((uint64_t)(rt_tick_t)(now - output->last_write_tick) * 1000u) / RT_TICK_PER_SECOND);
                if (gap_ms > pcm_audio_stats.max_gap_ms) pcm_audio_stats.max_gap_ms = gap_ms;
                if (gap_ms >= 50u) pcm_audio_stats.gap_gt50ms++;
                if (gap_ms >= 100u) pcm_audio_stats.gap_gt100ms++;
            }
            output->last_write_tick = now;
        }
    }
    else if (result < 0)
    {
        pcm_audio_stats.errs++;
    }
    rt_hw_interrupt_enable(level);
}
#endif

static void cache_format(epd_pcm_output_t *output)
{
#if !SDK_A2DP_MIX_ENABLE
    audio_ioctl(output->client, AUDIO_IOCTL_SET_CACHE_SAMPLERATE,
        (void *)(uintptr_t)(output->convert_a2dp ? A2DP_RATE : output->rate));
    audio_ioctl(output->client, AUDIO_IOCTL_SET_CACHE_CH,
        (void *)(uintptr_t)(output->convert_a2dp ? 2 : 1));
#else
    (void)output;
#endif
}

static int client_callback(audio_server_callback_cmt_t command, void *data,
    uint32_t reserved)
{
    epd_pcm_output_t *output = data;
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    pcm_stats_on_callback(output, command);
#endif
    if (command == as_callback_cmd_suspended) output->suspended = true;
    if (command == as_callback_cmd_resumed) output->suspended = false;
    if (command == as_callback_cmd_closed) output->lost = true;
    if (output->reopening && (command == as_callback_cmd_opened ||
                             command == as_callback_cmd_closed)) return 0;
    if (!output->callback) return 0;
#ifdef RT_USING_THREAD_MEM_CONTEXT
    return audio_callback_context_invoke(output->callback_context, output->callback,
                                         command, output->callback_data, reserved);
#else
    return output->callback(command, output->callback_data, reserved);
#endif
}

static int open_client(epd_pcm_output_t *output)
{
    audio_parameter_t parameters = {0};
    bool a2dp = get_server_current_device() == AUDIO_DEVICE_A2DP_SINK;
    bool convert_a2dp = a2dp && !SDK_A2DP_MIX_ENABLE && audio_device_is_a2dp_sink();
    parameters.write_samplerate = convert_a2dp ? A2DP_RATE : output->rate;
    parameters.write_bits_per_sample = 16;
    parameters.write_channnel_num = convert_a2dp ? 2 : (a2dp ? output->channels : 1);
    uint32_t cache_bytes = output->controlled ? 2048u : PCM_CACHE_BYTES;
    if (!output->controlled && output->type == AUDIO_TYPE_LOCAL_MUSIC)
    {
        /* Target ~800 ms cushion on both mono speaker and stereo A2DP; in SOFTWARE_TX_MIX_ENABLE
         * audio_server scales by 96000/rate. Stereo A2DP consumes twice as many bytes/sec. */
        uint32_t music_cache = a2dp ? ((output->rate * 3u) / 2u) : ((output->rate * 3u) / 4u);
        uint32_t max_cache = a2dp ? 73728u : 36864u;
        if (music_cache < PCM_CACHE_BYTES) music_cache = PCM_CACHE_BYTES;
        if (music_cache > max_cache) music_cache = max_cache;
        cache_bytes = music_cache;
    }
    parameters.write_cache_size = cache_bytes;
    output->client = output->controlled ?
        audio_open2(output->type, AUDIO_TX, &parameters, client_callback, output,
                    a2dp ? AUDIO_DEVICE_A2DP_SINK : AUDIO_DEVICE_SPEAKER) :
        audio_open(output->type, AUDIO_TX, &parameters, client_callback, output);
    if (!output->client) return -2;
    output->a2dp = a2dp;
    output->convert_a2dp = convert_a2dp;
    cache_format(output);
    return 0;
}

static epd_pcm_output_t *create_output(audio_type_t type, uint32_t rate,
    uint8_t channels, audio_server_callback_func callback, void *data, bool controlled)
{
    if ((unsigned)type >= AUDIO_TYPE_NUMBER || rate < 8000 || rate > 48000 ||
        (channels != 1u && channels != 2u))
        return NULL;
#ifdef RT_USING_THREAD_MEM_CONTEXT
    rt_uint32_t callback_context = 0;
    if (callback && audio_callback_context_capture(&callback_context) != RT_EOK) return NULL;
#endif
    size_t psram_credit = (!controlled && type == AUDIO_TYPE_LOCAL_MUSIC) ? (192u * 1024u) : (32u * 1024u);
    epd_activity_work_t *work = epd_activity_work_open(psram_credit, 4096u);
    if (!work) goto release_callback;
    epd_activity_guard_t guard;
    if (!epd_activity_work_enter(work, &guard)) {
        epd_activity_work_close(work); goto release_callback;
    }
    epd_pcm_output_t *output = epd_app_alloc(sizeof(*output), EPD_APP_PSRAM);
    if (!output) {
        epd_activity_work_leave(&guard); epd_activity_work_close(work); goto release_callback;
    }
    memset(output, 0, sizeof(*output));
    output->memory_work = work;
#ifdef RT_USING_THREAD_MEM_CONTEXT
    output->callback_context = callback_context;
#endif
    output->rate = rate;
    output->channels = channels;
    output->type = type;
    output->callback = callback;
    output->callback_data = data;
    output->controlled = controlled;
    if (open_client(output) != 0)
    {
        epd_app_free(output);
        epd_activity_work_leave(&guard); epd_activity_work_close(work);
        goto release_callback;
    }
    epd_activity_work_leave(&guard);
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        pcm_audio_stats.active++;
        pcm_audio_stats.opens++;
        pcm_audio_stats.last_rate = output->rate;
        pcm_audio_stats.last_ch = output->channels;
        pcm_audio_stats.last_a2dp = output->a2dp ? 1u : 0u;
        rt_hw_interrupt_enable(level);
    }
#endif
    return output;
release_callback:
#ifdef RT_USING_THREAD_MEM_CONTEXT
    if (callback) audio_callback_context_release(callback_context);
#endif
    return NULL;
}

epd_pcm_output_t *epd_pcm_output_open(audio_type_t type, uint32_t rate,
    audio_server_callback_func callback, void *data)
{ return create_output(type, rate, 1u, callback, data, false); }

epd_pcm_output_t *epd_pcm_output_open_channels(audio_type_t type, uint32_t rate,
    uint8_t channels, audio_server_callback_func callback, void *data)
{ return create_output(type, rate, channels, callback, data, false); }

epd_pcm_output_t *epd_pcm_output_open_controlled(audio_type_t type, uint32_t rate,
    audio_server_callback_func callback, void *data)
{ return create_output(type, rate, 1u, callback, data, true); }

bool epd_pcm_output_route_changed(epd_pcm_output_t *output)
{ return output && output->a2dp != (get_server_current_device() == AUDIO_DEVICE_A2DP_SINK); }

static bool route_lost(epd_pcm_output_t *output)
{
    return output->lost || output->suspended || get_server_current_device() !=
        (output->a2dp ? AUDIO_DEVICE_A2DP_SINK : AUDIO_DEVICE_SPEAKER);
}

static void record_drain_padding(epd_pcm_output_t *output, const void *pcm,
    uint32_t bytes, uint32_t out_scale)
{
    if (!output->draining_write) return;
    const uint8_t *data = pcm;
    uint32_t end = bytes;
    /* Resampling the first silence block can retain the last source sample.
     * Count only its zero suffix, using PCM that audio_write cannot mutate. */
    while (end && !data[end - 1]) --end;
    if (end) output->padding_bytes = 0;
    output->padding_bytes += (bytes - end) * out_scale;
}

static int write_output(epd_pcm_output_t *output, const void *pcm_in,
    uint32_t bytes)
{
    if (!output || !output->client || !pcm_in || !bytes) return -2;
    uint32_t frame_bytes = (uint32_t)output->channels * sizeof(int16_t);
    if (bytes % frame_bytes) return -2;
    if (output->controlled)
    {
        if (route_lost(output)) return -4;
        if (output->pending_source && (pcm_in != output->pending_source || bytes != output->pending_length))
            return -2;
        if (!output->draining_write && output->drain_phase && output->drain_phase != 4) return -2;
        if (!output->draining_write && !output->pending_source && epd_pcm_output_route_changed(output)) return -3;
        if (!output->draining_write) output->drain_phase = 0;
    }
    bool a2dp = get_server_current_device() == AUDIO_DEVICE_A2DP_SINK;
    bool convert_a2dp = a2dp && !SDK_A2DP_MIX_ENABLE && audio_device_is_a2dp_sink();
    if (output->controlled) convert_a2dp = output->convert_a2dp;
    else if (a2dp != output->a2dp || convert_a2dp != output->convert_a2dp)
    {
        /* Reopening discards queued PCM in the previous route's format. */
        output->reopening = true;
        int result = audio_close(output->client);
        if (result == 0)
        {
            output->client = NULL;
            sifli_resample_close(output->resample);
            output->resample = NULL;
            output->input_bytes = output->output_bytes = output->output_offset = 0;
            result = open_client(output);
        }
        output->reopening = false;
        if (result != 0) return -2;
        convert_a2dp = output->convert_a2dp;
    }
    if (output->controlled)
    {
        output->pending_source = pcm_in;
        output->pending_length = bytes;
    }
    if (!convert_a2dp)
    {
        if (!output->a2dp && output->channels == 2u)
        {
            /* Downmix stereo to mono for the board's single speaker with symmetric rounding. */
            uint32_t frames = bytes / 4u;
            if (frames > PCM_BLOCK_SAMPLES) frames = PCM_BLOCK_SAMPLES;
            for (uint32_t i = 0; i < frames; ++i)
            {
                int16_t lr[2];
                memcpy(lr, (const uint8_t *)pcm_in + i * 4u, sizeof(lr));
                int32_t sum = (int32_t)lr[0] + (int32_t)lr[1];
                output->pcm[i] = (int16_t)(sum >= 0 ? (sum + 1) / 2 : (sum - 1) / 2);
            }
            uint32_t out_bytes = frames * sizeof(int16_t);
            int written = audio_write(output->client, (uint8_t *)output->pcm, out_bytes);
            if (written > 0)
            {
                if ((uint32_t)written > out_bytes || (written % 2)) return -2;
                if (output->draining_write) output->padding_bytes += (uint32_t)written;
                output->wrote = true;
                output->pending_source = NULL;
                return (int)((uint32_t)written * 2u);
            }
            return written;
        }
        uint32_t max_bytes = PCM_BLOCK_SAMPLES * frame_bytes;
        if (bytes > max_bytes) bytes = max_bytes;
        memcpy(output->pcm, pcm_in, bytes);
        int written = audio_write(output->client, (uint8_t *)output->pcm, bytes);
        if (written > 0)
        {
            if ((uint32_t)written > bytes || ((uint32_t)written % frame_bytes)) return -2;
            record_drain_padding(output, pcm_in, (uint32_t)written, 1u);
            output->wrote = true;
            output->pending_source = NULL;
        }
        return written;
    }

    /* Direct 44.1 kHz A2DP fast path: no resampling needed. */
    if (output->rate == A2DP_RATE)
    {
        if (output->channels == 2u)
        {
            uint32_t max_bytes = PCM_BLOCK_SAMPLES * 4u;
            if (bytes > max_bytes) bytes = max_bytes;
            memcpy(output->pcm, pcm_in, bytes);
            int written = audio_write(output->client, (uint8_t *)output->pcm, bytes);
            if (written > 0)
            {
                if ((uint32_t)written > bytes || (written % 4)) return -2;
                record_drain_padding(output, pcm_in, (uint32_t)written, 1u);
                output->wrote = true;
                output->pending_source = NULL;
            }
            return written;
        }
        uint32_t frames = bytes / sizeof(int16_t);
        if (frames > PCM_BLOCK_SAMPLES) frames = PCM_BLOCK_SAMPLES;
        for (uint32_t i = 0; i < frames; ++i)
        {
            int16_t sample;
            memcpy(&sample, (const uint8_t *)pcm_in + i * sizeof(sample), sizeof(sample));
            output->pcm[i * 2u] = output->pcm[i * 2u + 1u] = sample;
        }
        uint32_t out_bytes = frames * 4u;
        int written = audio_write(output->client, (uint8_t *)output->pcm, out_bytes);
        if (written > 0)
        {
            if ((uint32_t)written > out_bytes || (written % 4)) return -2;
            uint32_t accepted = (uint32_t)written / 2u;
            record_drain_padding(output, pcm_in, accepted, 2u);
            output->wrote = true;
            output->pending_source = NULL;
            return (int)accepted;
        }
        return written;
    }

    if (!output->input_bytes)
    {
        if (!output->resample)
        {
            output->resample = sifli_resample_open(output->channels, output->rate, A2DP_RATE);
            if (!output->resample) return -2;
        }
        /* Leave room for polyphase FIR fractional frame rounding across block boundaries. */
        uint32_t max_frames = (uint32_t)(((uint64_t)(PCM_BLOCK_SAMPLES - 4u) * output->rate) / A2DP_RATE);
        if (max_frames == 0u) max_frames = 1u;
        if (max_frames > PCM_BLOCK_SAMPLES) max_frames = PCM_BLOCK_SAMPLES;
        uint32_t frames = bytes / frame_bytes;
        if (frames > max_frames) frames = max_frames;
        output->input_bytes = frames * frame_bytes;
        memcpy(output->pcm, pcm_in, output->input_bytes);
        uint32_t res_bytes = sifli_resample_process(output->resample, output->pcm,
            output->input_bytes, 0);
        output->output_bytes = (output->channels == 1u) ? (res_bytes * 2u) : res_bytes;
        output->output_offset = 0;
    }
    if (bytes < output->input_bytes) return -2;
    if (output->output_bytes)
    {
        if (output->output_bytes > sizeof(output->pcm)) return -2;
        uint32_t remaining = output->output_bytes - output->output_offset;
        if (output->channels == 1u)
        {
            uint32_t frames = remaining / 4u;
            const int16_t *src_mono = sifli_resample_get_output(output->resample) +
                                      (output->output_offset / 4u);
            for (uint32_t i = 0; i < frames; ++i)
                output->pcm[i * 2u] = output->pcm[i * 2u + 1u] = src_mono[i];
        }
        else
        {
            memcpy(output->pcm,
                (const uint8_t *)sifli_resample_get_output(output->resample) + output->output_offset,
                remaining);
        }
        /* audio_write may modify its buffer; retain the unscaled conversion. */
        int written = audio_write(output->client, (uint8_t *)output->pcm, remaining);
        if (written <= 0) return written;
        if ((uint32_t)written > remaining || (written % 4)) return -2;
        if (output->channels == 1u)
        {
            const uint8_t *src_mono = (const uint8_t *)(sifli_resample_get_output(output->resample) +
                                      (output->output_offset / 4u));
            record_drain_padding(output, src_mono, (uint32_t)written / 2u, 2u);
        }
        else
        {
            record_drain_padding(output,
                (const uint8_t *)sifli_resample_get_output(output->resample) + output->output_offset,
                (uint32_t)written, 1u);
        }
        output->output_offset += (uint32_t)written;
        output->wrote = true;
        if (output->output_offset != output->output_bytes) return 0;
    }
    int accepted = (int)output->input_bytes;
    output->input_bytes = output->output_bytes = output->output_offset = 0;
    output->pending_source = NULL;
    output->wrote = true;
    return accepted;
}

int epd_pcm_output_write(epd_pcm_output_t *output, const void *pcm, uint32_t bytes)
{
    if (!output) return -2;
    epd_activity_guard_t guard;
    if (!epd_activity_work_enter(output->memory_work, &guard)) return -4;
    int result = write_output(output, pcm, bytes);
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    pcm_stats_on_write(output, result);
#endif
    epd_activity_work_leave(&guard);
    return result;
}

int epd_pcm_output_drain_step(epd_pcm_output_t *output, uint32_t now_ms)
{
    static const int16_t silence[PCM_BLOCK_SAMPLES] = {0};
    if (!output || !output->client || !output->controlled) return -2;
    if (route_lost(output)) return -4;
    if (!output->drain_phase && (output->pending_source || output->input_bytes)) return -2;
    if (output->drain_phase == 4 || !output->wrote) return 1;
    if (!output->drain_phase)
    {
        if (output->pending_source || output->input_bytes) return -2;
        output->silence_bytes = ((output->rate * EPD_PCM_TAIL_SILENCE_MS + 999u) / 1000u) *
                                (uint32_t)output->channels * sizeof(int16_t);
        output->padding_bytes = 0;
        output->drain_phase = 1;
    }
    if (output->drain_phase == 1)
    {
        uint32_t bytes = output->silence_bytes;
        if (bytes > sizeof(silence)) bytes = sizeof(silence);
        if (bytes)
        {
            output->draining_write = true;
            int n = epd_pcm_output_write(output, silence, bytes);
            output->draining_write = false;
            if (n < 0) return n == -1 ? -4 : n;
            output->silence_bytes -= (uint32_t)n;
        }
        if (output->silence_bytes) return 0;
        output->drain_phase = 2;
    }
    if (output->drain_phase == 2)
    {
#if SOFTWARE_TX_MIX_ENABLE
        uint32_t cached_ms = 0;
        if (audio_ioctl(output->client, AUDIO_IOCTL_FLUSH_TIME_MS, &cached_ms) != 0) return -4;
        output->settle_until = now_ms + cached_ms +
            (output->a2dp ? EPD_PCM_A2DP_PIPELINE_MS : EPD_PCM_SPEAKER_PIPELINE_MS);
#else
        uint32_t cached = 0;
        if (audio_ioctl(output->client, AUDIO_IOCTL_BYTES_IN_CACHE, &cached) != 0) return -4;
        /* SDK consumers leave sub-block tails queued. FIFO ordering proves all
         * source PCM has left the cache once only appended silence remains. */
        if (cached > output->padding_bytes) return 0;
        uint32_t bytes_per_second = output->convert_a2dp ? A2DP_RATE * 4u :
            output->rate * (output->a2dp ? (uint32_t)output->channels * 2u : 2u);
        output->settle_until = now_ms + (cached * 1000u + bytes_per_second - 1u) / bytes_per_second +
            (output->a2dp ? EPD_PCM_A2DP_PIPELINE_MS : EPD_PCM_SPEAKER_PIPELINE_MS);
#endif
        audio_server_set_speaker_tx_draining();
        output->drain_phase = 3;
    }
    if ((int32_t)(now_ms - output->settle_until) < 0) return 0;
    output->drain_phase = 4;
    return 1;
}

uint32_t epd_pcm_output_cached_ms(epd_pcm_output_t *output)
{
    uint32_t milliseconds = 0;
    if (!output || !output->client) return 0;
    audio_ioctl(output->client, AUDIO_IOCTL_FLUSH_TIME_MS, &milliseconds);
    return milliseconds;
}

void epd_pcm_output_set_draining(epd_pcm_output_t *output)
{
    if (!output || !output->client || output->a2dp) return;
    audio_server_set_speaker_tx_draining();
}

int epd_pcm_output_close(epd_pcm_output_t *output)
{
    if (!output) return 0;
    int result = output->client ? audio_close(output->client) : 0;
    if (result != 0) return result;
    sifli_resample_close(output->resample);
#ifdef RT_USING_THREAD_MEM_CONTEXT
    if (output->callback) audio_callback_context_release(output->callback_context);
#endif
    epd_activity_work_t *work = output->memory_work;
    epd_app_free(output);
    epd_activity_work_close(work);
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        if (pcm_audio_stats.active > 0u) pcm_audio_stats.active--;
        pcm_audio_stats.closes++;
        rt_hw_interrupt_enable(level);
    }
#endif
    return 0;
}

bool epd_audio_is_active(void)
{
    return audio_server_is_tx_active();
}

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static void epd_audio_stats(int argc, char **argv)
{
    uint32_t cur_spk_ur = audio_server_get_speaker_tx_empty_total();
    rt_base_t level = rt_hw_interrupt_disable();
    pcm_audio_stats_t s = pcm_audio_stats;
    uint32_t spk_ur = cur_spk_ur - s.spk_ur_base;
    if (argc >= 2 && !strcmp(argv[1], "reset"))
    {
        uint32_t active = pcm_audio_stats.active;
        uint32_t rate = pcm_audio_stats.last_rate;
        uint32_t ch = pcm_audio_stats.last_ch;
        uint32_t a2dp = pcm_audio_stats.last_a2dp;
        memset(&pcm_audio_stats, 0, sizeof(pcm_audio_stats));
        pcm_audio_stats.active = active;
        pcm_audio_stats.last_rate = rate;
        pcm_audio_stats.last_ch = ch;
        pcm_audio_stats.last_a2dp = a2dp;
        pcm_audio_stats.spk_ur_base = cur_spk_ur;
    }
    rt_hw_interrupt_enable(level);
    rt_kprintf("epd_audio_stats active=%lu opens=%lu closes=%lu writes=%lu bytes=%lu errs=%lu underrun=%lu underrun_raw=%lu half=%lu susp=%lu res=%lu closed=%lu max_gap_ms=%lu gap50=%lu gap100=%lu rate=%lu ch=%lu a2dp=%lu spk_ur=%lu\n",
               (unsigned long)s.active, (unsigned long)s.opens, (unsigned long)s.closes,
               (unsigned long)s.writes, (unsigned long)s.bytes, (unsigned long)s.errs,
               (unsigned long)s.underrun, (unsigned long)s.underrun_raw,
               (unsigned long)s.half, (unsigned long)s.susp, (unsigned long)s.res,
               (unsigned long)s.closed, (unsigned long)s.max_gap_ms,
               (unsigned long)s.gap_gt50ms, (unsigned long)s.gap_gt100ms,
               (unsigned long)s.last_rate, (unsigned long)s.last_ch, (unsigned long)s.last_a2dp,
               (unsigned long)spk_ur);
}
MSH_CMD_EXPORT(epd_audio_stats, show or reset PCM audio underrun and gap statistics);
#endif

RTM_EXPORT(epd_pcm_output_open);
RTM_EXPORT(epd_pcm_output_open_channels);
RTM_EXPORT(epd_pcm_output_write);
RTM_EXPORT(epd_pcm_output_cached_ms);
RTM_EXPORT(epd_pcm_output_set_draining);
RTM_EXPORT(epd_pcm_output_close);
RTM_EXPORT(epd_audio_is_active);
#else
#include "epd_pcm_output.h"
bool epd_audio_is_active(void) { return false; }
#endif
