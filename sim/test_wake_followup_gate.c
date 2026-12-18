#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "mosaico_wake_followup_gate.h"

#define FRAME_SAMPLES 512u
#define FRAME_DURATION_US 32000LL
#define QUIET_FRAMES 6u
#define SPEECH_FRAMES 8u
#define SPEECH_GAP_FRAMES 5u
#define DEADLINE_US 10000000LL
#define QUALIFICATION_WINDOW_US \
    ((SPEECH_FRAMES + 2u * SPEECH_GAP_FRAMES) * FRAME_DURATION_US)
#define QUIET_LEVEL 100u
#define SPEECH_LEVEL 1000u
#define QUIET_CEILING 256u
#define SPEECH_FLOOR 450u
#define MAXIMUM_SPEECH_GAP_SAMPLES (SPEECH_GAP_FRAMES * FRAME_SAMPLES)
#define MAXIMUM_TOTAL_GAP_SAMPLES (2u * MAXIMUM_SPEECH_GAP_SAMPLES)

static bool arm_default(mosaico_wake_followup_gate_t *gate,
                        int64_t deadline_us,
                        int64_t qualification_deadline_us,
                        int64_t qualification_window_us,
                        size_t required_quiet_samples,
                        size_t required_speech_samples)
{
    const size_t maximum_candidate_samples =
            required_speech_samples > SIZE_MAX - MAXIMUM_TOTAL_GAP_SAMPLES
                    ? SIZE_MAX
                    : required_speech_samples + MAXIMUM_TOTAL_GAP_SAMPLES;
    const size_t required_energetic_samples =
            required_speech_samples / 2 + required_speech_samples % 2;
    return mosaico_wake_followup_gate_arm(
            gate, deadline_us, qualification_deadline_us,
            qualification_window_us, required_quiet_samples,
            required_speech_samples, required_energetic_samples,
            MAXIMUM_SPEECH_GAP_SAMPLES,
            maximum_candidate_samples, QUIET_CEILING, SPEECH_FLOOR);
}

static mosaico_wake_followup_gate_event_t feed_level_frames(
        mosaico_wake_followup_gate_t *gate,
        int64_t *now_us,
        bool playback,
        bool speech,
        uint32_t post_level,
        size_t frame_count)
{
    mosaico_wake_followup_gate_event_t event =
            MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    for (size_t i = 0; i < frame_count; i++) {
        *now_us += FRAME_DURATION_US;
        event = mosaico_wake_followup_gate_process(
                gate, *now_us, playback, speech, post_level, FRAME_SAMPLES);
        if (event != MOSAICO_WAKE_FOLLOWUP_GATE_WAITING) {
            break;
        }
    }
    return event;
}

static mosaico_wake_followup_gate_event_t feed_frames(
        mosaico_wake_followup_gate_t *gate,
        int64_t *now_us,
        bool playback,
        bool speech,
        size_t frame_count)
{
    return feed_level_frames(gate, now_us, playback, speech,
                             speech ? SPEECH_LEVEL : QUIET_LEVEL,
                             frame_count);
}

static mosaico_wake_followup_gate_termination_t last_termination(
        const mosaico_wake_followup_gate_t *gate)
{
    mosaico_wake_followup_gate_termination_t termination;
    assert(mosaico_wake_followup_gate_get_last_termination(
            gate, &termination));
    return termination;
}

