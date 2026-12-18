/**
 * Experimental speech barge-in, built only with
 * CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE (off in the release profile; the
 * option's help says why).
 *
 * The capture task stamps every AFE input frame with the playback and
 * policy phase it was captured in (the capture-phase fence and
 * capture_reference_metadata()) and reserves it in the reference sidecar;
 * the fetch task consumes the matching entry for each post-AEC frame and
 * runs the barge gate on it (process_speech_barge()). A qualified candidate
 * opens a turn through begin_wake_turn(). The probe logs, per reply, what
 * the gate saw.
 */
#include "mosaico_wake_internal.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE

static const char *TAG = "mosaico_afe";

#define REFERENCE_COMMIT_WAIT_US 8000u

_Static_assert(MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY >=
                       AFE_RINGBUF_FRAMES + 2u,
               "reference sidecar must cover the configured AFE ring");

#define BARGE_PROBE_DTD_REQUIRED_SPEECH_MS 192u

static const uint32_t s_barge_probe_survival_ratios_q8[
        BARGE_PROBE_SURVIVAL_BUCKETS] = {96u, 128u, 160u, 192u, 224u};

static const uint16_t s_barge_probe_max_echo_correlation_q15[
        BARGE_PROBE_CORRELATION_BUCKETS] = {
            4096u, 8192u, 12288u, 16384u, 20480u, 24576u,
        };

void begin_capture_phase_transition(void)
{
    atomic_fetch_add_explicit(&s_wake.capture_phase_writers, 1u,
                              memory_order_acq_rel);
}

void end_capture_phase_transition(void)
{
    const uint32_t previous = atomic_fetch_add_explicit(
            &s_wake.capture_phase_serial, 1u, memory_order_acq_rel);
    if (previous == UINT32_MAX) {
        uint32_t wrapped = 0;
        (void)atomic_compare_exchange_strong_explicit(
                &s_wake.capture_phase_serial, &wrapped, 1u,
                memory_order_acq_rel, memory_order_acquire);
    }
    atomic_fetch_sub_explicit(&s_wake.capture_phase_writers, 1u,
                              memory_order_release);
}

uint32_t snapshot_capture_phase_serial(void)
{
    if (atomic_load_explicit(&s_wake.capture_phase_writers,
                             memory_order_acquire) != 0) {
        return 0;
    }
    const uint32_t before = atomic_load_explicit(
            &s_wake.capture_phase_serial, memory_order_acquire);
    if (atomic_load_explicit(&s_wake.capture_phase_writers,
                             memory_order_acquire) != 0) {
        return 0;
    }
    const uint32_t after = atomic_load_explicit(
            &s_wake.capture_phase_serial, memory_order_acquire);
    if (atomic_load_explicit(&s_wake.capture_phase_writers,
                             memory_order_acquire) != 0) {
        return 0;
    }
    return before != 0 && before == after ? before : 0;
}

void reset_barge_probe(void)
{
    mosaico_wake_barge_gate_reset(&s_wake.barge_gate);
    s_wake.barge_probe_active = false;
    s_wake.barge_probe_next_us = 0;
    s_wake.barge_probe_peak_microphone = 0;
    s_wake.barge_probe_peak_post = 0;
    s_wake.barge_probe_peak_raw_reference = 0;
    s_wake.barge_probe_peak_reference = 0;
    s_wake.barge_probe_longest_speech_samples = 0;
    s_wake.barge_probe_longest_candidate_samples = 0;
    s_wake.barge_probe_longest_candidate_window_samples = 0;
    s_wake.barge_probe_longest_candidate_gap_samples = 0;
    s_wake.barge_probe_speech_samples = 0;
    s_wake.barge_probe_eligible_samples = 0;
    s_wake.barge_probe_live_samples = 0;
    s_wake.barge_probe_live_vad_samples = 0;
    s_wake.barge_probe_fresh_silence_samples = 0;
    s_wake.barge_probe_max_fresh_silence_samples = 0;
    memset(s_wake.barge_probe_survival, 0,
           sizeof(s_wake.barge_probe_survival));
    memset(s_wake.barge_probe_decorrelation, 0,
           sizeof(s_wake.barge_probe_decorrelation));
    s_wake.barge_probe_correlation_valid_samples = 0;
    s_wake.barge_probe_correlation_compute_total_us = 0;
    s_wake.barge_probe_correlation_compute_count = 0;
    s_wake.barge_probe_correlation_compute_max_us = 0;
    s_wake.barge_probe_min_correlation_q15 = UINT16_MAX;
    s_wake.barge_probe_max_correlation_q15 = 0;
    s_wake.barge_probe_min_correlation_lag_samples = 0;
    s_wake.barge_probe_max_correlation_lag_samples = 0;
    s_wake.barge_probe_min_threshold = UINT32_MAX;
    s_wake.barge_probe_max_threshold = 0;
    s_wake.barge_probe_best_score_q8 = 0;
    s_wake.barge_probe_best_score_microphone = 0;
    s_wake.barge_probe_best_score_post = 0;
    s_wake.barge_probe_best_score_threshold = 0;
    s_wake.barge_probe_best_score_raw_reference = 0;
    s_wake.barge_probe_best_score_reference = 0;
}

