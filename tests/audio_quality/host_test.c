#define _USE_MATH_DEFINES
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_audio_stubs.h"
#include "sifli_resample.h"
#include "music_resample.h"
#include "epd_pcm_output.h"
#include "a2dp_gain.inc"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double goertzel_amp(const int16_t *pcm, size_t frames, size_t stride, size_t offset,
                           double sample_rate, double freq_hz)
{
    double real = 0.0, imag = 0.0;
    double w = 2.0 * M_PI * freq_hz / sample_rate;
    for (size_t i = 0; i < frames; ++i)
    {
        /* Hann window to eliminate spectral leakage on non-integer cycles. */
        double win = 0.5 - 0.5 * cos(2.0 * M_PI * (double)i / (double)frames);
        double x = (double)pcm[i * stride + offset] * win;
        real += x * cos(w * (double)i);
        imag -= x * sin(w * (double)i);
    }
    /* Hann coherent gain = 0.5 -> divide by (frames * 0.25) for peak amplitude. */
    return sqrt(real * real + imag * imag) / ((double)frames * 0.25);
}

static void test_resample_dc_and_passthrough(void)
{
    /* 44.1 -> 44.1 bit-exact pass-through */
    sifli_resample_t *r = sifli_resample_open(2, 44100, 44100);
    assert(r != NULL);
    int16_t src[64];
    for (int i = 0; i < 64; ++i) src[i] = (int16_t)(i * 317 - 10000);
    uint32_t out_bytes = sifli_resample_process(r, src, sizeof(src), 0);
    assert(out_bytes == sizeof(src));
    assert(memcmp(sifli_resample_get_output(r), src, sizeof(src)) == 0);
    sifli_resample_close(r);

    /* DC unity gain across common conversion pairs */
    const uint32_t pairs[][2] = {
        {48000, 44100}, {44100, 48000}, {24000, 44100}, {16000, 44100}, {32000, 44100}
    };
    for (size_t p = 0; p < sizeof(pairs) / sizeof(pairs[0]); ++p)
    {
        sifli_resample_t *dc = sifli_resample_open(1, pairs[p][0], pairs[p][1]);
        assert(dc != NULL);
        int16_t in[256];
        for (int i = 0; i < 256; ++i) in[i] = 12345;
        uint32_t nb = sifli_resample_process(dc, in, sizeof(in), 0);
        const int16_t *out = sifli_resample_get_output(dc);
        uint32_t n = nb / sizeof(int16_t);
        uint32_t skip = (32u * pairs[p][1] + pairs[p][0] - 1u) / pairs[p][0] + 2u;
        assert(n > skip + 20u);
        for (uint32_t i = skip; i < n; ++i)
        {
            int diff = abs((int)out[i] - 12345);
            assert(diff <= 1);
        }
        sifli_resample_close(dc);
    }
    printf("PASS test_resample_dc_and_passthrough\n");
}

static void test_resample_passband_and_aliasing(void)
{
    /* 1) Passband flatness at 1 kHz and 15 kHz for 48 -> 44.1 kHz */
    const double freqs[2] = {1000.0, 15000.0};
    for (int f = 0; f < 2; ++f)
    {
        sifli_resample_t *r = sifli_resample_open(1, 48000, 44100);
        assert(r != NULL);
        const size_t N = 4800; /* 100 ms */
        int16_t *in = (int16_t *)malloc(N * sizeof(int16_t));
        assert(in != NULL);
        for (size_t i = 0; i < N; ++i)
            in[i] = (int16_t)llround(20000.0 * sin(2.0 * M_PI * freqs[f] * (double)i / 48000.0));
        uint32_t ob = sifli_resample_process(r, in, (uint32_t)(N * sizeof(int16_t)), 0);
        size_t out_n = ob / sizeof(int16_t);
        const int16_t *out = sifli_resample_get_output(r);
        assert(out_n >= 4400);
        /* Skip filter startup transient (64 samples). */
        double amp = goertzel_amp(out + 64, out_n - 128, 1, 0, 44100.0, freqs[f]);
        double gain_db = 20.0 * log10(amp / 20000.0);
        printf("  48->44.1 passband %.0f Hz gain = %.3f dB\n", freqs[f], gain_db);
        assert(fabs(gain_db) < 0.25);
        free(in);
        sifli_resample_close(r);
    }

    /* 2) Stopband aliasing rejection: 23 kHz tone at 48 kHz folds to 21.1 kHz at 44.1 kHz */
    sifli_resample_t *r = sifli_resample_open(1, 48000, 44100);
    assert(r != NULL);
    const size_t N = 9600; /* 200 ms */
    int16_t *in = (int16_t *)malloc(N * sizeof(int16_t));
    assert(in != NULL);
    for (size_t i = 0; i < N; ++i)
        in[i] = (int16_t)llround(24000.0 * sin(2.0 * M_PI * 23000.0 * (double)i / 48000.0));
    uint32_t ob = sifli_resample_process(r, in, (uint32_t)(N * sizeof(int16_t)), 0);
    size_t out_n = ob / sizeof(int16_t);
    const int16_t *out = sifli_resample_get_output(r);
    double alias_amp = goertzel_amp(out + 64, out_n - 128, 1, 0, 44100.0, 44100.0 - 23000.0);
    double rej_db = 20.0 * log10(24000.0 / (alias_amp > 1e-6 ? alias_amp : 1e-6));
    printf("  48->44.1 stopband 23 kHz -> 21.1 kHz alias rejection = %.2f dB\n", rej_db);
    assert(rej_db >= 50.0);
    free(in);
    sifli_resample_close(r);
    printf("PASS test_resample_passband_and_aliasing\n");
}

