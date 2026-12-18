/**
 * The wake pipeline's shared state and the calls between its translation
 * units.
 *
 * mosaico_wake.c owns the AFE lifecycle, the capture feed, the fetch task
 * with turn admission and local endpointing, and the public API.
 * mosaico_wake_followup.c owns the passive follow-up wait: the arm mailbox,
 * the quiet-then-speech gate on the fetch task and the tuning shadows.
 * mosaico_wake_barge.c, built only with CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE,
 * owns experimental speech barge-in: the capture-phase fence, the reference
 * sidecar metadata, the probe telemetry and the detector; the feed and fetch
 * paths of mosaico_wake.c keep the sidecar's reserve, commit and consume
 * calls inline behind the same option. mosaico_wake_disabled.c replaces all
 * of them when the wake word is disabled.
 *
 * s_wake is the one context. Cross-task inputs are atomics that the fetch
 * task consumes; plain fields belong to the fetch task unless a comment
 * names another owner.
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_afe_config.h"
#include "esp_afe_sr_iface.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "model_path.h"
#include "sdkconfig.h"
#include "mosaico_wake.h"
#include "mosaico_wake_barge_gate.h"
#include "mosaico_wake_echo_correlation.h"
#include "mosaico_wake_followup_gate.h"
#include "mosaico_wake_reference_envelope.h"
#include "mosaico_wake_reference_queue.h"

#ifndef CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE
#define CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE 0
#endif

#ifndef CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
#define CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE 0
#endif
#ifndef CONFIG_MOSAICO_WAKE_BARGE_CORRELATION_TELEMETRY
#define CONFIG_MOSAICO_WAKE_BARGE_CORRELATION_TELEMETRY 0
#endif
#ifndef CONFIG_MOSAICO_WAKE_BARGE_WARMUP_MS
#define CONFIG_MOSAICO_WAKE_BARGE_WARMUP_MS 512
#endif
#ifndef CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS
#define CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS 256
#endif
#ifndef CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS
#define CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS 96
#endif
#ifndef CONFIG_MOSAICO_WAKE_BARGE_ABS_LEVEL
#define CONFIG_MOSAICO_WAKE_BARGE_ABS_LEVEL 128
#endif
#ifndef CONFIG_MOSAICO_WAKE_BARGE_ECHO_MARGIN
#define CONFIG_MOSAICO_WAKE_BARGE_ECHO_MARGIN 1
#endif
#ifndef CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS
#define CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS 160
#endif
#ifndef CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS
#define CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS 480
#endif

/* [MOSAICO] The board has a single ES8311 codec: ADC left channel carries the
 * analog microphone, right channel loops back the DAC output as the AEC
 * reference ("MR"). The former ES7210 array fed the AFE as "RMNM". */
#define AFE_INPUT_FORMAT "MR"
#define AFE_INPUT_CHANNELS 2u   /* [MOSAICO] interleaved "MR" frames */
#define AFE_RINGBUF_FRAMES 50u
#define AFE_SAMPLE_RATE_HZ 16000u

#define FOLLOWUP_REQUEST_CANCEL_MASK (1u << 31)
#define FOLLOWUP_REQUEST_GENERATION_MASK (FOLLOWUP_REQUEST_CANCEL_MASK - 1u)

#if CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY
#define FOLLOWUP_TUNING_SHADOW_COUNT 10u
#endif

#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
#define BARGE_PROBE_SURVIVAL_BUCKETS 5u
#define BARGE_PROBE_CORRELATION_BUCKETS 6u

typedef struct {
    size_t speech_samples;
    size_t gap_samples;
    size_t window_samples;
    size_t longest_speech_samples;
    size_t eligible_samples;
    bool would_trigger;
} barge_probe_candidate_t;

typedef struct {
    uint32_t playback_epoch;
    uint32_t policy_epoch;
    uint32_t capture_reset_generation;
    bool playback_active;
    bool policy_allowed;
    bool valid;
} feed_reference_phase_t;
#endif