static void test_ordered_response_tail_is_drained_without_afe_reset(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            QUIET_FRAMES * FRAME_SAMPLES,
            SPEECH_FRAMES * FRAME_SAMPLES));

    /* The reference flag can fall before already-processed response-tail
     * frames leave the FIFO. Consume that ordered tail in-band: it must not
     * qualify as a follow-up and no AFE ring reset is required. */
    assert(feed_frames(&gate, &now_us, true, true, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, true, 116) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!gate.quiet_qualified);

    assert(feed_frames(&gate, &now_us, false, false, QUIET_FRAMES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(feed_frames(&gate, &now_us, false, true, SPEECH_FRAMES - 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, true, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    assert(mosaico_wake_followup_gate_poll(&gate, now_us) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
}

static void test_overlong_silence_resets_partial_speech(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            QUIET_FRAMES * FRAME_SAMPLES,
            SPEECH_FRAMES * FRAME_SAMPLES));
    assert(feed_frames(&gate, &now_us, false, false, QUIET_FRAMES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, true, SPEECH_FRAMES - 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(
            &gate, &now_us, false, false,
            SPEECH_GAP_FRAMES + QUIET_FRAMES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(feed_frames(&gate, &now_us, false, true, SPEECH_FRAMES - 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, true, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
}

static void test_exact_maximum_vad_gap_can_continue(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    const size_t required_speech_samples = 6 * FRAME_SAMPLES;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            FRAME_SAMPLES, required_speech_samples));
    assert(feed_frames(&gate, &now_us, false, false, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, true, 5) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);

    assert(feed_frames(
            &gate, &now_us, false, false, SPEECH_GAP_FRAMES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_candidate);
    assert(gate.speech_gap_samples == MAXIMUM_SPEECH_GAP_SAMPLES);
    assert(gate.speech_samples == 5 * FRAME_SAMPLES);
    assert(gate.energetic_speech_samples == 3 * FRAME_SAMPLES);
    assert(gate.candidate_window_samples ==
           (SPEECH_GAP_FRAMES + 5) * FRAME_SAMPLES);

    assert(feed_frames(&gate, &now_us, false, true, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
}

static void test_maximum_vad_gap_plus_one_sample_resets_candidate(void)
{
    mosaico_wake_followup_gate_t gate;
    const size_t required_quiet_samples =
            MAXIMUM_SPEECH_GAP_SAMPLES + 2;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            required_quiet_samples, SIZE_MAX));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL,
            required_quiet_samples) == MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_candidate);

    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, QUIET_LEVEL,
            MAXIMUM_SPEECH_GAP_SAMPLES + 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!gate.speech_candidate);
    assert(!gate.quiet_qualified);
    assert(!gate.calibration_valid);
    assert(gate.speech_samples == 0);
    assert(gate.speech_gap_samples == 0);
    assert(gate.quiet_samples == MAXIMUM_SPEECH_GAP_SAMPLES + 1);
}

static void test_candidate_window_exact_boundary_can_qualify(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 3, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, QUIET_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_samples == 2);
    assert(gate.candidate_window_samples == 4);
    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    assert(gate.speech_samples == 4);
    assert(gate.candidate_window_samples == 6);
}

static void test_final_speech_frame_prefix_can_qualify_at_window_boundary(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 2, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, QUIET_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);

    /* Only two samples remain in both the speech and total windows. A larger
     * indivisible AFE frame must still contribute that valid prefix. */
    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, SPEECH_LEVEL, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    assert(gate.speech_samples == 4);
    assert(gate.candidate_window_samples == 6);
}

static void test_candidate_window_plus_one_resets_before_deadline(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 2, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, QUIET_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 5, false, false, QUIET_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_candidate);
    assert(gate.speech_samples == 2);
    assert(gate.candidate_window_samples == 6);

    assert(mosaico_wake_followup_gate_process(
            &gate, 6, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!gate.speech_candidate);
    assert(!gate.quiet_qualified);
    assert(gate.speech_samples == 0);
    assert(gate.candidate_window_samples == 0);
}

static void test_postdeadline_candidate_window_boundary_times_out(void)
{
    const int64_t deadline_us = 1000;
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, deadline_us, deadline_us + 1000, 1000,
            1, 2, 1, 2, 3, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 800, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 900, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us, false, false, QUIET_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT);
    assert(!gate.active);
}

static void test_predeadline_poll_discards_stalled_candidate(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, 10000, 10000, 1000,
            1, 4, 2, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 100, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 200, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);

    assert(mosaico_wake_followup_gate_poll(&gate, 1200) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.active);
    assert(!gate.speech_candidate);
    assert(!gate.quiet_qualified);
    assert(gate.speech_samples == 0);
    const mosaico_wake_followup_gate_termination_t termination =
            last_termination(&gate);
    assert(termination.reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE);
    assert(termination.speech_samples == 2);
    assert(termination.energetic_speech_samples == 2);
    assert(termination.current_window_samples == 2);
}

static void test_predeadline_frame_cannot_complete_stalled_candidate(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, 10000, 10000, 1000,
            1, 4, 2, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 100, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 200, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);

    /* This frame would satisfy both quotas if it were appended to the old
     * evidence, but it arrives exactly at that candidate's time boundary. */
    assert(mosaico_wake_followup_gate_process(
            &gate, 1200, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.active);
    assert(!gate.speech_candidate);
    assert(!gate.quiet_qualified);
    assert(gate.speech_samples == 0);
    assert(last_termination(&gate).reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE);
}

