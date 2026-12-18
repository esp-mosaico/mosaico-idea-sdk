// SPDX-License-Identifier: Apache-2.0
/**
 * Real-time 16 kHz audio DSP engine (pure float, zero soft-float double):
 *  - 512-sample YIN pitch detector with parabolic interpolation (+/-1 cent)
 *  - 256-point radix-2 FFT + Hann window + A-weighting dB(A) (Fast/Slow)
 *  - 32-band spectrum, 12-pitch chroma, zero-crossing scope, onset/clap flux
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_DSP_SAMPLE_RATE 16000u
#define MOSAICO_DSP_WIN_SIZE    512u
#define MOSAICO_DSP_FFT_SIZE    256u
#define MOSAICO_DSP_YIN_MAX_LAG 296u

typedef struct mosaico_dsp {
#ifdef ESP_PLATFORM
    portMUX_TYPE ring_lock;
#endif
    int16_t ring[MOSAICO_DSP_WIN_SIZE];
    uint16_t write_pos;
    uint32_t sample_seq;
    uint32_t last_analyzed_seq;
    bool last_analyzed_yin;
    bool active;

    /* Precomputed tables & scratch buffers (allocate struct in PSRAM on MCU) */
    float hann_win[MOSAICO_DSP_FFT_SIZE];
    float a_weight[MOSAICO_DSP_FFT_SIZE / 2];
    float work_x[MOSAICO_DSP_WIN_SIZE];
    float work_re[MOSAICO_DSP_FFT_SIZE];
    float work_im[MOSAICO_DSP_FFT_SIZE];
    float work_diff[MOSAICO_DSP_YIN_MAX_LAG];
    float work_cmnd[MOSAICO_DSP_YIN_MAX_LAG];

    /* Pitch detection (YIN) */
    float pitch_hz;
    float pitch_conf;      /* 0..1 */
    int8_t midi_note;      /* -1 if none, else 24..96 */
    float cents;           /* -50..+50 */
    uint16_t a4_hz;        /* 415..446 */

    /* Level & A-weighted dB */
    float rms_dbfs;        /* -96..0 */
    float db_fast;         /* approx dB(A) SPL reference (28..118) */
    float db_slow;
    float db_max;
    float db_avg;
    uint32_t db_avg_n;

    /* Spectrum & visualizers */
    float bands32[32];
    float peaks32[32];
    float chroma12[12];
    int16_t scope_wave[128];
    float onset_flux;
    float prev_mag[MOSAICO_DSP_FFT_SIZE / 2];
    bool clap_edge;
    uint32_t last_clap_seq;
} mosaico_dsp_t;

void mosaico_dsp_init(mosaico_dsp_t *d, uint16_t a4_hz);
void mosaico_dsp_reset_stats(mosaico_dsp_t *d);
/* Feed mono 16 kHz PCM samples (called from mic tap or host simulator). */
void mosaico_dsp_feed(mosaico_dsp_t *d, const int16_t *pcm, size_t count);
/* Run FFT (+ optional YIN pitch) analysis on the latest 512 samples. */
void mosaico_dsp_analyze_ex(mosaico_dsp_t *d, bool run_yin);
void mosaico_dsp_analyze(mosaico_dsp_t *d);
/* Helper: format MIDI note name ("C4", "F#3", etc., sharp/flat selectable). */
void mosaico_dsp_midi_name(int midi, bool use_flat, char *out, size_t cap);
/* Helper: convert MIDI note to frequency given A4 reference. */
float mosaico_dsp_midi_to_hz(float midi, uint16_t a4_hz);

#ifdef __cplusplus
}
#endif
