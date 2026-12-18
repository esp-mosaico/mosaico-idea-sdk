/* Owns: the reply, product and UI-cue PCM over the voice focus.
 * Tested by: board_voice_manual_turn (compiles it), board_source_contracts,
 * voice_source_contracts; hardware. */
/**
 * PCM that shares the codec with the voice turn.
 *
 * The reply's decoded PCM (play_pcm()) plays only under the exact TTS
 * generation and playback epoch that status_changed() published. Product
 * effects and streams and the UI cues claim the codec through the turn
 * owner and a fresh low-level playback epoch; a cue may also play over an
 * open microphone turn. Each writer publishes its AEC playback reference
 * source, and a product stream period stays bound to the epoch it was
 * admitted with.
 */
#include "board_voice_internal.h"

#include <stdatomic.h>

#include "mosaico_wake.h"
#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
atomic_uint s_wake_started_ms;
#endif

board_voice_playback_claim_t s_playback_claim;
board_voice_playback_claim_t s_product_effect_reference_claim;
board_playback_reference_state_t s_playback_reference;
_Atomic(board_audio_playback_epoch_t) s_voice_playback_epoch;
_Atomic uint32_t s_voice_playback_tts_generation;
board_product_stream_playback_admission_t s_product_stream_admission;

static bool product_stream_admission_matches_locked(
        uint32_t lifecycle_epoch, uint32_t focus_epoch)
{
    return board_product_stream_playback_admission_matches(
            &s_product_stream_admission, lifecycle_epoch, focus_epoch);
}

bool cancel_product_stream_admission_locked(void)
{
    board_audio_playback_epoch_t epoch =
            board_product_stream_playback_admission_take(
                    &s_product_stream_admission);
    return board_audio_cancel_playback_epoch(epoch);
}

void apply_playback_reference(bool active, void *context)
{
    (void)context;
    mosaico_wake_set_playback_reference_active(active);
}

void set_playback_reference(uint32_t source, bool active)
{
    board_playback_reference_set(&s_playback_reference, source, active,
                                 apply_playback_reference, NULL);
}

static void set_product_effect_reference_locked(bool active)
{
    set_playback_reference(BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT, active);
}

void schedule_product_effect_reference_tail_locked(void)
{
    if (s_product_effect_reference_claim.active_token != 0) {
        board_audio_schedule_product_effect_reference_tail(
                s_product_effect_reference_claim.active_token);
    }
}

void cancel_product_effect_reference_locked(void)
{
    board_voice_playback_claim_invalidate(
            &s_product_effect_reference_claim);
    board_audio_cancel_product_effect_reference_tail();
    set_product_effect_reference_locked(false);
}

void board_voice_set_product_stream_reference(bool active)
{
    set_playback_reference(BOARD_PLAYBACK_REFERENCE_PRODUCT_STREAM, active);
}

void board_voice_product_effect_reference_drained(uint64_t token)
{
    if (!turn_lock_take()) return;
    if (board_voice_playback_claim_release(
                &s_product_effect_reference_claim, token)) {
        set_product_effect_reference_locked(false);
    }
    turn_lock_give();
}

esp_err_t play_pcm(const int16_t *mono_pcm,
                   size_t sample_count,
                   uint32_t sample_rate_hz,
                   uint32_t tts_generation,
                   void *ctx)
{
    (void)ctx;
    if (tts_generation == 0 ||
            atomic_load_explicit(&s_voice_playback_tts_generation,
                                 memory_order_acquire) != tts_generation) {
        return ESP_OK;
    }
    board_audio_playback_epoch_t epoch = atomic_load_explicit(
            &s_voice_playback_epoch, memory_order_acquire);
    /* Recheck after claiming the epoch. PROCESSING invalidates the generation
     * before publishing a replacement epoch, so an old decoded block can use
     * only its old (now cancelled) epoch, never the replacement's epoch. */
    if (atomic_load_explicit(&s_voice_playback_tts_generation,
                             memory_order_acquire) != tts_generation) {
        return ESP_OK;
    }
    esp_err_t err = board_audio_play_mono_admitted(
            mono_pcm, sample_count, sample_rate_hz, epoch);
#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
    if (err == ESP_OK && sample_count && atomic_load(&s_voice_playback_tts_generation) == tts_generation) {
        unsigned started = atomic_exchange(&s_wake_started_ms, 0);
        if (started) {
            const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
            ESP_LOGI("voice_perf", "wake_first_pcm_ms=%u min_internal=%u largest_internal=%u",
                     ((uint32_t)(esp_timer_get_time() / 1000) | 1u) - started,
                     (unsigned)heap_caps_get_minimum_free_size(caps),
                     (unsigned)heap_caps_get_largest_free_block(caps));
        }
    }
#endif
    return err;
}

