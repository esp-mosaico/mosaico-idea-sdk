/**
 * Passive follow-up wait of a hands-free conversation.
 *
 * After a reply drains, the board arms one generation
 * (mosaico_wake_followup_arm_until()). The arm publishes the deadline pair
 * and then the generation in s_wake's single-writer mailbox and wakes the
 * fetch task, which adopts it (apply_followup_request()), runs every
 * post-AFE frame through the quiet-then-speech gate (process_followup())
 * and reports exactly one MOSAICO_WAKE_FOLLOWUP_SPEECH or _TIMEOUT for that
 * generation. A cancel shares the mailbox through its cancel bit
 * (mosaico_wake.c). With CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY,
 * calibration shadows run the same frames through other thresholds and
 * only log.
 */
#include "mosaico_wake_internal.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#if CONFIG_MOSAICO_WAKE_WORD_ENABLE

static const char *TAG = "mosaico_afe";

#if CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE
/* Kconfig ranges alone admit pairs that mosaico_wake_followup_gate_arm()
 * rejects at runtime, and a rejected arm only logs before ending the turn —
 * passive follow-up silently stops working with no other symptom. Fail the
 * build instead, so an out-of-range tuning attempt is impossible to ship. */
_Static_assert(CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MAX_LEVEL <
                       CONFIG_MOSAICO_WAKE_FOLLOWUP_ABS_LEVEL,
               "follow-up quiet ceiling must stay strictly below the speech "
               "floor; an equal or inverted pair fails every runtime arm");
_Static_assert(CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS <=
                       CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS,
               "energetic follow-up quota cannot exceed the total speech "
               "quota; the gate rejects that pair at arm time");
#endif

#if CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY
/* Temporary hardware-calibration shadows. They consume the same post-AFE
 * frames as the production gate but can never publish a wake event. */
static const uint32_t s_followup_shadow_speech_ms[
        FOLLOWUP_TUNING_SHADOW_COUNT] = {
            960u, 928u, 896u, 896u, 864u,
            832u, 800u, 768u, 768u, 640u,
        };
static const uint32_t s_followup_shadow_gap_ms[
        FOLLOWUP_TUNING_SHADOW_COUNT] = {
            320u, 256u, 320u, 256u, 256u,
            256u, 256u, 256u, 224u, 320u,
};
#endif

static void log_followup_gate_termination(uint32_t generation);

void reset_followup_state(void)
{
    atomic_store_explicit(&s_wake.followup_idle_finish_generation, 0,
                          memory_order_release);
    const uint32_t generation = s_wake.followup_active_generation;
    if (generation != 0 && s_wake.followup_gate.active) {
        /* All reset paths run on the fetch owner. Preserve a live candidate's
         * terminal snapshot before clearing generation-owned state so an
         * explicit cancel, replacement, discontinuity, or teardown is visible
         * in the same telemetry stream as ordinary gate decisions. */
        mosaico_wake_followup_gate_cancel(&s_wake.followup_gate);
        log_followup_gate_termination(generation);
    }
    s_wake.followup_active_generation = 0;
    mosaico_wake_followup_gate_reset(&s_wake.followup_gate);
    s_wake.followup_result_frames = 0;
    s_wake.followup_silence_frames = 0;
    s_wake.followup_speech_frames = 0;
    s_wake.followup_playback_frames = 0;
    s_wake.followup_peak_microphone_level = 0;
    s_wake.followup_peak_post_level = 0;
    s_wake.followup_logged_termination_sequence = 0;
    s_wake.followup_probe_next_us = 0;
#if CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY
    memset(s_wake.followup_tuning_shadow, 0,
           sizeof(s_wake.followup_tuning_shadow));
    memset(s_wake.followup_tuning_shadow_triggered, 0,
           sizeof(s_wake.followup_tuning_shadow_triggered));
    memset(s_wake.followup_tuning_shadow_trigger_frame, 0,
           sizeof(s_wake.followup_tuning_shadow_trigger_frame));
#endif
}