static void test_resample_long_run_zero_drift_and_chunk_invariance(void)
{
    /* 10 seconds at 48 kHz -> MUST equal 441,000 frames at 44.1 kHz with 0 drift! */
    sifli_resample_t *r = sifli_resample_open(2, 48000, 44100);
    assert(r != NULL);
    int16_t chunk[512 * 2];
    const uint32_t chunk_pattern[] = {160, 257, 508, 1, 7, 333, 400};
    uint64_t total_in = 0, total_out = 0;
    size_t pat = 0;
    while (total_in < 480000u)
    {
        uint32_t n = chunk_pattern[pat++ % (sizeof(chunk_pattern) / sizeof(chunk_pattern[0]))];
        if (total_in + n > 480000u) n = (uint32_t)(480000u - total_in);
        for (uint32_t i = 0; i < n; ++i)
        {
            double t = (double)(total_in + i) / 48000.0;
            chunk[i * 2] = (int16_t)llround(18000.0 * sin(2.0 * M_PI * 1000.0 * t));
            chunk[i * 2 + 1] = (int16_t)llround(18000.0 * sin(2.0 * M_PI * 3000.0 * t));
        }
        uint32_t ob = sifli_resample_process(r, chunk, n * 4u, 0);
        assert((ob % 4u) == 0);
        total_out += ob / 4u;
        total_in += n;
    }
    printf("  10s 48->44.1 total_out = %llu frames (expected 441000)\n",
           (unsigned long long)total_out);
    assert(total_out == 441000u);
    sifli_resample_close(r);

    /* Chunk invariance + stereo crosstalk isolation */
    const size_t N = 2400;
    int16_t *in = (int16_t *)malloc(N * 2 * sizeof(int16_t));
    int16_t *out_bulk = (int16_t *)malloc(N * 2 * sizeof(int16_t));
    int16_t *out_tiny = (int16_t *)malloc(N * 2 * sizeof(int16_t));
    assert(in && out_bulk && out_tiny);
    for (size_t i = 0; i < N; ++i)
    {
        double t = (double)i / 48000.0;
        in[i * 2] = (int16_t)llround(20000.0 * sin(2.0 * M_PI * 1000.0 * t));
        in[i * 2 + 1] = (int16_t)llround(20000.0 * sin(2.0 * M_PI * 3500.0 * t));
    }
    sifli_resample_t *rb = sifli_resample_open(2, 48000, 44100);
    sifli_resample_t *rt = sifli_resample_open(2, 48000, 44100);
    assert(rb && rt);
    uint32_t nb = sifli_resample_process(rb, in, (uint32_t)(N * 4), 1);
    memcpy(out_bulk, sifli_resample_get_output(rb), nb);

    uint32_t nt = 0;
    for (size_t pos = 0; pos < N; )
    {
        size_t take = (pos % 13) + 1;
        if (pos + take > N) take = N - pos;
        uint8_t last = (pos + take == N) ? 1u : 0u;
        uint32_t b = sifli_resample_process(rt, in + pos * 2, (uint32_t)(take * 4), last);
        memcpy((uint8_t *)out_tiny + nt, sifli_resample_get_output(rt), b);
        nt += b;
        pos += take;
    }
    assert(nb == nt);
    assert(memcmp(out_bulk, out_tiny, nb) == 0);

    /* Stereo isolation check */
    size_t out_frames = nb / 4;
    double l_1k = goertzel_amp(out_bulk + 64 * 2, out_frames - 128, 2, 0, 44100.0, 1000.0);
    double l_3k5 = goertzel_amp(out_bulk + 64 * 2, out_frames - 128, 2, 0, 44100.0, 3500.0);
    double r_1k = goertzel_amp(out_bulk + 64 * 2, out_frames - 128, 2, 1, 44100.0, 1000.0);
    double r_3k5 = goertzel_amp(out_bulk + 64 * 2, out_frames - 128, 2, 1, 44100.0, 3500.0);
    double sep_l = 20.0 * log10(l_1k / (l_3k5 > 1e-6 ? l_3k5 : 1e-6));
    double sep_r = 20.0 * log10(r_3k5 / (r_1k > 1e-6 ? r_1k : 1e-6));
    printf("  stereo separation: L=%.1f dB, R=%.1f dB\n", sep_l, sep_r);
    assert(sep_l > 80.0 && sep_r > 80.0);

    sifli_resample_close(rb);
    sifli_resample_close(rt);
    free(in);
    free(out_bulk);
    free(out_tiny);

    /* OOM graceful handling */
    host_audio_set_oom_countdown(2); /* fail table allocation */
    assert(sifli_resample_open(2, 48000, 44100) == NULL);
    host_audio_set_oom_countdown(-1);
    assert(host_audio_outstanding_allocs() == 0);
    printf("PASS test_resample_long_run_zero_drift_and_chunk_invariance\n");
}