static esp_err_t play_product_pcm_internal(const int16_t *mono_pcm,
                                           size_t sample_count,
                                           bool stream_writer,
                                           uint32_t stream_lifecycle_epoch,
                                           uint32_t stream_focus_epoch)
{
    if (mono_pcm == NULL || sample_count == 0 ||
            sample_count > MOSAICO_BOARD_PRODUCT_PCM_MAX_SAMPLES) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((!stream_writer && board_product_audio_stream_is_open()) ||
            !atomic_load_explicit(&s_turn_lock_ready, memory_order_acquire) ||
            board_audio_speaker() == NULL || !turn_lock_take()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!atomic_load_explicit(&s_turn_lock_ready, memory_order_acquire) ||
            (!stream_writer && board_product_audio_stream_is_open()) ||
            (stream_writer && !board_product_audio_period_is_current(
                                      stream_lifecycle_epoch,
                                      stream_focus_epoch)) ||
            s_voice_turn_busy || s_turn_owner != BOARD_VOICE_TURN_NONE) {
        turn_lock_give();
        return ESP_ERR_INVALID_STATE;
    }

    const board_voice_turn_owner_t playback_owner = stream_writer
            ? BOARD_VOICE_TURN_PRODUCT_STREAM
            : BOARD_VOICE_TURN_PRODUCT_EFFECT;
    const uint64_t playback_token = board_voice_playback_claim_begin(
            &s_playback_claim);
    uint64_t effect_reference_token = 0;
    s_turn_owner = playback_owner;
    if (!stream_writer) {
        /* Replace any older pending tail before publishing this new source.
         * A callback that already claimed the old token is rejected by the
         * independent reference generation below. */
        board_audio_cancel_product_effect_reference_tail();
        effect_reference_token = board_voice_playback_claim_begin(
                &s_product_effect_reference_claim);
        set_product_effect_reference_locked(true);
    }
    update_product_audio_focus_locked();
    /* The low-level epoch is part of this admission. A PTT/wake that wins
     * after the mutex is dropped cancels it; a later prepare receives a
     * different epoch and cannot revive this caller. */
    bool reuse_stream_epoch = stream_writer &&
            product_stream_admission_matches_locked(
                    stream_lifecycle_epoch, stream_focus_epoch) &&
            board_audio_playback_epoch_is_current(
                    s_product_stream_admission.playback_epoch);
    board_audio_playback_epoch_t audio_epoch = reuse_stream_epoch
            ? s_product_stream_admission.playback_epoch
            : BOARD_AUDIO_PLAYBACK_EPOCH_INVALID;
    if (!reuse_stream_epoch) {
        audio_epoch = board_audio_prepare_response();
        if (stream_writer) {
            board_product_stream_playback_admission_record(
                    &s_product_stream_admission, audio_epoch,
                    stream_lifecycle_epoch, stream_focus_epoch);
        }
    }
    update_wake_gate_locked(mosaico_voice_is_ready());
    turn_lock_give();

    esp_err_t err = board_audio_play_mono_admitted(
            mono_pcm, sample_count, MOSAICO_BOARD_PRODUCT_PCM_SAMPLE_RATE_HZ,
            audio_epoch);
    bool preempted = true;
    if (turn_lock_take()) {
        if (s_turn_owner == playback_owner &&
                board_voice_playback_claim_release(&s_playback_claim,
                                                   playback_token)) {
            if (stream_writer && err != ESP_OK &&
                    product_stream_admission_matches_locked(
                            stream_lifecycle_epoch, stream_focus_epoch)) {
                (void)cancel_product_stream_admission_locked();
            }
            if (!stream_writer) {
                board_audio_schedule_product_effect_reference_tail(
                        effect_reference_token);
            }
            s_turn_owner = BOARD_VOICE_TURN_NONE;
            preempted = false;
            update_product_audio_focus_locked();
            update_wake_gate_locked(mosaico_voice_is_ready());
        }
        turn_lock_give();
    }
    return preempted ? ESP_ERR_INVALID_STATE : err;
}