static void test_invalid_candidate_window_limits_are_rejected(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(!mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, 0,
            1, 4, 2, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(!mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 0, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(!mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 5, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(!mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 2, 0, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(!mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 2, 2, 3, QUIET_CEILING, SPEECH_FLOOR));
    assert(!mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 2, 6, 6, QUIET_CEILING, SPEECH_FLOOR));
}

static void test_natural_speech_with_short_vad_pauses_is_accepted(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    const size_t required_speech_samples = 7 * FRAME_SAMPLES;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            FRAME_SAMPLES, required_speech_samples));
    assert(feed_frames(&gate, &now_us, false, false, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, true, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, false, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, true, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, false, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, true, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    assert(gate.energetic_speech_samples ==
           (7 * FRAME_SAMPLES) / 2);
}

static void test_low_energy_candidate_with_gap_can_recover(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            FRAME_SAMPLES, 6 * FRAME_SAMPLES));
    assert(feed_frames(&gate, &now_us, false, false, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, true, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(&gate, &now_us, false, false, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_level_frames(
            &gate, &now_us, false, true, SPEECH_FLOOR, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_candidate);
    assert(gate.quiet_qualified);
    assert(gate.calibration_valid);
    assert(gate.speech_samples == 6 * FRAME_SAMPLES);
    assert(gate.energetic_speech_samples == 2 * FRAME_SAMPLES);

    /* Speech duration is already complete. A later energetic VAD frame can
     * satisfy the independent quota without increasing the capped speech
     * counter. */
    assert(feed_frames(&gate, &now_us, false, true, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    assert(gate.speech_samples == 6 * FRAME_SAMPLES);
    assert(gate.energetic_speech_samples == 3 * FRAME_SAMPLES);
}

static void test_silence_tail_cannot_complete_candidate(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            FRAME_SAMPLES, SPEECH_FRAMES * FRAME_SAMPLES));
    assert(feed_frames(&gate, &now_us, false, false, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(feed_frames(
            &gate, &now_us, false, true, SPEECH_FRAMES - 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);

    /* Even a full allowed tail contributes only to the candidate window and
     * cannot complete the required speech duration. */
    assert(feed_frames(
            &gate, &now_us, false, false, SPEECH_GAP_FRAMES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_candidate);
    assert(gate.speech_samples ==
           (SPEECH_FRAMES - 1) * FRAME_SAMPLES);
    assert(gate.candidate_window_samples ==
           (SPEECH_FRAMES - 1 + SPEECH_GAP_FRAMES) * FRAME_SAMPLES);
    assert(gate.energetic_speech_samples == 4 * FRAME_SAMPLES);

    assert(mosaico_wake_followup_gate_process(
            &gate, now_us, false, true, SPEECH_LEVEL, 0) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_candidate);
    assert(gate.speech_gap_samples == MAXIMUM_SPEECH_GAP_SAMPLES);

    now_us += 1;
    assert(mosaico_wake_followup_gate_process(
            &gate, now_us, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!gate.speech_candidate);
    assert(!gate.quiet_qualified);
    assert(gate.speech_samples == 0);
}

static void test_playback_revokes_quiet_qualification(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            QUIET_FRAMES * FRAME_SAMPLES,
            SPEECH_FRAMES * FRAME_SAMPLES));
    assert(feed_frames(&gate, &now_us, false, false, QUIET_FRAMES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(feed_frames(&gate, &now_us, true, false, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!gate.quiet_qualified);
    assert(feed_frames(&gate, &now_us, false, true, SPEECH_FRAMES * 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
}

static void test_deadline_wins_over_speech_threshold(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, FRAME_DURATION_US,
            FRAME_SAMPLES, FRAME_SAMPLES));
    assert(mosaico_wake_followup_gate_process(
            &gate, DEADLINE_US - 1, false, false,
            QUIET_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, DEADLINE_US, false, true,
            SPEECH_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT);
    assert(mosaico_wake_followup_gate_poll(&gate, DEADLINE_US + 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
}

static void test_noise_bursts_do_not_extend_absolute_timeout(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    const int64_t deadline_us = 640000;
    assert(arm_default(
            &gate, deadline_us, deadline_us, QUALIFICATION_WINDOW_US,
            FRAME_SAMPLES,
            SPEECH_FRAMES * FRAME_SAMPLES));

    assert(feed_frames(&gate, &now_us, false, false, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);

    mosaico_wake_followup_gate_event_t event =
            MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    while (event == MOSAICO_WAKE_FOLLOWUP_GATE_WAITING) {
        /* Short speech-shaped noise is reset once its following quiet gap
         * exceeds the configured allowance. */
        event = feed_frames(&gate, &now_us, false, true, 2);
        if (event != MOSAICO_WAKE_FOLLOWUP_GATE_WAITING) break;
        event = feed_frames(
                &gate, &now_us, false, false, SPEECH_GAP_FRAMES + 1);
    }
    assert(event == MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT);
    assert(now_us >= deadline_us);
    assert(!gate.active);
}

static void test_predeadline_speech_uses_only_remaining_qualification(void)
{
    mosaico_wake_followup_gate_t gate;
    const int64_t deadline_us = 1000000;
    assert(arm_default(
            &gate, deadline_us, deadline_us + QUALIFICATION_WINDOW_US,
            QUALIFICATION_WINDOW_US, FRAME_SAMPLES,
            SPEECH_FRAMES * FRAME_SAMPLES));

    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us - 4 * FRAME_DURATION_US,
            false, false, QUIET_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    for (size_t frame = 3; frame > 0; frame--) {
        assert(mosaico_wake_followup_gate_process(
                &gate, deadline_us - (int64_t)frame * FRAME_DURATION_US,
                false, true, SPEECH_LEVEL, FRAME_SAMPLES) ==
               MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    }
    assert(gate.speech_samples == 3 * FRAME_SAMPLES);
    assert(mosaico_wake_followup_gate_poll(&gate, deadline_us) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);

    mosaico_wake_followup_gate_event_t event =
            MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    for (size_t frame = 0; frame < 5; frame++) {
        event = mosaico_wake_followup_gate_process(
                &gate, deadline_us + (int64_t)frame * FRAME_DURATION_US,
                false, true, SPEECH_LEVEL, FRAME_SAMPLES);
    }
    assert(event == MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    assert(!gate.active);
}

static void test_postdeadline_gap_times_out_only_after_gap_limit(void)
{
    mosaico_wake_followup_gate_t gate;
    const int64_t deadline_us = 1000000;
    assert(arm_default(
            &gate, deadline_us, deadline_us + QUALIFICATION_WINDOW_US,
            QUALIFICATION_WINDOW_US, FRAME_SAMPLES,
            SPEECH_FRAMES * FRAME_SAMPLES));
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us - 3 * FRAME_DURATION_US,
            false, false, QUIET_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us - 2 * FRAME_DURATION_US,
            false, true, SPEECH_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us - FRAME_DURATION_US,
            false, true, SPEECH_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_poll(&gate, deadline_us) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    for (size_t frame = 0; frame < SPEECH_GAP_FRAMES; frame++) {
        assert(mosaico_wake_followup_gate_process(
                &gate, deadline_us + (int64_t)frame * FRAME_DURATION_US,
                false, false, QUIET_LEVEL, FRAME_SAMPLES) ==
               MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    }
    assert(gate.speech_gap_samples == MAXIMUM_SPEECH_GAP_SAMPLES);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us +
                    (int64_t)SPEECH_GAP_FRAMES * FRAME_DURATION_US,
            false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT);
    assert(!gate.active);
}

static void test_postdeadline_bounded_gap_can_resume_speech(void)
{
    mosaico_wake_followup_gate_t gate;
    const int64_t deadline_us = 1000000;
    assert(arm_default(
            &gate, deadline_us, deadline_us + QUALIFICATION_WINDOW_US,
            QUALIFICATION_WINDOW_US, FRAME_SAMPLES,
            4 * FRAME_SAMPLES));
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us - 4 * FRAME_DURATION_US,
            false, false, QUIET_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us - 3 * FRAME_DURATION_US,
            false, true, SPEECH_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us - 2 * FRAME_DURATION_US,
            false, false, QUIET_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us - FRAME_DURATION_US,
            false, true, SPEECH_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us, false, false,
            QUIET_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_gap_samples == FRAME_SAMPLES);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us + FRAME_DURATION_US, false, true,
            SPEECH_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_gap_samples == 0);
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us + 2 * FRAME_DURATION_US, false, true,
            SPEECH_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    assert(!gate.active);
}

static void test_qualification_never_crosses_hard_deadline(void)
{
    mosaico_wake_followup_gate_t gate;
    const int64_t deadline_us = 1000000;
    const int64_t hard_deadline_us = deadline_us + 100000;
    assert(arm_default(
            &gate, deadline_us, hard_deadline_us,
            QUALIFICATION_WINDOW_US, FRAME_SAMPLES,
            SPEECH_FRAMES * FRAME_SAMPLES));
    assert(mosaico_wake_followup_gate_process(
            &gate, deadline_us - 4 * FRAME_DURATION_US,
            false, false, QUIET_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    for (size_t frame = 3; frame > 0; frame--) {
        assert(mosaico_wake_followup_gate_process(
                &gate, deadline_us - (int64_t)frame * FRAME_DURATION_US,
                false, true, SPEECH_LEVEL, FRAME_SAMPLES) ==
               MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    }
    for (size_t frame = 0; frame < 4; frame++) {
        assert(mosaico_wake_followup_gate_process(
                &gate, deadline_us + (int64_t)frame * FRAME_DURATION_US,
                false, true, SPEECH_LEVEL, FRAME_SAMPLES) ==
               MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    }
    assert(gate.speech_samples == 7 * FRAME_SAMPLES);
    assert(mosaico_wake_followup_gate_poll(&gate, hard_deadline_us) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT);
    assert(!gate.active);
}

static void test_quiet_calibration_uses_weighted_mean_and_peak(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            4, 4));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, 10, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, false, 20, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(gate.calibration_valid);
    assert(gate.quiet_level_weighted_sum == 70);
    assert(gate.quiet_level_peak == 20);
    /* The hardware speech floor dominates the calibrated 51 level. */
    assert(gate.energy_threshold == SPEECH_FLOOR);
}

static void test_threshold_only_rises_within_armed_window(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            4, 4));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, 100, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.energy_threshold == SPEECH_FLOOR);

    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_FLOOR + 1, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, 10, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(gate.energy_threshold == SPEECH_FLOOR);

    assert(mosaico_wake_followup_gate_process(
            &gate, 4, true, false, 0, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!gate.calibration_valid);
    assert(mosaico_wake_followup_gate_process(
            &gate, 5, false, false, 200, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.energy_threshold == 600);
}

static void test_vad_lag_does_not_poison_frozen_quiet_threshold(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            4, 4));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, 100, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(gate.energy_threshold == SPEECH_FLOOR);

    /* WebRTC VAD can keep reporting silence while its minimum-speech window
     * fills. These high-energy speech-onset frames must not recalibrate the
     * already-qualified ambient threshold from the user's own voice. */
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, false, 1000, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(gate.energy_threshold == SPEECH_FLOOR);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, 1000, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.energy_threshold == SPEECH_FLOOR);
    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, 1000, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 5, false, true, 1000, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
}

static void test_exactly_half_energetic_candidate_is_accepted(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            4, 4));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, 100, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_FLOOR + 1, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, true, SPEECH_FLOOR, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
}

static void test_fixed_energetic_quota_is_independent_of_speech_quota(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 8, 2, 2, 10, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, true, SPEECH_FLOOR, 6) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_samples == 7);
    assert(gate.energetic_speech_samples == 1);
    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    assert(gate.speech_samples == 8);
    assert(gate.energetic_speech_samples == 2);
}

static void test_low_energy_candidate_reuses_qualified_quiet_interval(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            4, 4));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, 100, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_FLOOR + 1, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, true, SPEECH_FLOOR, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(gate.calibration_valid);
    assert(gate.speech_candidate);
    assert(gate.speech_samples == 4);
    assert(gate.energetic_speech_samples == 1);

    /* One later energetic sample completes the fixed quota. The remaining
     * samples in the frame are harmless because both counters are capped. */
    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, 1000, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    assert(gate.speech_samples == 4);
    assert(gate.energetic_speech_samples == 2);
}

static void test_postdeadline_candidate_still_requires_energy(void)
{
    const int64_t deadline_us = 1000;
    mosaico_wake_followup_gate_t rejected;
    assert(arm_default(
            &rejected, deadline_us, deadline_us + 1000, 1000, 1, 4));
    assert(mosaico_wake_followup_gate_process(
            &rejected, 800, false, false, 100, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &rejected, 850, false, true, SPEECH_FLOOR + 1, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &rejected, 900, false, true, SPEECH_FLOOR, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &rejected, deadline_us, false, true, SPEECH_FLOOR, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(rejected.speech_samples == 4);
    assert(rejected.energetic_speech_samples == 1);
    assert(mosaico_wake_followup_gate_process(
            &rejected, deadline_us + 1, false, true,
            SPEECH_FLOOR + 1, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);

    mosaico_wake_followup_gate_t accepted;
    assert(arm_default(
            &accepted, deadline_us, deadline_us + 1000, 1000, 1, 4));
    assert(mosaico_wake_followup_gate_process(
            &accepted, 800, false, false, 100, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &accepted, 900, false, true, SPEECH_FLOOR + 1, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &accepted, deadline_us, false, true, SPEECH_FLOOR, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
}

static void test_missing_calibration_and_saturated_threshold_fail_closed(void)
{
    mosaico_wake_followup_gate_t missing;
    assert(arm_default(
            &missing, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 1));
    missing.quiet_qualified = true;
    assert(mosaico_wake_followup_gate_process(
            &missing, 1, false, true, UINT32_MAX, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!missing.speech_candidate);

    mosaico_wake_followup_gate_t saturated;
    assert(mosaico_wake_followup_gate_arm(
            &saturated, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 1, 1, 1, 2, UINT32_MAX - 1, UINT32_MAX));
    assert(mosaico_wake_followup_gate_process(
            &saturated, 2, false, false, UINT32_MAX - 1, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(saturated.energy_threshold == UINT32_MAX);
    assert(saturated.quiet_qualified);
    assert(mosaico_wake_followup_gate_process(
            &saturated, 3, false, true, UINT32_MAX, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!saturated.speech_candidate);
    assert(saturated.quiet_qualified);
    assert(saturated.active);
}

static void test_oversized_counts_are_bounded_without_wraparound(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            4, 4));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, 100, SIZE_MAX) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_samples == 4);
    assert(gate.quiet_level_weighted_sum == 400);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_FLOOR + 1, SIZE_MAX) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!gate.speech_candidate);
    assert(gate.speech_samples == 0);
    assert(gate.energetic_speech_samples == 0);
    assert(gate.candidate_window_samples == 0);
}

static void test_oversized_gap_count_resets_without_wraparound(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, SIZE_MAX, SIZE_MAX / 2 + 1, SIZE_MAX - 1, SIZE_MAX,
            QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, QUIET_LEVEL, SIZE_MAX - 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_candidate);
    assert(gate.speech_samples == 1);
    assert(gate.speech_gap_samples == SIZE_MAX - 1);
    assert(gate.candidate_window_samples == SIZE_MAX);

    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, false, QUIET_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!gate.speech_candidate);
    assert(gate.speech_gap_samples == 0);
    assert(gate.speech_samples == 0);
}

static void test_latched_vad_hardware_idle_levels_complete_quiet_only(void)
{
    static const uint32_t measured_idle_levels[] = { 26, 60, 100, 197 };
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            sizeof(measured_idle_levels) / sizeof(measured_idle_levels[0]) *
                    FRAME_SAMPLES,
            2 * FRAME_SAMPLES));

    int64_t now_us = 0;
    for (size_t i = 0;
            i < sizeof(measured_idle_levels) / sizeof(measured_idle_levels[0]);
            i++) {
        now_us += FRAME_DURATION_US;
        assert(mosaico_wake_followup_gate_process(
                &gate, now_us, false, true, measured_idle_levels[i],
                FRAME_SAMPLES) == MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    }
    assert(gate.quiet_qualified);
    assert(gate.calibration_valid);
    assert(gate.energy_threshold == SPEECH_FLOOR);
    assert(!gate.speech_candidate);
    assert(gate.speech_samples == 0);
}

static void test_quiet_ceiling_boundary_is_inclusive(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            2 * FRAME_SAMPLES, FRAME_SAMPLES));

    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, true, QUIET_CEILING, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_samples == FRAME_SAMPLES);
    assert(!gate.quiet_qualified);

    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, QUIET_CEILING + 1, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_samples == 0);
    assert(!gate.calibration_valid);

    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, true, QUIET_CEILING, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, QUIET_CEILING, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(gate.calibration_valid);
}

static void test_zero_baseline_keeps_hardware_speech_floor(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            FRAME_SAMPLES, FRAME_SAMPLES));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, true, 0, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(gate.calibration_valid);
    assert(gate.energy_threshold >= SPEECH_FLOOR);
}

