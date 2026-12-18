#include "mosaico_wake_followup_gate.h"

#include <limits.h>
#include <string.h>

static size_t bounded_increment(size_t value, size_t increment, size_t limit)
{
    if (value >= limit || increment >= limit - value) {
        return limit;
    }
    return value + increment;
}

static uint32_t multiply_u32_saturating(uint32_t value, uint32_t multiplier)
{
    if (multiplier != 0 && value > UINT32_MAX / multiplier) {
        return UINT32_MAX;
    }
    return value * multiplier;
}

static bool accumulate_weighted_level(uint64_t *sum,
                                      uint32_t level,
                                      size_t sample_count)
{
    if (sum == NULL) {
        return false;
    }
    if (level != 0 && sample_count > UINT64_MAX / level) {
        return false;
    }
    const uint64_t weighted_level = (uint64_t)level * sample_count;
    if (*sum > UINT64_MAX - weighted_level) {
        return false;
    }
    *sum += weighted_level;
    return true;
}

static size_t add_size_saturating(size_t value, size_t increment)
{
    return increment > SIZE_MAX - value ? SIZE_MAX : value + increment;
}

static bool candidate_snapshot_is_better(
        const mosaico_wake_followup_gate_termination_t *candidate,
        const mosaico_wake_followup_gate_termination_t *best)
{
    /* "Best" intentionally prefers the greatest capped VAD-speech evidence
     * for tuning diagnostics. Energy and peak are tie-breakers; this is not a
     * normalized distance to the gate's two independent quotas. */
    if (best->reason == MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_NONE) {
        return true;
    }
    if (candidate->speech_samples != best->speech_samples) {
        return candidate->speech_samples > best->speech_samples;
    }
    if (candidate->energetic_speech_samples !=
            best->energetic_speech_samples) {
        return candidate->energetic_speech_samples >
               best->energetic_speech_samples;
    }
    return candidate->peak_level > best->peak_level;
}

static void record_candidate_termination(
        mosaico_wake_followup_gate_t *gate,
        mosaico_wake_followup_gate_termination_reason_t reason,
        size_t attempted_gap_samples,
        size_t attempted_window_samples)
{
    if (gate == NULL || !gate->speech_candidate ||
            reason == MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_NONE) {
        return;
    }

    gate->termination_sequence++;
    if (gate->termination_sequence == 0) {
        gate->termination_sequence = 1;
    }
    const mosaico_wake_followup_gate_termination_t termination = {
        .sequence = gate->termination_sequence,
        .reason = reason,
        .speech_samples = gate->speech_samples,
        .energetic_speech_samples = gate->energetic_speech_samples,
        .required_speech_samples = gate->required_speech_samples,
        .required_energetic_samples = gate->required_energetic_samples,
        .attempted_gap_samples = attempted_gap_samples,
        .current_gap_samples = gate->speech_gap_samples,
        .maximum_gap_samples = gate->maximum_speech_gap_samples,
        .attempted_window_samples = attempted_window_samples,
        .current_window_samples = gate->candidate_window_samples,
        .maximum_window_samples = gate->maximum_candidate_samples,
        .energy_threshold = gate->energy_threshold,
        .peak_level = gate->candidate_level_peak,
    };
    gate->last_termination = termination;
    if (candidate_snapshot_is_better(
            &termination, &gate->best_candidate)) {
        gate->best_candidate = termination;
    }
}

static void update_candidate_peak(mosaico_wake_followup_gate_t *gate,
                                  uint32_t post_level,
                                  size_t sample_count)
{
    if (sample_count != 0 && post_level > gate->candidate_level_peak) {
        gate->candidate_level_peak = post_level;
    }
}

static void reset_candidate(mosaico_wake_followup_gate_t *gate)
{
    gate->speech_samples = 0;
    gate->energetic_speech_samples = 0;
    gate->speech_gap_samples = 0;
    gate->candidate_window_samples = 0;
    gate->speech_started_us = 0;
    gate->candidate_level_peak = 0;
    gate->speech_candidate = false;
}