static void test_music_resample_stereo_96k(void)
{
    const size_t N = 2001; /* deliberately odd total frames */
    int16_t mono_l[2001], mono_r[2001], stereo[2001 * 2];
    int16_t out_l[1002], out_r[1002], out_s[1002 * 2];
    for (size_t i = 0; i < N; ++i)
    {
        double t = (double)i / 96000.0;
        mono_l[i] = (int16_t)llround(22000.0 * sin(2.0 * M_PI * 1000.0 * t));
        mono_r[i] = (int16_t)llround(22000.0 * sin(2.0 * M_PI * 4000.0 * t));
        stereo[i * 2] = mono_l[i];
        stereo[i * 2 + 1] = mono_r[i];
    }

    music_resample_t sl = {0}, sr = {0}, ss[2] = {0};
    size_t pos = 0, nl = 0, nr = 0, ns = 0;
    const size_t steps[] = {1, 7, 13, 255, 64};
    size_t k = 0;
    while (pos < N)
    {
        size_t take = steps[k++ % 5];
        if (pos + take > N) take = N - pos;
        int16_t bl[256], br[256], bs[256 * 2];
        memcpy(bl, mono_l + pos, take * sizeof(int16_t));
        memcpy(br, mono_r + pos, take * sizeof(int16_t));
        memcpy(bs, stereo + pos * 2, take * 2 * sizeof(int16_t));
        size_t cl = music_resample_by2(&sl, bl, take);
        size_t cr = music_resample_by2(&sr, br, take);
        size_t cs = music_resample_by2_stereo(ss, bs, take);
        assert(cl == cr && cr == cs);
        memcpy(out_l + nl, bl, cl * sizeof(int16_t));
        memcpy(out_r + nr, br, cr * sizeof(int16_t));
        memcpy(out_s + ns * 2, bs, cs * 2 * sizeof(int16_t));
        nl += cl; nr += cr; ns += cs;
        pos += take;
    }
    nl += music_resample_finish(&sl, out_l + nl);
    nr += music_resample_finish(&sr, out_r + nr);
    ns += music_resample_finish_stereo(ss, out_s + ns * 2);
    assert(nl == 1001 && nr == 1001 && ns == 1001);
    for (size_t i = 0; i < ns; ++i)
    {
        assert(out_s[i * 2] == out_l[i]);
        assert(out_s[i * 2 + 1] == out_r[i]);
    }
    printf("PASS test_music_resample_stereo_96k\n");
}

