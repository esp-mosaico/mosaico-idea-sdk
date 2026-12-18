#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "mosaico_wake_barge_gate.h"
#include "mosaico_wake_reference_envelope.h"

#define TEN_MS_SAMPLES 160u
#define FEED_SAMPLES 320u
#define FRAME_SAMPLES 512u
#define WARMUP_FRAMES \
    (MOSAICO_WAKE_BARGE_WARMUP_SAMPLES / FRAME_SAMPLES)
#define SPEECH_FRAMES \
    (MOSAICO_WAKE_BARGE_MIN_SPEECH_SAMPLES / FRAME_SAMPLES)

static const mosaico_wake_barge_gate_config_t DEFAULT_CONFIG = {
    .required_warmup_samples = MOSAICO_WAKE_BARGE_WARMUP_SAMPLES,
    .required_speech_samples = MOSAICO_WAKE_BARGE_MIN_SPEECH_SAMPLES,
    .absolute_level = MOSAICO_WAKE_BARGE_DEFAULT_ABSOLUTE_LEVEL,
    .echo_margin = MOSAICO_WAKE_BARGE_DEFAULT_ECHO_MARGIN,
    .minimum_calibration_reference_level =
            MOSAICO_WAKE_BARGE_DEFAULT_MIN_CALIBRATION_REFERENCE_LEVEL,
    .minimum_reference_level =
            MOSAICO_WAKE_BARGE_DEFAULT_MIN_REFERENCE_LEVEL,
    .maximum_residual_ratio_q8 =
            MOSAICO_WAKE_BARGE_DEFAULT_MAX_RESIDUAL_RATIO_Q8,
    .maximum_speech_gap_samples =
            MOSAICO_WAKE_BARGE_DEFAULT_MAX_GAP_SAMPLES,
    .maximum_candidate_samples =
            MOSAICO_WAKE_BARGE_DEFAULT_MAX_CANDIDATE_SAMPLES,
};

static mosaico_wake_barge_gate_t new_gate(void)
{
    mosaico_wake_barge_gate_t gate;
    assert(mosaico_wake_barge_gate_init(&gate, &DEFAULT_CONFIG));
    return gate;
}

static mosaico_wake_barge_gate_t new_gate_with_margin(uint32_t echo_margin)
{
    mosaico_wake_barge_gate_config_t config = DEFAULT_CONFIG;
    config.echo_margin = echo_margin;
    mosaico_wake_barge_gate_t gate;
    assert(mosaico_wake_barge_gate_init(&gate, &config));
    return gate;
}

/* The production path with a fresh raw reference: the frame is live and its
 * reference level is the envelope the threshold projects. With the default
 * echo margin of one the threshold is max(absolute level, projected residual). */
static bool process_live(mosaico_wake_barge_gate_t *gate,
                         bool allowed,
                         bool reference_active,
                         bool vad_speech,
                         uint32_t post_level,
                         uint32_t reference_level,
                         size_t sample_count)
{
    const uint32_t live_floor = gate->config.minimum_calibration_reference_level;
    const uint32_t raw_reference_level =
            reference_level > live_floor ? reference_level : live_floor;
    return mosaico_wake_barge_gate_process_aligned(
            gate, allowed, reference_active, vad_speech, post_level,
            raw_reference_level, reference_level, sample_count);
}

static void assert_envelopes_equal(
        const mosaico_wake_reference_envelope_t *left,
        const mosaico_wake_reference_envelope_t *right)
{
    assert(left->level == right->level);
    assert(left->release_peak_level == right->release_peak_level);
    assert(left->hold_samples_remaining == right->hold_samples_remaining);
    assert(left->release_samples_elapsed == right->release_samples_elapsed);
}

static void test_reference_envelope_attack_hold_and_release(void)
{
    mosaico_wake_reference_envelope_t envelope = {0};
    assert(mosaico_wake_reference_envelope_process(
            &envelope, 2048, FEED_SAMPLES) == 2048);
    assert(envelope.hold_samples_remaining ==
           MOSAICO_WAKE_REFERENCE_ENVELOPE_HOLD_SAMPLES);

    assert(mosaico_wake_reference_envelope_process(
            &envelope, 0,
            MOSAICO_WAKE_REFERENCE_ENVELOPE_HOLD_SAMPLES) == 2048);
    assert(envelope.hold_samples_remaining == 0);
    assert(envelope.release_samples_elapsed == 0);

    const uint32_t first_release =
            mosaico_wake_reference_envelope_process(&envelope, 0, 1);
    assert(first_release < 2048);
    assert(first_release > 0);
    assert(mosaico_wake_reference_envelope_process(
            &envelope, 0,
            MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_SAMPLES - 1u) == 0);
    assert(envelope.release_samples_elapsed ==
           MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_SAMPLES);

    mosaico_wake_reference_envelope_reset(&envelope);
    assert(envelope.level == 0);
    assert(mosaico_wake_reference_envelope_process(NULL, UINT32_MAX,
                                                    SIZE_MAX) == 0);
}

