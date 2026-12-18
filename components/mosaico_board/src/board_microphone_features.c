/* Owns: the per-frame microphone and reference levels of the MR capture.
 * Tested by: microphone_feature_extraction (compiles it),
 * board_source_contracts. */
#include "board_microphone_features.h"

#include <limits.h>
#include <string.h>

typedef struct {
    int64_t sum;
    uint64_t square_sum;
    int32_t minimum;
    int32_t maximum;
} microphone_accumulator_t;

static uint16_t integer_square_root_u64(uint64_t value)
{
    uint64_t result = 0;
    uint64_t bit = UINT64_C(1) << 62;
    while (bit > value) bit >>= 2;
    while (bit != 0) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }
        bit >>= 2;
    }
    return (uint16_t)(result > UINT16_MAX ? UINT16_MAX : result);
}

static void accumulator_finish(const microphone_accumulator_t *accumulator,
                               size_t sample_count,
                               uint16_t *rms,
                               uint16_t *peak)
{
    uint64_t count = sample_count;
    uint64_t square_of_sum = (uint64_t)(
            accumulator->sum < 0 ? -accumulator->sum : accumulator->sum);
    square_of_sum *= square_of_sum;
    uint64_t variance_numerator = accumulator->square_sum * count;
    variance_numerator = variance_numerator > square_of_sum
                             ? variance_numerator - square_of_sum : 0;
    uint64_t variance = variance_numerator / (count * count);
    *rms = integer_square_root_u64(variance);

    if (peak == NULL) return;
    int64_t rounded_sum = accumulator->sum >= 0
            ? accumulator->sum + (int64_t)count / 2
            : accumulator->sum - (int64_t)count / 2;
    int32_t mean = (int32_t)(rounded_sum / (int64_t)count);
    uint32_t above = (uint32_t)(accumulator->maximum - mean);
    uint32_t below = (uint32_t)(mean - accumulator->minimum);
    uint32_t centered_peak = above > below ? above : below;
    *peak = (uint16_t)(centered_peak > UINT16_MAX
                               ? UINT16_MAX : centered_peak);
}

bool board_microphone_features_calculate(
        const int16_t *rmnm,
        size_t sample_count,
        board_microphone_features_t *out)
{
    if (rmnm == NULL || sample_count == 0 || out == NULL) return false;
    memset(out, 0, sizeof(*out));
    microphone_accumulator_t accumulators[3] = {
        {.minimum = INT16_MAX, .maximum = INT16_MIN},
        {.minimum = INT16_MAX, .maximum = INT16_MIN},
        {.minimum = INT16_MAX, .maximum = INT16_MIN},
    };
    /* [MOSAICO] Compacted MR frames: feature 0 = microphone (M), feature 1
     * reports the AEC reference loopback (single-mic board keeps the
     * two-channel product contract shape), feature 2 = reference again for
     * the legacy "raw reference" slot. */
    static const uint8_t rmnm_indices[3] = {0u, 1u, 1u};
    for (size_t index = 0; index < sample_count; index++) {
        const int16_t *frame =
                rmnm + index * BOARD_MICROPHONE_RMNM_CHANNELS;
        for (size_t feature = 0; feature < 3u; feature++) {
            int32_t sample = frame[rmnm_indices[feature]];
            microphone_accumulator_t *accumulator = &accumulators[feature];
            accumulator->sum += sample;
            accumulator->square_sum +=
                    (uint64_t)((int64_t)sample * sample);
            if (sample < accumulator->minimum) {
                accumulator->minimum = sample;
            }
            if (sample > accumulator->maximum) {
                accumulator->maximum = sample;
            }
        }
    }
    accumulator_finish(&accumulators[0], sample_count,
                       &out->microphone_rms_pcm[0],
                       &out->microphone_peak_pcm[0]);
    accumulator_finish(&accumulators[1], sample_count,
                       &out->microphone_rms_pcm[1],
                       &out->microphone_peak_pcm[1]);
    accumulator_finish(&accumulators[2], sample_count,
                       &out->reference_rms_pcm, NULL);
    return true;
}