static void require_new_quiet_calibration(
        mosaico_wake_followup_gate_t *gate,
        mosaico_wake_followup_gate_termination_reason_t reason,
        size_t attempted_gap_samples,
        size_t attempted_window_samples)
{
    record_candidate_termination(
            gate, reason, attempted_gap_samples,
            attempted_window_samples);
    reset_candidate(gate);
    gate->quiet_samples = 0;
    gate->quiet_level_weighted_sum = 0;
    gate->quiet_level_peak = 0;
    gate->quiet_qualified = false;
    gate->calibration_valid = false;
}

static bool candidate_has_enough_energy(
        const mosaico_wake_followup_gate_t *gate)
{
    return gate->calibration_valid && !gate->calibration_blocked &&
           gate->energetic_speech_samples >=
                   gate->required_energetic_samples;
}

static bool candidate_is_qualified(
        const mosaico_wake_followup_gate_t *gate)
{
    return gate->speech_samples >= gate->required_speech_samples &&
           candidate_has_enough_energy(gate);
}

static mosaico_wake_followup_gate_termination_reason_t
candidate_window_termination_reason(
        const mosaico_wake_followup_gate_t *gate)
{
    if (gate->speech_samples >= gate->required_speech_samples &&
            gate->energetic_speech_samples <
                    gate->required_energetic_samples) {
        return MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ENERGY;
    }
    return MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_WINDOW;
}

static bool candidate_window_can_add(
        const mosaico_wake_followup_gate_t *gate,
        size_t sample_count)
{
    return gate->candidate_window_samples <=
                   gate->maximum_candidate_samples &&
           sample_count <= gate->maximum_candidate_samples -
                           gate->candidate_window_samples;
}

static void add_candidate_speech_samples(
        mosaico_wake_followup_gate_t *gate,
        bool energetic,
        size_t sample_count)
{
    gate->candidate_window_samples += sample_count;
    gate->speech_samples = bounded_increment(
            gate->speech_samples, sample_count,
            gate->required_speech_samples);
    if (energetic) {
        gate->energetic_speech_samples = bounded_increment(
                gate->energetic_speech_samples, sample_count,
                gate->required_energetic_samples);
    }
}

void mosaico_wake_followup_gate_reset(mosaico_wake_followup_gate_t *gate)
{
    if (gate != NULL) {
        memset(gate, 0, sizeof(*gate));
    }
}

void mosaico_wake_followup_gate_cancel(mosaico_wake_followup_gate_t *gate)
{
    if (gate == NULL || !gate->active) {
        return;
    }
    record_candidate_termination(
            gate, MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_CANCEL,
            gate->speech_gap_samples, gate->candidate_window_samples);
    reset_candidate(gate);
    gate->active = false;
}

bool mosaico_wake_followup_gate_arm(mosaico_wake_followup_gate_t *gate,
                                  int64_t deadline_us,
                                  int64_t qualification_deadline_us,
                                  int64_t qualification_window_us,
                                  size_t required_quiet_samples,
                                  size_t required_speech_samples,
                                  size_t required_energetic_samples,
                                  size_t maximum_speech_gap_samples,
                                  size_t maximum_candidate_samples,
                                  uint32_t maximum_quiet_level,
                                  uint32_t minimum_speech_level)
{
    if (gate == NULL || deadline_us <= 0 ||
            qualification_deadline_us < deadline_us ||
            qualification_window_us <= 0 ||
            required_quiet_samples == 0 || required_speech_samples == 0 ||
            required_energetic_samples == 0 ||
            required_energetic_samples > required_speech_samples ||
            maximum_speech_gap_samples == 0 ||
            maximum_candidate_samples < required_speech_samples ||
            maximum_speech_gap_samples >= maximum_candidate_samples ||
            maximum_quiet_level >= minimum_speech_level) {
        return false;
    }
    *gate = (mosaico_wake_followup_gate_t) {
        .deadline_us = deadline_us,
        .qualification_deadline_us = qualification_deadline_us,
        .qualification_window_us = qualification_window_us,
        .required_quiet_samples = required_quiet_samples,
        .required_speech_samples = required_speech_samples,
        .required_energetic_samples = required_energetic_samples,
        .maximum_speech_gap_samples = maximum_speech_gap_samples,
        .maximum_candidate_samples = maximum_candidate_samples,
        .maximum_quiet_level = maximum_quiet_level,
        .minimum_speech_level = minimum_speech_level,
        .energy_threshold = minimum_speech_level,
        .active = true,
    };
    return true;
}