void apply_followup_request(void)
{
    const uint32_t requested = atomic_load_explicit(
            &s_wake.followup_requested_generation, memory_order_acquire);
    if ((requested & FOLLOWUP_REQUEST_CANCEL_MASK) != 0) {
        apply_cancel_request();
        return;
    }
    if (requested == s_wake.followup_active_generation) {
        return;
    }

    reset_followup_state();
    if (requested == 0) {
        return;
    }

    s_wake.followup_active_generation = requested;
    /* Do not reset the live AFE ring at this boundary. The S31 fetch side pulls
     * from that ring while capture keeps feeding it; resetting it here caused
     * an armed follow-up window to receive no usable fetch results on hardware.
     * Output is FIFO ordered, so the gate can safely consume any queued reply
     * tail: speech-shaped tail cannot qualify until the configured quiet
     * interval is observed, followed by sustained near-end speech. Ring resets
     * remain reserved for actual capture discontinuities. */
    const int64_t now_us = esp_timer_get_time();
    const uint32_t now_ms = (uint32_t)(now_us / 1000);
    const uint32_t deadline_ms = atomic_load_explicit(
            &s_wake.followup_requested_deadline_ms, memory_order_acquire);
    const uint32_t qualification_deadline_ms = atomic_load_explicit(
            &s_wake.followup_requested_qualification_deadline_ms,
            memory_order_acquire);
    int32_t remaining_ms = (int32_t)(deadline_ms - now_ms);
    if (remaining_ms < 0) remaining_ms = 0;
    int32_t qualification_remaining_ms =
            (int32_t)(qualification_deadline_ms - now_ms);
    if (qualification_remaining_ms < remaining_ms) {
        qualification_remaining_ms = remaining_ms;
    }
    const size_t required_quiet_samples = (AFE_SAMPLE_RATE_HZ *
            CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS) / 1000u;
    const size_t required_speech_samples = (AFE_SAMPLE_RATE_HZ *
            CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS) / 1000u;
    const size_t required_energetic_samples = (AFE_SAMPLE_RATE_HZ *
            CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS) / 1000u;
    const size_t maximum_speech_gap_samples = (AFE_SAMPLE_RATE_HZ *
            CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS) / 1000u;
    const size_t maximum_candidate_samples = (AFE_SAMPLE_RATE_HZ *
            (CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS +
             2u * CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS)) / 1000u;
    if (!mosaico_wake_followup_gate_arm(
                &s_wake.followup_gate,
                now_us + (int64_t)remaining_ms * 1000,
                now_us + (int64_t)qualification_remaining_ms * 1000,
                (int64_t)(CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS +
                          2u * CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS) * 1000,
                required_quiet_samples, required_speech_samples,
                required_energetic_samples,
                maximum_speech_gap_samples, maximum_candidate_samples,
                CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MAX_LEVEL,
                CONFIG_MOSAICO_WAKE_FOLLOWUP_ABS_LEVEL)) {
        ESP_LOGE(TAG, "invalid follow-up gate configuration");
        reset_followup_state();
        uint32_t expected = requested;
        (void)atomic_compare_exchange_strong_explicit(
                &s_wake.followup_requested_generation, &expected, 0,
                memory_order_acq_rel, memory_order_acquire);
        publish_followup_event(MOSAICO_WAKE_FOLLOWUP_TIMEOUT, requested);
        return;
    }
#if CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY
    for (size_t index = 0; index < FOLLOWUP_TUNING_SHADOW_COUNT; index++) {
        const uint32_t speech_ms = s_followup_shadow_speech_ms[index];
        const uint32_t gap_ms = s_followup_shadow_gap_ms[index];
        const size_t shadow_speech_samples =
                (AFE_SAMPLE_RATE_HZ * speech_ms) / 1000u;
        const size_t shadow_gap_samples =
                (AFE_SAMPLE_RATE_HZ * gap_ms) / 1000u;
        const size_t shadow_candidate_samples =
                (AFE_SAMPLE_RATE_HZ * (speech_ms + 2u * gap_ms)) / 1000u;
        if (!mosaico_wake_followup_gate_arm(
                    &s_wake.followup_tuning_shadow[index],
                    now_us + (int64_t)remaining_ms * 1000,
                    now_us + (int64_t)qualification_remaining_ms * 1000,
                    (int64_t)(speech_ms + 2u * gap_ms) * 1000,
                    required_quiet_samples, shadow_speech_samples,
                    required_energetic_samples,
                    shadow_gap_samples, shadow_candidate_samples,
                    CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MAX_LEVEL,
                    CONFIG_MOSAICO_WAKE_FOLLOWUP_ABS_LEVEL)) {
            ESP_LOGE(TAG, "invalid follow-up tuning shadow index=%u",
                     (unsigned)index);
        }
    }
#endif
    s_wake.rearm_blocked = false;
    set_wakenet_enabled(false);
    /* Long reply echo can leave ESP-SR's VAD trigger latched in SPEECH after
     * playback and its reference have drained. reset_vad() only calls
     * vad_reset_trigger() in the S31 AFE; it preserves the adapted WebRTC
     * noise model and does not reset the live audio ring. Any queued reply
     * tail can assert speech again, and the quiet-then-speech gate still has
     * to observe a fresh uninterrupted quiet interval before admission. */
    if (s_wake.interface != NULL && s_wake.afe != NULL &&
            s_wake.interface->reset_vad(s_wake.afe) < 0) {
        ESP_LOGW(TAG, "follow-up VAD trigger reset failed");
    }
    ESP_LOGI(TAG,
             "follow-up wait armed generation=%u timeout=%u ms qualification=%u ms quiet=%u ms speech=%u ms energetic=%u ms gap=%u ms window=%u ms ceiling=%u floor=%u",
             (unsigned)requested,
             (unsigned)remaining_ms,
             (unsigned)qualification_remaining_ms,
             (unsigned)CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS,
             (unsigned)CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS,
             (unsigned)CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS,
             (unsigned)CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS,
             (unsigned)(CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS +
                        2u * CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS),
             (unsigned)CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MAX_LEVEL,
             (unsigned)CONFIG_MOSAICO_WAKE_FOLLOWUP_ABS_LEVEL);
}