typedef struct {
    srmodel_list_t *models;
    afe_config_t *afe_config;
    const esp_afe_sr_iface_t *interface;
    esp_afe_sr_data_t *afe;
    int16_t *feed_frame;
    size_t feed_samples_per_channel;
    size_t feed_used_per_channel;
    size_t fetch_samples;
    uint32_t feed_reset_generation;
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    feed_reference_phase_t feed_reference_phase;
    bool feed_frame_phase_clean;
    bool feed_phase_guard_pending;
    uint32_t feed_phase_guard_before;
    uint32_t feed_phase_guard_after;
    mosaico_wake_echo_correlation_t echo_correlation;
    uint32_t echo_correlation_playback_epoch;
    uint32_t echo_correlation_policy_epoch;
#endif
    mosaico_wake_config_t callbacks;

    _Atomic(TaskHandle_t) fetch_task;
    _Atomic bool fetch_handle_published;
    _Atomic bool fetch_task_exited;
    _Atomic bool fetch_running;
    _Atomic bool processing_enabled;
    _Atomic bool voice_ready;
    /* The lock-key gate. voice_ready is the wake-word gate and also arms
     * WakeNet; a product may allow manual turns while it denies the wake
     * word, so manual admission must not depend on it. */
    _Atomic bool manual_turn_ready;
    _Atomic bool turn_active;
    _Atomic bool wakenet_enabled;
    _Atomic bool playback_reference_active;
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    _Atomic bool speech_barge_allowed;
    _Atomic uint32_t speech_barge_epoch;
    _Atomic uint32_t capture_phase_serial;
    _Atomic uint32_t capture_phase_writers;
    uint32_t speech_barge_applied_epoch;
    _Atomic uint32_t playback_reference_epoch;
    mosaico_wake_reference_queue_t reference_queue;
    StaticSemaphore_t reference_commit_semaphore_storage;
    SemaphoreHandle_t reference_commit_semaphore;
    /* The fetch owner applies the envelope only after sidecar metadata is
     * aligned to the returned post-AEC sample interval. */
    mosaico_wake_reference_envelope_t aligned_reference_envelope;
    uint32_t aligned_reference_applied_epoch;
    uint32_t aligned_reference_capture_generation;
    bool reference_queue_error_logged;
#endif
    _Atomic uint32_t microphone_level;
    _Atomic bool followup_deadline_writer_active;
    _Atomic uint32_t followup_requested_generation;
    _Atomic uint32_t followup_idle_finish_generation;
    _Atomic uint32_t followup_requested_deadline_ms;
    _Atomic uint32_t followup_requested_qualification_deadline_ms;
    _Atomic uint32_t reset_generation;
    _Atomic uint32_t detections;
    _Atomic uint32_t completed_turns;
    _Atomic uint32_t canceled_turns;
    _Atomic uint32_t feed_failures;
    _Atomic uint32_t fetch_failures;
    _Atomic uint32_t fetch_stack_min_free_bytes;

    bool wakenet_applied;
    bool aec_applied;
    bool vad_applied;
    bool rearm_blocked;
    /* Cross-task request to lift rearm_blocked (fetch task consumes). The
     * board posts it when response playback reaches SPEAKING, where wake-word
     * barge-in becomes safe. A text-only response instead clears the latch
     * through the ordinary ready=false PROCESSING cycle below. */
    _Atomic bool rearm_allow_request;
    bool speech_seen;
    bool post_wake_silence_seen;
    size_t turn_samples;
    /* Cross-task manual-turn request (lock-key hold): absolute expiry time in
     * esp_timer microseconds, 0 = none. The fetch task consumes it. */
    _Atomic int64_t manual_turn_deadline_us;
    /* Owned by the fetch task. The atomic request is the cross-task mailbox. */
    uint32_t followup_active_generation;
    mosaico_wake_followup_gate_t followup_gate;
    uint32_t followup_result_frames;
    uint32_t followup_silence_frames;
    uint32_t followup_speech_frames;
    uint32_t followup_playback_frames;
    uint32_t followup_peak_microphone_level;
    uint32_t followup_peak_post_level;
    uint32_t followup_logged_termination_sequence;
    int64_t followup_probe_next_us;
#if CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY
    mosaico_wake_followup_gate_t followup_tuning_shadow[
            FOLLOWUP_TUNING_SHADOW_COUNT];
    bool followup_tuning_shadow_triggered[FOLLOWUP_TUNING_SHADOW_COUNT];
    uint32_t followup_tuning_shadow_trigger_frame[
            FOLLOWUP_TUNING_SHADOW_COUNT];
#endif
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    mosaico_wake_barge_gate_t barge_gate;
    bool barge_probe_active;
    int64_t barge_probe_next_us;
    uint32_t barge_probe_peak_microphone;
    uint32_t barge_probe_peak_post;
    uint32_t barge_probe_peak_raw_reference;
    uint32_t barge_probe_peak_reference;
    size_t barge_probe_longest_speech_samples;
    size_t barge_probe_longest_candidate_samples;
    size_t barge_probe_longest_candidate_window_samples;
    size_t barge_probe_longest_candidate_gap_samples;
    size_t barge_probe_speech_samples;
    size_t barge_probe_eligible_samples;
    size_t barge_probe_live_samples;
    size_t barge_probe_live_vad_samples;
    size_t barge_probe_fresh_silence_samples;
    size_t barge_probe_max_fresh_silence_samples;
    barge_probe_candidate_t barge_probe_survival[
            BARGE_PROBE_SURVIVAL_BUCKETS];
    barge_probe_candidate_t barge_probe_decorrelation[
            BARGE_PROBE_CORRELATION_BUCKETS];
    size_t barge_probe_correlation_valid_samples;
    uint64_t barge_probe_correlation_compute_total_us;
    uint32_t barge_probe_correlation_compute_count;
    uint32_t barge_probe_correlation_compute_max_us;
    uint16_t barge_probe_min_correlation_q15;
    uint16_t barge_probe_max_correlation_q15;
    uint16_t barge_probe_min_correlation_lag_samples;
    uint16_t barge_probe_max_correlation_lag_samples;
    uint32_t barge_probe_min_threshold;
    uint32_t barge_probe_max_threshold;
    uint32_t barge_probe_best_score_q8;
    uint32_t barge_probe_best_score_microphone;
    uint32_t barge_probe_best_score_post;
    uint32_t barge_probe_best_score_threshold;
    uint32_t barge_probe_best_score_raw_reference;
    uint32_t barge_probe_best_score_reference;
#endif
} wake_context_t;