static void test_reference_envelope_split_10ms_is_equivalent(void)
{
    mosaico_wake_reference_envelope_t whole = {0};
    mosaico_wake_reference_envelope_t split = {0};

    assert(mosaico_wake_reference_envelope_process(
            &whole, 2048, FEED_SAMPLES) == 2048);
    assert(mosaico_wake_reference_envelope_process(
            &split, 2048, TEN_MS_SAMPLES) == 2048);
    assert(mosaico_wake_reference_envelope_process(
            &split, 2048, TEN_MS_SAMPLES) == 2048);
    assert_envelopes_equal(&whole, &split);

    for (size_t frame = 0; frame < 40; frame++) {
        const uint32_t reference = frame == 30 ? 512u : 0u;
        const uint32_t whole_level =
                mosaico_wake_reference_envelope_process(
                        &whole, reference, FEED_SAMPLES);
        assert(mosaico_wake_reference_envelope_process(
                &split, reference, TEN_MS_SAMPLES) != UINT32_MAX);
        const uint32_t split_level =
                mosaico_wake_reference_envelope_process(
                        &split, reference, TEN_MS_SAMPLES);
        assert(whole_level == split_level);
        assert_envelopes_equal(&whole, &split);
    }
}

static void test_reference_envelope_saturation_boundaries(void)
{
    mosaico_wake_reference_envelope_t envelope = {0};
    assert(mosaico_wake_reference_envelope_process(
            &envelope, UINT32_MAX, 0) == UINT32_MAX);
    assert(mosaico_wake_reference_envelope_process(
            &envelope, 0, SIZE_MAX) == 0);
    assert(envelope.hold_samples_remaining == 0);
    assert(envelope.release_samples_elapsed ==
           MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_SAMPLES);
    assert(mosaico_wake_reference_envelope_process(
            &envelope, UINT32_MAX, 0) == UINT32_MAX);
}

static void warm_up(mosaico_wake_barge_gate_t *gate,
                    uint32_t post_level,
                    uint32_t reference_level)
{
    assert(reference_level != 0);
    if (reference_level < gate->config.minimum_calibration_reference_level) {
        const uint32_t scale =
                (gate->config.minimum_calibration_reference_level +
                 reference_level - 1u) / reference_level;
        assert(post_level <= UINT32_MAX / scale);
        assert(reference_level <= UINT32_MAX / scale);
        post_level *= scale;
        reference_level *= scale;
    }
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!process_live(
                gate, true, true, true, post_level, reference_level,
                FRAME_SAMPLES));
    }
    assert(gate->warmup_samples == gate->config.required_warmup_samples);
}

static void test_echo_only_never_triggers(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    warm_up(&gate, 100, 256); /* residual ratio = 100 Q8 */
    const uint32_t threshold = mosaico_wake_barge_gate_aligned_threshold(&gate, 256);
    assert(threshold > 0);

    for (size_t frame = 0; frame < 100; frame++) {
        assert(!process_live(
                &gate, true, true, true, threshold - 1u, 256,
                FRAME_SAMPLES));
    }
    assert(!gate.triggered);
    assert(gate.speech_samples == 0);
}

static void test_256ms_near_end_speech_triggers_once(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    warm_up(&gate, 100, 256);

    for (size_t frame = 0; frame < SPEECH_FRAMES - 1; frame++) {
        assert(!process_live(
                &gate, true, true, true, 450, 256, FRAME_SAMPLES));
    }
    assert(process_live(
            &gate, true, true, true, 450, 256, FRAME_SAMPLES));
    assert(gate.triggered);
    /* Latched: another full span of qualifying speech in the same playback
     * interval does not trigger again. */
    assert(!process_live(
            &gate, true, true, true, 450, 256,
            gate.config.required_speech_samples));
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX, 1, SIZE_MAX));
}