static bool finish_followup_wait(mosaico_wake_followup_event_t event)
{
    const uint32_t generation = s_wake.followup_active_generation;
    if (generation == 0 ||
            (generation & FOLLOWUP_REQUEST_CANCEL_MASK) != 0) {
        return false;
    }

    const bool speech = event == MOSAICO_WAKE_FOLLOWUP_SPEECH;
    if (speech) {
        /* Close the arm-vs-detect window before consuming the generation. A
         * concurrent arm must not start another wait while this endpoint
         * turn is being published. */
        atomic_store_explicit(&s_wake.turn_active, true,
                              memory_order_release);
    }

    uint32_t expected = generation;
    if (!atomic_compare_exchange_strong_explicit(
            &s_wake.followup_requested_generation, &expected, 0,
            memory_order_acq_rel, memory_order_acquire)) {
        /* Cancellation or a replacement generation won the race. */
        if (speech) {
            atomic_store_explicit(&s_wake.turn_active, false,
                                  memory_order_release);
        }
        reset_followup_state();
        return false;
    }

    reset_followup_state();
    if (s_wake.interface != NULL && s_wake.afe != NULL) {
        (void)s_wake.interface->reset_vad(s_wake.afe);
    }

    if (speech) {
        s_wake.speech_seen = true;
        s_wake.post_wake_silence_seen = true;
        s_wake.turn_samples = 0;
        s_wake.rearm_blocked = true;
        atomic_fetch_add_explicit(&s_wake.detections, 1,
                                  memory_order_relaxed);
        ESP_LOGI(TAG, "follow-up speech detected generation=%u",
                 (unsigned)generation);
    } else {
        s_wake.rearm_blocked = false;
        ESP_LOGI(TAG, "follow-up wait timed out generation=%u",
                 (unsigned)generation);
    }
    publish_followup_event(event, generation);
    return true;
}

