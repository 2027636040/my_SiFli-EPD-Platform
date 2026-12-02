"""Host unit tests for Phase 1 Bluetooth audio quality upgrades.

Compiles production sifli_resample.c, music_resample.c, epd_pcm_output.c, and the
extracted A2DP Q15 gain functions from audio_server.c against lightweight host doubles.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SDK = ROOT / "SiFli-SDK"


def extract_function(source, name):
    pattern = r'/\*[\s\S]*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\''
    clean = re.sub(pattern, lambda m: "".join("\n" if c == "\n" else " " for c in m[0]), source)
    matches = list(re.finditer(rf"^[A-Za-z_][\w* \t]*\b{name}\s*\([^;{{}}]*\)\s*\{{", clean, re.M))
    if len(matches) != 1:
        raise RuntimeError(f"Expected one function definition for {name}, found {len(matches)}")
    start = matches[0].start()
    end = matches[0].end()
    depth = 1
    while depth:
        depth += (clean[end] == "{") - (clean[end] == "}")
        end += 1
    return source[start:end]


def extract_table(source, name):
    m = re.search(rf"static\s+const\s+uint16_t\s+{name}\[[^\]]+\]\s*=\s*\{{[\s\S]*?\}};", source)
    if not m:
        raise RuntimeError(f"Expected table definition for {name}")
    return m.group(0)


HOST_STUBS_H = r"""
#ifndef HOST_AUDIO_STUBS_H
#define HOST_AUDIO_STUBS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AUDIO_MAX_VOLUME (15)
#define AUDIO_TX 1u
#define AUDIO_IOCTL_SET_CACHE_SAMPLERATE 1
#define AUDIO_IOCTL_SET_CACHE_CH 2
#define AUDIO_IOCTL_FLUSH_TIME_MS 3
#define AUDIO_IOCTL_BYTES_IN_CACHE 4
#define RT_EOK 0
#define RTM_EXPORT(x)

typedef enum {
    AUDIO_TYPE_LOCAL_MUSIC = 0,
    AUDIO_TYPE_BT_MUSIC = 1,
    AUDIO_TYPE_NOTIFY = 2,
    AUDIO_TYPE_LOCAL_RING = 3,
    AUDIO_TYPE_NUMBER = 4
} audio_type_t;

typedef enum {
    AUDIO_DEVICE_SPEAKER = 0,
    AUDIO_DEVICE_A2DP_SINK = 1,
    AUDIO_DEVICE_NUMBER = 2
} audio_device_e;

typedef enum {
    as_callback_cmd_opened = 0,
    as_callback_cmd_closed = 1,
    as_callback_cmd_suspended = 2,
    as_callback_cmd_resumed = 3
} audio_server_callback_cmt_t;

typedef int (*audio_server_callback_func)(audio_server_callback_cmt_t cmd, void *user_data, uint32_t reserved);

typedef struct {
    uint32_t write_samplerate;
    uint8_t write_bits_per_sample;
    uint8_t write_channnel_num;
    uint32_t write_cache_size;
} audio_parameter_t;

struct audio_client {
    audio_type_t audio_type;
    audio_parameter_t parameter;
    audio_device_e device;
};
typedef struct audio_client *audio_client_t;

typedef struct {
    uint8_t is_server_inited;
    uint8_t public_is_tx_mute;
    uint8_t volume;
    uint8_t private_volume[AUDIO_TYPE_NUMBER];
} audio_server_t;

extern audio_server_t g_server;
extern uint8_t g_tws_volume;
extern uint8_t g_tws_volume_relative;
static inline audio_server_t *get_server(void) { return &g_server; }

void *audio_mem_malloc(size_t size);
void audio_mem_free(void *p);

typedef int epd_app_mem_t;
#define EPD_APP_PSRAM 1
void *epd_app_alloc(size_t size, epd_app_mem_t mem);
void epd_app_free(void *p);

typedef struct epd_activity_work epd_activity_work_t;
typedef struct { int dummy; } epd_activity_guard_t;
epd_activity_work_t *epd_activity_work_open(size_t psram, size_t sram);
bool epd_activity_work_enter(epd_activity_work_t *work, epd_activity_guard_t *guard);
void epd_activity_work_leave(epd_activity_guard_t *guard);
void epd_activity_work_close(epd_activity_work_t *work);

audio_device_e get_server_current_device(void);
bool audio_device_is_a2dp_sink(void);
audio_client_t audio_open(audio_type_t type, uint32_t rw, audio_parameter_t *param,
                          audio_server_callback_func cb, void *user_data);