static void test_bounded_gap_preserves_candidate_without_counting_as_speech(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    warm_up(&gate, 50, 256);

    /* 96 ms eligible + 32 ms gap + 96 ms eligible + 32 ms gap +
     * 64 ms eligible: 256 ms of evidence inside a 320 ms window. */
    assert(!process_live(
            &gate, true, true, true, 450, 256, 3u * FRAME_SAMPLES));
    const size_t speech_before_gap = gate.speech_samples;
    assert(!process_live(
            &gate, true, true, false, 450, 256, FRAME_SAMPLES));
    assert(gate.speech_samples == speech_before_gap);
    assert(!process_live(
            &gate, true, true, true, 450, 256, 3u * FRAME_SAMPLES));
    assert(!process_live(
            &gate, true, true, true, 0, 256, FRAME_SAMPLES));
    assert(process_live(
            &gate, true, true, true, 450, 256, 2u * FRAME_SAMPLES));
    assert(gate.candidate_window_samples == 10u * FRAME_SAMPLES);
}

static void test_gap_and_candidate_window_boundaries(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    warm_up(&gate, 50, 256);
    assert(!process_live(
            &gate, true, true, true, 450, 256, FRAME_SAMPLES));
    assert(!process_live(
            &gate, true, true, false, 450, 256,
            gate.config.maximum_speech_gap_samples));
    assert(gate.speech_samples == FRAME_SAMPLES);
    assert(gate.speech_gap_samples ==
           gate.config.maximum_speech_gap_samples);
    assert(!process_live(
            &gate, true, true, false, 450, 256, 1));
    assert(gate.speech_samples == 0);
    assert(gate.candidate_window_samples == 0);

    for (size_t burst = 0; burst < 3; burst++) {
        assert(!process_live(
                &gate, true, true, true, 450, 256, FRAME_SAMPLES));
        assert(!process_live(
                &gate, true, true, false, 0, 256,
                gate.config.maximum_speech_gap_samples));
    }
    assert(!process_live(
            &gate, true, true, true, 450, 256, FRAME_SAMPLES));
    assert(!process_live(
            &gate, true, true, false, 0, 256, FRAME_SAMPLES));
    assert(gate.candidate_window_samples ==
           gate.config.maximum_candidate_samples);
    assert(gate.speech_samples < gate.config.required_speech_samples);
    assert(!process_live(
            &gate, true, true, true, 450, 256, FRAME_SAMPLES));
    assert(gate.speech_samples == FRAME_SAMPLES);
    assert(gate.candidate_window_samples == FRAME_SAMPLES);
}

static void test_missing_reference_fails_closed(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    warm_up(&gate, 50, 256);
    assert(mosaico_wake_barge_gate_aligned_threshold(&gate, 0) == UINT32_MAX);
    assert(mosaico_wake_barge_gate_aligned_threshold(
            &gate, gate.config.minimum_reference_level - 1u) == UINT32_MAX);
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX,
            gate.config.minimum_reference_level - 1u, SIZE_MAX));
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX, 0, SIZE_MAX));
    assert(!gate.triggered);
    assert(gate.speech_samples == 0);
    assert(gate.warmup_samples == gate.config.required_warmup_samples);
}

static void test_weak_reference_never_advances_calibration(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    assert(gate.config.minimum_calibration_reference_level == 1024u);
    assert(gate.config.minimum_reference_level == 128u);
    assert(mosaico_wake_barge_gate_aligned_threshold(&gate, UINT32_MAX) ==
           UINT32_MAX);
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX, 0, SIZE_MAX));
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX,
            gate.config.minimum_reference_level - 1u, SIZE_MAX));
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX,
            gate.config.minimum_calibration_reference_level - 1u,
            SIZE_MAX));
    assert(gate.warmup_samples == 0);
    assert(gate.calibrated_residual_q8 == 0);

    assert(!process_live(
            &gate, true, true, true, 256,
            gate.config.minimum_calibration_reference_level,
            gate.config.required_warmup_samples - 1u));
    assert(gate.warmup_samples == gate.config.required_warmup_samples - 1u);
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX, 0, SIZE_MAX));
    assert(gate.warmup_samples == gate.config.required_warmup_samples - 1u);
    assert(!process_live(
            &gate, true, true, true, 256,
            gate.config.minimum_calibration_reference_level, 1));
    assert(gate.warmup_samples == gate.config.required_warmup_samples);
    assert(gate.calibrated_residual_q8 == 64);
    assert(mosaico_wake_barge_gate_aligned_threshold(
            &gate, gate.config.minimum_reference_level) != UINT32_MAX);
    assert(process_live(
            &gate, true, true, true, gate.config.absolute_level,
            gate.config.minimum_reference_level,
            gate.config.required_speech_samples));
}

static void warm_up_cross_scale(mosaico_wake_barge_gate_t *gate)
{
    static const uint32_t REFERENCES[] = {1024, 2048, 4096, 8192};
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        const uint32_t reference = REFERENCES[
                frame % (sizeof(REFERENCES) / sizeof(REFERENCES[0]))];
        assert(!process_live(
                gate, true, true, true, reference / 4u, reference,
                FRAME_SAMPLES));
    }
    assert(gate->calibrated_residual_q8 == 64);
}