static void log_followup_gate_termination(uint32_t generation)
{
    mosaico_wake_followup_gate_termination_t termination;
    if (!mosaico_wake_followup_gate_get_last_termination(
                &s_wake.followup_gate, &termination) ||
            termination.sequence ==
                    s_wake.followup_logged_termination_sequence) {
        return;
    }
    s_wake.followup_logged_termination_sequence = termination.sequence;
    ESP_LOGI(TAG,
             "follow-up candidate end generation=%u sequence=%u reason=%s speech=%u/%u energetic=%u/%u gap=%u/%u attempted_gap=%u window=%u/%u attempted_window=%u peak=%u threshold=%u",
             (unsigned)generation,
             (unsigned)termination.sequence,
             mosaico_wake_followup_gate_termination_reason_name(
                     termination.reason),
             (unsigned)termination.speech_samples,
             (unsigned)termination.required_speech_samples,
             (unsigned)termination.energetic_speech_samples,
             (unsigned)termination.required_energetic_samples,
             (unsigned)termination.current_gap_samples,
             (unsigned)termination.maximum_gap_samples,
             (unsigned)termination.attempted_gap_samples,
             (unsigned)termination.current_window_samples,
             (unsigned)termination.maximum_window_samples,
             (unsigned)termination.attempted_window_samples,
             (unsigned)termination.peak_level,
             (unsigned)termination.energy_threshold);
}

#if CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY
static void log_followup_shadow_best_candidates(void)
{
    const int64_t now_us = esp_timer_get_time();
    for (size_t index = 0; index < FOLLOWUP_TUNING_SHADOW_COUNT; index++) {
        if (s_wake.followup_tuning_shadow_triggered[index]) {
            continue;
        }
        (void)mosaico_wake_followup_gate_poll(
                &s_wake.followup_tuning_shadow[index], now_us);
        mosaico_wake_followup_gate_termination_t best;
        if (!mosaico_wake_followup_gate_get_best_candidate(
                    &s_wake.followup_tuning_shadow[index], &best)) {
            continue;
        }
        ESP_LOGI(TAG,
                 "follow-up tuning shadow missed index=%u speech_ms=%u energetic_ms=%u gap_ms=%u best_reason=%s best_speech=%u/%u best_energetic=%u/%u best_gap=%u/%u best_window=%u/%u peak=%u threshold=%u",
                 (unsigned)index,
                 (unsigned)s_followup_shadow_speech_ms[index],
                 (unsigned)CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS,
                 (unsigned)s_followup_shadow_gap_ms[index],
                 mosaico_wake_followup_gate_termination_reason_name(
                         best.reason),
                 (unsigned)best.speech_samples,
                 (unsigned)best.required_speech_samples,
                 (unsigned)best.energetic_speech_samples,
                 (unsigned)best.required_energetic_samples,
                 (unsigned)best.current_gap_samples,
                 (unsigned)best.maximum_gap_samples,
                 (unsigned)best.current_window_samples,
                 (unsigned)best.maximum_window_samples,
                 (unsigned)best.peak_level,
                 (unsigned)best.energy_threshold);
    }
}
#endif

bool expire_followup_if_due(void)
{
    if (s_wake.followup_active_generation == 0) {
        return false;
    }
    const mosaico_wake_followup_gate_event_t event =
            mosaico_wake_followup_gate_poll(
                    &s_wake.followup_gate, esp_timer_get_time());
    /* poll() can terminate a stalled candidate while keeping the overall wait
     * armed. Emit that boundary immediately instead of deferring it until a
     * later frame, cancellation, or the nominal follow-up timeout. */
    log_followup_gate_termination(s_wake.followup_active_generation);
    if (event != MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT) {
        return false;
    }
#if CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY
    log_followup_shadow_best_candidates();
#endif
    ESP_LOGI(TAG,
             "follow-up gate expired quiet=%u speech=%u frames=%u silence=%u vad_speech=%u playback=%u peak_mic=%u peak_post=%u quiet_peak=%u threshold=%u",
             s_wake.followup_gate.quiet_qualified ? 1u : 0u,
             (unsigned)s_wake.followup_gate.speech_samples,
             (unsigned)s_wake.followup_result_frames,
             (unsigned)s_wake.followup_silence_frames,
             (unsigned)s_wake.followup_speech_frames,
             (unsigned)s_wake.followup_playback_frames,
             (unsigned)s_wake.followup_peak_microphone_level,
             (unsigned)s_wake.followup_peak_post_level,
             (unsigned)s_wake.followup_gate.quiet_level_peak,
             (unsigned)s_wake.followup_gate.energy_threshold);
    return finish_followup_wait(MOSAICO_WAKE_FOLLOWUP_TIMEOUT);
}

