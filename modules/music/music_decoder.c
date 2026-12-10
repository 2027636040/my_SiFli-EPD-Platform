#include "music_decoder.h"

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <dfs_posix.h>
#include <rtthread.h>
#include "epd_memory.h"
#include <audio_server.h>
#include <FLAC/stream_decoder.h>
#include "epd_pcm_output.h"
#include "music_resample.h"

enum {
    EVENT_SUSPEND = 1u << 1,
    EVENT_RESUME = 1u << 2
};

#define FLAC_IO_BUF_BYTES (128u * 1024u)
#define FLAC_IO_READ_CHUNK (32u * 1024u)

struct music_decoder {
    music_backend_wake_fn wake;
    void *wake_userdata;
    music_backend_snapshot_t snapshot;
    char *filename;
    FLAC__StreamDecoder *decoder;
    int file_fd;
    bool file_eof;
    bool io_eof;
    uint64_t file_bytes;
    uint8_t *io_buf;
    size_t io_cap;
    uint64_t io_offset;
    size_t io_pos;
    size_t io_len;
    epd_pcm_output_t *output;
    int16_t *pcm;
    size_t pcm_capacity;
    size_t pcm_bytes;
    size_t pcm_offset;
    uint64_t total_samples;
    uint64_t base_sample;
    uint64_t resume_sample;
    unsigned max_blocksize;
    uint32_t output_rate;
    music_resample_t resample[2];
    bool metadata_seen;
    bool eof;
    bool draining;
    bool suspended;
    rt_tick_t drain_start, drain_ticks;
    uint32_t tail_bytes;
    bool resume_seek;
    bool accepting_callbacks;
    bool cancelled;
    unsigned events;
};

static bool cancelled(music_decoder_t *b)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool value = b->cancelled;
    rt_hw_interrupt_enable(level);
    return value;
}

static void wake_service(music_decoder_t *b)
{
    if (b->wake) b->wake(b->wake_userdata);
}

static int fail(music_decoder_t *b, music_backend_error_t error, int detail)
{
    if (b->snapshot.state != MUSIC_BACKEND_ERROR) {
        b->snapshot.error = error;
        b->snapshot.error_detail = detail;
        b->snapshot.state = MUSIC_BACKEND_ERROR;
        wake_service(b);
    }
    return -(int)b->snapshot.error;
}

static bool supported_rate(uint32_t rate)
{
    static const uint32_t rates[] = {
        8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 96000
    };
    size_t i;
    for (i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i)
        if (rates[i] == rate) return true;
    return false;
}

static uint64_t samples_to_ms(uint64_t samples, uint32_t rate)
{
    return samples / rate * 1000 + samples % rate * 1000 / rate;
}

static bool pcm_size(size_t frames, unsigned channels, size_t *bytes)
{
    if (!channels || channels > 2u) return false;
    size_t frame_bytes = (size_t)channels * sizeof(int16_t);
    if (frames > SIZE_MAX / frame_bytes) return false;
    *bytes = frames * frame_bytes;
    return true;
}

/* Audio Manager callbacks wake the worker; only the worker touches files,
 * decoders and output buffers. */
static int audio_callback(audio_server_callback_cmt_t command, void *userdata,
                          uint32_t reserved)
{
    music_decoder_t *b = userdata;
    (void)reserved;
    rt_base_t level = rt_hw_interrupt_disable();
    bool accepted = b->accepting_callbacks && !b->cancelled;
    if (accepted) {
        switch (command) {
        case as_callback_cmd_suspended:
            b->events = (b->events & ~EVENT_RESUME) | EVENT_SUSPEND;
            break;
        case as_callback_cmd_resumed:
            b->events = (b->events & ~EVENT_SUSPEND) | EVENT_RESUME;
            break;
        default: break;
        }
    }
    rt_hw_interrupt_enable(level);
    if (accepted) wake_service(b);
    return 0;
}

static void callback_gate(music_decoder_t *b, bool accepting)
{
    rt_base_t level = rt_hw_interrupt_disable();
    b->accepting_callbacks = accepting;
    b->events = 0;
    rt_hw_interrupt_enable(level);
}

