#include "mosaico_wake_echo_correlation.h"

#include <limits.h>
#include <string.h>

static uint32_t integer_square_root_u64(uint64_t value)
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
    return result > UINT32_MAX ? UINT32_MAX : (uint32_t)result;
}

static int16_t delayed_reference_sample(
        const mosaico_wake_echo_correlation_t *correlation,
        const int16_t *interleaved,
        size_t channel_count,
        size_t reference_channel,
        size_t sample_index,
        size_t lag_samples)
{
    if (sample_index >= lag_samples) {
        return interleaved[(sample_index - lag_samples) * channel_count +
                           reference_channel];
    }
    const size_t history_offset = lag_samples - sample_index;
    return correlation->reference_history[
            correlation->reference_history_samples - history_offset];
}

static void update_reference_history(
        mosaico_wake_echo_correlation_t *correlation,
        const int16_t *interleaved,
        size_t samples_per_channel,
        size_t channel_count,
        size_t reference_channel)
{
    const size_t capacity = MOSAICO_WAKE_ECHO_CORRELATION_MAX_LAG_SAMPLES;
    if (samples_per_channel >= capacity) {
        const size_t first = samples_per_channel - capacity;
        for (size_t index = 0; index < capacity; index++) {
            correlation->reference_history[index] =
                    interleaved[(first + index) * channel_count +
                                reference_channel];
        }
        correlation->reference_history_samples = capacity;
        return;
    }

    const size_t retained = correlation->reference_history_samples <
            capacity - samples_per_channel
            ? correlation->reference_history_samples
            : capacity - samples_per_channel;
    if (retained != 0) {
        memmove(correlation->reference_history,
                correlation->reference_history +
                        correlation->reference_history_samples - retained,
                retained * sizeof(correlation->reference_history[0]));
    }
    for (size_t index = 0; index < samples_per_channel; index++) {
        correlation->reference_history[retained + index] =
                interleaved[index * channel_count + reference_channel];
    }
    correlation->reference_history_samples = retained + samples_per_channel;
}

void mosaico_wake_echo_correlation_reset(
        mosaico_wake_echo_correlation_t *correlation)
{
    if (correlation != NULL) {
        correlation->reference_history_samples = 0;
    }
}

