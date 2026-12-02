#ifndef MUSIC_RESAMPLE_H
#define MUSIC_RESAMPLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int32_t filter[8];
    int16_t pending;
    bool has_pending;
} music_resample_t;

/* Zero-initialize on open/seek. Convert in place, preserving an odd last input
 * until the next call. Returns output samples, at most ceil(count / 2). */
size_t music_resample_by2(music_resample_t *state, int16_t *pcm, size_t count);
/* Emit an odd final input by repeating it as the second sample of the pair.
 * Padding is not included in the decoder's source-sample progress. */
size_t music_resample_finish(music_resample_t *state, int16_t *pcm);

/* Interleaved stereo (L, R) equivalents using independent L/R filter states.
 * frames is the number of stereo frames (2 * frames int16 samples). */
size_t music_resample_by2_stereo(music_resample_t state[2], int16_t *pcm, size_t frames);
size_t music_resample_finish_stereo(music_resample_t state[2], int16_t *pcm);

#endif