static void test_cross_scale_calibration_projects_current_reference(void)
{
    mosaico_wake_barge_gate_t medium = new_gate();
    warm_up_cross_scale(&medium);
    const uint32_t medium_threshold =
            mosaico_wake_barge_gate_aligned_threshold(&medium, 512);
    assert(medium_threshold > 0);
    assert(!process_live(
            &medium, true, true, true, medium_threshold - 1u, 512,
            medium.config.required_speech_samples));
    assert(process_live(
            &medium, true, true, true, medium_threshold, 512,
            medium.config.required_speech_samples));

    mosaico_wake_barge_gate_t loud = new_gate();
    warm_up_cross_scale(&loud);
    const uint32_t loud_threshold =
            mosaico_wake_barge_gate_aligned_threshold(&loud, 2048);
    assert(loud_threshold > 0);
    assert(!process_live(
            &loud, true, true, true, loud_threshold - 1u, 2048,
            loud.config.required_speech_samples));
    assert(process_live(
            &loud, true, true, true, loud_threshold, 2048,
            loud.config.required_speech_samples));
}

static void test_ninetieth_percentile_ignores_one_ratio_outlier(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    for (size_t frame = 0; frame < WARMUP_FRAMES - 1u; frame++) {
        const uint32_t ratio_q8 = 80u + (uint32_t)(frame % 4u) * 2u;
        assert(!process_live(
                &gate, true, true, true, ratio_q8 * 4u, 1024,
                FRAME_SAMPLES));
    }
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX,
            gate.config.minimum_calibration_reference_level,
            FRAME_SAMPLES));
    assert(gate.warmup_samples == gate.config.required_warmup_samples);
    assert(gate.calibrated_residual_q8 >= 80);
    assert(gate.calibrated_residual_q8 <= 86);
    assert(gate.calibrated_residual_q8 <
           gate.config.maximum_residual_ratio_q8);
}

static void test_ninetieth_percentile_keeps_repeated_ratio_outliers(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    for (size_t frame = 0; frame < WARMUP_FRAMES - 2u; frame++) {
        assert(!process_live(
                &gate, true, true, true, 320, 1024, FRAME_SAMPLES));
    }
    for (size_t frame = 0; frame < 2; frame++) {
        assert(!process_live(
                &gate, true, true, true, UINT32_MAX,
                gate.config.minimum_calibration_reference_level,
                FRAME_SAMPLES));
    }
    assert(gate.warmup_samples == gate.config.required_warmup_samples);
    assert(gate.calibrated_residual_q8 ==
           gate.config.maximum_residual_ratio_q8);
}

static void test_20_32ms_cadence_rejects_delayed_echo_sequence(void)
{
    mosaico_wake_reference_envelope_t envelope = {0};
    mosaico_wake_barge_gate_t gate = new_gate();
    uint32_t envelope_level = mosaico_wake_reference_envelope_process(
            &envelope, 2048, 0);
    size_t next_feed_sample = FEED_SAMPLES;
    size_t next_fetch_sample = FRAME_SAMPLES;

    /* Calibrate at residual ratio 40 Q8 while feed and fetch retain their
     * device cadences of 20 ms and 32 ms. */
    for (size_t fetch = 0; fetch < WARMUP_FRAMES; fetch++) {
        while (next_feed_sample <= next_fetch_sample) {
            envelope_level = mosaico_wake_reference_envelope_process(
                    &envelope, 2048, FEED_SAMPLES);
            next_feed_sample += FEED_SAMPLES;
        }
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 320, 2048, envelope_level,
                FRAME_SAMPLES));
        next_fetch_sample += FRAME_SAMPLES;
    }
    assert(gate.calibrated_residual_q8 == 40);
    assert(gate.reference_live);

    /* Start a legitimate candidate immediately before the discontinuity. */
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, 700, 2048, envelope_level,
            2u * FRAME_SAMPLES));
    assert(gate.speech_samples == 2u * FRAME_SAMPLES);

    /* Hardware captured raw ref=196 with delayed post-AEC level=1261. Exercise
     * longer than hold + full release + a new 256 ms candidate: the raw floor
     * must keep every tail frame ineligible even after the envelope reaches
     * the weak live level. */
    const uint32_t raw_reference_level = 196;
    const size_t tail_frames =
            (MOSAICO_WAKE_REFERENCE_ENVELOPE_HOLD_SAMPLES +
             MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_SAMPLES +
             MOSAICO_WAKE_BARGE_MIN_SPEECH_SAMPLES + FRAME_SAMPLES - 1u) /
            FRAME_SAMPLES + 2u;
    for (size_t fetch = 0; fetch < tail_frames; fetch++) {
        while (next_feed_sample <= next_fetch_sample) {
            envelope_level = mosaico_wake_reference_envelope_process(
                    &envelope, raw_reference_level, FEED_SAMPLES);
            next_feed_sample += FEED_SAMPLES;
        }
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 1261, raw_reference_level,
                envelope_level, FRAME_SAMPLES));
        next_fetch_sample += FRAME_SAMPLES;
    }
    assert(!gate.triggered);
    assert(gate.speech_samples == 0);
    assert(gate.speech_gap_samples == 0);
    assert(gate.candidate_window_samples == 0);
    assert(!gate.reference_live);
    assert(gate.warmup_samples == gate.config.required_warmup_samples);
    assert(gate.calibrated_residual_q8 == 40);
}