/* Defined in mosaico_wake.c. */
extern wake_context_t s_wake;

/* mosaico_wake.c: admission guards, callbacks and fetch-task services. */
bool resource_user_enter(void);
void resource_user_exit(void);
void notify_fetch_task_if_running(void);
void publish_followup_event(mosaico_wake_followup_event_t event,
                            uint32_t generation);
uint32_t mean_absolute_level(const int16_t *samples,
                             size_t sample_count,
                             size_t stride);
void apply_cancel_request(void);
void set_wakenet_enabled(bool enable);
bool speech_barge_phase_current(void);
bool begin_wake_turn(mosaico_wake_event_t event, const char *cause);

/* mosaico_wake_followup.c: the fetch task's side of the follow-up wait. */
void reset_followup_state(void);
void apply_followup_request(void);
bool expire_followup_if_due(void);
bool process_followup(const afe_fetch_result_t *result,
                      size_t sample_count);

#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
/* mosaico_wake_barge.c: the capture-phase fence, the reference sidecar
 * metadata and the detector. */
void begin_capture_phase_transition(void);
void end_capture_phase_transition(void);
uint32_t snapshot_capture_phase_serial(void);
void reset_barge_probe(void);
bool wait_for_reference_commit(void *context);
void signal_reference_commit(void *context);
feed_reference_phase_t snapshot_feed_reference_phase(void);
mosaico_wake_reference_metadata_t capture_reference_metadata(void);
bool process_speech_barge(const afe_fetch_result_t *result,
                          size_t sample_count,
                          mosaico_wake_reference_queue_status_t
                                  reference_status,
                          const mosaico_wake_reference_metadata_t
                                  *reference_metadata);
#endif
