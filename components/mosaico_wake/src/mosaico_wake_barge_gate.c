#include "mosaico_wake_barge_gate.h"

#include <limits.h>
#include <string.h>

static size_t add_saturating_to_limit(size_t value,
                                      size_t increment,
                                      size_t limit)
{
    if (value >= limit || increment >= limit - value) {
        return limit;
    }
    return value + increment;
}

static uint32_t level_ratio_q8(uint32_t post_level,
                               uint32_t reference_level)
{
    if (reference_level == 0) {
        return 0;
    }
    const uint64_t scaled = (uint64_t)post_level << 8;
    const uint64_t ratio = scaled / reference_level;
    return ratio > UINT32_MAX ? UINT32_MAX : (uint32_t)ratio;
}

static size_t calibration_bucket_index(
        const mosaico_wake_barge_gate_t *gate,
        uint32_t ratio_q8)
{
    const uint64_t domain =
            (uint64_t)gate->config.maximum_residual_ratio_q8 + 1u;
    size_t index = (size_t)(((uint64_t)ratio_q8 *
            MOSAICO_WAKE_BARGE_CALIBRATION_BUCKETS) / domain);
    return index < MOSAICO_WAKE_BARGE_CALIBRATION_BUCKETS
            ? index : MOSAICO_WAKE_BARGE_CALIBRATION_BUCKETS - 1u;
}

static void finish_calibration(mosaico_wake_barge_gate_t *gate)
{
    /* ceil(9 * samples / 10), written without a multiplying overflow. */
    const size_t ninetieth_percentile_rank =
            gate->warmup_samples - gate->warmup_samples / 10u;
    size_t cumulative = 0;
    for (size_t index = 0;
            index < MOSAICO_WAKE_BARGE_CALIBRATION_BUCKETS; index++) {
        cumulative = add_saturating_to_limit(
                cumulative, gate->calibration_bucket_samples[index],
                gate->warmup_samples);
        if (cumulative >= ninetieth_percentile_rank) {
            gate->calibrated_residual_q8 =
                    gate->calibration_bucket_max_ratio_q8[index];
            return;
        }
    }

    /* Every accepted warmup sample is assigned to one bucket. Keep an
     * impossible accounting mismatch fail-closed rather than underestimating
     * echo. */
    gate->calibrated_residual_q8 =
            gate->config.maximum_residual_ratio_q8;
}

static void record_calibration(mosaico_wake_barge_gate_t *gate,
                               uint32_t post_level,
                               uint32_t reference_level,
                               size_t sample_count)
{
    const size_t remaining = gate->config.required_warmup_samples -
            gate->warmup_samples;
    const size_t accepted_samples = sample_count < remaining
            ? sample_count : remaining;
    if (accepted_samples == 0) return;

    uint32_t ratio_q8 = level_ratio_q8(post_level, reference_level);
    if (ratio_q8 > gate->config.maximum_residual_ratio_q8) {
        ratio_q8 = gate->config.maximum_residual_ratio_q8;
    }
    const size_t bucket = calibration_bucket_index(gate, ratio_q8);
    gate->calibration_bucket_samples[bucket] = add_saturating_to_limit(
            gate->calibration_bucket_samples[bucket], accepted_samples,
            gate->config.required_warmup_samples);
    if (ratio_q8 > gate->calibration_bucket_max_ratio_q8[bucket]) {
        gate->calibration_bucket_max_ratio_q8[bucket] = ratio_q8;
    }
    gate->warmup_samples += accepted_samples;
    if (gate->warmup_samples == gate->config.required_warmup_samples) {
        finish_calibration(gate);
    }
}

static uint32_t multiply_saturating(uint32_t value, uint32_t multiplier)
{
    return multiplier != 0 && value > UINT32_MAX / multiplier
            ? UINT32_MAX : value * multiplier;
}

static uint32_t add_u32_saturating(uint32_t left, uint32_t right)
{
    return right > UINT32_MAX - left ? UINT32_MAX : left + right;
}

static uint32_t residual_level(uint32_t reference_level,
                               uint32_t calibrated_ratio_q8)
{
    const uint64_t projected =
            ((uint64_t)reference_level * calibrated_ratio_q8) >> 8;
    return projected > UINT32_MAX ? UINT32_MAX : (uint32_t)projected;
}

static void reset_speech_candidate(mosaico_wake_barge_gate_t *gate)
{
    gate->speech_samples = 0;
    gate->speech_gap_samples = 0;
    gate->candidate_window_samples = 0;
}

uint32_t mosaico_wake_barge_gate_aligned_threshold(
        const mosaico_wake_barge_gate_t *gate,
        uint32_t reference_envelope_level)
{
    if (gate == NULL || !gate->initialized || !gate->reference_live) {
        return UINT32_MAX;
    }
    if (gate->warmup_samples < gate->config.required_warmup_samples ||
            reference_envelope_level < gate->config.minimum_reference_level) {
        return UINT32_MAX;
    }

    const uint32_t residual = residual_level(
            reference_envelope_level, gate->calibrated_residual_q8);
    const uint32_t margin_steps = gate->config.echo_margin - 1u;
    const uint32_t headroom = multiply_saturating(
            gate->config.absolute_level, margin_steps);
    const uint32_t threshold = add_u32_saturating(residual, headroom);
    return threshold > gate->config.absolute_level
            ? threshold : gate->config.absolute_level;
}

