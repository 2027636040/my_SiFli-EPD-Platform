/* SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef READER57_EPD_WAVEFORM_H
#define READER57_EPD_WAVEFORM_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define EPD_WAVE_GL16_FAST 4

/* Calibrated text/menu composite; not an index in the vendor BIN. */
#define EPD_WAVE_TEXT 16
/* Built-in short-pulse binary waveforms (not indices in the vendor BIN). */
#define EPD_WAVE_DU_FAST 17
#define EPD_WAVE_A2_ULTRA 18

void ref57_wave_init(void);
int ref57_wave_prepare_mode(int mode);
int ref57_wave_get_selected_mode(void);
uint32_t ref57_wave_get_frames(void);
void ref57_wave_fill_lut(uint32_t *lut, uint32_t frame_num);
bool ref57_wave_mode_partial_diag_zero(int mode);
uint8_t ref57_wave_polish_half_phases(void);
void ref57_wave_set_temperature(int temp_c);
int ref57_wave_get_temperature(void);
void ref57_wave_set_fast_params(uint8_t du_fast_drive, uint8_t a2_ultra_drive,
                                bool gl_fast_bw_preshake);
void ref57_wave_get_fast_params(uint8_t *du_fast_drive, uint8_t *a2_ultra_drive,
                                bool *gl_fast_bw_preshake);
void ref57_wave_set_fast_profile(uint8_t du_b, uint8_t du_w, uint8_t du_pre,
                                 uint8_t a2_b, uint8_t a2_w, uint8_t a2_pre,
                                 bool gl_fast_bw_preshake);
void ref57_wave_get_fast_profile(uint8_t *du_b, uint8_t *du_w, uint8_t *du_pre,
                                 uint8_t *a2_b, uint8_t *a2_w, uint8_t *a2_pre,
                                 bool *gl_fast_bw_preshake);
#define EPD_WAVE_LEL_FAST 20u          /* 85.38 Hz (11.713 ms/frame) */
#define EPD_WAVE_LEL_FULL_DEFAULT 245u /* 55.03 Hz (18.173 ms/frame) */

void ref57_wave_set_full_boost(uint8_t extra_w, uint8_t extra_b);
void ref57_wave_get_full_boost(uint8_t *extra_w, uint8_t *extra_b);
void ref57_wave_set_full_lel(uint8_t lel);
uint8_t ref57_wave_get_full_lel(void);
uint8_t ref57_wave_frame_lel(uint32_t frame_num);

#ifdef __cplusplus
}
#endif
#endif