mosaico_wake_echo_correlation_result_t
mosaico_wake_echo_correlation_process(
        mosaico_wake_echo_correlation_t *correlation,
        const int16_t *interleaved,
        size_t samples_per_channel,
        size_t channel_count,
        size_t microphone_channel,
        size_t reference_channel)
{
    mosaico_wake_echo_correlation_result_t result = {0};
    if (correlation == NULL || interleaved == NULL ||
            samples_per_channel !=
                    MOSAICO_WAKE_ECHO_CORRELATION_FRAME_SAMPLES ||
            channel_count < 2u ||
            microphone_channel >= channel_count ||
            reference_channel >= channel_count ||
            microphone_channel == reference_channel) {
        return result;
    }

    const bool history_ready = correlation->reference_history_samples ==
            MOSAICO_WAKE_ECHO_CORRELATION_MAX_LAG_SAMPLES;
    if (!history_ready) {
        update_reference_history(correlation, interleaved,
                                 samples_per_channel, channel_count,
                                 reference_channel);
        return result;
    }

    for (size_t index = 0;
            index < correlation->reference_history_samples; index++) {
        if (correlation->reference_history[index] == INT16_MIN ||
                correlation->reference_history[index] == INT16_MAX) {
            update_reference_history(correlation, interleaved,
                                     samples_per_channel, channel_count,
                                     reference_channel);
            return result;
        }
    }

    int64_t microphone_sum = 0;
    uint64_t microphone_square_sum = 0;
    for (size_t index = 0; index < samples_per_channel; index++) {
        const int32_t microphone = interleaved[
                index * channel_count + microphone_channel];
        const int32_t reference = interleaved[
                index * channel_count + reference_channel];
        if (microphone == INT16_MIN || microphone == INT16_MAX ||
                reference == INT16_MIN || reference == INT16_MAX) {
            update_reference_history(correlation, interleaved,
                                     samples_per_channel, channel_count,
                                     reference_channel);
            return result;
        }
        microphone_sum += microphone;
        microphone_square_sum +=
                (uint64_t)((int64_t)microphone * microphone);
    }
    const uint64_t count = samples_per_channel;
    const uint64_t microphone_sum_square = (uint64_t)(
            microphone_sum < 0 ? -microphone_sum : microphone_sum) *
            (uint64_t)(microphone_sum < 0
                    ? -microphone_sum : microphone_sum);
    const uint64_t microphone_variance_numerator =
            microphone_square_sum * count > microphone_sum_square
            ? microphone_square_sum * count - microphone_sum_square : 0;
    const uint64_t minimum_variance_numerator = count * count *
            MOSAICO_WAKE_ECHO_CORRELATION_MIN_RMS_LEVEL *
            MOSAICO_WAKE_ECHO_CORRELATION_MIN_RMS_LEVEL;
    if (microphone_variance_numerator < minimum_variance_numerator) {
        update_reference_history(correlation, interleaved,
                                 samples_per_channel, channel_count,
                                 reference_channel);
        return result;
    }
    const uint32_t microphone_norm = integer_square_root_u64(
            microphone_variance_numerator);

    uint32_t best_q15 = 0;
    size_t best_lag = 0;
    bool have_valid_lag = false;
    for (size_t lag = 0;
            lag <= MOSAICO_WAKE_ECHO_CORRELATION_MAX_LAG_SAMPLES;
            lag += MOSAICO_WAKE_ECHO_CORRELATION_LAG_STEP_SAMPLES) {
        int64_t reference_sum = 0;
        int64_t cross_sum = 0;
        uint64_t reference_square_sum = 0;
        for (size_t index = 0; index < samples_per_channel; index++) {
            const int32_t microphone = interleaved[
                    index * channel_count + microphone_channel];
            const int32_t reference = delayed_reference_sample(
                    correlation, interleaved, channel_count,
                    reference_channel, index, lag);
            reference_sum += reference;
            cross_sum += (int64_t)microphone * reference;
            reference_square_sum +=
                    (uint64_t)((int64_t)reference * reference);
        }

        const uint64_t reference_sum_magnitude = (uint64_t)(
                reference_sum < 0 ? -reference_sum : reference_sum);
        const uint64_t reference_sum_square =
                reference_sum_magnitude * reference_sum_magnitude;
        const uint64_t reference_variance_numerator =
                reference_square_sum * count > reference_sum_square
                ? reference_square_sum * count - reference_sum_square : 0;
        if (reference_variance_numerator < minimum_variance_numerator) {
            continue;
        }

        const int64_t covariance_signed = (int64_t)count * cross_sum -
                microphone_sum * reference_sum;
        const uint64_t covariance = (uint64_t)(covariance_signed < 0
                ? -covariance_signed : covariance_signed);
        const uint32_t reference_norm = integer_square_root_u64(
                reference_variance_numerator);
        const uint64_t denominator =
                (uint64_t)microphone_norm * reference_norm;
        if (denominator == 0) continue;
        const uint64_t scaled = covariance > (UINT64_MAX >> 15)
                ? UINT64_MAX : covariance << 15;
        uint64_t coefficient_q15 = scaled / denominator;
        if (coefficient_q15 > MOSAICO_WAKE_ECHO_CORRELATION_Q15_ONE) {
            coefficient_q15 = MOSAICO_WAKE_ECHO_CORRELATION_Q15_ONE;
        }
        have_valid_lag = true;
        if (coefficient_q15 > best_q15) {
            best_q15 = (uint32_t)coefficient_q15;
            best_lag = lag;
        }
    }

    update_reference_history(correlation, interleaved,
                             samples_per_channel, channel_count,
                             reference_channel);
    if (!have_valid_lag) return result;
    result.coefficient_q15 = (uint16_t)best_q15;
    result.lag_samples = (uint16_t)best_lag;
    result.valid = true;
    return result;
}