static void reset_barge_probe_candidate_window(
        barge_probe_candidate_t *candidate)
{
    candidate->speech_samples = 0;
    candidate->gap_samples = 0;
    candidate->window_samples = 0;
}

static void update_barge_probe_candidate(
        barge_probe_candidate_t *candidate,
        bool eligible,
        size_t sample_count,
        size_t required_speech_samples)
{
    const mosaico_wake_barge_gate_config_t *config =
            &s_wake.barge_gate.config;
    if (eligible) {
        candidate->eligible_samples = sample_count >
                SIZE_MAX - candidate->eligible_samples
                ? SIZE_MAX : candidate->eligible_samples + sample_count;
    }
    if (candidate->would_trigger) return;
    if (candidate->window_samples == 0 && !eligible) return;

    if (!eligible) {
        const size_t gap_remaining = config->maximum_speech_gap_samples -
                candidate->gap_samples;
        const size_t window_remaining = config->maximum_candidate_samples -
                candidate->window_samples;
        if (sample_count > gap_remaining ||
                sample_count > window_remaining) {
            reset_barge_probe_candidate_window(candidate);
            return;
        }
        candidate->gap_samples += sample_count;
        candidate->window_samples += sample_count;
        return;
    }

    candidate->gap_samples = 0;
    size_t remaining = sample_count;
    while (remaining != 0) {
        if (candidate->window_samples >=
                config->maximum_candidate_samples) {
            reset_barge_probe_candidate_window(candidate);
        }
        const size_t speech_remaining = required_speech_samples -
                candidate->speech_samples;
        const size_t window_remaining = config->maximum_candidate_samples -
                candidate->window_samples;
        size_t accepted = remaining < speech_remaining
                ? remaining : speech_remaining;
        if (accepted > window_remaining) accepted = window_remaining;
        candidate->speech_samples += accepted;
        candidate->window_samples += accepted;
        remaining -= accepted;
        if (candidate->speech_samples >
                candidate->longest_speech_samples) {
            candidate->longest_speech_samples = candidate->speech_samples;
        }
        if (candidate->speech_samples >= required_speech_samples) {
            candidate->would_trigger = true;
            return;
        }
        if (accepted == 0 || candidate->window_samples >=
                config->maximum_candidate_samples) {
            reset_barge_probe_candidate_window(candidate);
        }
    }
}

