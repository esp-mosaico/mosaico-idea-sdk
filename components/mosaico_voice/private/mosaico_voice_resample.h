/* Causal 3:2 decimator. Two fractional-delay FIR phases, 25 taps,
 * Hamming-windowed 7 kHz sinc at 24 kHz, each normalized to unity Q15.
 * The history survives packet boundaries and resets with the Opus decoder. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct { int16_t history[25]; unsigned phase; } voice_resample_t;

static inline size_t voice_resample_24_to_16(voice_resample_t *r, int16_t *pcm, size_t samples)
{
    static const int16_t taps[2][25] = {
        {0, 88, -74, -176, 350, 162, -937, 355, 1736, -2124, -2444, 9904, 19088, 9904, -2444, -2124, 1736, 355, -937, 162, 350, -176, -74, 88, 0},
        {-53, 69, 54, -234, 50, 542, -529, -763, 1654, 338, -3893, 2627, 16599, 16340, 2505, -3590, 300, 1416, -625, -412, 400, 34, -155, 36, 58},
    };
    size_t written = 0;
    for (size_t i = 0; i < samples; ++i) {
        memmove(r->history + 1, r->history, 24 * sizeof(int16_t));
        r->history[0] = pcm[i];
        unsigned phase = r->phase;
        r->phase = (phase + 1) % 3;
        if (phase == 1) continue;
        int64_t sum = 16384;
        for (size_t j = 0; j < 25; ++j)
            sum += (int32_t)r->history[j] * taps[phase == 2][j];
        sum >>= 15;
        pcm[written++] = sum < INT16_MIN ? INT16_MIN : sum > INT16_MAX ? INT16_MAX : (int16_t)sum;
    }
    return written;
}