static void test_calibrated_vad_requires_level_above_threshold_to_start(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            FRAME_SAMPLES, 2 * FRAME_SAMPLES));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, true, QUIET_LEVEL, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    const uint32_t threshold = gate.energy_threshold;
    assert(threshold >= SPEECH_FLOOR);

    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, threshold, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
    assert(!gate.speech_candidate);
    assert(gate.speech_samples == 0);

    assert(threshold < UINT32_MAX);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, true, threshold + 1, FRAME_SAMPLES) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.speech_candidate);
    assert(gate.speech_samples == FRAME_SAMPLES);
}

static void test_continuous_above_ceiling_never_calibrates(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            2 * FRAME_SAMPLES, FRAME_SAMPLES));
    assert(feed_level_frames(
            &gate, &now_us, false, true, QUIET_CEILING + 1, 20) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_samples == 0);
    assert(!gate.quiet_qualified);
    assert(!gate.calibration_valid);
    assert(!gate.speech_candidate);
}

static void test_playback_low_energy_never_accumulates_quiet(void)
{
    mosaico_wake_followup_gate_t gate;
    int64_t now_us = 0;
    assert(arm_default(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            2 * FRAME_SAMPLES, FRAME_SAMPLES));
    assert(feed_level_frames(&gate, &now_us, true, true, 0, 8) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_samples == 0);
    assert(!gate.quiet_qualified);

    assert(feed_level_frames(&gate, &now_us, false, true, 0, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.quiet_qualified);
}

#if SIZE_MAX > UINT32_MAX
static void test_weighted_level_overflow_blocks_arm_window(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            SIZE_MAX, 1, 1, 1, 2, UINT32_MAX - 1, UINT32_MAX));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, UINT32_MAX - 1, SIZE_MAX) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(gate.calibration_blocked);
    assert(!gate.calibration_valid);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, UINT32_MAX, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!gate.speech_candidate);
}
#endif