static void test_epd_pcm_output_routes(void)
{
    /* 1) A2DP 44.1 kHz stereo fast path: bit-exact pass-through, no resampler */
    host_audio_reset();
    host_audio_set_device(AUDIO_DEVICE_A2DP_SINK);
    epd_pcm_output_t *out = epd_pcm_output_open_channels(AUDIO_TYPE_LOCAL_MUSIC, 44100, 2, NULL, NULL);
    assert(out != NULL);
    assert(host_audio_last_open_rate() == 44100);
    assert(host_audio_last_open_channels() == 2);
    int16_t stereo44[256 * 2];
    for (int i = 0; i < 256; ++i)
    {
        stereo44[i * 2] = (int16_t)(1000 + i * 10);
        stereo44[i * 2 + 1] = (int16_t)(-2000 - i * 10);
    }
    int w = epd_pcm_output_write(out, stereo44, sizeof(stereo44));
    assert(w == (int)sizeof(stereo44));
    assert(host_audio_captured_bytes() == sizeof(stereo44));
    assert(memcmp(host_audio_captured_pcm(), stereo44, sizeof(stereo44)) == 0);
    assert(epd_pcm_output_close(out) == 0);

    /* 2) A2DP 48 kHz stereo resample path + cache-full retry safety */
    host_audio_reset();
    host_audio_set_device(AUDIO_DEVICE_A2DP_SINK);
    out = epd_pcm_output_open_channels(AUDIO_TYPE_LOCAL_MUSIC, 48000, 2, NULL, NULL);
    assert(out != NULL);
    assert(host_audio_last_open_rate() == 44100);
    assert(host_audio_last_open_channels() == 2);
    int16_t stereo48[4800 * 2];
    for (int i = 0; i < 4800; ++i)
    {
        double t = (double)i / 48000.0;
        stereo48[i * 2] = (int16_t)llround(20000.0 * sin(2.0 * M_PI * 1000.0 * t));
        stereo48[i * 2 + 1] = (int16_t)llround(20000.0 * sin(2.0 * M_PI * 3000.0 * t));
    }
    uint32_t offset = 0;
    int retries = 0;
    while (offset < sizeof(stereo48))
    {
        uint32_t chunk = sizeof(stereo48) - offset;
        if (chunk > 640) chunk = 640;
        if ((offset / 640) % 5 == 2 && retries == 0)
        {
            host_audio_fail_next_write_full();
            int r0 = epd_pcm_output_write(out, (uint8_t *)stereo48 + offset, chunk);
            assert(r0 == 0);
            retries++;
            continue;
        }
        retries = 0;
        int acc = epd_pcm_output_write(out, (uint8_t *)stereo48 + offset, chunk);
        assert(acc > 0 && (acc % 4) == 0);
        offset += (uint32_t)acc;
    }
    size_t cap_frames = host_audio_captured_bytes() / 4;
    assert(cap_frames == 4410);
    const int16_t *cap = (const int16_t *)host_audio_captured_pcm();
    double l_1k = goertzel_amp(cap + 64 * 2, cap_frames - 128, 2, 0, 44100.0, 1000.0);
    double l_3k = goertzel_amp(cap + 64 * 2, cap_frames - 128, 2, 0, 44100.0, 3000.0);
    double r_1k = goertzel_amp(cap + 64 * 2, cap_frames - 128, 2, 1, 44100.0, 1000.0);
    double r_3k = goertzel_amp(cap + 64 * 2, cap_frames - 128, 2, 1, 44100.0, 3000.0);
    assert(20.0 * log10(l_1k / (l_3k > 1e-6 ? l_3k : 1e-6)) > 80.0);
    assert(20.0 * log10(r_3k / (r_1k > 1e-6 ? r_1k : 1e-6)) > 80.0);
    assert(epd_pcm_output_close(out) == 0);

    /* 3) A2DP 16 kHz mono (TTS / notification) MUST convert to 44.1 kHz stereo even with SOFTWARE_TX_MIX_ENABLE=1! */
    host_audio_reset();
    host_audio_set_device(AUDIO_DEVICE_A2DP_SINK);
    out = epd_pcm_output_open(AUDIO_TYPE_NOTIFY, 16000, NULL, NULL);
    assert(out != NULL);
    assert(host_audio_last_open_rate() == 44100);
    assert(host_audio_last_open_channels() == 2);
    int16_t mono16[1600];
    for (int i = 0; i < 1600; ++i) mono16[i] = 10000;
    offset = 0;
    while (offset < sizeof(mono16))
    {
        int acc = epd_pcm_output_write(out, (uint8_t *)mono16 + offset, sizeof(mono16) - offset);
        assert(acc > 0 && (acc % 2) == 0);
        offset += (uint32_t)acc;
    }
    cap_frames = host_audio_captured_bytes() / 4;
    assert(cap_frames == 4410);
    cap = (const int16_t *)host_audio_captured_pcm();
    for (size_t i = 96; i < cap_frames; ++i)
    {
        assert(cap[i * 2] == cap[i * 2 + 1]);
        assert(abs((int)cap[i * 2] - 10000) <= 1);
    }
    assert(epd_pcm_output_close(out) == 0);

    /* 4) Speaker 44.1 kHz stereo downmixes cleanly to mono with rounding */
    host_audio_reset();
    host_audio_set_device(AUDIO_DEVICE_SPEAKER);
    out = epd_pcm_output_open_channels(AUDIO_TYPE_LOCAL_MUSIC, 44100, 2, NULL, NULL);
    assert(out != NULL);
    assert(host_audio_last_open_rate() == 44100);
    assert(host_audio_last_open_channels() == 1);
    int16_t spk_in[4 * 2] = {1000, 3000, -1000, -3000, 32767, 32767, -32768, -32768};
    int16_t spk_exp[4] = {2000, -2000, 32767, -32768};
    w = epd_pcm_output_write(out, spk_in, sizeof(spk_in));
    assert(w == (int)sizeof(spk_in));
    assert(host_audio_captured_bytes() == sizeof(spk_exp));
    assert(memcmp(host_audio_captured_pcm(), spk_exp, sizeof(spk_exp)) == 0);

    /* 5) Dynamic route switch Speaker -> A2DP reopens as 44.1 kHz stereo */
    host_audio_set_device(AUDIO_DEVICE_A2DP_SINK);
    host_audio_clear_capture();
    w = epd_pcm_output_write(out, spk_in, sizeof(spk_in));
    assert(w == (int)sizeof(spk_in));
    assert(host_audio_last_open_rate() == 44100);
    assert(host_audio_last_open_channels() == 2);
    assert(host_audio_captured_bytes() == sizeof(spk_in));
    assert(memcmp(host_audio_captured_pcm(), spk_in, sizeof(spk_in)) == 0);
    assert(epd_pcm_output_close(out) == 0);

    assert(host_audio_outstanding_allocs() == 0);
    printf("PASS test_epd_pcm_output_routes\n");
}

