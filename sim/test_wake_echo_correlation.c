#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mosaico_wake_echo_correlation.h"

#define FRAME_SAMPLES 512u
#define CHANNELS 2u

static uint32_t next_random(uint32_t *state)
{
    *state = *state * UINT32_C(1664525) + UINT32_C(1013904223);
    return *state;
}

static int16_t random_sample(uint32_t *state)
{
    return (int16_t)((int32_t)(next_random(state) >> 16) - 32768) / 2;
}

static void fill_reference(int16_t *frame, uint32_t *state)
{
    for (size_t index = 0; index < FRAME_SAMPLES; index++) {
        frame[index * CHANNELS] = 0;
        frame[index * CHANNELS + 1u] = random_sample(state);
    }
}

static int16_t delayed_reference(const int16_t *previous,
                                 const int16_t *current,
                                 size_t index,
                                 size_t lag)
{
    return index >= lag
            ? current[(index - lag) * CHANNELS + 1u]
            : previous[(FRAME_SAMPLES - lag + index) * CHANNELS + 1u];
}

static void test_delayed_and_inverted_echo_correlate(void)
{
    int16_t previous[FRAME_SAMPLES * CHANNELS];
    int16_t current[FRAME_SAMPLES * CHANNELS];
    uint32_t state = 1;
    fill_reference(previous, &state);
    fill_reference(current, &state);

    mosaico_wake_echo_correlation_t correlation = {0};
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, previous, FRAME_SAMPLES, CHANNELS, 0, 1).valid);

    /* A non-grid delay catches coarse-only lag searches that would report a
     * decorrelated false negative for broadband echo. */
    const size_t lag = 77u;
    for (size_t index = 0; index < FRAME_SAMPLES; index++) {
        current[index * CHANNELS] = delayed_reference(
                previous, current, index, lag);
    }
    mosaico_wake_echo_correlation_result_t result =
            mosaico_wake_echo_correlation_process(
                    &correlation, current, FRAME_SAMPLES, CHANNELS, 0, 1);
    assert(result.valid);
    assert(result.lag_samples == lag);
    assert(result.coefficient_q15 >= 32760u);

    fill_reference(previous, &state);
    fill_reference(current, &state);
    mosaico_wake_echo_correlation_reset(&correlation);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, previous, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    for (size_t index = 0; index < FRAME_SAMPLES; index++) {
        current[index * CHANNELS] = (int16_t)-delayed_reference(
                previous, current, index, lag);
    }
    result = mosaico_wake_echo_correlation_process(
            &correlation, current, FRAME_SAMPLES, CHANNELS, 0, 1);
    assert(result.valid);
    assert(result.lag_samples == lag);
    assert(result.coefficient_q15 >= 32760u);
}

static void test_independent_near_end_is_decorrelated(void)
{
    int16_t previous[FRAME_SAMPLES * CHANNELS];
    int16_t current[FRAME_SAMPLES * CHANNELS];
    uint32_t reference_state = 17;
    uint32_t microphone_state = 991;
    fill_reference(previous, &reference_state);
    fill_reference(current, &reference_state);
    for (size_t index = 0; index < FRAME_SAMPLES; index++) {
        previous[index * CHANNELS] = random_sample(&microphone_state);
        current[index * CHANNELS] = random_sample(&microphone_state);
    }

    mosaico_wake_echo_correlation_t correlation = {0};
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, previous, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    const mosaico_wake_echo_correlation_result_t result =
            mosaico_wake_echo_correlation_process(
                    &correlation, current, FRAME_SAMPLES, CHANNELS, 0, 1);
    assert(result.valid);
    assert(result.coefficient_q15 < 8000u);
}