esp_err_t mosaico_board_play_product_pcm(const int16_t *mono_pcm,
                                       size_t sample_count)
{
    return play_product_pcm_internal(mono_pcm, sample_count, false, 0, 0);
}

/**
 * Play one bounded system-cue chunk over an open microphone turn.
 *
 * The turn owner is intentionally left untouched: the cue only claims a fresh
 * low-level playback epoch and publishes the product-effect AEC reference so
 * WakeNet/ASR subtract the earcon from the open capture path. A voice phase
 * change (PROCESSING prepares the response epoch) or any barge-in invalidates
 * the epoch and truncates the cue at its next 20 ms boundary.
 */
static esp_err_t play_ui_cue_chunk_over_voice_turn(const int16_t *mono_pcm,
                                                   size_t sample_count,
                                                   board_audio_playback_epoch_t
                                                           epoch)
{
    esp_err_t err = board_audio_play_mono_admitted(
            mono_pcm, sample_count, MOSAICO_BOARD_PRODUCT_PCM_SAMPLE_RATE_HZ,
            epoch);
    if (err != ESP_OK) return err;
    return board_audio_playback_epoch_is_current(epoch) ? ESP_OK
                                                        : ESP_ERR_INVALID_STATE;
}

esp_err_t board_voice_play_ui_cue_pcm(const int16_t *mono_pcm,
                                      size_t sample_count,
                                      size_t *out_played_samples)
{
    if (out_played_samples != NULL) *out_played_samples = 0;
    if (mono_pcm == NULL || sample_count == 0) return ESP_ERR_INVALID_ARG;

    size_t offset = 0;
    while (offset < sample_count) {
        size_t chunk = sample_count - offset;
        if (chunk > MOSAICO_BOARD_PRODUCT_PCM_MAX_SAMPLES) {
            chunk = MOSAICO_BOARD_PRODUCT_PCM_MAX_SAMPLES;
        }

        if (!atomic_load_explicit(&s_turn_lock_ready, memory_order_acquire) ||
                board_audio_speaker() == NULL || !turn_lock_take()) {
            return offset != 0 ? ESP_OK : ESP_ERR_INVALID_STATE;
        }
        const board_voice_turn_owner_t owner = atomic_load_explicit(
                &s_turn_owner, memory_order_acquire);
        const bool over_voice_turn =
                !atomic_load_explicit(&s_voice_response_active,
                                      memory_order_acquire) &&
                (owner == BOARD_VOICE_TURN_PHYSICAL_ARMED ||
                 owner == BOARD_VOICE_TURN_PHYSICAL_ACTIVE ||
                 owner == BOARD_VOICE_TURN_WAKE_ACTIVE);
        if (!over_voice_turn) {
            turn_lock_give();
            if (owner != BOARD_VOICE_TURN_NONE) {
                /* A response is speaking or product audio owns the codec
                 * write path; never interleave a second writer with it. */
                return offset != 0 ? ESP_OK : ESP_ERR_INVALID_STATE;
            }
            /* Idle: the proven short-effect admission serializes ownership,
             * epoch and the AEC reference tail per chunk. */
            esp_err_t err = play_product_pcm_internal(mono_pcm + offset,
                                                      chunk, false, 0, 0);
            if (err != ESP_OK) return offset != 0 ? ESP_OK : err;
            offset += chunk;
            if (out_played_samples != NULL) *out_played_samples = offset;
            continue;
        }

        /* Cue over an armed/listening turn. Replace any pending effect tail
         * before publishing this reference source, exactly like the idle
         * short-effect path does. */
        board_audio_cancel_product_effect_reference_tail();
        const uint64_t reference_token = board_voice_playback_claim_begin(
                &s_product_effect_reference_claim);
        set_product_effect_reference_locked(true);
        const board_audio_playback_epoch_t epoch =
                board_audio_prepare_response();
        turn_lock_give();

        esp_err_t err = ESP_OK;
        while (offset < sample_count && err == ESP_OK) {
            chunk = sample_count - offset;
            if (chunk > MOSAICO_BOARD_PRODUCT_PCM_MAX_SAMPLES) {
                chunk = MOSAICO_BOARD_PRODUCT_PCM_MAX_SAMPLES;
            }
            err = play_ui_cue_chunk_over_voice_turn(mono_pcm + offset, chunk,
                                                    epoch);
            if (err == ESP_OK) {
                offset += chunk;
                if (out_played_samples != NULL) *out_played_samples = offset;
            }
        }

        if (turn_lock_take()) {
            if (s_product_effect_reference_claim.active_token ==
                    reference_token) {
                board_audio_schedule_product_effect_reference_tail(
                        reference_token);
            }
            turn_lock_give();
        }
        /* A truncated tail after audible playback still reports success. */
        return offset != 0 ? ESP_OK : err;
    }
    return ESP_OK;
}

