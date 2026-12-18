#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MOSAICO_WAKE_ECHO_CORRELATION_MAX_LAG_SAMPLES 128u
#define MOSAICO_WAKE_ECHO_CORRELATION_LAG_STEP_SAMPLES 1u
#define MOSAICO_WAKE_ECHO_CORRELATION_Q15_ONE 32768u
#define MOSAICO_WAKE_ECHO_CORRELATION_FRAME_SAMPLES 512u
#define MOSAICO_WAKE_ECHO_CORRELATION_MIN_RMS_LEVEL 64u

typedef struct {
    int16_t reference_history[
            MOSAICO_WAKE_ECHO_CORRELATION_MAX_LAG_SAMPLES];
    size_t reference_history_samples;
} mosaico_wake_echo_correlation_t;

typedef struct {
    uint16_t coefficient_q15;
    uint16_t lag_samples;
    bool valid;
} mosaico_wake_echo_correlation_result_t;

/** Clear the delayed-reference history. */
void mosaico_wake_echo_correlation_reset(
        mosaico_wake_echo_correlation_t *correlation);

/**
 * Measure the maximum absolute, DC-removed normalized correlation between
 * microphone and delayed playback-reference samples in one interleaved frame.
 *
 * The first 512-sample frame after reset only primes reference history and
 * returns an invalid result. Later frames search non-negative reference delays
 * from zero through 8 ms at 16 kHz. The Mosaico MR loopback path measured
 * 27-36 samples during pure device playback; this bound retains more than 3x
 * timing headroom while keeping the synchronous capture-side cost below one
 * 32 ms frame. Low-AC-energy or clipped frames fail closed. Invalid arguments
 * also return an invalid result and leave existing history unchanged.
 */
mosaico_wake_echo_correlation_result_t
mosaico_wake_echo_correlation_process(
        mosaico_wake_echo_correlation_t *correlation,
        const int16_t *interleaved,
        size_t samples_per_channel,
        size_t channel_count,
        size_t microphone_channel,
        size_t reference_channel);