static void update_state(music_decoder_t *b)
{
    if (b->snapshot.state == MUSIC_BACKEND_ERROR ||
        b->snapshot.state == MUSIC_BACKEND_ENDED ||
        b->snapshot.state == MUSIC_BACKEND_IDLE) return;
    if (!b->snapshot.want_play) {
        if (b->snapshot.state != MUSIC_BACKEND_PREPARED)
            b->snapshot.state = MUSIC_BACKEND_PAUSED;
    } else if (b->suspended) b->snapshot.state = MUSIC_BACKEND_SUSPENDED;
    else if (b->draining) b->snapshot.state = MUSIC_BACKEND_DRAINING;
    else b->snapshot.state = MUSIC_BACKEND_PLAYING;
}

static int consume_events(music_decoder_t *b)
{
    unsigned events;
    rt_base_t level = rt_hw_interrupt_disable();
    events = b->events;
    b->events = 0;
    rt_hw_interrupt_enable(level);
    if (cancelled(b)) return fail(b, MUSIC_BACKEND_CANCELLED, 0);
    if (b->snapshot.state == MUSIC_BACKEND_ERROR) return -(int)b->snapshot.error;
    if (b->snapshot.state == MUSIC_BACKEND_ENDED) return 0;
    if (events & EVENT_SUSPEND) b->suspended = true;
    if (events & EVENT_RESUME) {
        b->suspended = false;
        if (b->draining && b->output) {
            b->drain_start = rt_tick_get();
            b->drain_ticks = rt_tick_from_millisecond(
                epd_pcm_output_cached_ms(b->output) + 20);
        }
    }
    update_state(b);
    return 0;
}

static FLAC__StreamDecoderReadStatus flac_read(const FLAC__StreamDecoder *decoder,
    FLAC__byte buffer[], size_t *bytes, void *userdata)
{
    music_decoder_t *b = userdata;
    ssize_t count;
    (void)decoder;
    if (!*bytes || cancelled(b)) return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
    if (*bytes > INT_MAX) *bytes = INT_MAX;
    if (!b->io_buf) {
        count = read(b->file_fd, buffer, *bytes);
        if (count < 0) {
            fail(b, MUSIC_BACKEND_IO, errno);
            return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
        }
        *bytes = (size_t)count;
        b->file_eof = count == 0;
        if (cancelled(b)) return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
        return count ? FLAC__STREAM_DECODER_READ_STATUS_CONTINUE :
                       FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
    }
    size_t want = *bytes;
    size_t copied = 0;
    while (copied < want) {
        if (b->io_pos < b->io_len) {
            size_t avail = b->io_len - b->io_pos;
            size_t take = want - copied;
            if (take > avail) take = avail;
            memcpy(buffer + copied, b->io_buf + b->io_pos, take);
            b->io_pos += take;
            copied += take;
            continue;
        }
        if (copied > 0) break;
        if (b->io_eof) {
            b->file_eof = true;
            *bytes = 0;
            return FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
        }
        b->io_offset += (uint64_t)b->io_len;
        b->io_pos = b->io_len = 0;
        size_t req = b->io_cap > FLAC_IO_READ_CHUNK ? FLAC_IO_READ_CHUNK : b->io_cap;
        count = read(b->file_fd, b->io_buf, req);
        if (count < 0) {
            fail(b, MUSIC_BACKEND_IO, errno);
            return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
        }
        if (count == 0) {
            b->io_eof = true;
            b->file_eof = true;
            *bytes = 0;
            return FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
        }
        b->io_len = (size_t)count;
        if (cancelled(b)) return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
    }
    *bytes = copied;
    b->file_eof = false;
    return FLAC__STREAM_DECODER_READ_STATUS_CONTINUE;
}

/* Opportunistically fill the already-allocated 128 KB PSRAM read-ahead buffer
 * while the audio output ring buffer is full, insulating playback from brief
 * TF card FTL/contention stalls without adding PSRAM footprint. */
static void flac_prefetch(music_decoder_t *b)
{
    if (!b || !b->io_buf || b->io_eof || b->eof || cancelled(b)) return;
    size_t avail = b->io_len - b->io_pos;
    if (b->io_cap < FLAC_IO_READ_CHUNK || avail > b->io_cap - FLAC_IO_READ_CHUNK) return;
    if (b->io_pos > 0) {
        if (avail > 0) memmove(b->io_buf, b->io_buf + b->io_pos, avail);
        b->io_offset += (uint64_t)b->io_pos;
        b->io_pos = 0;
        b->io_len = avail;
    }
    size_t room = b->io_cap - b->io_len;
    size_t req = room > FLAC_IO_READ_CHUNK ? FLAC_IO_READ_CHUNK : room;
    ssize_t count = read(b->file_fd, b->io_buf + b->io_len, req);
    if (count > 0) b->io_len += (size_t)count;
    else if (count == 0) b->io_eof = true;
}