bool process_followup(const afe_fetch_result_t *result,
                      size_t sample_count)
{
    const uint32_t generation = s_wake.followup_active_generation;
    if (generation == 0) {
        return false;
    }
    if (atomic_load_explicit(&s_wake.followup_requested_generation,
                             memory_order_acquire) != generation) {
        reset_followup_state();
        return false;
    }
    if (expire_followup_if_due()) {
        return true;
    }
    const bool vad_speech = result->vad_state != VAD_SILENCE;
    const bool playback = atomic_load_explicit(
            &s_wake.playback_reference_active, memory_order_acquire);
    const uint32_t post_level = mean_absolute_level(result->data,
                                                     sample_count, 1);
    const uint32_t microphone_level = atomic_load_explicit(
            &s_wake.microphone_level, memory_order_acquire);
    s_wake.followup_result_frames++;
    if (vad_speech) {
        s_wake.followup_speech_frames++;
    } else {
        s_wake.followup_silence_frames++;
    }
    if (playback) {
        s_wake.followup_playback_frames++;
    }
    if (microphone_level > s_wake.followup_peak_microphone_level) {
        s_wake.followup_peak_microphone_level = microphone_level;
    }
    if (post_level > s_wake.followup_peak_post_level) {
        s_wake.followup_peak_post_level = post_level;
    }
    const int64_t now_us = esp_timer_get_time();
    if (now_us >= s_wake.followup_probe_next_us) {
        ESP_LOGD(TAG,
                 "follow-up probe mic=%u post=%u volume=%.1f vad=%u quiet=%u speech=%u",
                 (unsigned)microphone_level, (unsigned)post_level,
                 (double)result->data_volume, vad_speech ? 1u : 0u,
                 s_wake.followup_gate.quiet_qualified ? 1u : 0u,
                 (unsigned)s_wake.followup_gate.speech_samples);
        s_wake.followup_probe_next_us = now_us + 250000;
    }
#if CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY
    for (size_t index = 0; index < FOLLOWUP_TUNING_SHADOW_COUNT; index++) {
        if (s_wake.followup_tuning_shadow_triggered[index]) {
            continue;
        }
        const mosaico_wake_followup_gate_event_t shadow_event =
                mosaico_wake_followup_gate_process(
                        &s_wake.followup_tuning_shadow[index],
                        now_us,
                        playback,
                        vad_speech,
                        post_level,
                        sample_count);
        if (shadow_event == MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH) {
            s_wake.followup_tuning_shadow_triggered[index] = true;
            s_wake.followup_tuning_shadow_trigger_frame[index] =
                    s_wake.followup_result_frames;
            ESP_LOGI(TAG,
                     "follow-up tuning shadow accepted index=%u speech=%u energetic=%u gap=%u frame=%u threshold=%u",
                     (unsigned)index,
                     (unsigned)s_followup_shadow_speech_ms[index],
                     (unsigned)CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS,
                     (unsigned)s_followup_shadow_gap_ms[index],
                     (unsigned)s_wake.followup_result_frames,
                     (unsigned)s_wake.followup_tuning_shadow[index].
                             energy_threshold);
        }
    }
#endif
    const bool quiet_qualified = s_wake.followup_gate.quiet_qualified;
    const mosaico_wake_followup_gate_event_t event =
            mosaico_wake_followup_gate_process(
                    &s_wake.followup_gate,
                    now_us,
                    playback,
                    vad_speech,
            post_level,
            sample_count);
    log_followup_gate_termination(generation);
    if (!quiet_qualified && s_wake.followup_gate.quiet_qualified) {
        ESP_LOGI(TAG,
                 "follow-up quiet qualified generation=%u peak=%u threshold=%u",
                 (unsigned)generation,
                 (unsigned)s_wake.followup_gate.quiet_level_peak,
                 (unsigned)s_wake.followup_gate.energy_threshold);
    }
    if (event == MOSAICO_WAKE_FOLLOWUP_GATE_TIMEOUT) {
#if CONFIG_MOSAICO_WAKE_FOLLOWUP_TUNING_TELEMETRY
        log_followup_shadow_best_candidates();
#endif
        (void)finish_followup_wait(MOSAICO_WAKE_FOLLOWUP_TIMEOUT);
    } else if (event == MOSAICO_WAKE_FOLLOWUP_GATE_SPEECH) {
        ESP_LOGI(TAG,
                 "follow-up gate accepted generation=%u frames=%u silence=%u vad_speech=%u energetic_samples=%u playback=%u peak_mic=%u peak_post=%u threshold=%u",
                 (unsigned)generation,
                 (unsigned)s_wake.followup_result_frames,
                 (unsigned)s_wake.followup_silence_frames,
                 (unsigned)s_wake.followup_speech_frames,
                 (unsigned)s_wake.followup_gate.energetic_speech_samples,
                 (unsigned)s_wake.followup_playback_frames,
                 (unsigned)s_wake.followup_peak_microphone_level,
                 (unsigned)s_wake.followup_peak_post_level,
                 (unsigned)s_wake.followup_gate.energy_threshold);
        (void)finish_followup_wait(MOSAICO_WAKE_FOLLOWUP_SPEECH);
    } else if (!vad_speech && !playback &&
               s_wake.followup_gate.quiet_qualified &&
               !s_wake.followup_gate.speech_candidate &&
               atomic_load_explicit(&s_wake.followup_idle_finish_generation,
                                    memory_order_acquire) == generation) {
        /* Evaluate only after this frame has passed through the real VAD
         * gate. The board must not cancel a candidate from another task. */
        (void)finish_followup_wait(MOSAICO_WAKE_FOLLOWUP_TIMEOUT);
    }
    return true;
}