static void test_aligned_hardware_levels_restore_live_sensitivity(void)
{
    const uint32_t reference_level = 12338;
    const uint32_t warmup_post_level = 193; /* residual ratio = 4 Q8 */

    mosaico_wake_barge_gate_t live = new_gate_with_margin(2);
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &live, true, true, true, warmup_post_level,
                reference_level, reference_level, FRAME_SAMPLES));
    }
    assert(live.calibrated_residual_q8 == 4);
    assert(live.reference_live);
    assert(mosaico_wake_barge_gate_aligned_threshold(
            &live, reference_level) == 320);
    for (size_t frame = 0; frame < SPEECH_FRAMES - 1u; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &live, true, true, true, 689, reference_level,
                reference_level, FRAME_SAMPLES));
    }
    assert(mosaico_wake_barge_gate_process_aligned(
            &live, true, true, true, 689, reference_level,
            reference_level, FRAME_SAMPLES));

    mosaico_wake_barge_gate_config_t strict_config = DEFAULT_CONFIG;
    strict_config.echo_margin = 4;
    mosaico_wake_barge_gate_t strict;
    assert(mosaico_wake_barge_gate_init(&strict, &strict_config));
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &strict, true, true, true, warmup_post_level,
                reference_level, reference_level, FRAME_SAMPLES));
    }
    assert(mosaico_wake_barge_gate_aligned_threshold(
            &strict, reference_level) == 576);
    for (size_t frame = 0; frame < SPEECH_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &strict, true, true, true, 575, reference_level,
                reference_level, FRAME_SAMPLES));
    }
    assert(!strict.triggered);
}

static void test_aligned_additive_headroom_accepts_observed_ratio(void)
{
    const uint32_t reference_level = 12260;
    const uint32_t warmup_post_level = 575; /* residual ratio = 12 Q8 */

    mosaico_wake_barge_gate_t speech = new_gate_with_margin(2);
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &speech, true, true, true, warmup_post_level,
                reference_level, reference_level, FRAME_SAMPLES));
    }
    assert(speech.calibrated_residual_q8 == 12);
    assert(speech.reference_live);
    assert(mosaico_wake_barge_gate_aligned_threshold(
            &speech, reference_level) == 702);
    for (size_t frame = 0; frame < SPEECH_FRAMES - 1u; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &speech, true, true, true, 827, reference_level,
                reference_level, FRAME_SAMPLES));
    }
    assert(mosaico_wake_barge_gate_process_aligned(
            &speech, true, true, true, 827, reference_level,
            reference_level, FRAME_SAMPLES));

    mosaico_wake_barge_gate_t echo = new_gate_with_margin(2);
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &echo, true, true, true, warmup_post_level,
                reference_level, reference_level, FRAME_SAMPLES));
    }
    const uint32_t threshold = mosaico_wake_barge_gate_aligned_threshold(
            &echo, reference_level);
    assert(threshold == 702);
    for (size_t frame = 0; frame < 200; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &echo, true, true, true, threshold - 1u, reference_level,
                reference_level, FRAME_SAMPLES));
    }
    assert(!echo.triggered);
    assert(echo.speech_samples == 0);
}

static void test_aligned_additive_headroom_is_stricter_for_low_residual(void)
{
    const uint32_t reference_level = 2048;
    mosaico_wake_barge_gate_t gate = new_gate_with_margin(2);
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 32, reference_level,
                reference_level, FRAME_SAMPLES));
    }
    assert(gate.calibrated_residual_q8 == 4);
    assert(mosaico_wake_barge_gate_aligned_threshold(
            &gate, reference_level) == 160);
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, 159, reference_level,
            reference_level, gate.config.required_speech_samples));
    assert(gate.speech_samples == 0);
    assert(mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, 160, reference_level,
            reference_level, gate.config.required_speech_samples));
}

