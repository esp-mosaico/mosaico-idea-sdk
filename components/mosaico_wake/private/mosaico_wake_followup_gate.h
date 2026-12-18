#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    MOSAICO_WAKE_FOLLOWUP_GATE_WAITING = 0,
    MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH,
    MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT,
} mosaico_wake_followup_gate_event_t;

typedef enum {
    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_NONE = 0,
    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ACCEPT,
    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_ENERGY,
    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_GAP,
    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_WINDOW,
    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_PLAYBACK,
    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_DEADLINE,
    MOSAICO_WAKE_FOLLOWUP_GATE_TERMINATION_CANCEL,
} mosaico_wake_followup_gate_termination_reason_t;

/* A termination snapshot describes one candidate at the exact decision
 * boundary. The attempted counts include the indivisible input frame that
 * crossed a boundary, while the current counts contain only samples retained
 * by the candidate. */
typedef struct {
    uint32_t sequence;
    mosaico_wake_followup_gate_termination_reason_t reason;
    size_t speech_samples;
    size_t energetic_speech_samples;
    size_t required_speech_samples;
    size_t required_energetic_samples;
    size_t attempted_gap_samples;
    size_t current_gap_samples;
    size_t maximum_gap_samples;
    size_t attempted_window_samples;
    size_t current_window_samples;
    size_t maximum_window_samples;
    uint32_t energy_threshold;
    uint32_t peak_level;
} mosaico_wake_followup_gate_termination_t;

typedef struct {
    int64_t deadline_us;
    int64_t qualification_deadline_us;
    int64_t qualification_window_us;
    int64_t speech_started_us;
    size_t quiet_samples;
    size_t speech_samples;
    size_t energetic_speech_samples;
    size_t speech_gap_samples;
    size_t candidate_window_samples;
    size_t required_quiet_samples;
    size_t required_speech_samples;
    size_t required_energetic_samples;
    size_t maximum_speech_gap_samples;
    size_t maximum_candidate_samples;
    uint64_t quiet_level_weighted_sum;
    uint32_t quiet_level_peak;
    uint32_t maximum_quiet_level;
    uint32_t minimum_speech_level;
    uint32_t energy_threshold;
    uint32_t candidate_level_peak;
    uint32_t termination_sequence;
    mosaico_wake_followup_gate_termination_t last_termination;
    mosaico_wake_followup_gate_termination_t best_candidate;
    bool active;
    bool quiet_qualified;
    bool speech_candidate;
    bool calibration_valid;
    bool calibration_blocked;
} mosaico_wake_followup_gate_t;

void mosaico_wake_followup_gate_reset(mosaico_wake_followup_gate_t *gate);

/* Cancels an armed gate while retaining termination telemetry for a live
 * candidate. Reset remains the zero-initialization operation. */
void mosaico_wake_followup_gate_cancel(mosaico_wake_followup_gate_t *gate);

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
                                  uint32_t minimum_speech_level);

mosaico_wake_followup_gate_event_t mosaico_wake_followup_gate_poll(
        mosaico_wake_followup_gate_t *gate,
        int64_t now_us);

mosaico_wake_followup_gate_event_t mosaico_wake_followup_gate_process(
        mosaico_wake_followup_gate_t *gate,
        int64_t now_us,
        bool playback_reference_active,
        bool vad_speech,
        uint32_t post_level,
        size_t sample_count);

bool mosaico_wake_followup_gate_get_last_termination(
        const mosaico_wake_followup_gate_t *gate,
        mosaico_wake_followup_gate_termination_t *termination);

/* Returns the candidate with the greatest capped VAD-speech evidence seen by
 * this arm. Energetic speech and peak level are deterministic tie-breakers,
 * not a combined quota score. */
bool mosaico_wake_followup_gate_get_best_candidate(
        const mosaico_wake_followup_gate_t *gate,
        mosaico_wake_followup_gate_termination_t *termination);

const char *mosaico_wake_followup_gate_termination_reason_name(
        mosaico_wake_followup_gate_termination_reason_t reason);