static void test_a2dp_q15_volume_curve(void)
{
    /* Verify monotonic perceptual ~3 dB logarithmic steps */
    assert(a2dp_volume_q15_gain(0) == 0);
    assert(a2dp_volume_q15_gain(15) == 32768);
    for (uint8_t v = 1; v < 15; ++v)
    {
        uint16_t g0 = a2dp_volume_q15_gain(v);
        uint16_t g1 = a2dp_volume_q15_gain((uint8_t)(v + 1));
        assert(g1 > g0);
        double step_db = 20.0 * log10((double)g1 / (double)g0);
        assert(fabs(step_db - 3.0) < 0.05);
    }

    /* Verify audio_server a2dp_client_q15_gain modes */
    host_server_reset();
    struct audio_client music = {.audio_type = AUDIO_TYPE_LOCAL_MUSIC};
    struct audio_client touch = {.audio_type = AUDIO_TYPE_LOCAL_RING};

    /* Mode A: AVRCP Absolute Volume active (g_tws_volume_relative = 0) */
    g_tws_volume_relative = 0;
    g_tws_volume = 10;
    g_server.private_volume[AUDIO_TYPE_LOCAL_MUSIC] = 10;
    g_server.private_volume[AUDIO_TYPE_LOCAL_RING] = 5;
    assert(a2dp_client_q15_gain(&music) == 32768u); /* 0 dBFS bit-exact! */
    /* Touch is 5 steps (-15 dB) quieter than media level 10 */
    uint16_t rel = a2dp_client_q15_gain(&touch);
    double rel_db = 20.0 * log10((double)rel / 32768.0);
    assert(fabs(rel_db - (-15.0)) < 0.1);

    /* Mute ALWAYS zeroes output even with AVRCP Absolute Volume active */
    g_server.public_is_tx_mute = 1;
    assert(a2dp_client_q15_gain(&music) == 0u);
    g_server.public_is_tx_mute = 0;

    /* Mode B: Software fallback (g_tws_volume_relative = 1) */
    g_tws_volume_relative = 1;
    assert(a2dp_client_q15_gain(&music) == a2dp_volume_q15_gain(10));
    assert(a2dp_client_q15_gain(&touch) == a2dp_volume_q15_gain(5));

    /* Unpinned private_volume (0xFF) falls back to g_tws_volume */
    g_server.private_volume[AUDIO_TYPE_LOCAL_MUSIC] = 0xFF;
    g_tws_volume = 12;
    assert(a2dp_client_q15_gain(&music) == a2dp_volume_q15_gain(12));
    printf("PASS test_a2dp_q15_volume_curve\n");
}

int main(void)
{
    test_resample_dc_and_passthrough();
    test_resample_passband_and_aliasing();
    test_resample_long_run_zero_drift_and_chunk_invariance();
    test_music_resample_stereo_96k();
    test_epd_pcm_output_routes();
    test_a2dp_q15_volume_curve();
    printf("ALL AUDIO QUALITY HOST TESTS PASSED\n");
    return 0;
}