static void test_default_margin_accepts_hardware_ratio_fifteen(void)
{
    const uint32_t reference_envelope_level = 11941;
    const uint32_t raw_reference_level = 11159;
    mosaico_wake_barge_gate_t gate = new_gate();
    assert(gate.config.echo_margin == 1);
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        /* floor(700 * 256 / 11941) = 15 Q8. */
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 700,
                reference_envelope_level, reference_envelope_level,
                FRAME_SAMPLES));
    }
    assert(gate.calibrated_residual_q8 == 15);
    assert(mosaico_wake_barge_gate_aligned_threshold(
            &gate, reference_envelope_level) == 699);
    for (size_t frame = 0; frame < SPEECH_FRAMES - 1u; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 735, raw_reference_level,
                reference_envelope_level, FRAME_SAMPLES));
    }
    assert(mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, 735, raw_reference_level,
            reference_envelope_level, FRAME_SAMPLES));
}

static void test_aligned_modulated_reference_remains_live(void)
{
    const uint32_t reference_envelope_level = 12260;
    const uint32_t raw_reference_levels[] = {
        3000, 2500, 700, 2000, 1500, 700, 3000, 2500, 2000, 1500,
    };
    mosaico_wake_barge_gate_t gate = new_gate_with_margin(2);
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 575, reference_envelope_level,
                reference_envelope_level, FRAME_SAMPLES));
    }
    assert(gate.calibrated_residual_q8 == 12);
    assert(mosaico_wake_barge_gate_aligned_threshold(
            &gate, reference_envelope_level) == 702);

    /* A held peak envelope must not make ordinary TTS modulation permanently
     * stale. Frames below the absolute raw floor use the bounded gap; eight
     * fresh frames still contribute the required 256 ms of speech evidence. */
    for (size_t frame = 0;
            frame + 1u < sizeof(raw_reference_levels) /
                    sizeof(raw_reference_levels[0]); frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 827, raw_reference_levels[frame],
                reference_envelope_level, FRAME_SAMPLES));
    }
    const size_t last = sizeof(raw_reference_levels) /
            sizeof(raw_reference_levels[0]) - 1u;
    assert(mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, 827, raw_reference_levels[last],
            reference_envelope_level, FRAME_SAMPLES));
    assert(gate.triggered);
}

static void test_aligned_reference_gap_and_floor_boundaries(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 40, 2048, 2048,
                FRAME_SAMPLES));
    }
    assert(gate.reference_live);

    /* 96 ms of live evidence, exactly 96 ms of stale-reference gap, then
     * 160 ms live must retain exactly 256 ms of near-end evidence. */
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, 500, 2048, 2048,
            3u * FRAME_SAMPLES));
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, UINT32_MAX, 196, 2048,
            gate.config.maximum_speech_gap_samples));
    assert(!gate.reference_live);
    assert(gate.speech_samples == 3u * FRAME_SAMPLES);
    /* Equality at the absolute raw floor re-enters immediately. */
    assert(mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, 500, 1024, 2048,
            5u * FRAME_SAMPLES));
    assert(gate.reference_live);

    gate = new_gate();
    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 40, 2048, 2048,
                FRAME_SAMPLES));
    }
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, 500, 2048, 2048,
            FRAME_SAMPLES));
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, UINT32_MAX, 196, 2048,
            gate.config.maximum_speech_gap_samples + 1u));
    assert(gate.speech_samples == 0);
    assert(gate.candidate_window_samples == 0);

    /* Envelope modulation cannot revoke freshness; only the raw floor can. */
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, false, 0, 2048, 2048, FRAME_SAMPLES));
    assert(gate.reference_live);
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, false, 0, 1024, UINT32_MAX, FRAME_SAMPLES));
    assert(gate.reference_live);
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, false, 0, 1023, 1024, FRAME_SAMPLES));
    assert(!gate.reference_live);
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, false, 0, UINT32_MAX, UINT32_MAX,
            FRAME_SAMPLES));
    assert(gate.reference_live);
}

static void test_non_live_reference_cannot_calibrate_or_start_candidate(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, UINT32_MAX, 196, 2048, SIZE_MAX));
    assert(gate.warmup_samples == 0);
    assert(!gate.reference_live);

    for (size_t frame = 0; frame < WARMUP_FRAMES; frame++) {
        assert(!mosaico_wake_barge_gate_process_aligned(
                &gate, true, true, true, 40, 2048, 2048,
                FRAME_SAMPLES));
    }
    assert(!mosaico_wake_barge_gate_process_aligned(
            &gate, true, true, true, UINT32_MAX, 196, 2048,
            gate.config.maximum_speech_gap_samples));
    assert(gate.speech_samples == 0);
    assert(gate.candidate_window_samples == 0);
}