/* Public product entry point: expose the cue-PCM path (idle short-effect or
 * over-an-armed-mic-turn) so a product can play a short recorded sound (e.g.
 * a cat meow) that coexists with the always-armed wake listener. Additive
 * wrapper — the turn arbitration above is unchanged. */
esp_err_t mosaico_board_play_ui_cue_pcm(const int16_t *mono_pcm,
                                      size_t sample_count)
{
    return board_voice_play_ui_cue_pcm(mono_pcm, sample_count, NULL);
}

esp_err_t board_voice_play_product_stream_pcm(const int16_t *mono_pcm,
                                              size_t sample_count,
                                              uint32_t lifecycle_epoch,
                                              uint32_t focus_epoch)
{
    return play_product_pcm_internal(mono_pcm, sample_count, true,
                                     lifecycle_epoch, focus_epoch);
}

void board_voice_stop_product_stream(void)
{
    if (!turn_lock_take()) {
        /* Never let a broken lifecycle turn delayed product cleanup into an
         * unconditional cancellation of an unrelated replacement TTS. */
        return;
    }
    /* Conditional cancellation is a no-op if a newer TTS admission already
     * replaced this stream's low-level generation. */
    (void)cancel_product_stream_admission_locked();
    if (s_turn_owner == BOARD_VOICE_TURN_PRODUCT_STREAM) {
        board_voice_playback_claim_invalidate(&s_playback_claim);
        s_turn_owner = BOARD_VOICE_TURN_NONE;
        update_product_audio_focus_locked();
        update_wake_gate_locked(mosaico_voice_is_ready());
    }
    turn_lock_give();
}

void board_voice_cancel_product_stream_period(uint32_t lifecycle_epoch,
                                              uint32_t focus_epoch)
{
    if (!turn_lock_take()) return;
    board_audio_playback_epoch_t epoch =
            board_product_stream_playback_admission_take_if_matches(
                    &s_product_stream_admission,
                    lifecycle_epoch, focus_epoch);
    if (epoch != BOARD_AUDIO_PLAYBACK_EPOCH_INVALID) {
        (void)board_audio_cancel_playback_epoch(epoch);
    }
    turn_lock_give();
}