audio_client_t audio_open2(audio_type_t type, uint32_t rw, audio_parameter_t *param,
                           audio_server_callback_func cb, void *user_data, audio_device_e dev);
int audio_write(audio_client_t handle, uint8_t *data, uint32_t data_len);
int audio_ioctl(audio_client_t handle, int cmd, void *parameter);
int audio_close(audio_client_t handle);

/* Test harness controls */
void host_audio_reset(void);
void host_audio_clear_capture(void);
void host_audio_set_device(audio_device_e dev);
void host_audio_fail_next_write_full(void);
void host_audio_set_oom_countdown(int countdown);
int host_audio_outstanding_allocs(void);
uint32_t host_audio_last_open_rate(void);
uint8_t host_audio_last_open_channels(void);
size_t host_audio_captured_bytes(void);
const uint8_t *host_audio_captured_pcm(void);
void host_server_reset(void);

#endif
"""

HOST_STUBS_C = r"""
#include "host_audio_stubs.h"
#include <stdlib.h>
#include <string.h>

audio_server_t g_server;
uint8_t g_tws_volume = AUDIO_MAX_VOLUME;
uint8_t g_tws_volume_relative = 0;

static audio_device_e s_device = AUDIO_DEVICE_SPEAKER;
static uint32_t s_last_open_rate = 0;
static uint8_t s_last_open_channels = 0;
static bool s_fail_next_full = false;
static int s_oom_countdown = -1;
static int s_allocs = 0;
static uint8_t *s_capture = NULL;
static size_t s_capture_len = 0;
static size_t s_capture_cap = 0;

struct epd_activity_work { int tag; };

static void *tracked_alloc(size_t size)
{
    if (s_oom_countdown == 0) return NULL;
    if (s_oom_countdown > 0) --s_oom_countdown;
    void *p = malloc(size ? size : 1);
    if (p) ++s_allocs;
    return p;
}

static void tracked_free(void *p)
{
    if (!p) return;
    --s_allocs;
    free(p);
}

void *audio_mem_malloc(size_t size) { return tracked_alloc(size); }
void audio_mem_free(void *p) { tracked_free(p); }
void *epd_app_alloc(size_t size, epd_app_mem_t mem) { (void)mem; return tracked_alloc(size); }
void epd_app_free(void *p) { tracked_free(p); }

epd_activity_work_t *epd_activity_work_open(size_t psram, size_t sram)
{
    (void)psram; (void)sram;
    return (epd_activity_work_t *)tracked_alloc(sizeof(epd_activity_work_t));
}
bool epd_activity_work_enter(epd_activity_work_t *work, epd_activity_guard_t *guard)
{ (void)work; guard->dummy = 1; return true; }
void epd_activity_work_leave(epd_activity_guard_t *guard) { (void)guard; }
void epd_activity_work_close(epd_activity_work_t *work) { tracked_free(work); }

audio_device_e get_server_current_device(void) { return s_device; }
bool audio_device_is_a2dp_sink(void) { return s_device == AUDIO_DEVICE_A2DP_SINK; }

audio_client_t audio_open(audio_type_t type, uint32_t rw, audio_parameter_t *param,
                          audio_server_callback_func cb, void *user_data)
{
    return audio_open2(type, rw, param, cb, user_data, s_device);
}

audio_client_t audio_open2(audio_type_t type, uint32_t rw, audio_parameter_t *param,
                           audio_server_callback_func cb, void *user_data, audio_device_e dev)
{
    (void)rw; (void)cb; (void)user_data;
    struct audio_client *c = (struct audio_client *)tracked_alloc(sizeof(*c));
    if (!c) return NULL;
    c->audio_type = type;
    c->parameter = *param;
    c->device = dev;
    s_last_open_rate = param->write_samplerate;
    s_last_open_channels = param->write_channnel_num;
    return c;
}

int audio_write(audio_client_t handle, uint8_t *data, uint32_t data_len)
{
    (void)handle;
    if (s_fail_next_full)
    {
        s_fail_next_full = false;
        return 0;
    }
    if (s_capture_len + data_len > s_capture_cap)
    {
        size_t next = s_capture_cap ? s_capture_cap * 2 : 65536;
        while (next < s_capture_len + data_len) next *= 2;
        uint8_t *grown = (uint8_t *)realloc(s_capture, next);
        if (!grown) return -2;
        s_capture = grown;
        s_capture_cap = next;
    }
    memcpy(s_capture + s_capture_len, data, data_len);
    s_capture_len += data_len;
    /* Deliberately poison caller buffer to verify epd_pcm_output never relies on mutability. */
    memset(data, 0xA5, data_len);
    return (int)data_len;
}