static void test_authorization_and_reference_loss_reset_everything(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    warm_up(&gate, 100, 256);
    assert(!process_live(
            &gate, true, true, true, 450, 256, FRAME_SAMPLES));
    assert(!process_live(
            &gate, false, true, true, 450, 256, FRAME_SAMPLES));
    assert(gate.warmup_samples == 0);
    assert(gate.speech_samples == 0);
    assert(gate.calibrated_residual_q8 == 0);
    assert(!gate.triggered);
    assert(gate.initialized);
    assert(gate.config.required_warmup_samples ==
           DEFAULT_CONFIG.required_warmup_samples);

    warm_up(&gate, 100, 256);
    assert(!process_live(
            &gate, true, false, true, 450, 256, FRAME_SAMPLES));
    assert(gate.warmup_samples == 0);
    assert(gate.calibrated_residual_q8 == 0);
}

static void test_reset_rearms_with_fresh_calibration(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    warm_up(&gate, 64, 256);
    assert(process_live(
            &gate, true, true, true, 450, 256,
            gate.config.required_speech_samples));
    assert(!process_live(
            &gate, false, true, true, 450, 256, FRAME_SAMPLES));
    assert(!gate.triggered);
    assert(gate.warmup_samples == 0);
    for (size_t index = 0;
            index < MOSAICO_WAKE_BARGE_CALIBRATION_BUCKETS; index++) {
        assert(gate.calibration_bucket_samples[index] == 0);
        assert(gate.calibration_bucket_max_ratio_q8[index] == 0);
    }

    warm_up(&gate, 200, 256);
    assert(gate.calibrated_residual_q8 == 200);
    const uint32_t threshold = mosaico_wake_barge_gate_aligned_threshold(&gate, 256);
    assert(threshold > 0);
    assert(!process_live(
            &gate, true, true, true, threshold - 1u, 256,
            gate.config.required_speech_samples));
    assert(process_live(
            &gate, true, true, true, threshold, 256,
            gate.config.required_speech_samples));
}

static void test_ratio_and_calibration_boundaries(void)
{
    mosaico_wake_barge_gate_t absolute = new_gate();
    warm_up(&absolute, 1, 256);
    assert(!process_live(
            &absolute, true, true, true,
            absolute.config.absolute_level - 1u, 256,
            absolute.config.required_speech_samples));
    assert(process_live(
            &absolute, true, true, true, absolute.config.absolute_level, 256,
            absolute.config.required_speech_samples));

    mosaico_wake_barge_gate_t calibrated = new_gate();
    warm_up(&calibrated, 200, 256); /* projected level = 200 */
    assert(calibrated.calibrated_residual_q8 == 200);
    const uint32_t calibrated_threshold =
            mosaico_wake_barge_gate_aligned_threshold(&calibrated, 256);
    assert(calibrated_threshold > 0);
    assert(!process_live(
            &calibrated, true, true, true, calibrated_threshold - 1u, 256,
            calibrated.config.required_speech_samples));
    assert(process_live(
            &calibrated, true, true, true, calibrated_threshold, 256,
            calibrated.config.required_speech_samples));
}