static mosaico_wake_followup_gate_event_t expire_gate(
        mosaico_wake_followup_gate_t *gate,
        mosaico_wake_followup_gate_termination_reason_t reason,
        size_t attempted_gap_samples,
        size_t attempted_window_samples)
{
    record_candidate_termination(
            gate, reason, attempted_gap_samples,
            attempted_window_samples);
    gate->active = false;
    return MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT;
}

static int64_t speech_candidate_deadline_us(
        const mosaico_wake_followup_gate_t *gate)
{
    int64_t deadline_us = gate->speech_started_us;
    if (gate->speech_started_us >
            INT64_MAX - gate->qualification_window_us) {
        deadline_us = INT64_MAX;
    } else {
        deadline_us += gate->qualification_window_us;
    }
    if (deadline_us > gate->qualification_deadline_us) {
        deadline_us = gate->qualification_deadline_us;
    }
    return deadline_us;
}

mosaico_wake_followup_gate_event_t mosaico_wake_followup_gate_poll(
        mosaico_wake_followup_gate_t *gate,
        int64_t now_us)
{
    if (gate == NULL || !gate->active) {
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }
    if (gate->speech_candidate &&
            now_us >= speech_candidate_deadline_us(gate)) {
        if (now_us < gate->deadline_us) {
            /* A sample-count window alone cannot detect a stalled AFE fetch.
             * Discard the candidate once its matching wall-clock window has
             * elapsed, then require fresh quiet before another attempt. */
            require_new_quiet_calibration(
                    gate, MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE,
                    gate->speech_gap_samples,
                    gate->candidate_window_samples);
            return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
        }
        return expire_gate(
                gate, MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE,
                gate->speech_gap_samples,
                gate->candidate_window_samples);
    }
    if (now_us < gate->deadline_us) {
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }
    if (gate->speech_candidate && gate->calibration_valid &&
            !gate->calibration_blocked &&
            gate->speech_started_us < gate->deadline_us &&
            gate->candidate_window_samples <
                    gate->maximum_candidate_samples &&
            now_us < speech_candidate_deadline_us(gate)) {
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }
    const mosaico_wake_followup_gate_termination_reason_t reason =
            gate->speech_candidate &&
            gate->candidate_window_samples >=
                    gate->maximum_candidate_samples
            ? candidate_window_termination_reason(gate)
            : MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE;
    return expire_gate(
            gate, reason, gate->speech_gap_samples,
            gate->candidate_window_samples);
}