typedef struct {
    bool playback;
    bool vad_speech;
    uint32_t post_level;
    size_t sample_count;
} replay_frame_t;

static void assert_gate_state_equal(const mosaico_wake_followup_gate_t *left,
                                    const mosaico_wake_followup_gate_t *right)
{
    assert(left->quiet_samples == right->quiet_samples);
    assert(left->speech_samples == right->speech_samples);
    assert(left->energetic_speech_samples == right->energetic_speech_samples);
    assert(left->speech_gap_samples == right->speech_gap_samples);
    assert(left->candidate_window_samples ==
           right->candidate_window_samples);
    assert(left->quiet_level_weighted_sum ==
           right->quiet_level_weighted_sum);
    assert(left->quiet_level_peak == right->quiet_level_peak);
    assert(left->maximum_quiet_level == right->maximum_quiet_level);
    assert(left->minimum_speech_level == right->minimum_speech_level);
    assert(left->maximum_speech_gap_samples ==
           right->maximum_speech_gap_samples);
    assert(left->maximum_candidate_samples ==
           right->maximum_candidate_samples);
    assert(left->energy_threshold == right->energy_threshold);
    assert(left->active == right->active);
    assert(left->quiet_qualified == right->quiet_qualified);
    assert(left->speech_candidate == right->speech_candidate);
    assert(left->calibration_valid == right->calibration_valid);
    assert(left->calibration_blocked == right->calibration_blocked);
}