static void test_dc_is_removed_and_reset_reprimes_history(void)
{
    int16_t previous[FRAME_SAMPLES * CHANNELS];
    int16_t current[FRAME_SAMPLES * CHANNELS];
    uint32_t state = 123;
    fill_reference(previous, &state);
    fill_reference(current, &state);
    const size_t lag = 32u;
    for (size_t index = 0; index < FRAME_SAMPLES; index++) {
        const int32_t reference = delayed_reference(
                previous, current, index, lag);
        current[index * CHANNELS] = (int16_t)(reference / 2 + 3000);
    }

    mosaico_wake_echo_correlation_t correlation = {0};
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, previous, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    mosaico_wake_echo_correlation_result_t result =
            mosaico_wake_echo_correlation_process(
                    &correlation, current, FRAME_SAMPLES, CHANNELS, 0, 1);
    assert(result.valid);
    assert(result.lag_samples == lag);
    assert(result.coefficient_q15 >= 32750u);

    mosaico_wake_echo_correlation_reset(&correlation);
    result = mosaico_wake_echo_correlation_process(
            &correlation, current, FRAME_SAMPLES, CHANNELS, 0, 1);
    assert(!result.valid);
}

static void test_invalid_and_zero_variance_fail_closed(void)
{
    int16_t frame[FRAME_SAMPLES * CHANNELS] = {0};
    mosaico_wake_echo_correlation_t correlation = {0};
    assert(!mosaico_wake_echo_correlation_process(
            NULL, frame, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, NULL, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, frame, 0, CHANNELS, 0, 1).valid);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, frame, FRAME_SAMPLES - 1u,
            CHANNELS, 0, 1).valid);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, frame, FRAME_SAMPLES, 1, 0, 0).valid);

    assert(!mosaico_wake_echo_correlation_process(
            &correlation, frame, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, frame, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
}

static void test_low_ac_energy_fails_closed(void)
{
    int16_t frame[FRAME_SAMPLES * CHANNELS];
    for (size_t index = 0; index < FRAME_SAMPLES; index++) {
        frame[index * CHANNELS] = (index & 1u) ? 1 : -1;
        frame[index * CHANNELS + 1u] = (index & 1u) ? -1 : 1;
    }
    mosaico_wake_echo_correlation_t correlation = {0};
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, frame, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, frame, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
}

static void test_clipped_input_fails_closed(void)
{
    int16_t previous[FRAME_SAMPLES * CHANNELS];
    int16_t current[FRAME_SAMPLES * CHANNELS];
    uint32_t state = 71;
    fill_reference(previous, &state);
    fill_reference(current, &state);
    for (size_t index = 0; index < FRAME_SAMPLES; index++) {
        previous[index * CHANNELS] = random_sample(&state);
        current[index * CHANNELS] = random_sample(&state);
    }

    mosaico_wake_echo_correlation_t correlation = {0};
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, previous, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    current[100u * CHANNELS] = INT16_MAX;
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, current, FRAME_SAMPLES, CHANNELS, 0, 1).valid);

    mosaico_wake_echo_correlation_reset(&correlation);
    current[100u * CHANNELS] = random_sample(&state);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, previous, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    current[(FRAME_SAMPLES - 1u) * CHANNELS + 1u] = INT16_MIN;
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, current, FRAME_SAMPLES, CHANNELS, 0, 1).valid);

    fill_reference(previous, &state);
    fill_reference(current, &state);
    for (size_t index = 0; index < FRAME_SAMPLES; index++) {
        previous[index * CHANNELS] = random_sample(&state);
        current[index * CHANNELS] = random_sample(&state);
    }
    previous[(FRAME_SAMPLES - 1u) * CHANNELS + 1u] = INT16_MAX;
    mosaico_wake_echo_correlation_reset(&correlation);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, previous, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
    assert(!mosaico_wake_echo_correlation_process(
            &correlation, current, FRAME_SAMPLES, CHANNELS, 0, 1).valid);
}

int main(void)
{
    test_delayed_and_inverted_echo_correlate();
    test_independent_near_end_is_decorrelated();
    test_dc_is_removed_and_reset_reprimes_history();
    test_invalid_and_zero_variance_fail_closed();
    test_low_ac_energy_fails_closed();
    test_clipped_input_fails_closed();
    puts("wake echo correlation tests passed");
    return 0;
}
