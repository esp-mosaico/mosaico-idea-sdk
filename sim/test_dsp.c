// SPDX-License-Identifier: Apache-2.0
#include "mosaico_dsp.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void feed_sine(mosaico_dsp_t *d, float freq_hz, float amp, unsigned samples)
{
    int16_t buf[MOSAICO_DSP_WIN_SIZE];
    unsigned left = samples;
    unsigned n = 0;
    while (left > 0u) {
        unsigned chunk = (left > MOSAICO_DSP_WIN_SIZE) ? MOSAICO_DSP_WIN_SIZE : left;
        for (unsigned i = 0; i < chunk; ++i) {
            float v = sinf(6.28318531f * freq_hz * (float)(n + i) / (float)MOSAICO_DSP_SAMPLE_RATE);
            buf[i] = (int16_t)(v * amp * 32767.0f);
        }
        mosaico_dsp_feed(d, buf, chunk);
        n += chunk;
        left -= chunk;
    }
}

static void test_helpers(void)
{
    char name[16];
    mosaico_dsp_midi_name(69, false, name, sizeof(name));
    assert(strcmp(name, "A4") == 0);
    mosaico_dsp_midi_name(60, false, name, sizeof(name));
    assert(strcmp(name, "C4") == 0);
    mosaico_dsp_midi_name(61, false, name, sizeof(name));
    assert(strcmp(name, "C#4") == 0);
    mosaico_dsp_midi_name(61, true, name, sizeof(name));
    assert(strcmp(name, "Db4") == 0);
    mosaico_dsp_midi_name(-1, false, name, sizeof(name));
    assert(strcmp(name, "--") == 0);

    assert(fabsf(mosaico_dsp_midi_to_hz(69.0f, 440u) - 440.0f) < 0.01f);
    assert(fabsf(mosaico_dsp_midi_to_hz(60.0f, 440u) - 261.6256f) < 0.05f);
}

static void test_pitch_fft_and_clap(void)
{
    mosaico_dsp_t *d = (mosaico_dsp_t *)calloc(1u, sizeof(*d));
    assert(d != NULL);
    mosaico_dsp_init(d, 440u);

    /* Silence => no pitch detected, low dB(A) floor */
    int16_t zeros[MOSAICO_DSP_WIN_SIZE] = {0};
    mosaico_dsp_feed(d, zeros, MOSAICO_DSP_WIN_SIZE);
    mosaico_dsp_analyze(d);
    assert(d->midi_note == -1 && d->pitch_hz == 0.0f);
    assert(d->rms_dbfs <= -90.0f);
    assert(!d->clap_edge);

    /* 440 Hz A4 pure sine => accurate YIN pitch & MIDI 69 & chroma[9] peak */
    for (int f = 0; f < 4; ++f) {
        feed_sine(d, 440.0f, 0.5f, MOSAICO_DSP_WIN_SIZE);
        mosaico_dsp_analyze(d);
    }
    assert(d->midi_note == 69);
    assert(fabsf(d->pitch_hz - 440.0f) < 1.5f);
    assert(fabsf(d->cents) < 6.0f);
    assert(d->pitch_conf > 0.9f);
    assert(d->chroma12[9] > 0.8f); /* A is pitch class 9 */
    assert(d->db_fast > 60.0f && d->db_max >= d->db_fast);

    /* Early exit when no new samples arrived clears clap_edge without losing state */
    float prev_hz = d->pitch_hz;
    mosaico_dsp_analyze(d);
    assert(d->pitch_hz == prev_hz && !d->clap_edge);

    /* 261.63 Hz C4 */
    feed_sine(d, 261.6256f, 0.5f, MOSAICO_DSP_WIN_SIZE);
    mosaico_dsp_analyze(d);
    assert(d->midi_note == 60);
    assert(fabsf(d->pitch_hz - 261.6256f) < 1.5f);

    /* Reset stats pins db_max/db_avg to current db_fast */
    mosaico_dsp_reset_stats(d);
    assert(d->db_max == d->db_fast && d->db_avg == d->db_fast && d->db_avg_n == 1u);

    /* Advance beyond clap debounce (2800 samples) with silence, then burst wideband transient */
    for (int i = 0; i < 8; ++i) {
        mosaico_dsp_feed(d, zeros, MOSAICO_DSP_WIN_SIZE);
        mosaico_dsp_analyze_ex(d, false);
    }
    int16_t burst[MOSAICO_DSP_WIN_SIZE];
    uint32_t rng = 0x12345678u;
    for (unsigned i = 0; i < MOSAICO_DSP_WIN_SIZE; ++i) {
        rng = rng * 1664525u + 1013904223u;
        burst[i] = (int16_t)(((int32_t)(rng >> 16) - 32768) / 2);
    }
    mosaico_dsp_feed(d, burst, MOSAICO_DSP_WIN_SIZE);
    mosaico_dsp_analyze_ex(d, false);
    assert(d->clap_edge && d->onset_flux > 0.35f);

    free(d);
}

int main(void)
{
    test_helpers();
    test_pitch_fft_and_clap();
    printf("[PASS] mosaico_dsp\n");
    return 0;
}