static void test_false_trigger_trace_replays_deterministically(void)
{
    /* This represents a VAD-positive residual whose post-AFE level never
     * clears the calibrated energy ceiling. */
    static const replay_frame_t trace[] = {
        { false, false, 90,  512 },
        { false, false, 100, 512 },
        { false, false, 110, 512 },
        { false, false, 100, 512 },
        { false, true,  250, 1024 },
        { false, true,  260, 1024 },
        { false, false, 105, 512 },
    };
    mosaico_wake_followup_gate_t first;
    mosaico_wake_followup_gate_t replay;
    assert(arm_default(
            &first, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            4 * 512, 4 * 512));
    assert(arm_default(
            &replay, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            4 * 512, 4 * 512));

    int64_t now_us = 0;
    for (size_t i = 0; i < sizeof(trace) / sizeof(trace[0]); i++) {
        now_us += FRAME_DURATION_US;
        const mosaico_wake_followup_gate_event_t first_event =
                mosaico_wake_followup_gate_process(
                        &first, now_us, trace[i].playback,
                        trace[i].vad_speech, trace[i].post_level,
                        trace[i].sample_count);
        const mosaico_wake_followup_gate_event_t replay_event =
                mosaico_wake_followup_gate_process(
                        &replay, now_us, trace[i].playback,
                        trace[i].vad_speech, trace[i].post_level,
                        trace[i].sample_count);
        assert(first_event == MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
        assert(first_event == replay_event);
        assert_gate_state_equal(&first, &replay);
    }
    assert(first.quiet_qualified);
    assert(first.quiet_samples == 4 * 512);
    assert(first.speech_samples == 0);
    assert(!first.speech_candidate);
}

static void test_gap_rejection_telemetry_preserves_boundary_snapshot(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 8, 4, 2, 20, QUIET_CEILING, SPEECH_FLOOR));
    assert(!mosaico_wake_followup_gate_get_last_termination(&gate, NULL));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, QUIET_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(!mosaico_wake_followup_gate_get_last_termination(
            &gate, &(mosaico_wake_followup_gate_termination_t) { 0 }));

    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, false, SPEECH_LEVEL + 3000, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    const mosaico_wake_followup_gate_termination_t termination =
            last_termination(&gate);
    assert(termination.sequence == 1);
    assert(termination.reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_GAP);
    assert(termination.speech_samples == 2);
    assert(termination.energetic_speech_samples == 2);
    assert(termination.required_speech_samples == 8);
    assert(termination.required_energetic_samples == 4);
    assert(termination.current_gap_samples == 2);
    assert(termination.attempted_gap_samples == 3);
    assert(termination.maximum_gap_samples == 2);
    assert(termination.current_window_samples == 4);
    assert(termination.attempted_window_samples == 5);
    assert(termination.maximum_window_samples == 20);
    assert(termination.energy_threshold == SPEECH_FLOOR);
    /* The rejected overflow frame is not part of the candidate snapshot. */
    assert(termination.peak_level == SPEECH_LEVEL);
    assert(!strcmp(mosaico_wake_followup_gate_termination_reason_name(
                           termination.reason),
                   "gap"));
}