static void close_barge_probe(const char *reason)
{
    if (!s_wake.barge_probe_active) return;
    const uint16_t minimum_correlation =
            s_wake.barge_probe_min_correlation_q15 == UINT16_MAX
            ? 0 : s_wake.barge_probe_min_correlation_q15;
    const uint64_t average_correlation_compute_us =
            s_wake.barge_probe_correlation_compute_count == 0
            ? 0 : s_wake.barge_probe_correlation_compute_total_us /
                    s_wake.barge_probe_correlation_compute_count;
    ESP_LOGI(TAG,
             "speech barge correlation closed reason=%s rule=surv128+corr+192ms valid=%u ms min/max=%u/%u min/max_lag=%u/%u compute_avg/max=%u/%u us n=%u",
             reason != NULL ? reason : "unknown",
             (unsigned)(s_wake.barge_probe_correlation_valid_samples /
                        (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)minimum_correlation,
             (unsigned)s_wake.barge_probe_max_correlation_q15,
             (unsigned)s_wake.barge_probe_min_correlation_lag_samples,
             (unsigned)s_wake.barge_probe_max_correlation_lag_samples,
             (unsigned)(average_correlation_compute_us > UINT32_MAX
                     ? UINT32_MAX : average_correlation_compute_us),
             (unsigned)s_wake.barge_probe_correlation_compute_max_us,
             (unsigned)s_wake.barge_probe_correlation_compute_count);
    ESP_LOGI(TAG,
             "speech barge correlation buckets low reason=%s dcorr12=%u/%u/%u dcorr25=%u/%u/%u dcorr37=%u/%u/%u",
             reason != NULL ? reason : "unknown",
             (unsigned)(s_wake.barge_probe_decorrelation[0]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_decorrelation[0]
                     .eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_decorrelation[0].would_trigger ? 1u : 0u,
             (unsigned)(s_wake.barge_probe_decorrelation[1]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_decorrelation[1]
                     .eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_decorrelation[1].would_trigger ? 1u : 0u,
             (unsigned)(s_wake.barge_probe_decorrelation[2]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_decorrelation[2]
                     .eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_decorrelation[2].would_trigger ? 1u : 0u);
    ESP_LOGI(TAG,
             "speech barge correlation buckets high reason=%s dcorr50=%u/%u/%u dcorr62=%u/%u/%u dcorr75=%u/%u/%u",
             reason != NULL ? reason : "unknown",
             (unsigned)(s_wake.barge_probe_decorrelation[3]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_decorrelation[3]
                     .eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_decorrelation[3].would_trigger ? 1u : 0u,
             (unsigned)(s_wake.barge_probe_decorrelation[4]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_decorrelation[4]
                     .eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_decorrelation[4].would_trigger ? 1u : 0u,
             (unsigned)(s_wake.barge_probe_decorrelation[5]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_decorrelation[5]
                     .eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_decorrelation[5].would_trigger ? 1u : 0u);
    const uint32_t minimum_threshold =
            s_wake.barge_probe_min_threshold == UINT32_MAX
            ? 0 : s_wake.barge_probe_min_threshold;
    const uint64_t best_survival =
            s_wake.barge_probe_best_score_microphone == 0
            ? UINT32_MAX
            : ((uint64_t)s_wake.barge_probe_best_score_post << 8) /
                    s_wake.barge_probe_best_score_microphone;
    const uint32_t best_survival_q8 = best_survival > UINT32_MAX
            ? UINT32_MAX : (uint32_t)best_survival;
    ESP_LOGI(TAG,
             "speech barge levels reason=%s mic=%u post=%u raw_ref=%u env_ref=%u",
             reason != NULL ? reason : "unknown",
             (unsigned)s_wake.barge_probe_peak_microphone,
             (unsigned)s_wake.barge_probe_peak_post,
             (unsigned)s_wake.barge_probe_peak_raw_reference,
             (unsigned)s_wake.barge_probe_peak_reference);
    ESP_LOGI(TAG,
             "speech barge evidence reason=%s vad=%u candidate=%u/%u/%u eligible=%u ms",
             reason != NULL ? reason : "unknown",
             (unsigned)(s_wake.barge_probe_longest_speech_samples /
                        (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_longest_candidate_samples /
                        (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_longest_candidate_window_samples /
                        (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_longest_candidate_gap_samples /
                        (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_eligible_samples /
                        (AFE_SAMPLE_RATE_HZ / 1000u)));
    ESP_LOGI(TAG,
             "speech barge probe metrics reason=%s live=%u/%u ms fresh_silence=%u ms ratio_q8=%u threshold=%u/%u best_score_q8=%u best=%u/%u mic=%u survival_q8=%u raw/env=%u/%u",
             reason != NULL ? reason : "unknown",
             (unsigned)(s_wake.barge_probe_live_samples /
                        (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_live_vad_samples /
                        (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_max_fresh_silence_samples /
                        (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)s_wake.barge_gate.calibrated_residual_q8,
             (unsigned)minimum_threshold,
             (unsigned)s_wake.barge_probe_max_threshold,
             (unsigned)s_wake.barge_probe_best_score_q8,
             (unsigned)s_wake.barge_probe_best_score_post,
             (unsigned)s_wake.barge_probe_best_score_threshold,
             (unsigned)s_wake.barge_probe_best_score_microphone,
             (unsigned)best_survival_q8,
             (unsigned)s_wake.barge_probe_best_score_raw_reference,
             (unsigned)s_wake.barge_probe_best_score_reference);
    ESP_LOGI(TAG,
             "speech barge survival buckets low reason=%s surv96=%u/%u/%u surv128=%u/%u/%u surv160=%u/%u/%u",
             reason != NULL ? reason : "unknown",
             (unsigned)(s_wake.barge_probe_survival[0]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_survival[0].eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_survival[0].would_trigger ? 1u : 0u,
             (unsigned)(s_wake.barge_probe_survival[1]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_survival[1].eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_survival[1].would_trigger ? 1u : 0u,
             (unsigned)(s_wake.barge_probe_survival[2]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_survival[2].eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_survival[2].would_trigger ? 1u : 0u);
    ESP_LOGI(TAG,
             "speech barge survival buckets high reason=%s surv192=%u/%u/%u surv224=%u/%u/%u triggered=%u",
             reason != NULL ? reason : "unknown",
             (unsigned)(s_wake.barge_probe_survival[3]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_survival[3].eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_survival[3].would_trigger ? 1u : 0u,
             (unsigned)(s_wake.barge_probe_survival[4]
                     .longest_speech_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             (unsigned)(s_wake.barge_probe_survival[4].eligible_samples /
                     (AFE_SAMPLE_RATE_HZ / 1000u)),
             s_wake.barge_probe_survival[4].would_trigger ? 1u : 0u,
             s_wake.barge_gate.triggered ? 1u : 0u);
    s_wake.barge_probe_active = false;
}

bool wait_for_reference_commit(void *context)
{
    SemaphoreHandle_t semaphore = (SemaphoreHandle_t)context;
    if (semaphore == NULL) return false;
    /* feed() may unblock the higher-priority fetch task immediately before
     * the capture owner can publish COMMITTED. A dedicated signal avoids
     * coupling this handoff to scheduler tick phase or the task's control
     * notification slot. */
    TickType_t timeout_ticks = pdMS_TO_TICKS(
            (REFERENCE_COMMIT_WAIT_US + 999u) / 1000u);
    if (timeout_ticks == 0) timeout_ticks = 1;
    return xSemaphoreTake(semaphore, timeout_ticks) == pdTRUE;
}

void signal_reference_commit(void *context)
{
    SemaphoreHandle_t semaphore = (SemaphoreHandle_t)context;
    if (semaphore != NULL) {
        (void)xSemaphoreGive(semaphore);
    }
}

feed_reference_phase_t snapshot_feed_reference_phase(void)
{
    for (unsigned attempt = 0; attempt < 2; attempt++) {
        const uint32_t reset_before = atomic_load_explicit(
                &s_wake.reset_generation, memory_order_acquire);
        const uint32_t playback_epoch_before = atomic_load_explicit(
                &s_wake.playback_reference_epoch, memory_order_acquire);
        const uint32_t policy_epoch_before = atomic_load_explicit(
                &s_wake.speech_barge_epoch, memory_order_acquire);
        const bool playback_active = atomic_load_explicit(
                &s_wake.playback_reference_active, memory_order_acquire);
        const bool policy_allowed = atomic_load_explicit(
                &s_wake.speech_barge_allowed, memory_order_acquire);
        const uint32_t policy_epoch_after = atomic_load_explicit(
                &s_wake.speech_barge_epoch, memory_order_acquire);
        const uint32_t playback_epoch_after = atomic_load_explicit(
                &s_wake.playback_reference_epoch, memory_order_acquire);
        const uint32_t reset_after = atomic_load_explicit(
                &s_wake.reset_generation, memory_order_acquire);
        if (reset_before == reset_after &&
                playback_epoch_before == playback_epoch_after &&
                policy_epoch_before == policy_epoch_after) {
            return (feed_reference_phase_t) {
                .playback_epoch = playback_epoch_before,
                .policy_epoch = policy_epoch_before,
                .capture_reset_generation = reset_before,
                .playback_active = playback_active,
                .policy_allowed = policy_allowed,
                .valid = true,
            };
        }
    }
    return (feed_reference_phase_t) {0};
}

static bool feed_reference_phase_matches(
        const feed_reference_phase_t *left,
        const feed_reference_phase_t *right)
{
    return left != NULL && right != NULL && left->valid && right->valid &&
            left->playback_epoch == right->playback_epoch &&
            left->policy_epoch == right->policy_epoch &&
            left->capture_reset_generation ==
                    right->capture_reset_generation &&
            left->playback_active == right->playback_active &&
            left->policy_allowed == right->policy_allowed;
}

mosaico_wake_reference_metadata_t capture_reference_metadata(void)
{
    const feed_reference_phase_t start_phase =
            s_wake.feed_reference_phase;
    const feed_reference_phase_t end_phase =
            snapshot_feed_reference_phase();
    const bool phase_stable = s_wake.feed_frame_phase_clean &&
            feed_reference_phase_matches(
            &start_phase, &end_phase) &&
            start_phase.capture_reset_generation ==
                    s_wake.feed_reset_generation;
    mosaico_wake_reference_metadata_t metadata = {
        .microphone_level = mean_absolute_level(
                s_wake.feed_frame,
                s_wake.feed_samples_per_channel,
                AFE_INPUT_CHANNELS),
        .reference_level = mean_absolute_level(
                s_wake.feed_frame + 1,
                s_wake.feed_samples_per_channel,
                AFE_INPUT_CHANNELS),
        .playback_epoch = start_phase.valid
                ? start_phase.playback_epoch : end_phase.playback_epoch,
        .speech_barge_epoch = start_phase.valid
                ? start_phase.policy_epoch : end_phase.policy_epoch,
        .capture_reset_generation = start_phase.valid
                ? start_phase.capture_reset_generation
                : s_wake.feed_reset_generation,
        .sample_count = s_wake.feed_samples_per_channel,
        .playback_active = phase_stable && start_phase.playback_active,
        .speech_barge_allowed = phase_stable && start_phase.policy_allowed,
    };
    s_wake.feed_reference_phase.valid = false;
#if CONFIG_MOSAICO_WAKE_BARGE_CORRELATION_TELEMETRY
    if (!metadata.playback_active || !metadata.speech_barge_allowed) {
        mosaico_wake_echo_correlation_reset(&s_wake.echo_correlation);
        s_wake.echo_correlation_playback_epoch = metadata.playback_epoch;
        s_wake.echo_correlation_policy_epoch = metadata.speech_barge_epoch;
        return metadata;
    }
    if (s_wake.echo_correlation_playback_epoch != metadata.playback_epoch ||
            s_wake.echo_correlation_policy_epoch !=
                    metadata.speech_barge_epoch) {
        mosaico_wake_echo_correlation_reset(&s_wake.echo_correlation);
        s_wake.echo_correlation_playback_epoch = metadata.playback_epoch;
        s_wake.echo_correlation_policy_epoch = metadata.speech_barge_epoch;
    }
    const int64_t correlation_start_us = esp_timer_get_time();
    const mosaico_wake_echo_correlation_result_t correlation =
            mosaico_wake_echo_correlation_process(
                    &s_wake.echo_correlation, s_wake.feed_frame,
                    s_wake.feed_samples_per_channel,
                    AFE_INPUT_CHANNELS, 0, 1);
    const int64_t correlation_elapsed_us =
            esp_timer_get_time() - correlation_start_us;
    metadata.echo_correlation_q15 = correlation.coefficient_q15;
    metadata.echo_correlation_lag_samples = correlation.lag_samples;
    metadata.echo_correlation_compute_us = correlation_elapsed_us <= 0
            ? 0 : correlation_elapsed_us > UINT32_MAX
                    ? UINT32_MAX : (uint32_t)correlation_elapsed_us;
    metadata.echo_correlation_valid = correlation.valid;
#endif
    return metadata;
}

static uint32_t barge_threshold_level(uint32_t reference_level)
{
    return mosaico_wake_barge_gate_aligned_threshold(
            &s_wake.barge_gate, reference_level);
}

static void reset_aligned_reference(uint32_t playback_epoch,
                                    uint32_t speech_barge_epoch,
                                    uint32_t capture_reset_generation)
{
    mosaico_wake_reference_envelope_reset(
            &s_wake.aligned_reference_envelope);
    s_wake.aligned_reference_applied_epoch = playback_epoch;
    s_wake.speech_barge_applied_epoch = speech_barge_epoch;
    s_wake.aligned_reference_capture_generation =
            capture_reset_generation;
    s_wake.reference_queue_error_logged = false;
}

bool process_speech_barge(const afe_fetch_result_t *result,
                          size_t sample_count,
                          mosaico_wake_reference_queue_status_t
                                  reference_status,
                          const mosaico_wake_reference_metadata_t
                                  *reference_metadata)
{
    const uint32_t playback_reference_epoch = atomic_load_explicit(
            &s_wake.playback_reference_epoch, memory_order_acquire);
    const uint32_t speech_barge_epoch = atomic_load_explicit(
            &s_wake.speech_barge_epoch, memory_order_acquire);
    const uint32_t capture_reset_generation = atomic_load_explicit(
            &s_wake.reset_generation, memory_order_acquire);
    if (playback_reference_epoch !=
                s_wake.aligned_reference_applied_epoch ||
            speech_barge_epoch != s_wake.speech_barge_applied_epoch ||
            capture_reset_generation !=
                s_wake.aligned_reference_capture_generation) {
        close_barge_probe("reference-epoch");
        reset_barge_probe();
        reset_aligned_reference(playback_reference_epoch,
                                speech_barge_epoch,
                                capture_reset_generation);
    }

    const bool playback_now = atomic_load_explicit(
            &s_wake.playback_reference_active, memory_order_acquire);
    const bool policy_allowed_now = atomic_load_explicit(
            &s_wake.speech_barge_allowed, memory_order_acquire);
    const bool phase_requested = playback_now && policy_allowed_now;
    if (reference_status != MOSAICO_WAKE_REFERENCE_QUEUE_OK) {
        if (phase_requested && !s_wake.reference_queue_error_logged) {
            ESP_LOGW(TAG,
                     "speech barge reference sidecar unavailable status=%s playback_epoch=%u policy_epoch=%u capture_generation=%u",
                     mosaico_wake_reference_queue_status_name(reference_status),
                     (unsigned)playback_reference_epoch,
                     (unsigned)speech_barge_epoch,
                     (unsigned)capture_reset_generation);
            s_wake.reference_queue_error_logged = true;
        }
        close_barge_probe("reference-sidecar");
        reset_barge_probe();
        mosaico_wake_reference_envelope_reset(
                &s_wake.aligned_reference_envelope);
        return false;
    }

    /* Old PRODUCT or preceding-playback metadata is consumed to preserve
     * alignment, but it cannot enter the new VOICE reply's envelope. */
    if (reference_metadata == NULL ||
            !reference_metadata->playback_active ||
            !reference_metadata->speech_barge_allowed ||
            reference_metadata->playback_epoch != playback_reference_epoch ||
            reference_metadata->speech_barge_epoch != speech_barge_epoch ||
            reference_metadata->capture_reset_generation !=
                    capture_reset_generation ||
            !playback_now || !policy_allowed_now) {
        close_barge_probe("reference-boundary");
        reset_barge_probe();
        mosaico_wake_reference_envelope_reset(
                &s_wake.aligned_reference_envelope);
        return false;
    }

    const bool allowed =
            atomic_load_explicit(&s_wake.voice_ready, memory_order_acquire) &&
            !atomic_load_explicit(&s_wake.turn_active, memory_order_acquire) &&
            atomic_load_explicit(&s_wake.followup_requested_generation,
                                 memory_order_acquire) == 0 &&
            s_wake.followup_active_generation == 0 &&
            !s_wake.rearm_blocked;
    if (speech_barge_epoch != atomic_load_explicit(
                &s_wake.speech_barge_epoch, memory_order_acquire) ||
            playback_reference_epoch != atomic_load_explicit(
                &s_wake.playback_reference_epoch, memory_order_acquire) ||
            capture_reset_generation != atomic_load_explicit(
                &s_wake.reset_generation, memory_order_acquire)) {
        close_barge_probe("reference-race");
        reset_barge_probe();
        reset_aligned_reference(
                atomic_load_explicit(&s_wake.playback_reference_epoch,
                                     memory_order_acquire),
                atomic_load_explicit(&s_wake.speech_barge_epoch,
                                     memory_order_acquire),
                atomic_load_explicit(&s_wake.reset_generation,
                                     memory_order_acquire));
        return false;
    }
    const uint32_t post_level = mean_absolute_level(result->data,
                                                     sample_count, 1);
    const uint32_t reference_level =
            mosaico_wake_reference_envelope_process(
                    &s_wake.aligned_reference_envelope,
                    reference_metadata->reference_level,
                    sample_count);
    const bool vad_speech = result->vad_state != VAD_SILENCE;

    if (allowed && !s_wake.barge_probe_active) {
        s_wake.barge_probe_active = true;
        s_wake.barge_probe_next_us = 0;
        s_wake.barge_probe_peak_microphone = 0;
        s_wake.barge_probe_peak_post = 0;
        s_wake.barge_probe_peak_raw_reference = 0;
        s_wake.barge_probe_peak_reference = 0;
        s_wake.barge_probe_longest_speech_samples = 0;
        s_wake.barge_probe_longest_candidate_samples = 0;
        s_wake.barge_probe_longest_candidate_window_samples = 0;
        s_wake.barge_probe_longest_candidate_gap_samples = 0;
        s_wake.barge_probe_speech_samples = 0;
        s_wake.barge_probe_eligible_samples = 0;
        s_wake.barge_probe_live_samples = 0;
        s_wake.barge_probe_live_vad_samples = 0;
        s_wake.barge_probe_fresh_silence_samples = 0;
        s_wake.barge_probe_max_fresh_silence_samples = 0;
        memset(s_wake.barge_probe_survival, 0,
               sizeof(s_wake.barge_probe_survival));
        memset(s_wake.barge_probe_decorrelation, 0,
               sizeof(s_wake.barge_probe_decorrelation));
        s_wake.barge_probe_correlation_valid_samples = 0;
        s_wake.barge_probe_correlation_compute_total_us = 0;
        s_wake.barge_probe_correlation_compute_count = 0;
        s_wake.barge_probe_correlation_compute_max_us = 0;
        s_wake.barge_probe_min_correlation_q15 = UINT16_MAX;
        s_wake.barge_probe_max_correlation_q15 = 0;
        s_wake.barge_probe_min_correlation_lag_samples = 0;
        s_wake.barge_probe_max_correlation_lag_samples = 0;
        s_wake.barge_probe_min_threshold = UINT32_MAX;
        s_wake.barge_probe_max_threshold = 0;
        s_wake.barge_probe_best_score_q8 = 0;
        s_wake.barge_probe_best_score_microphone = 0;
        s_wake.barge_probe_best_score_post = 0;
        s_wake.barge_probe_best_score_threshold = 0;
        s_wake.barge_probe_best_score_raw_reference = 0;
        s_wake.barge_probe_best_score_reference = 0;
        ESP_LOGI(TAG,
                 "speech barge probe armed warmup=%u ms speech=%u ms gap=%u ms window=%u ms floor=%u headroom_steps=%u live_ref=%u threshold_ref=%u max_ratio_q8=%u",
                 (unsigned)CONFIG_MOSAICO_WAKE_BARGE_WARMUP_MS,
                 (unsigned)CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS,
                 (unsigned)CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS,
                 (unsigned)(CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS +
                            2u * CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS),
                 (unsigned)CONFIG_MOSAICO_WAKE_BARGE_ABS_LEVEL,
                 (unsigned)(CONFIG_MOSAICO_WAKE_BARGE_ECHO_MARGIN - 1u),
                 (unsigned)s_wake.barge_gate.config
                        .minimum_calibration_reference_level,
                 (unsigned)s_wake.barge_gate.config.minimum_reference_level,
                 (unsigned)s_wake.barge_gate.config.maximum_residual_ratio_q8);
    }
    if (!allowed && s_wake.barge_probe_active) {
        close_barge_probe("phase");
    }

    const bool qualification_ready = s_wake.barge_gate.warmup_samples >=
            s_wake.barge_gate.config.required_warmup_samples;
    const bool raw_reference_live = reference_metadata->reference_level >=
            s_wake.barge_gate.config.minimum_calibration_reference_level;
    const bool triggered = mosaico_wake_barge_gate_process_aligned(
            &s_wake.barge_gate, allowed, true, vad_speech,
            post_level, reference_metadata->reference_level,
            reference_level, sample_count);
    if (allowed) {
        if (qualification_ready && raw_reference_live && !vad_speech) {
            s_wake.barge_probe_fresh_silence_samples = sample_count >
                    SIZE_MAX - s_wake.barge_probe_fresh_silence_samples
                    ? SIZE_MAX
                    : s_wake.barge_probe_fresh_silence_samples + sample_count;
            if (s_wake.barge_probe_fresh_silence_samples >
                    s_wake.barge_probe_max_fresh_silence_samples) {
                s_wake.barge_probe_max_fresh_silence_samples =
                        s_wake.barge_probe_fresh_silence_samples;
            }
        } else {
            s_wake.barge_probe_fresh_silence_samples = 0;
        }
        const bool survival_base = qualification_ready &&
                raw_reference_live && vad_speech &&
                post_level >= s_wake.barge_gate.config.absolute_level &&
                reference_metadata->microphone_level >=
                        s_wake.barge_gate.config.absolute_level;
        for (size_t index = 0;
                index < BARGE_PROBE_SURVIVAL_BUCKETS; index++) {
            const bool survival_eligible = survival_base &&
                    ((uint64_t)post_level << 8) >=
                            (uint64_t)reference_metadata->microphone_level *
                            s_barge_probe_survival_ratios_q8[index];
            update_barge_probe_candidate(
                    &s_wake.barge_probe_survival[index],
                    survival_eligible,
                    sample_count,
                    s_wake.barge_gate.config.required_speech_samples);
        }
        if (reference_metadata->echo_correlation_valid) {
            s_wake.barge_probe_correlation_valid_samples = sample_count >
                    SIZE_MAX - s_wake.barge_probe_correlation_valid_samples
                    ? SIZE_MAX
                    : s_wake.barge_probe_correlation_valid_samples +
                            sample_count;
            if (reference_metadata->echo_correlation_q15 <
                    s_wake.barge_probe_min_correlation_q15) {
                s_wake.barge_probe_min_correlation_q15 =
                        reference_metadata->echo_correlation_q15;
                s_wake.barge_probe_min_correlation_lag_samples =
                        reference_metadata->echo_correlation_lag_samples;
            }
            if (reference_metadata->echo_correlation_q15 >
                    s_wake.barge_probe_max_correlation_q15) {
                s_wake.barge_probe_max_correlation_q15 =
                        reference_metadata->echo_correlation_q15;
                s_wake.barge_probe_max_correlation_lag_samples =
                        reference_metadata->echo_correlation_lag_samples;
            }
        }
        const bool survival_128 = survival_base &&
                ((uint64_t)post_level << 8) >=
                        (uint64_t)reference_metadata->microphone_level * 128u;
        if (reference_metadata->echo_correlation_compute_us != 0) {
            if (s_wake.barge_probe_correlation_compute_count != UINT32_MAX) {
                s_wake.barge_probe_correlation_compute_count++;
            }
            if (reference_metadata->echo_correlation_compute_us >
                    s_wake.barge_probe_correlation_compute_max_us) {
                s_wake.barge_probe_correlation_compute_max_us =
                        reference_metadata->echo_correlation_compute_us;
            }
            if (UINT64_MAX -
                    s_wake.barge_probe_correlation_compute_total_us <
                    reference_metadata->echo_correlation_compute_us) {
                s_wake.barge_probe_correlation_compute_total_us = UINT64_MAX;
            } else {
                s_wake.barge_probe_correlation_compute_total_us +=
                        reference_metadata->echo_correlation_compute_us;
            }
        }
        for (size_t index = 0;
                index < BARGE_PROBE_CORRELATION_BUCKETS; index++) {
            const bool decorrelation_eligible = survival_128 &&
                    reference_metadata->echo_correlation_valid &&
                    reference_metadata->echo_correlation_q15 <
                            s_barge_probe_max_echo_correlation_q15[index];
            update_barge_probe_candidate(
                    &s_wake.barge_probe_decorrelation[index],
                    decorrelation_eligible, sample_count,
                    (AFE_SAMPLE_RATE_HZ *
                     BARGE_PROBE_DTD_REQUIRED_SPEECH_MS) / 1000u);
        }
        if (reference_metadata->microphone_level >
                s_wake.barge_probe_peak_microphone) {
            s_wake.barge_probe_peak_microphone =
                    reference_metadata->microphone_level;
        }
        if (post_level > s_wake.barge_probe_peak_post) {
            s_wake.barge_probe_peak_post = post_level;
        }
        if (reference_metadata->reference_level >
                s_wake.barge_probe_peak_raw_reference) {
            s_wake.barge_probe_peak_raw_reference =
                    reference_metadata->reference_level;
        }
        if (reference_level > s_wake.barge_probe_peak_reference) {
            s_wake.barge_probe_peak_reference = reference_level;
        }
        if (vad_speech) {
            s_wake.barge_probe_speech_samples += sample_count;
            if (s_wake.barge_probe_speech_samples >
                    s_wake.barge_probe_longest_speech_samples) {
                s_wake.barge_probe_longest_speech_samples =
                        s_wake.barge_probe_speech_samples;
            }
        } else {
            s_wake.barge_probe_speech_samples = 0;
        }
        const uint32_t threshold = s_wake.barge_gate.reference_live
                ? barge_threshold_level(reference_level) : UINT32_MAX;
        if (threshold != UINT32_MAX) {
            if (sample_count > SIZE_MAX - s_wake.barge_probe_live_samples) {
                s_wake.barge_probe_live_samples = SIZE_MAX;
            } else {
                s_wake.barge_probe_live_samples += sample_count;
            }
            if (vad_speech) {
                if (sample_count >
                        SIZE_MAX - s_wake.barge_probe_live_vad_samples) {
                    s_wake.barge_probe_live_vad_samples = SIZE_MAX;
                } else {
                    s_wake.barge_probe_live_vad_samples += sample_count;
                }
            }
            if (threshold < s_wake.barge_probe_min_threshold) {
                s_wake.barge_probe_min_threshold = threshold;
            }
            if (threshold > s_wake.barge_probe_max_threshold) {
                s_wake.barge_probe_max_threshold = threshold;
            }
            if (s_wake.barge_gate.reference_live && vad_speech &&
                    post_level >= threshold) {
                if (sample_count >
                        SIZE_MAX - s_wake.barge_probe_eligible_samples) {
                    s_wake.barge_probe_eligible_samples = SIZE_MAX;
                } else {
                    s_wake.barge_probe_eligible_samples += sample_count;
                }
            }
            const uint64_t score = threshold == 0 ? UINT32_MAX
                    : ((uint64_t)post_level << 8) / threshold;
            const uint32_t score_q8 = score > UINT32_MAX
                    ? UINT32_MAX : (uint32_t)score;
            if (vad_speech &&
                    score_q8 > s_wake.barge_probe_best_score_q8) {
                s_wake.barge_probe_best_score_q8 = score_q8;
                s_wake.barge_probe_best_score_microphone =
                        reference_metadata->microphone_level;
                s_wake.barge_probe_best_score_post = post_level;
                s_wake.barge_probe_best_score_threshold = threshold;
                s_wake.barge_probe_best_score_raw_reference =
                        reference_metadata->reference_level;
                s_wake.barge_probe_best_score_reference = reference_level;
            }
        }
        const int64_t now_us = esp_timer_get_time();
        if (now_us >= s_wake.barge_probe_next_us) {
            const uint32_t microphone_level = atomic_load_explicit(
                    &s_wake.microphone_level, memory_order_acquire);
            ESP_LOGD(TAG,
                     "speech barge probe mic=%u latest_mic=%u raw_ref=%u env_ref=%u post=%u vad=%u live=%u corr=%u/%u@%u warm=%u ms candidate=%u ms ratio_q8=%u threshold=%u",
                     (unsigned)reference_metadata->microphone_level,
                     (unsigned)microphone_level,
                     (unsigned)reference_metadata->reference_level,
                     (unsigned)reference_level,
                     (unsigned)post_level,
                     vad_speech ? 1u : 0u,
                     s_wake.barge_gate.reference_live ? 1u : 0u,
                     reference_metadata->echo_correlation_valid ? 1u : 0u,
                     (unsigned)reference_metadata->echo_correlation_q15,
                     (unsigned)reference_metadata
                            ->echo_correlation_lag_samples,
                     (unsigned)(s_wake.barge_gate.warmup_samples /
                                (AFE_SAMPLE_RATE_HZ / 1000u)),
                     (unsigned)(s_wake.barge_gate.speech_samples /
                                (AFE_SAMPLE_RATE_HZ / 1000u)),
                     (unsigned)s_wake.barge_gate.calibrated_residual_q8,
                     (unsigned)(s_wake.barge_gate.reference_live
                             ? barge_threshold_level(reference_level)
                             : UINT32_MAX));
            s_wake.barge_probe_next_us = now_us + 250000;
        }
    }

    if (s_wake.barge_gate.speech_samples >
            s_wake.barge_probe_longest_candidate_samples) {
        s_wake.barge_probe_longest_candidate_samples =
                s_wake.barge_gate.speech_samples;
    }
    if (s_wake.barge_gate.candidate_window_samples >
            s_wake.barge_probe_longest_candidate_window_samples) {
        s_wake.barge_probe_longest_candidate_window_samples =
                s_wake.barge_gate.candidate_window_samples;
    }
    if (s_wake.barge_gate.speech_gap_samples >
            s_wake.barge_probe_longest_candidate_gap_samples) {
        s_wake.barge_probe_longest_candidate_gap_samples =
                s_wake.barge_gate.speech_gap_samples;
    }
    if (playback_reference_epoch != atomic_load_explicit(
                &s_wake.playback_reference_epoch, memory_order_acquire) ||
            speech_barge_epoch != atomic_load_explicit(
                &s_wake.speech_barge_epoch, memory_order_acquire) ||
            capture_reset_generation != atomic_load_explicit(
                &s_wake.reset_generation, memory_order_acquire)) {
        close_barge_probe("reference-race");
        reset_barge_probe();
        reset_aligned_reference(
                atomic_load_explicit(&s_wake.playback_reference_epoch,
                                     memory_order_acquire),
                atomic_load_explicit(&s_wake.speech_barge_epoch,
                                     memory_order_acquire),
                atomic_load_explicit(&s_wake.reset_generation,
                                     memory_order_acquire));
        return false;
    }
    if (!triggered) {
        return false;
    }
    /* The phase can reach READY between this frame's initial snapshot and
     * qualification. Recheck immediately before publishing the callback; the
     * board mutex performs the final serialized admission check. */
    if (!speech_barge_phase_current()) {
        mosaico_wake_barge_gate_reset(&s_wake.barge_gate);
        return false;
    }
    const uint64_t survival = reference_metadata->microphone_level == 0
            ? UINT32_MAX
            : ((uint64_t)post_level << 8) /
                    reference_metadata->microphone_level;
    const uint32_t survival_q8 = survival > UINT32_MAX
            ? UINT32_MAX : (uint32_t)survival;
    ESP_LOGI(TAG,
             "speech barge accepted mic=%u latest_mic=%u raw_ref=%u env_ref=%u post=%u survival_q8=%u corr=%u/%u@%u ratio_q8=%u threshold=%u",
             (unsigned)reference_metadata->microphone_level,
             (unsigned)atomic_load_explicit(&s_wake.microphone_level,
                                            memory_order_acquire),
             (unsigned)reference_metadata->reference_level,
             (unsigned)reference_level, (unsigned)post_level,
             (unsigned)survival_q8,
             reference_metadata->echo_correlation_valid ? 1u : 0u,
             (unsigned)reference_metadata->echo_correlation_q15,
             (unsigned)reference_metadata->echo_correlation_lag_samples,
             (unsigned)s_wake.barge_gate.calibrated_residual_q8,
             (unsigned)barge_threshold_level(reference_level));
    if (begin_wake_turn(MOSAICO_WAKE_EVENT_BARGE_SPEECH,
                        "speech barge-in")) {
        return true;
    }
    mosaico_wake_barge_gate_reset(&s_wake.barge_gate);
    return false;
}

#endif
