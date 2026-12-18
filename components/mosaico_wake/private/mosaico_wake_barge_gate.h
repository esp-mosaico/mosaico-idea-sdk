#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MOSAICO_WAKE_BARGE_SAMPLE_RATE_HZ 16000u
#define MOSAICO_WAKE_BARGE_WARMUP_MS 512u
#define MOSAICO_WAKE_BARGE_MIN_SPEECH_MS 256u
#define MOSAICO_WAKE_BARGE_DEFAULT_ABSOLUTE_LEVEL 128u
#define MOSAICO_WAKE_BARGE_DEFAULT_ECHO_MARGIN 1u
#define MOSAICO_WAKE_BARGE_DEFAULT_MIN_CALIBRATION_REFERENCE_LEVEL 1024u
#define MOSAICO_WAKE_BARGE_DEFAULT_MIN_REFERENCE_LEVEL 128u
#define MOSAICO_WAKE_BARGE_DEFAULT_MAX_RESIDUAL_RATIO_Q8 1024u
#define MOSAICO_WAKE_BARGE_DEFAULT_MAX_GAP_MS 96u
#define MOSAICO_WAKE_BARGE_CALIBRATION_BUCKETS 64u

#define MOSAICO_WAKE_BARGE_WARMUP_SAMPLES \
    ((MOSAICO_WAKE_BARGE_SAMPLE_RATE_HZ * MOSAICO_WAKE_BARGE_WARMUP_MS) / 1000u)
#define MOSAICO_WAKE_BARGE_MIN_SPEECH_SAMPLES \
    ((MOSAICO_WAKE_BARGE_SAMPLE_RATE_HZ * MOSAICO_WAKE_BARGE_MIN_SPEECH_MS) / 1000u)
#define MOSAICO_WAKE_BARGE_DEFAULT_MAX_GAP_SAMPLES \
    ((MOSAICO_WAKE_BARGE_SAMPLE_RATE_HZ * \
      MOSAICO_WAKE_BARGE_DEFAULT_MAX_GAP_MS) / 1000u)
#define MOSAICO_WAKE_BARGE_DEFAULT_MAX_CANDIDATE_SAMPLES \
    (MOSAICO_WAKE_BARGE_MIN_SPEECH_SAMPLES + \
     2u * MOSAICO_WAKE_BARGE_DEFAULT_MAX_GAP_SAMPLES)

/**
 * Pure playback-time near-end speech gate.
 *
 * post_level and reference_level must use the same non-negative level unit.
 * Warmup advances only while the playback reference is strong enough to
 * normalize safely. Accepted residual/reference ratios are capped and
 * accumulated into a sample-weighted histogram. The 90th percentile is used
 * instead of the maximum so an isolated low-reference or near-end transient
 * cannot poison the reply, while repeated echo excursions remain protective.
 * Each later frame projects that robust Q8 ratio back into the post_level unit
 * using its current reference level and adds one absolute-level headroom step
 * per configured margin step above one: a post level qualifies at
 * max(absolute_level, projected residual + (echo_margin - 1) *
 * absolute_level). This keeps quiet-reference qualification strict without a
 * residual-proportional penalty during a fresh, loud playback interval.
 *
 * The caller serializes access. A trigger is emitted once per allowed playback
 * interval and remains latched until allowed or reference_active becomes false.
 */
typedef struct {
    size_t required_warmup_samples;
    size_t required_speech_samples;
    uint32_t absolute_level;
    uint32_t echo_margin;
    uint32_t minimum_calibration_reference_level;
    uint32_t minimum_reference_level;
    uint32_t maximum_residual_ratio_q8;
    size_t maximum_speech_gap_samples;
    size_t maximum_candidate_samples;
} mosaico_wake_barge_gate_config_t;

typedef struct {
    mosaico_wake_barge_gate_config_t config;
    size_t warmup_samples;
    size_t speech_samples;
    size_t speech_gap_samples;
    size_t candidate_window_samples;
    uint32_t calibrated_residual_q8;
    size_t calibration_bucket_samples[
            MOSAICO_WAKE_BARGE_CALIBRATION_BUCKETS];
    uint32_t calibration_bucket_max_ratio_q8[
            MOSAICO_WAKE_BARGE_CALIBRATION_BUCKETS];
    bool reference_live;
    bool triggered;
    bool initialized;
} mosaico_wake_barge_gate_t;

/** Initialize a gate. Every configuration field must be nonzero. */
bool mosaico_wake_barge_gate_init(
        mosaico_wake_barge_gate_t *gate,
        const mosaico_wake_barge_gate_config_t *config);

/** Clear runtime qualification state while preserving the configuration. */
void mosaico_wake_barge_gate_reset(mosaico_wake_barge_gate_t *gate);

/** Return the threshold used by process_aligned(), or UINT32_MAX if non-live. */
uint32_t mosaico_wake_barge_gate_aligned_threshold(
        const mosaico_wake_barge_gate_t *gate,
        uint32_t reference_envelope_level);

/**
 * Process one post-AEC frame with an aligned raw reference and its held
 * envelope; return true exactly once when sustained near-end speech is
 * qualified. The raw level is used only as a freshness veto and must meet the
 * calibration reference floor. Non-live frames do not calibrate or add speech
 * evidence; they consume the ordinary bounded candidate gap instead.
 * Calibration and threshold projection continue to use the envelope so a
 * falling playback frame cannot underestimate delayed acoustic echo. Live
 * qualification uses the additive threshold returned by
 * mosaico_wake_barge_gate_aligned_threshold.
 */
bool mosaico_wake_barge_gate_process_aligned(
        mosaico_wake_barge_gate_t *gate,
        bool allowed,
        bool reference_active,
        bool vad_speech,
        uint32_t post_level,
        uint32_t raw_reference_level,
        uint32_t reference_envelope_level,
        size_t sample_count);