static void test_window_rejection_reports_attempted_speech_frame(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 5, 3, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, QUIET_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 5, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);

    const mosaico_wake_followup_gate_termination_t termination =
            last_termination(&gate);
    assert(termination.reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_WINDOW);
    assert(termination.speech_samples == 4);
    assert(termination.energetic_speech_samples == 3);
    assert(termination.required_speech_samples == 5);
    assert(termination.required_energetic_samples == 3);
    assert(termination.current_gap_samples == 0);
    assert(termination.attempted_gap_samples == 0);
    assert(termination.current_window_samples == 6);
    assert(termination.attempted_window_samples == 7);
    assert(termination.maximum_window_samples == 6);
}

static void test_accept_telemetry_keeps_qualifying_prefix(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 2, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, QUIET_LEVEL, 2) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, SPEECH_LEVEL, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);

    const mosaico_wake_followup_gate_termination_t termination =
            last_termination(&gate);
    assert(termination.reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ACCEPT);
    assert(termination.speech_samples == 4);
    assert(termination.energetic_speech_samples == 2);
    assert(termination.current_window_samples == 6);
    assert(termination.attempted_window_samples == 7);
    assert(termination.peak_level == SPEECH_LEVEL);
}

static void test_quota_playback_deadline_and_cancel_telemetry(void)
{
    mosaico_wake_followup_gate_t energy;
    assert(mosaico_wake_followup_gate_arm(
            &energy, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 4, 2, 2, 6, QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &energy, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &energy, 2, false, true, SPEECH_FLOOR + 1, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &energy, 3, false, true, SPEECH_FLOOR, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(energy.speech_candidate);
    assert(energy.speech_samples == 4);
    assert(energy.energetic_speech_samples == 1);
    assert(!mosaico_wake_followup_gate_get_last_termination(
            &energy,
            &(mosaico_wake_followup_gate_termination_t) { 0 }));
    assert(mosaico_wake_followup_gate_process(
            &energy, 4, false, true, SPEECH_FLOOR + 1, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH);
    mosaico_wake_followup_gate_termination_t termination =
            last_termination(&energy);
    assert(termination.reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ACCEPT);
    assert(termination.speech_samples == 4);
    assert(termination.energetic_speech_samples == 2);
    assert(termination.required_energetic_samples == 2);
    assert(termination.peak_level == SPEECH_FLOOR + 1);

    mosaico_wake_followup_gate_t playback;
    assert(mosaico_wake_followup_gate_arm(
            &playback, DEADLINE_US, DEADLINE_US,
            QUALIFICATION_WINDOW_US, 1, 4, 3, 2, 6,
            QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &playback, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &playback, 2, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &playback, 3, false, true, SPEECH_FLOOR, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &playback, 4, true, true, SPEECH_LEVEL + 1, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    termination = last_termination(&playback);
    assert(termination.reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_PLAYBACK);
    assert(termination.speech_samples == 4);
    assert(termination.energetic_speech_samples == 1);
    assert(termination.peak_level == SPEECH_LEVEL);

    mosaico_wake_followup_gate_t deadline;
    assert(mosaico_wake_followup_gate_arm(
            &deadline, 1000, 2000, 1000, 1, 4, 3, 2, 6,
            QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &deadline, 800, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &deadline, 900, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &deadline, 950, false, true, SPEECH_FLOOR, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_poll(&deadline, 1900) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT);
    termination = last_termination(&deadline);
    assert(termination.reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE);
    assert(termination.speech_samples == 4);
    assert(termination.energetic_speech_samples == 1);

    mosaico_wake_followup_gate_t cancel;
    assert(mosaico_wake_followup_gate_arm(
            &cancel, DEADLINE_US, DEADLINE_US,
            QUALIFICATION_WINDOW_US, 1, 4, 3, 2, 6,
            QUIET_CEILING, SPEECH_FLOOR));
    assert(mosaico_wake_followup_gate_process(
            &cancel, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &cancel, 2, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &cancel, 3, false, true, SPEECH_FLOOR, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    mosaico_wake_followup_gate_cancel(&cancel);
    assert(!cancel.active);
    assert(!cancel.speech_candidate);
    termination = last_termination(&cancel);
    assert(termination.reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_CANCEL);
    assert(termination.speech_samples == 4);
    assert(termination.energetic_speech_samples == 1);
}

static void test_best_candidate_is_retained_for_the_arm(void)
{
    mosaico_wake_followup_gate_t gate;
    assert(mosaico_wake_followup_gate_arm(
            &gate, DEADLINE_US, DEADLINE_US, QUALIFICATION_WINDOW_US,
            1, 6, 3, 2, 10, QUIET_CEILING, SPEECH_FLOOR));
    assert(!mosaico_wake_followup_gate_get_best_candidate(
            &gate, &(mosaico_wake_followup_gate_termination_t) { 0 }));
    assert(mosaico_wake_followup_gate_process(
            &gate, 1, false, false, QUIET_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 2, false, true, SPEECH_LEVEL, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 3, false, false, QUIET_LEVEL, 3) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(last_termination(&gate).reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_GAP);

    assert(mosaico_wake_followup_gate_process(
            &gate, 4, false, true, SPEECH_LEVEL, 1) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 5, false, true, SPEECH_FLOOR, 5) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    assert(mosaico_wake_followup_gate_process(
            &gate, 6, false, true, SPEECH_FLOOR, 4) ==
           MOSAICO_WAKE_FOLLOWUP_GATE_WAITING);
    const mosaico_wake_followup_gate_termination_t latest =
            last_termination(&gate);
    assert(latest.sequence == 2);
    assert(latest.reason ==
           MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ENERGY);
    assert(latest.speech_samples == 6);
    assert(latest.energetic_speech_samples == 1);

    mosaico_wake_followup_gate_termination_t best;
    assert(mosaico_wake_followup_gate_get_best_candidate(&gate, &best));
    assert(best.sequence == latest.sequence);
    assert(best.reason == latest.reason);
    assert(best.speech_samples == latest.speech_samples);
    assert(best.energetic_speech_samples ==
           latest.energetic_speech_samples);
}

int main(void)
{
    test_ordered_response_tail_is_drained_without_afe_reset();
    test_overlong_silence_resets_partial_speech();
    test_exact_maximum_vad_gap_can_continue();
    test_maximum_vad_gap_plus_one_sample_resets_candidate();
    test_candidate_window_exact_boundary_can_qualify();
    test_final_speech_frame_prefix_can_qualify_at_window_boundary();
    test_candidate_window_plus_one_resets_before_deadline();
    test_postdeadline_candidate_window_boundary_times_out();
    test_predeadline_poll_discards_stalled_candidate();
    test_predeadline_frame_cannot_complete_stalled_candidate();
    test_invalid_candidate_window_limits_are_rejected();
    test_natural_speech_with_short_vad_pauses_is_accepted();
    test_low_energy_candidate_with_gap_can_recover();
    test_silence_tail_cannot_complete_candidate();
    test_playback_revokes_quiet_qualification();
    test_deadline_wins_over_speech_threshold();
    test_noise_bursts_do_not_extend_absolute_timeout();
    test_predeadline_speech_uses_only_remaining_qualification();
    test_postdeadline_gap_times_out_only_after_gap_limit();
    test_postdeadline_bounded_gap_can_resume_speech();
    test_qualification_never_crosses_hard_deadline();
    test_quiet_calibration_uses_weighted_mean_and_peak();
    test_threshold_only_rises_within_armed_window();
    test_vad_lag_does_not_poison_frozen_quiet_threshold();
    test_exactly_half_energetic_candidate_is_accepted();
    test_fixed_energetic_quota_is_independent_of_speech_quota();
    test_low_energy_candidate_reuses_qualified_quiet_interval();
    test_postdeadline_candidate_still_requires_energy();
    test_missing_calibration_and_saturated_threshold_fail_closed();
    test_oversized_counts_are_bounded_without_wraparound();
    test_oversized_gap_count_resets_without_wraparound();
    test_latched_vad_hardware_idle_levels_complete_quiet_only();
    test_quiet_ceiling_boundary_is_inclusive();
    test_zero_baseline_keeps_hardware_speech_floor();
    test_calibrated_vad_requires_level_above_threshold_to_start();
    test_continuous_above_ceiling_never_calibrates();
    test_playback_low_energy_never_accumulates_quiet();
#if SIZE_MAX > UINT32_MAX
    test_weighted_level_overflow_blocks_arm_window();
#endif
    test_false_trigger_trace_replays_deterministically();
    test_gap_rejection_telemetry_preserves_boundary_snapshot();
    test_window_rejection_reports_attempted_speech_frame();
    test_accept_telemetry_keeps_qualifying_prefix();
    test_quota_playback_deadline_and_cancel_telemetry();
    test_best_candidate_is_retained_for_the_arm();
    return 0;
}
