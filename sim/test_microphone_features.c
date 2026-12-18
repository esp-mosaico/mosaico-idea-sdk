#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "board_microphone_features.h"

/* [MOSAICO] Compacted MR frames: channel 0 = microphone, channel 1 = DAC
 * loopback reference. Feature slots: {mic, reference, reference}. */

static void test_dc_is_removed(void)
{
    const int16_t frames[][BOARD_MICROPHONE_RMNM_CHANNELS] = {
        {10000, 500},
        {10000, 500},
        {10000, 500},
        {10000, 500},
    };
    board_microphone_features_t features;
    assert(board_microphone_features_calculate(
            &frames[0][0], 4, &features));
    assert(features.microphone_rms_pcm[0] == 0);
    assert(features.microphone_rms_pcm[1] == 0);
    assert(features.microphone_peak_pcm[0] == 0);
    assert(features.microphone_peak_pcm[1] == 0);
    assert(features.reference_rms_pcm == 0);
}

static void test_slots_and_reference_are_independent(void)
{
    const int16_t frames[][BOARD_MICROPHONE_RMNM_CHANNELS] = {
        { 9000, -500},
        {11000,  500},
        { 9000, -500},
        {11000,  500},
    };
    board_microphone_features_t features;
    assert(board_microphone_features_calculate(
            &frames[0][0], 4, &features));
    assert(features.microphone_rms_pcm[0] == 1000);
    assert(features.microphone_rms_pcm[1] == 500);
    assert(features.microphone_peak_pcm[0] == 1000);
    assert(features.microphone_peak_pcm[1] == 500);
    assert(features.reference_rms_pcm == 500);
}

static void test_asymmetric_peak_uses_removed_mean(void)
{
    const int16_t frames[][BOARD_MICROPHONE_RMNM_CHANNELS] = {
        {0, 0},
        {0, 0},
        {0, 0},
        {4000, 0},
    };
    board_microphone_features_t features;
    assert(board_microphone_features_calculate(
            &frames[0][0], 4, &features));
    assert(features.microphone_rms_pcm[0] == 1732);
    assert(features.microphone_peak_pcm[0] == 3000);
    assert(features.microphone_rms_pcm[1] == 0);
    assert(features.microphone_peak_pcm[1] == 0);
}

static void test_invalid_input(void)
{
    board_microphone_features_t features;
    const int16_t frame[BOARD_MICROPHONE_RMNM_CHANNELS] = {0};
    assert(!board_microphone_features_calculate(NULL, 1, &features));
    assert(!board_microphone_features_calculate(frame, 0, &features));
    assert(!board_microphone_features_calculate(frame, 1, NULL));
}

int main(void)
{
    test_dc_is_removed();
    test_slots_and_reference_are_independent();
    test_asymmetric_peak_uses_removed_mean();
    test_invalid_input();
    puts("microphone features PASS");
    return 0;
}