static void test_saturation_and_counters_do_not_wrap(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX,
            gate.config.minimum_calibration_reference_level, SIZE_MAX));
    assert(gate.warmup_samples == gate.config.required_warmup_samples);
    assert(gate.calibrated_residual_q8 ==
           gate.config.maximum_residual_ratio_q8);

    assert(!process_live(
            &gate, true, true, true, UINT32_MAX - 1, UINT32_MAX, SIZE_MAX));
    assert(process_live(
            &gate, true, true, true, UINT32_MAX, UINT32_MAX, SIZE_MAX));
    assert(gate.triggered);
    assert(gate.speech_samples == gate.config.required_speech_samples);

    mosaico_wake_barge_gate_t threshold = new_gate();
    warm_up(&threshold, 256, 256);
    assert(!process_live(
            &threshold, true, true, true, UINT32_MAX - 1, UINT32_MAX,
            SIZE_MAX));
    assert(process_live(
            &threshold, true, true, true, UINT32_MAX, UINT32_MAX,
            SIZE_MAX));

    mosaico_wake_barge_gate_t counter = new_gate();
    warm_up(&counter, 1, 256);
    assert(process_live(
            &counter, true, true, true, UINT32_MAX, 256, SIZE_MAX));
    assert(counter.speech_samples == counter.config.required_speech_samples);

    mosaico_wake_barge_gate_config_t aligned_config = DEFAULT_CONFIG;
    aligned_config.echo_margin = UINT32_MAX;
    mosaico_wake_barge_gate_t aligned;
    assert(mosaico_wake_barge_gate_init(&aligned, &aligned_config));
    assert(!mosaico_wake_barge_gate_process_aligned(
            &aligned, true, true, true, UINT32_MAX,
            aligned.config.minimum_calibration_reference_level,
            aligned.config.minimum_calibration_reference_level, SIZE_MAX));
    assert(aligned.reference_live);
    assert(aligned.calibrated_residual_q8 ==
           aligned.config.maximum_residual_ratio_q8);
    assert(mosaico_wake_barge_gate_aligned_threshold(
            &aligned, UINT32_MAX) == UINT32_MAX);
    assert(!mosaico_wake_barge_gate_process_aligned(
            &aligned, true, true, true, UINT32_MAX - 1u, UINT32_MAX,
            UINT32_MAX, SIZE_MAX));
    assert(mosaico_wake_barge_gate_process_aligned(
            &aligned, true, true, true, UINT32_MAX, UINT32_MAX,
            UINT32_MAX, SIZE_MAX));
}

static void test_invalid_configuration_fails_closed(void)
{
    mosaico_wake_barge_gate_t gate = new_gate();
    mosaico_wake_barge_gate_config_t invalid = DEFAULT_CONFIG;

    invalid.required_warmup_samples = 0;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);
    assert(!process_live(
            &gate, true, true, true, UINT32_MAX, 1, SIZE_MAX));

    invalid = DEFAULT_CONFIG;
    invalid.required_speech_samples = 0;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    invalid = DEFAULT_CONFIG;
    invalid.absolute_level = 0;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    invalid = DEFAULT_CONFIG;
    invalid.echo_margin = 0;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    invalid = DEFAULT_CONFIG;
    invalid.minimum_calibration_reference_level = 0;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    invalid = DEFAULT_CONFIG;
    invalid.minimum_reference_level = 0;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    invalid = DEFAULT_CONFIG;
    invalid.minimum_calibration_reference_level =
            invalid.minimum_reference_level - 1u;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    invalid = DEFAULT_CONFIG;
    invalid.maximum_residual_ratio_q8 = 0;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    invalid = DEFAULT_CONFIG;
    invalid.maximum_speech_gap_samples = 0;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    invalid = DEFAULT_CONFIG;
    invalid.maximum_candidate_samples =
            invalid.required_speech_samples - 1u;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    invalid = DEFAULT_CONFIG;
    invalid.maximum_speech_gap_samples = invalid.maximum_candidate_samples;
    assert(!mosaico_wake_barge_gate_init(&gate, &invalid));
    assert(!gate.initialized);

    assert(!mosaico_wake_barge_gate_init(NULL, &DEFAULT_CONFIG));
    assert(!mosaico_wake_barge_gate_init(&gate, NULL));
}

int main(void)
{
    test_reference_envelope_attack_hold_and_release();
    test_reference_envelope_split_10ms_is_equivalent();
    test_reference_envelope_saturation_boundaries();
    test_echo_only_never_triggers();
    test_256ms_near_end_speech_triggers_once();
    test_bounded_gap_preserves_candidate_without_counting_as_speech();
    test_gap_and_candidate_window_boundaries();
    test_missing_reference_fails_closed();
    test_weak_reference_never_advances_calibration();
    test_cross_scale_calibration_projects_current_reference();
    test_ninetieth_percentile_ignores_one_ratio_outlier();
    test_ninetieth_percentile_keeps_repeated_ratio_outliers();
    test_20_32ms_cadence_rejects_delayed_echo_sequence();
    test_aligned_hardware_levels_restore_live_sensitivity();
    test_aligned_additive_headroom_accepts_observed_ratio();
    test_aligned_additive_headroom_is_stricter_for_low_residual();
    test_default_margin_accepts_hardware_ratio_fifteen();
    test_aligned_modulated_reference_remains_live();
    test_aligned_reference_gap_and_floor_boundaries();
    test_non_live_reference_cannot_calibrate_or_start_candidate();
    test_authorization_and_reference_loss_reset_everything();
    test_reset_rearms_with_fresh_calibration();
    test_ratio_and_calibration_boundaries();
    test_saturation_and_counters_do_not_wrap();
    test_invalid_configuration_fails_closed();
    puts("wake barge gate tests passed");
    return 0;
}