static FLAC__StreamDecoderSeekStatus flac_file_seek(const FLAC__StreamDecoder *decoder,
    FLAC__uint64 offset, void *userdata)
{
    music_decoder_t *b = userdata;
    off_t target = (off_t)offset;
    (void)decoder;
    if (cancelled(b)) return FLAC__STREAM_DECODER_SEEK_STATUS_ERROR;
    if (target < 0 || (uint64_t)target != offset || offset > b->file_bytes) {
        fail(b, MUSIC_BACKEND_SEEK, EOVERFLOW);
        return FLAC__STREAM_DECODER_SEEK_STATUS_ERROR;
    }
    if (b->io_buf && offset >= b->io_offset && offset <= b->io_offset + (uint64_t)b->io_len) {
        b->io_pos = (size_t)(offset - b->io_offset);
        b->file_eof = false;
        return FLAC__STREAM_DECODER_SEEK_STATUS_OK;
    }
    if (lseek(b->file_fd, target, SEEK_SET) != target) {
        fail(b, MUSIC_BACKEND_IO, errno);
        return FLAC__STREAM_DECODER_SEEK_STATUS_ERROR;
    }
    b->io_offset = offset;
    b->io_pos = b->io_len = 0;
    b->io_eof = false;
    b->file_eof = false;
    return FLAC__STREAM_DECODER_SEEK_STATUS_OK;
}

static FLAC__StreamDecoderTellStatus flac_tell(const FLAC__StreamDecoder *decoder,
    FLAC__uint64 *offset, void *userdata)
{
    music_decoder_t *b = userdata;
    off_t position;
    (void)decoder;
    if (cancelled(b)) return FLAC__STREAM_DECODER_TELL_STATUS_ERROR;
    if (b->io_buf) {
        *offset = b->io_offset + (uint64_t)b->io_pos;
        return FLAC__STREAM_DECODER_TELL_STATUS_OK;
    }
    position = lseek(b->file_fd, 0, SEEK_CUR);
    if (position < 0) {
        fail(b, MUSIC_BACKEND_IO, errno);
        return FLAC__STREAM_DECODER_TELL_STATUS_ERROR;
    }
    *offset = (uint64_t)position;
    return FLAC__STREAM_DECODER_TELL_STATUS_OK;
}

static FLAC__StreamDecoderLengthStatus flac_length(const FLAC__StreamDecoder *decoder,
    FLAC__uint64 *length, void *userdata)
{
    music_decoder_t *b = userdata;
    (void)decoder;
    if (cancelled(b)) return FLAC__STREAM_DECODER_LENGTH_STATUS_ERROR;
    *length = b->file_bytes;
    return FLAC__STREAM_DECODER_LENGTH_STATUS_OK;
}

static FLAC__bool flac_eof(const FLAC__StreamDecoder *decoder, void *userdata)
{
    (void)decoder;
    return ((music_decoder_t *)userdata)->file_eof;
}

/* Quantize one channel to signed 16-bit PCM, rounding ties away from zero and clamping.
 * The wide intermediate also handles the positive 24-bit full-scale round-up. */
static int16_t quantize_sample(FLAC__int32 sample, unsigned bits)
{
    int64_t value = sample;
    if (bits == 24) {
        value = value < 0 ? -((-value + 128) / 256) : (value + 128) / 256;
    }
    if (value > INT16_MAX) value = INT16_MAX;
    if (value < INT16_MIN) value = INT16_MIN;
    return (int16_t)value;
}