int audio_ioctl(audio_client_t handle, int cmd, void *parameter)
{
    (void)handle;
    if (cmd == AUDIO_IOCTL_FLUSH_TIME_MS || cmd == AUDIO_IOCTL_BYTES_IN_CACHE)
        *(uint32_t *)parameter = 0;
    return 0;
}

int audio_close(audio_client_t handle)
{
    tracked_free(handle);
    return 0;
}

void host_audio_reset(void)
{
    s_device = AUDIO_DEVICE_SPEAKER;
    s_last_open_rate = 0;
    s_last_open_channels = 0;
    s_fail_next_full = false;
    s_oom_countdown = -1;
    s_capture_len = 0;
}

void host_audio_clear_capture(void) { s_capture_len = 0; }
void host_audio_set_device(audio_device_e dev) { s_device = dev; }
void host_audio_fail_next_write_full(void) { s_fail_next_full = true; }
void host_audio_set_oom_countdown(int countdown) { s_oom_countdown = countdown; }
int host_audio_outstanding_allocs(void) { return s_allocs; }
uint32_t host_audio_last_open_rate(void) { return s_last_open_rate; }
uint8_t host_audio_last_open_channels(void) { return s_last_open_channels; }
size_t host_audio_captured_bytes(void) { return s_capture_len; }
const uint8_t *host_audio_captured_pcm(void) { return s_capture; }

void host_server_reset(void)
{
    memset(&g_server, 0, sizeof(g_server));
    g_server.is_server_inited = 1;
    g_server.volume = AUDIO_MAX_VOLUME;
    for (int i = 0; i < AUDIO_TYPE_NUMBER; ++i) g_server.private_volume[i] = 0xFF;
    g_tws_volume = AUDIO_MAX_VOLUME;
    g_tws_volume_relative = 0;
}
"""


def main():
    vswhere = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / "Microsoft Visual Studio/Installer/vswhere.exe"
    vs = subprocess.check_output([str(vswhere), "-latest", "-products", "*", "-requires",
                                  "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                  "-property", "installationPath"], text=True, timeout=30).strip()
    setup = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"

    audio_server_src = (SDK / "middleware/audio/audio_manager/audio_server.c").read_text(encoding="utf-8")
    a2dp_gain_inc = "\n\n".join([
        extract_table(audio_server_src, "s_a2dp_q15_gain"),
        extract_function(audio_server_src, "a2dp_volume_q15_gain"),
        extract_function(audio_server_src, "a2dp_client_q15_gain"),
    ])

    with tempfile.TemporaryDirectory(prefix="build-", dir=HERE) as directory:
        build = Path(directory)
        (build / "host_audio_stubs.h").write_text(HOST_STUBS_H, encoding="utf-8")
        (build / "host_audio_stubs.c").write_text(HOST_STUBS_C, encoding="utf-8")
        (build / "a2dp_gain.inc").write_text(a2dp_gain_inc + "\n", encoding="utf-8")
        for hdr in ("rtthread.h", "rtm.h", "audio_mem.h", "audio_server.h",
                    "epd_memory.h", "epd_activity_work.h"):
            (build / hdr).write_text('#include "host_audio_stubs.h"\n', encoding="utf-8")
        (build / "epd_pcm_output_host.c").write_text(
            (ROOT / "src/platform/epd_pcm_output.c").read_text(encoding="utf-8"),
            encoding="utf-8")

        command = (
            f'call "{setup}" >nul && cl /nologo /std:c11 /utf-8 /W4 /WX /O2 '
            f'/D_CRT_SECURE_NO_WARNINGS /DAUDIO_USING_MANAGER=1 /DSOFTWARE_TX_MIX_ENABLE=1 '
            f'/I"{build}" '
            f'/I"{SDK / "middleware/audio/include"}" '
            f'/I"{ROOT / "src/platform"}" '
            f'/I"{ROOT / "modules/music"}" '
            f'"{HERE / "host_test.c"}" '
            f'"{build / "host_audio_stubs.c"}" '
            f'"{SDK / "middleware/audio/audio_local_music/sifli_resample.c"}" '
            f'"{ROOT / "modules/music/music_resample.c"}" '
            f'"{build / "epd_pcm_output_host.c"}" '
            f'/Fe:"{build / "audio_quality.exe"}"'
        )
        script = build / "build.cmd"
        script.write_text("@echo off\n" + command + "\n", encoding="utf-8")
        subprocess.run(["cmd", "/d", "/c", str(script)], cwd=build, check=True, timeout=60)
        subprocess.run([str(build / "audio_quality.exe")], cwd=build, check=True, timeout=60)


if __name__ == "__main__":
    main()