static bool followup_arm_internal(uint32_t generation,
                                  uint32_t timeout_ms,
                                  int64_t hard_deadline_us,
                                  bool allow_qualification)
{
    if (!CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE) {
        return false;
    }
    if (generation == 0 ||
            (generation & FOLLOWUP_REQUEST_CANCEL_MASK) != 0 ||
            timeout_ms == 0 ||
            !atomic_load_explicit(&s_wake.fetch_running,
                                  memory_order_acquire) ||
            !atomic_load_explicit(&s_wake.processing_enabled,
                                  memory_order_acquire) ||
            atomic_load_explicit(&s_wake.turn_active, memory_order_acquire) ||
            atomic_load_explicit(&s_wake.playback_reference_active,
                                 memory_order_acquire) ||
            s_wake.callbacks.followup == NULL) {
        return false;
    }
    if (timeout_ms > CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS) {
        timeout_ms = CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS;
    }
    if (atomic_load_explicit(&s_wake.followup_requested_generation,
                             memory_order_acquire) != 0) {
        return false;
    }

    /* Compute the bounded absolute deadlines before claiming the single-writer
     * mailbox. No shared state is modified in this phase. */
    const int64_t now_us = esp_timer_get_time();
    int64_t deadline_us = now_us + (int64_t)timeout_ms * 1000;
    if (hard_deadline_us > 0 && deadline_us > hard_deadline_us) {
        deadline_us = hard_deadline_us;
    }
    if (deadline_us <= now_us) {
        return false;
    }
    int64_t qualification_deadline_us = deadline_us;
    if (allow_qualification && hard_deadline_us > deadline_us) {
        qualification_deadline_us = deadline_us +
                (int64_t)(CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS +
                          2u * CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS) * 1000;
        if (qualification_deadline_us > hard_deadline_us) {
            qualification_deadline_us = hard_deadline_us;
        }
    }
    const uint32_t deadline_ms = (uint32_t)(deadline_us / 1000);
    const uint32_t qualification_deadline_ms =
            (uint32_t)(qualification_deadline_us / 1000);

    /* Generation is the reader's publication marker, but the two deadline
     * fields precede it. Serialize candidate writers so a losing concurrent
     * arm cannot overwrite the winning generation's tuple before or after its
     * release publication. Contention fails without waiting. */
    bool writer_expected = false;
    if (!atomic_compare_exchange_strong_explicit(
                &s_wake.followup_deadline_writer_active,
                &writer_expected, true,
                memory_order_acq_rel, memory_order_acquire)) {
        return false;
    }
    if (atomic_load_explicit(&s_wake.followup_requested_generation,
                             memory_order_acquire) != 0) {
        atomic_store_explicit(&s_wake.followup_deadline_writer_active, false,
                              memory_order_release);
        return false;
    }

    /* Publish both deadlines before the generation release. The fetch owner
     * acquires generation before reading this immutable tuple. */
    atomic_store_explicit(&s_wake.followup_requested_deadline_ms, deadline_ms,
                          memory_order_relaxed);
    atomic_store_explicit(
            &s_wake.followup_requested_qualification_deadline_ms,
            qualification_deadline_ms, memory_order_relaxed);
    uint32_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(
            &s_wake.followup_requested_generation, &expected, generation,
            memory_order_release, memory_order_acquire)) {
        atomic_store_explicit(&s_wake.followup_deadline_writer_active, false,
                              memory_order_release);
        return false;
    }
    /* A WakeNet frame may have passed its first readiness check just before
     * this store. Revalidate after publication; begin_wake_turn performs the
     * symmetric second check after claiming turn_active. */
    if (atomic_load_explicit(&s_wake.followup_requested_generation,
                             memory_order_acquire) != generation ||
            atomic_load_explicit(&s_wake.turn_active, memory_order_acquire) ||
            atomic_load_explicit(&s_wake.playback_reference_active,
                                 memory_order_acquire)) {
        expected = generation;
        (void)atomic_compare_exchange_strong_explicit(
                &s_wake.followup_requested_generation, &expected, 0,
                memory_order_acq_rel, memory_order_acquire);
        atomic_store_explicit(&s_wake.followup_deadline_writer_active, false,
                              memory_order_release);
        return false;
    }
    atomic_store_explicit(&s_wake.followup_deadline_writer_active, false,
                          memory_order_release);
    notify_fetch_task_if_running();
    return true;
}