static FLAC__StreamDecoderWriteStatus flac_write(const FLAC__StreamDecoder *decoder,
    const FLAC__Frame *frame, const FLAC__int32 *const input[], void *userdata)
{
    music_decoder_t *b = userdata;
    size_t bytes;
    size_t frame_bytes;
    unsigned i;
    (void)decoder;
    if (cancelled(b)) return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    if (!b->metadata_seen || !frame->header.blocksize ||
        frame->header.blocksize > b->max_blocksize ||
        frame->header.sample_rate != b->snapshot.sample_rate ||
        frame->header.channels != b->snapshot.channels ||
        frame->header.bits_per_sample != b->snapshot.bits_per_sample ||
        b->pcm_offset != b->pcm_bytes) {
        fail(b, MUSIC_BACKEND_DECODE, 0);
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    }
    frame_bytes = (size_t)frame->header.channels * sizeof(int16_t);
    if (!pcm_size(frame->header.blocksize, frame->header.channels, &bytes)) {
        fail(b, MUSIC_BACKEND_NO_MEMORY, EOVERFLOW);
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    }
    if (bytes > b->pcm_capacity) {
        int16_t *pcm = epd_app_realloc(b->pcm, bytes, EPD_APP_PSRAM);
        if (!pcm) {
            fail(b, MUSIC_BACKEND_NO_MEMORY, 0);
            return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
        }
        b->pcm = pcm;
        b->pcm_capacity = bytes;
    }
    if (frame->header.channels == 2) {
        for (i = 0; i < frame->header.blocksize; ++i) {
            b->pcm[i * 2] = quantize_sample(input[0][i], frame->header.bits_per_sample);
            b->pcm[i * 2 + 1] = quantize_sample(input[1][i], frame->header.bits_per_sample);
        }
    } else {
        for (i = 0; i < frame->header.blocksize; ++i)
            b->pcm[i] = quantize_sample(input[0][i], frame->header.bits_per_sample);
    }
    b->pcm_offset = 0;
    if (b->snapshot.sample_rate == 96000) {
        size_t out_frames = frame->header.channels == 2 ?
            music_resample_by2_stereo(b->resample, b->pcm, frame->header.blocksize) :
            music_resample_by2(&b->resample[0], b->pcm, frame->header.blocksize);
        b->pcm_bytes = out_frames * frame_bytes;
    } else {
        b->pcm_bytes = bytes;
    }
    b->snapshot.decoded_samples += frame->header.blocksize;
    b->snapshot.pending_samples = b->snapshot.decoded_samples - b->snapshot.submitted_samples;
    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

static void flac_metadata(const FLAC__StreamDecoder *decoder,
    const FLAC__StreamMetadata *metadata, void *userdata)
{
    music_decoder_t *b = userdata;
    const FLAC__StreamMetadata_StreamInfo *info;
    (void)decoder;
    if (metadata->type != FLAC__METADATA_TYPE_STREAMINFO) return;
    info = &metadata->data.stream_info;
    if (!supported_rate(info->sample_rate) ||
        (info->channels != 1 && info->channels != 2) ||
        (info->bits_per_sample != 16 && info->bits_per_sample != 24) ||
        !info->max_blocksize || info->min_blocksize > info->max_blocksize) {
        fail(b, MUSIC_BACKEND_UNSUPPORTED, 0);
        return;
    }
    b->snapshot.sample_rate = info->sample_rate;
    b->output_rate = info->sample_rate == 96000 ? 48000 : info->sample_rate;
    b->snapshot.channels = (uint8_t)info->channels;
    b->snapshot.bits_per_sample = (uint8_t)info->bits_per_sample;
    b->total_samples = info->total_samples;
    b->max_blocksize = info->max_blocksize;
    b->snapshot.duration_known = info->total_samples != 0;
    b->snapshot.duration_ms = samples_to_ms(info->total_samples, info->sample_rate);
    b->metadata_seen = true;
}

static void flac_error(const FLAC__StreamDecoder *decoder,
    FLAC__StreamDecoderErrorStatus error, void *userdata)
{
    (void)decoder;
    fail(userdata, MUSIC_BACKEND_DECODE, (int)error);
}

static int close_output(music_decoder_t *b)
{
    int rc = 0;
    callback_gate(b, false);
    if (b->output) {
        rc = epd_pcm_output_close(b->output);
        if (rc == 0) b->output = NULL;
    }
    b->draining = false;
    b->tail_bytes = 0;
    b->drain_ticks = 0;
    b->suspended = false;
    return rc ? fail(b, MUSIC_BACKEND_OUTPUT, rc) : 0;
}

static int open_output(music_decoder_t *b)
{
    callback_gate(b, true);
    b->output = epd_pcm_output_open_channels(AUDIO_TYPE_LOCAL_MUSIC, b->output_rate,
                                             b->snapshot.channels, audio_callback, b);
    if (!b->output) {
        callback_gate(b, false);
        return fail(b, MUSIC_BACKEND_OUTPUT, 0);
    }
    return consume_events(b);
}

static int update_flac_position(music_decoder_t *b)
{
    uint32_t cached_ms = 0;
    uint64_t cached_samples;
    uint32_t frame_bytes;
    if (!b->output || b->snapshot.state == MUSIC_BACKEND_ENDED ||
        b->snapshot.state == MUSIC_BACKEND_ERROR) return 0;
    cached_ms = epd_pcm_output_cached_ms(b->output);
    frame_bytes = (uint32_t)b->snapshot.channels * sizeof(int16_t);
    uint32_t silence_ms = (uint32_t)((uint64_t)b->tail_bytes * 1000 /
                         ((uint64_t)b->output_rate * frame_bytes));
    cached_ms = cached_ms > silence_ms ? cached_ms - silence_ms : 0;
    cached_samples = (uint64_t)cached_ms * b->snapshot.sample_rate / 1000;
    if (cached_samples > b->snapshot.submitted_samples)
        cached_samples = b->snapshot.submitted_samples;
    /* Cache time remains in media units when the selected output resamples.
     * Hardware and remote-headset playback latency are not exposed here. */
    b->resume_sample = b->base_sample + b->snapshot.submitted_samples - cached_samples;
    b->snapshot.position_ms = samples_to_ms(b->resume_sample, b->snapshot.sample_rate);
    return 0;
}

static int seek_flac_samples(music_decoder_t *b, uint64_t sample)
{
    bool ok;
    if (close_output(b) < 0) return -(int)b->snapshot.error;
    b->pcm_bytes = b->pcm_offset = 0;
    b->snapshot.pending_samples = 0;
    b->snapshot.decoded_samples = b->snapshot.submitted_samples = 0;
    /* seek_absolute may deliver target PCM synchronously. */
    memset(b->resample, 0, sizeof(b->resample));
    b->eof = false;
    b->resume_seek = false;
    if (cancelled(b)) return fail(b, MUSIC_BACKEND_CANCELLED, 0);
    /* libFLAC rejects total_samples as a seek target. End is a valid prepared
     * media position and requires no target audio. */
    if (b->snapshot.duration_known && sample == b->total_samples) {
        b->eof = true;
        ok = true;
    } else {
        ok = FLAC__stream_decoder_seek_absolute(b->decoder, sample) != 0;
    }
    if (cancelled(b)) return fail(b, MUSIC_BACKEND_CANCELLED, 0);
    if (b->snapshot.state == MUSIC_BACKEND_ERROR) return -(int)b->snapshot.error;
    if (!ok) return fail(b, MUSIC_BACKEND_SEEK,
                         b->decoder ? (int)FLAC__stream_decoder_get_state(b->decoder) : 0);
    b->base_sample = b->resume_sample = sample;
    b->snapshot.position_ms = samples_to_ms(sample, b->snapshot.sample_rate);
    return 0;
}

music_decoder_t *music_decoder_create(music_backend_wake_fn wake, void *userdata)
{
    music_decoder_t *b = epd_app_alloc(sizeof(*b), EPD_APP_PSRAM);
    if (b) {
        memset(b, 0, sizeof(*b));
        b->file_fd = -1;
        b->wake = wake;
        b->wake_userdata = userdata;
    }
    return b;
}

void music_decoder_request_cancel(music_decoder_t *b)
{
    rt_base_t level;
    if (!b) return;
    level = rt_hw_interrupt_disable();
    b->cancelled = true;
    rt_hw_interrupt_enable(level);
    wake_service(b);
}

int music_decoder_close(music_decoder_t *b)
{
    uint64_t session;
    rt_base_t level;
    if (!b) return -MUSIC_BACKEND_INVALID;
    music_decoder_request_cancel(b);
    callback_gate(b, false);
    if (close_output(b) < 0) return -(int)b->snapshot.error;
    if (b->decoder) {
        FLAC__stream_decoder_finish(b->decoder);
        FLAC__stream_decoder_delete(b->decoder);
        b->decoder = NULL;
    }
    if (b->file_fd >= 0) close(b->file_fd);
    epd_app_free(b->io_buf);
    epd_app_free(b->pcm);
    epd_app_free(b->filename);
    session = b->snapshot.session_id;
    level = rt_hw_interrupt_disable();
    /* Cancellation may signal while close resets the session. The wake target
     * remains immutable until all producers and the worker have stopped. */
    memset(&b->snapshot, 0, sizeof(*b) - offsetof(music_decoder_t, snapshot));
    b->file_fd = -1;
    b->snapshot.session_id = session;
    rt_hw_interrupt_enable(level);
    return 0;
}

void music_decoder_destroy(music_decoder_t *b)
{
    if (b && music_decoder_close(b) == 0) epd_app_free(b);
}

int music_decoder_open(music_decoder_t *b, const char *path)
{
    unsigned char signature[12];
    size_t length;
    ssize_t count;
    int rc;
    off_t file_bytes;
    FLAC__StreamDecoderInitStatus init;
    if (!b || !path || !*path) return -MUSIC_BACKEND_INVALID;
    if (b->filename || b->decoder || b->output || b->file_fd >= 0) {
        rc = music_decoder_close(b);
        if (rc < 0) return rc;
    }
    if (cancelled(b)) return fail(b, MUSIC_BACKEND_CANCELLED, 0);
    {
        uint64_t session = b->snapshot.session_id + 1;
        memset(&b->snapshot, 0, sizeof(b->snapshot));
        b->snapshot.session_id = session;
    }
    b->snapshot.state = MUSIC_BACKEND_PREPARED;
    length = strlen(path);
    b->filename = epd_app_alloc(length + 1, EPD_APP_PSRAM);
    if (!b->filename) return fail(b, MUSIC_BACKEND_NO_MEMORY, 0);
    memcpy(b->filename, path, length + 1);
    b->file_fd = open(b->filename, O_RDONLY | O_BINARY);
    if (b->file_fd < 0) return fail(b, MUSIC_BACKEND_IO, errno);
    count = read(b->file_fd, signature, sizeof(signature));
    if (count < 0) return fail(b, MUSIC_BACKEND_IO, errno);
    if (count < 4) return fail(b, MUSIC_BACKEND_UNSUPPORTED, 0);
    if (memcmp(signature, "fLaC", 4) != 0)
        return fail(b, MUSIC_BACKEND_UNSUPPORTED, 0);
    b->snapshot.format = MUSIC_BACKEND_FORMAT_FLAC;
    file_bytes = lseek(b->file_fd, 0, SEEK_END);
    if (file_bytes < 0 || lseek(b->file_fd, 0, SEEK_SET) != 0)
        return fail(b, MUSIC_BACKEND_IO, errno);
    b->file_bytes = (uint64_t)file_bytes;
    b->io_buf = epd_app_alloc(FLAC_IO_BUF_BYTES, EPD_APP_PSRAM);
    b->io_cap = b->io_buf ? FLAC_IO_BUF_BYTES : 0u;
    b->io_offset = 0u;
    b->io_pos = b->io_len = 0u;
    b->decoder = FLAC__stream_decoder_new();
    if (!b->decoder) return fail(b, MUSIC_BACKEND_NO_MEMORY, 0);
    init = FLAC__stream_decoder_init_stream(b->decoder, flac_read, flac_file_seek,
        flac_tell, flac_length, flac_eof, flac_write, flac_metadata, flac_error, b);
    if (init != FLAC__STREAM_DECODER_INIT_STATUS_OK)
        return fail(b, MUSIC_BACKEND_DECODE, (int)init);
    rc = FLAC__stream_decoder_process_until_end_of_metadata(b->decoder);
    if (cancelled(b)) return fail(b, MUSIC_BACKEND_CANCELLED, 0);
    if (b->snapshot.state == MUSIC_BACKEND_ERROR) return -(int)b->snapshot.error;
    if (!rc || !b->metadata_seen)
        return fail(b, MUSIC_BACKEND_DECODE, (int)FLAC__stream_decoder_get_state(b->decoder));
    return 0;
}

int music_decoder_play(music_decoder_t *b)
{
    int rc;
    if (!b || (!b->decoder)) return -MUSIC_BACKEND_INVALID;
    if (consume_events(b) < 0) return -(int)b->snapshot.error;
    if (b->snapshot.state == MUSIC_BACKEND_ENDED) return -MUSIC_BACKEND_INVALID;
    if (b->snapshot.want_play) return 0;
    if (b->resume_seek) {
        rc = seek_flac_samples(b, b->resume_sample);
        if (rc < 0) return rc;
    }
    if (cancelled(b)) return fail(b, MUSIC_BACKEND_CANCELLED, 0);
    b->snapshot.want_play = true;
    update_state(b);
    wake_service(b);
    return consume_events(b);
}

int music_decoder_pause(music_decoder_t *b)
{
    if (!b || (!b->decoder)) return -MUSIC_BACKEND_INVALID;
    if (consume_events(b) < 0) return -(int)b->snapshot.error;
    if (b->snapshot.state == MUSIC_BACKEND_ENDED) return b->output ? close_output(b) : 0;
    b->snapshot.want_play = false;
    if (b->output) {
        if (update_flac_position(b) < 0) return -(int)b->snapshot.error;
        /* Keep the decoded frame while paused. If closing drops queued samples,
         * rebuild from the confirmed cache-adjusted position on explicit play. */
        b->resume_seek = b->resume_sample != b->base_sample + b->snapshot.submitted_samples;
        if (close_output(b) < 0) return -(int)b->snapshot.error;
    }
    b->snapshot.state = MUSIC_BACKEND_PAUSED;
    return consume_events(b);
}

int music_decoder_seek(music_decoder_t *b, uint64_t position_ms)
{
    int rc;
    uint64_t sample;
    if (!b || (!b->decoder)) return -MUSIC_BACKEND_INVALID;
    if (consume_events(b) < 0) return -(int)b->snapshot.error;
    {
        if (b->snapshot.duration_known && !b->snapshot.duration_estimated &&
            position_ms > b->snapshot.duration_ms) {
            sample = b->total_samples;
        } else {
            if (position_ms / 1000 > UINT64_MAX / b->snapshot.sample_rate)
                return fail(b, MUSIC_BACKEND_SEEK, EOVERFLOW);
            sample = position_ms / 1000 * b->snapshot.sample_rate;
            if (UINT64_MAX - sample < position_ms % 1000 * b->snapshot.sample_rate / 1000)
                return fail(b, MUSIC_BACKEND_SEEK, EOVERFLOW);
            sample += position_ms % 1000 * b->snapshot.sample_rate / 1000;
        }
        rc = seek_flac_samples(b, sample);
    }
    if (rc < 0) return rc;
    if (b->snapshot.state == MUSIC_BACKEND_ENDED) b->snapshot.state = MUSIC_BACKEND_PAUSED;
    update_state(b);
    return 0;
}

int music_decoder_pump(music_decoder_t *b)
{
    int rc;
    size_t bytes;
    FLAC__StreamDecoderState state;
    if (!b) return -MUSIC_BACKEND_INVALID;
    if (consume_events(b) < 0) return -(int)b->snapshot.error;
    if ((!b->decoder) || !b->snapshot.want_play ||
        b->suspended || b->snapshot.state == MUSIC_BACKEND_ENDED) return 0;
    if (!b->output) {
        if (open_output(b) < 0) return -(int)b->snapshot.error;
        return b->suspended ? 0 : 1;
    }
    if (update_flac_position(b) < 0) return -(int)b->snapshot.error;
    if (b->draining) {
        if ((rt_tick_t)(rt_tick_get() - b->drain_start) < b->drain_ticks) return 0;
        b->snapshot.position_ms = samples_to_ms(b->base_sample +
            b->snapshot.submitted_samples, b->snapshot.sample_rate);
        b->snapshot.state = MUSIC_BACKEND_ENDED;
        b->snapshot.want_play = false;
        return 0;
    }
    size_t frame_bytes = (size_t)b->snapshot.channels * sizeof(int16_t);
    if (b->pcm_offset < b->pcm_bytes) {
        size_t max_chunk = 512u * frame_bytes;
        bytes = b->pcm_bytes - b->pcm_offset;
        /* SDK FLAC example feeds small PCM blocks and retries when full. */
        if (bytes > max_chunk) bytes = max_chunk;
        bytes -= bytes % frame_bytes;
        if (!bytes) return 0;
        if (cancelled(b)) return fail(b, MUSIC_BACKEND_CANCELLED, 0);
        rc = epd_pcm_output_write(b->output, (uint8_t *)b->pcm + b->pcm_offset, (uint32_t)bytes);
        if (rc == -1) {
            b->suspended = true;
            update_state(b);
            return 0;
        }
        if (rc < 0) return fail(b, MUSIC_BACKEND_OUTPUT, rc);
        if ((size_t)rc > bytes || (size_t)rc % frame_bytes)
            return fail(b, MUSIC_BACKEND_OUTPUT, EINVAL);
        b->pcm_offset += (size_t)rc;
        b->snapshot.submitted_samples += ((size_t)rc / frame_bytes) *
            (b->snapshot.sample_rate / b->output_rate);
        /* The last downsampled output can contain one repeated padding input. */
        if (b->snapshot.submitted_samples > b->snapshot.decoded_samples)
            b->snapshot.submitted_samples = b->snapshot.decoded_samples;
        b->snapshot.pending_samples = b->snapshot.decoded_samples - b->snapshot.submitted_samples;
        if (rc == 0) flac_prefetch(b);
        return rc ? 1 : 0;
    }
    if (b->eof) {
        /* Push the last short block through the SDK cache with silence. This
         * is not media data and does not advance the saved playback position. */
        uint32_t tail = (b->output_rate / 10u) * (uint32_t)frame_bytes;
        if (b->tail_bytes < tail) {
            int16_t silence[320] = {0};
            uint32_t count = tail - b->tail_bytes;
            if (count > sizeof(silence)) count = sizeof(silence);
            rc = epd_pcm_output_write(b->output, silence, count);
            if (rc == -1) { b->suspended = true; update_state(b); return 0; }
            if (rc < 0 || (uint32_t)rc > count || ((uint32_t)rc % frame_bytes))
                return fail(b, MUSIC_BACKEND_OUTPUT, rc);
            b->tail_bytes += (uint32_t)rc;
            return rc ? 1 : 0;
        }
        uint32_t cached_ms = epd_pcm_output_cached_ms(b->output);
        epd_pcm_output_set_draining(b->output);
        b->drain_start = rt_tick_get();
        b->drain_ticks = rt_tick_from_millisecond(cached_ms + 20);
        b->draining = true;
        update_state(b);
        return 0;
    }
    b->pcm_offset = b->pcm_bytes = 0;
    /* STREAMINFO bounds the audio; bytes after its final sample may be tags.
     * Pending PCM has already been submitted above. Keep the normal resampler
     * finish, output padding and drain path for this logical end of stream. */
    if (b->snapshot.duration_known &&
        b->base_sample + b->snapshot.decoded_samples == b->total_samples) {
        state = FLAC__STREAM_DECODER_END_OF_STREAM;
    } else {
        rc = FLAC__stream_decoder_process_single(b->decoder);
        if (cancelled(b)) return fail(b, MUSIC_BACKEND_CANCELLED, 0);
        if (b->snapshot.state == MUSIC_BACKEND_ERROR) return -(int)b->snapshot.error;
        state = FLAC__stream_decoder_get_state(b->decoder);
        if (!rc) return fail(b, MUSIC_BACKEND_DECODE, (int)state);
    }
    if (state == FLAC__STREAM_DECODER_END_OF_STREAM) {
        if (b->snapshot.duration_known &&
            b->base_sample + b->snapshot.decoded_samples != b->total_samples)
            return fail(b, MUSIC_BACKEND_IO, 0);
        if (b->snapshot.sample_rate == 96000) {
            size_t out_frames = b->snapshot.channels == 2 ?
                music_resample_finish_stereo(b->resample, b->pcm) :
                music_resample_finish(&b->resample[0], b->pcm);
            b->pcm_bytes = out_frames * frame_bytes;
        }
        b->eof = true;
        b->snapshot.state = MUSIC_BACKEND_DRAINING;
    }
    return 1;
}

void music_decoder_snapshot(music_decoder_t *b, music_backend_snapshot_t *snapshot)
{
    if (!b || !snapshot) return;
    consume_events(b);
    if ((b->decoder) && b->snapshot.want_play)
        update_flac_position(b);
    *snapshot = b->snapshot;
}