mosaico_wake_followup_gate_event_t mosaico_wake_followup_gate_process(
        mosaico_wake_followup_gate_t *gate,
        int64_t now_us,
        bool playback_reference_active,
        bool vad_speech,
        uint32_t post_level,
        size_t sample_count)
{
    if (gate == NULL || !gate->active) {
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }

    const bool after_deadline = now_us >= gate->deadline_us;
    if (!after_deadline && gate->speech_candidate &&
            now_us >= speech_candidate_deadline_us(gate)) {
        /* The current frame arrived after the old candidate's wall-clock
         * window. It may seed a new quiet calibration below, but it must never
         * complete or extend the expired speech evidence. */
        require_new_quiet_calibration(
                gate, MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE,
                gate->speech_gap_samples,
                gate->candidate_window_samples);
    }
    if (after_deadline) {
        /* A candidate that started before the nominal deadline may finish
         * inside both its time and sample-count windows. Playback, an
         * exhausted window, or an invalid candidate fails closed. */
        if (!gate->speech_candidate ||
                gate->speech_started_us >= gate->deadline_us ||
                !gate->calibration_valid || gate->calibration_blocked ||
                playback_reference_active ||
                gate->candidate_window_samples >=
                        gate->maximum_candidate_samples ||
                now_us >= speech_candidate_deadline_us(gate)) {
            mosaico_wake_followup_gate_termination_reason_t reason =
                    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE;
            if (gate->speech_candidate && playback_reference_active) {
                reason = MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_PLAYBACK;
            } else if (gate->speech_candidate &&
                    gate->candidate_window_samples >=
                            gate->maximum_candidate_samples) {
                reason = candidate_window_termination_reason(gate);
            }
            return expire_gate(
                    gate, reason, gate->speech_gap_samples,
                    gate->candidate_window_samples);
        }
    } else if (playback_reference_active) {
        require_new_quiet_calibration(
                gate, MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_PLAYBACK,
                gate->speech_gap_samples,
                gate->candidate_window_samples);
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }

    if (gate->speech_candidate) {
        if (sample_count == 0) {
            return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
        }

        const size_t attempted_window_samples = add_size_saturating(
                gate->candidate_window_samples, sample_count);
        const size_t attempted_gap_samples = !vad_speech
                ? add_size_saturating(gate->speech_gap_samples, sample_count)
                : 0;
        const bool window_can_add =
                candidate_window_can_add(gate, sample_count);
        const bool gap_can_add =
                gate->speech_gap_samples <=
                        gate->maximum_speech_gap_samples &&
                sample_count <= gate->maximum_speech_gap_samples -
                                gate->speech_gap_samples;
        if (!vad_speech &&
                (!window_can_add || !gap_can_add)) {
            const mosaico_wake_followup_gate_termination_reason_t reason =
                    !window_can_add
                    ? candidate_window_termination_reason(gate)
                    : MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_GAP;
            if (after_deadline) {
                return expire_gate(
                        gate, reason, attempted_gap_samples,
                        attempted_window_samples);
            }
            /* The overflowing frame may become the first sample in a newly
             * energy-qualified quiet interval below. */
            require_new_quiet_calibration(
                    gate, reason, attempted_gap_samples,
                    attempted_window_samples);
        } else if (!vad_speech) {
            /* A bounded VAD gap keeps the candidate alive and consumes only
             * its total window; it contributes neither speech duration nor
             * energetic duration. */
            update_candidate_peak(gate, post_level, sample_count);
            gate->speech_gap_samples += sample_count;
            gate->candidate_window_samples += sample_count;
            if (after_deadline && gate->candidate_window_samples >=
                    gate->maximum_candidate_samples) {
                return expire_gate(
                        gate,
                        candidate_window_termination_reason(gate),
                        attempted_gap_samples,
                        attempted_window_samples);
            }
            return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
        } else {
            gate->speech_gap_samples = 0;
            /* AFE fetch frames need not divide a legal Kconfig window. Accept
             * the speech prefix that still belongs to this candidate before
             * deciding whether the remainder crosses its hard boundary. */
            const size_t window_remaining =
                    gate->maximum_candidate_samples -
                    gate->candidate_window_samples;
            size_t accepted_samples = sample_count < window_remaining
                    ? sample_count : window_remaining;
            update_candidate_peak(gate, post_level, accepted_samples);
            add_candidate_speech_samples(
                    gate, post_level > gate->energy_threshold,
                    accepted_samples);
            if (candidate_is_qualified(gate)) {
                record_candidate_termination(
                        gate,
                        MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ACCEPT,
                        attempted_gap_samples, attempted_window_samples);
                gate->active = false;
                return MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH;
            }
            if (accepted_samples < sample_count ||
                    gate->candidate_window_samples >=
                            gate->maximum_candidate_samples) {
                const mosaico_wake_followup_gate_termination_reason_t reason =
                        candidate_window_termination_reason(gate);
                if (after_deadline) {
                    return expire_gate(
                            gate, reason,
                            attempted_gap_samples,
                            attempted_window_samples);
                }
                require_new_quiet_calibration(
                        gate, reason,
                        attempted_gap_samples,
                        attempted_window_samples);
                return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
            }
            return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
        }
    }

    if (!gate->quiet_qualified) {
        if (gate->calibration_blocked || sample_count == 0) {
            return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
        }
        /* ESP-SR's WebRTC VAD can remain latched in SPEECH after playback on
         * S31. Define the prerequisite quiet interval by bounded post-AFE
         * energy instead. A signal above the ceiling can never teach itself
         * into the baseline, regardless of the VAD label. */
        if (post_level > gate->maximum_quiet_level) {
            require_new_quiet_calibration(
                    gate, MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_NONE,
                    0, 0);
            return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
        }
        const size_t previous_samples = gate->quiet_samples;
        gate->quiet_samples = bounded_increment(
                gate->quiet_samples, sample_count,
                gate->required_quiet_samples);
        const size_t accepted_samples = gate->quiet_samples - previous_samples;
        if (!accumulate_weighted_level(&gate->quiet_level_weighted_sum,
                                       post_level, accepted_samples)) {
            require_new_quiet_calibration(
                    gate, MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_NONE,
                    0, 0);
            gate->calibration_blocked = true;
            return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
        }
        if (accepted_samples != 0 && post_level > gate->quiet_level_peak) {
            gate->quiet_level_peak = post_level;
        }
        if (gate->quiet_samples >= gate->required_quiet_samples) {
            const uint32_t mean_level = (uint32_t)(
                    gate->quiet_level_weighted_sum / gate->quiet_samples);
            const uint32_t mean_threshold =
                    multiply_u32_saturating(mean_level, 3);
            const uint32_t peak_threshold =
                    multiply_u32_saturating(gate->quiet_level_peak, 2);
            uint32_t calibrated_threshold = mean_threshold;
            if (peak_threshold > calibrated_threshold) {
                calibrated_threshold = peak_threshold;
            }
            if (gate->minimum_speech_level > calibrated_threshold) {
                calibrated_threshold = gate->minimum_speech_level;
            }
            /* A new quiet interval can make the armed window stricter, but
             * must never lower its energy threshold. */
            if (calibrated_threshold > gate->energy_threshold) {
                gate->energy_threshold = calibrated_threshold;
            }
            gate->calibration_valid = true;
            gate->quiet_qualified = true;
        }
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }

    /* Freeze the threshold after qualification. VAD-positive idle frames at
     * or below the threshold retain the valid baseline without creating a
     * candidate; this is essential when WebRTC VAD is latched in SPEECH. */
    if (!gate->calibration_valid || gate->calibration_blocked || !vad_speech) {
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }
    if (!gate->speech_candidate && post_level <= gate->energy_threshold) {
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }
    if (sample_count == 0) {
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }
    if (!candidate_window_can_add(gate, sample_count)) {
        require_new_quiet_calibration(
                gate, MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_NONE,
                0, 0);
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }

    gate->speech_started_us = now_us;
    gate->speech_candidate = true;
    gate->speech_gap_samples = 0;
    update_candidate_peak(gate, post_level, sample_count);
    add_candidate_speech_samples(
            gate, post_level > gate->energy_threshold, sample_count);
    if (!candidate_is_qualified(gate)) {
        return MOSAICO_WAKE_FOLLOWUP_GATE_WAITING;
    }
    record_candidate_termination(
            gate, MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ACCEPT,
            0, sample_count);
    gate->active = false;
    return MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH;
}

bool mosaico_wake_followup_gate_get_last_termination(
        const mosaico_wake_followup_gate_t *gate,
        mosaico_wake_followup_gate_termination_t *termination)
{
    if (gate == NULL || termination == NULL ||
            gate->last_termination.reason ==
                    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_NONE) {
        return false;
    }
    *termination = gate->last_termination;
    return true;
}

bool mosaico_wake_followup_gate_get_best_candidate(
        const mosaico_wake_followup_gate_t *gate,
        mosaico_wake_followup_gate_termination_t *termination)
{
    if (gate == NULL || termination == NULL ||
            gate->best_candidate.reason ==
                    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_NONE) {
        return false;
    }
    *termination = gate->best_candidate;
    return true;
}

const char *mosaico_wake_followup_gate_termination_reason_name(
        mosaico_wake_followup_gate_termination_reason_t reason)
{
    switch (reason) {
    case MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ACCEPT:
        return "accept";
    case MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ENERGY:
        return "energy";
    case MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_GAP:
        return "gap";
    case MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_WINDOW:
        return "window";
    case MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_PLAYBACK:
        return "playback";
    case MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE:
        return "deadline";
    case MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_CANCEL:
        return "cancel";
    case MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_NONE:
    default:
        return "none";
    }
}