bool mosaico_wake_barge_gate_init(
        mosaico_wake_barge_gate_t *gate,
        const mosaico_wake_barge_gate_config_t *config)
{
    if (gate == NULL) {
        return false;
    }
    memset(gate, 0, sizeof(*gate));
    if (config == NULL || config->required_warmup_samples == 0 ||
            config->required_speech_samples == 0 ||
            config->absolute_level == 0 || config->echo_margin == 0 ||
            config->minimum_calibration_reference_level == 0 ||
            config->minimum_reference_level == 0 ||
            config->minimum_calibration_reference_level <
                    config->minimum_reference_level ||
            config->maximum_residual_ratio_q8 == 0 ||
            config->maximum_speech_gap_samples == 0 ||
            config->maximum_candidate_samples <
                    config->required_speech_samples ||
            config->maximum_speech_gap_samples >=
                    config->maximum_candidate_samples) {
        return false;
    }
    gate->config = *config;
    gate->initialized = true;
    return true;
}

void mosaico_wake_barge_gate_reset(mosaico_wake_barge_gate_t *gate)
{
    if (gate != NULL) {
        gate->warmup_samples = 0;
        reset_speech_candidate(gate);
        gate->calibrated_residual_q8 = 0;
        memset(gate->calibration_bucket_samples, 0,
               sizeof(gate->calibration_bucket_samples));
        memset(gate->calibration_bucket_max_ratio_q8, 0,
               sizeof(gate->calibration_bucket_max_ratio_q8));
        gate->reference_live = false;
        gate->triggered = false;
    }
}

static bool process_frame(
        mosaico_wake_barge_gate_t *gate,
        bool allowed,
        bool reference_active,
        bool vad_speech,
        uint32_t post_level,
        uint32_t reference_level,
        size_t sample_count)
{
    if (gate == NULL || !gate->initialized) {
        return false;
    }
    if (!allowed || !reference_active) {
        /* Idle fetches are continuous. Avoid clearing the histogram on every
         * frame once the preceding playback interval is already pristine. */
        if (gate->warmup_samples != 0 || gate->speech_samples != 0 ||
                gate->candidate_window_samples != 0 ||
                gate->calibrated_residual_q8 != 0 || gate->triggered) {
            mosaico_wake_barge_gate_reset(gate);
        }
        return false;
    }
    if (gate->triggered) {
        return false;
    }
    if (gate->warmup_samples < gate->config.required_warmup_samples) {
        if (reference_level <
                gate->config.minimum_calibration_reference_level) {
            /* Weak playback has an unstable normalized ratio. Do not let it
             * enter the reply calibration histogram. */
            reset_speech_candidate(gate);
            return false;
        }
        record_calibration(gate, post_level, reference_level, sample_count);
        reset_speech_candidate(gate);
        return false;
    }

    if (reference_level < gate->config.minimum_reference_level) {
        /* Qualification can use a quieter aligned reference than calibration,
         * but still needs enough signal to project a safe echo threshold. */
        reset_speech_candidate(gate);
        return false;
    }

    const uint32_t threshold_level =
            mosaico_wake_barge_gate_aligned_threshold(gate, reference_level);
    const bool eligible = vad_speech && post_level >= threshold_level;
    if (gate->candidate_window_samples == 0 && !eligible) {
        return false;
    }

    if (!eligible) {
        const size_t gap_remaining =
                gate->config.maximum_speech_gap_samples -
                gate->speech_gap_samples;
        const size_t window_remaining =
                gate->config.maximum_candidate_samples -
                gate->candidate_window_samples;
        if (sample_count > gap_remaining ||
                sample_count > window_remaining) {
            reset_speech_candidate(gate);
            return false;
        }
        gate->speech_gap_samples += sample_count;
        gate->candidate_window_samples += sample_count;
        return false;
    }

    gate->speech_gap_samples = 0;
    size_t remaining = sample_count;
    while (remaining != 0) {
        if (gate->candidate_window_samples >=
                gate->config.maximum_candidate_samples) {
            reset_speech_candidate(gate);
        }
        const size_t speech_remaining =
                gate->config.required_speech_samples - gate->speech_samples;
        const size_t window_remaining =
                gate->config.maximum_candidate_samples -
                gate->candidate_window_samples;
        size_t accepted = remaining < speech_remaining
                ? remaining : speech_remaining;
        if (accepted > window_remaining) accepted = window_remaining;
        gate->speech_samples += accepted;
        gate->candidate_window_samples += accepted;
        remaining -= accepted;
        if (gate->speech_samples >= gate->config.required_speech_samples) {
            gate->triggered = true;
            return true;
        }
        if (accepted == 0 || gate->candidate_window_samples >=
                gate->config.maximum_candidate_samples) {
            reset_speech_candidate(gate);
        }
    }
    return false;
}

bool mosaico_wake_barge_gate_process_aligned(
        mosaico_wake_barge_gate_t *gate,
        bool allowed,
        bool reference_active,
        bool vad_speech,
        uint32_t post_level,
        uint32_t raw_reference_level,
        uint32_t reference_envelope_level,
        size_t sample_count)
{
    if (gate == NULL || !gate->initialized) {
        return false;
    }
    if (!allowed || !reference_active) {
        return process_frame(
                gate, allowed, reference_active, false, post_level,
                reference_envelope_level, sample_count);
    }

    gate->reference_live =
            raw_reference_level >=
                    gate->config.minimum_calibration_reference_level;

    if (!gate->reference_live && gate->warmup_samples <
            gate->config.required_warmup_samples) {
        /* Preserve any valid histogram already collected, but never learn a
         * residual ratio from a stale or weak reference interval. */
        return process_frame(
                gate, true, true, false, post_level, 0, sample_count);
    }
    return process_frame(
            gate, true, true, vad_speech && gate->reference_live,
            post_level, reference_envelope_level, sample_count);
}