bool mosaico_wake_followup_arm(uint32_t generation, uint32_t timeout_ms)
{
    if (!resource_user_enter()) return false;
    const bool armed = followup_arm_internal(
            generation, timeout_ms, 0, false);
    resource_user_exit();
    return armed;
}

bool mosaico_wake_followup_arm_until(uint32_t generation,
                                   uint32_t timeout_ms,
                                   int64_t hard_deadline_us)
{
    if (!resource_user_enter()) return false;
    const bool armed = followup_arm_internal(
            generation, timeout_ms, hard_deadline_us, true);
    resource_user_exit();
    return armed;
}

void mosaico_wake_followup_cancel(uint32_t generation)
{
    if (!resource_user_enter()) return;
    uint32_t requested = atomic_load_explicit(
            &s_wake.followup_requested_generation, memory_order_acquire);
    bool changed = false;
    while (requested != 0 &&
            (requested & FOLLOWUP_REQUEST_CANCEL_MASK) == 0 &&
            (generation == 0 || requested == generation)) {
        if (atomic_compare_exchange_weak_explicit(
                &s_wake.followup_requested_generation, &requested, 0,
                memory_order_acq_rel, memory_order_acquire)) {
            changed = true;
            break;
        }
    }
    if (!changed) {
        resource_user_exit();
        return;
    }
    notify_fetch_task_if_running();
    resource_user_exit();
}

bool mosaico_wake_followup_finish_idle(uint32_t generation)
{
    if (!generation || !resource_user_enter()) return false;
    bool current = atomic_load_explicit(&s_wake.followup_requested_generation,
                                       memory_order_acquire) == generation &&
                   !atomic_load_explicit(&s_wake.turn_active, memory_order_acquire);
    if (current) {
        atomic_store_explicit(&s_wake.followup_idle_finish_generation, generation,
                              memory_order_release);
        notify_fetch_task_if_running();
    }
    resource_user_exit();
    return current;
}

#endif
