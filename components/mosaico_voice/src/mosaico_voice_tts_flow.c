/**
 * The voice owner's TTS flow.
 *
 * SDK callbacks put ordered TTS START and STOP transitions on the TTS
 * owner's wire (voice_tts_wire_*()), fenced by the realtime admission
 * under the turn lock. The owner drains them (voice_drain_tts()): a START
 * in the expected phase is accepted for exactly one generation and gets a
 * playback-ready commit only after the board's SPEAKING boundary; a STOP
 * starts the downlink drain. Lost or out-of-phase transitions settle
 * locally or resynchronize the transport (voice_tts_resync()).
 */
#include "mosaico_voice_owner.h"

#include <inttypes.h>
#include <stdatomic.h>

#include "esp_log.h"
#include "esp_timer.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

static const char *TAG = "mosaico_voice";

/* Must be called with s_turn_lock held. A live realtime lease always owns an
 * exact admission snapshot; mismatch is corruption/staleness and fails closed. */
static bool voice_realtime_tts_start_blocked_locked(const voice_context_t *ctx, uint32_t audio_generation)
{
    return mosaico_voice_realtime_start_blocked_locked(ctx->realtime, audio_generation);
}

/* TTS invokes these narrow session hooks with wire -> s_turn_lock held. */
bool voice_tts_start_blocked_locked(void *arg, uint32_t audio_generation)
{
    return voice_realtime_tts_start_blocked_locked(arg, audio_generation);
}

void voice_tts_start_committed_locked(void *arg, uint32_t generation,
        uint32_t *start_pcm_seq, uint32_t *guard_epoch)
{
    voice_context_t *ctx = arg;
    mosaico_voice_realtime_tts_committed_locked(ctx->realtime, generation, start_pcm_seq, guard_epoch);
}

bool voice_tts_wire_start(voice_context_t *ctx, uint32_t audio_generation,
        uint32_t control_seq, mosaico_voice_tts_message_t *message, bool *protocol_blocked)
{
    portENTER_CRITICAL(&s_turn_lock);
    bool admitted = mosaico_voice_realtime_tts_ingress_locked(ctx->realtime,
            audio_generation, control_seq, protocol_blocked);
    portEXIT_CRITICAL(&s_turn_lock);
    if (!admitted) return false;
    return mosaico_voice_tts_start(ctx->tts, audio_generation, control_seq, message, protocol_blocked);
}

bool voice_tts_wire_stop(voice_context_t *ctx,
                         uint32_t audio_generation,
                         uint32_t control_seq,
                         mosaico_voice_tts_message_t *message)
{
    return mosaico_voice_tts_stop(ctx->tts, audio_generation, control_seq, message);
}

void voice_tts_wire_reset(voice_context_t *ctx)
{
    mosaico_voice_tts_reset(ctx->tts);
    mosaico_voice_downlink_wake(ctx->downlink);
}

void voice_tts_wire_abandon_generation(voice_context_t *ctx,
                                       uint32_t generation)
{
    mosaico_voice_tts_abandon_generation(ctx->tts, generation);
}

bool voice_tts_wire_is_quiet(voice_context_t *ctx)
{
    return mosaico_voice_tts_is_quiet(ctx->tts);
}

static bool voice_tts_phase_accepts_response(const voice_context_t *ctx)
{
    const bool expected_phase = ctx->realtime_session_active ||
            (ctx->awaiting_response && !ctx->tx_active && !ctx->ptt_pressed);
    return expected_phase && ctx->audio_open && !ctx->turn_pending &&
           !mosaico_voice_turn_cancel_requested(ctx->turns) &&
           !mosaico_voice_turn_arm_pending(ctx->turns);
}

static bool voice_accept_tts_start(voice_context_t *ctx,
                                   uint32_t generation,
                                   uint32_t control_seq,
                                   uint32_t start_pcm_seq,
                                   uint32_t published_guard_epoch)
{
    if (ctx->realtime_session_active) {
        bool protocol_blocked = false;
        const uint32_t audio_generation = atomic_load_explicit(
                &ctx->current_audio_session_generation,
                memory_order_acquire);
        portENTER_CRITICAL(&s_turn_lock);
        protocol_blocked = audio_generation == 0 ||
                !mosaico_voice_realtime_active(ctx->realtime) ||
                mosaico_voice_realtime_closing(ctx->realtime) ||
                voice_realtime_tts_start_blocked_locked(
                        ctx, audio_generation);
        if (protocol_blocked) {
            mosaico_voice_realtime_hold_media_locked(ctx->realtime);
            atomic_store_explicit(&ctx->downlink_control.playback_ready_tts_generation, 0,
                                  memory_order_release);
        }
        portEXIT_CRITICAL(&s_turn_lock);
        if (protocol_blocked) {
            uint32_t pending = generation;
            (void)atomic_compare_exchange_strong_explicit(
                    &ctx->downlink_control.pending_tts_generation, &pending, 0,
                    memory_order_acq_rel, memory_order_acquire);
            mosaico_voice_downlink_wake(ctx->downlink);
            ESP_LOGW(TAG,
                     "discarded TTS start after realtime protocol rejection");
            return false;
        }
    }
    if (mosaico_voice_turn_cancel_requested(ctx->turns) ||
            mosaico_voice_turn_arm_pending(ctx->turns) ||
            voice_barge_requested(ctx)) {
        voice_invalidate_downlink(ctx);
        return false;
    }
    if (ctx->realtime_session_active && ctx->tx_active) {
        /* Server VAD may answer before the board's conservative local endpoint
         * arrives. Transfer the same encoder/ring cursor to the continuous
         * pump instead of rejecting or truncating that response. */
        voice_promote_realtime_stream(ctx);
    }
    uint32_t accepted = atomic_load_explicit(&ctx->downlink_control.accepted_tts_generation,
                                              memory_order_acquire);
    if (accepted != 0 && accepted != generation) {
        ESP_LOGI(TAG, "switching TTS generation %" PRIu32 " -> %" PRIu32,
                 accepted, generation);
        /* Generations already isolate old and replacement audio. Do not bump
         * the RX epoch here: UDP can lead START and those leading packets were
         * deliberately tagged with the pending replacement generation. The
         * feeder observes accepted=generation and retires old packets without
         * erasing the new prebuffer. */
        atomic_store_explicit(&ctx->downlink_control.accepted_tts_generation, 0,
                              memory_order_release);
        atomic_store_explicit(&ctx->downlink_control.playback_ready_tts_generation, 0,
                              memory_order_release);
        atomic_store_explicit(&ctx->downlink_control.rx_drain_generation, 0,
                              memory_order_release);
    }
    ctx->awaiting_response = false;
    ctx->speaking = true;
    atomic_store_explicit(&ctx->mcp_activity_signal, false,
                          memory_order_release);
    ctx->realtime_idle_deadline_us = 0;
    mosaico_voice_uplink_response_seen(ctx->uplink);
    mosaico_voice_response_tts_started(ctx->response, esp_timer_get_time());
    ctx->accepted_tts_start_control_seq = control_seq;
    if (ctx->realtime_session_active) {
        portENTER_CRITICAL(&s_turn_lock);
        mosaico_voice_realtime_accept_tts_locked(ctx->realtime, generation, start_pcm_seq, published_guard_epoch);
        portEXIT_CRITICAL(&s_turn_lock);
    }
    atomic_store_explicit(&ctx->downlink_control.rx_drain_generation, 0, memory_order_release);
    mosaico_voice_downlink_set_prebuffering(ctx->downlink, true);
    /* Accepted lets the synchronous board boundary query the exact START.
     * Playback remains closed until that boundary returns and the owner
     * publishes the matching ready generation below. */
    atomic_store_explicit(&ctx->downlink_control.playback_ready_tts_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->downlink_control.accepted_tts_generation, generation,
                          memory_order_release);
    atomic_store_explicit(&ctx->downlink_control.rx_stage_epoch_plus_one, 0, memory_order_release);
    uint32_t pending = generation;
    (void)atomic_compare_exchange_strong_explicit(&ctx->downlink_control.pending_tts_generation,
                                                  &pending, 0,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire);
    if (mosaico_voice_turn_cancel_requested(ctx->turns) ||
            mosaico_voice_turn_arm_pending(ctx->turns) ||
            voice_barge_requested(ctx)) {
        voice_invalidate_downlink(ctx);
        ctx->speaking = false;
        return false;
    }
    /* Every START is a playback-generation boundary, including a direct
     * replacement whose visible status/detail is still SPEAKING/回答中. Force
     * the callback so the board invalidates the old epoch and publishes the
     * exact new generation before any decoder work becomes claimable. */
    voice_status_force(ctx, MOSAICO_VOICE_STATUS_SPEAKING, "回答中");

    bool playback_ready = false;
    portENTER_CRITICAL(&s_turn_lock);
    const uint32_t playback_audio_generation = atomic_load_explicit(
            &ctx->current_audio_session_generation,
            memory_order_acquire);
    const bool realtime_protocol_open = !ctx->realtime_session_active ||
            (playback_audio_generation != 0 &&
             mosaico_voice_realtime_active(ctx->realtime) &&
             !mosaico_voice_realtime_closing(ctx->realtime) &&
             !mosaico_voice_realtime_media_held_locked(ctx->realtime) &&
             !voice_realtime_tts_start_blocked_locked(
                     ctx, playback_audio_generation));
    if (!atomic_load_explicit(&ctx->requested_shutdown,
                              memory_order_acquire) &&
            !mosaico_voice_realtime_closing(ctx->realtime) &&
            !mosaico_voice_turn_cancel_requested(ctx->turns) &&
            !mosaico_voice_turn_arm_pending(ctx->turns) &&
            !voice_barge_requested(ctx) &&
            realtime_protocol_open &&
            atomic_load_explicit(&ctx->downlink_control.pending_tts_generation,
                                 memory_order_acquire) == 0 &&
            atomic_load_explicit(&ctx->downlink_control.accepted_tts_generation,
                                 memory_order_acquire) == generation) {
        atomic_store_explicit(&ctx->downlink_control.playback_ready_tts_generation,
                              generation, memory_order_release);
        /* Re-read every asynchronous boundary after the ready store. The
         * matching producers use this same short lock; this defensive check
         * also keeps future lock-free publishers fail-closed. */
        const bool still_current =
                !atomic_load_explicit(&ctx->requested_shutdown,
                                      memory_order_acquire) &&
                !mosaico_voice_realtime_closing(ctx->realtime) &&
                !mosaico_voice_turn_cancel_requested(ctx->turns) &&
                !mosaico_voice_turn_arm_pending(ctx->turns) &&
                !voice_barge_requested(ctx) &&
                (!ctx->realtime_session_active ||
                 (playback_audio_generation == atomic_load_explicit(
                          &ctx->current_audio_session_generation,
                          memory_order_acquire) &&
                  mosaico_voice_realtime_active(ctx->realtime) &&
                  !mosaico_voice_realtime_media_held_locked(ctx->realtime) &&
                  !voice_realtime_tts_start_blocked_locked(
                          ctx, playback_audio_generation))) &&
                atomic_load_explicit(&ctx->downlink_control.pending_tts_generation,
                                     memory_order_acquire) == 0 &&
                atomic_load_explicit(&ctx->downlink_control.accepted_tts_generation,
                                     memory_order_acquire) == generation;
        if (still_current) {
            playback_ready = true;
        } else {
            uint32_t expected = generation;
            (void)atomic_compare_exchange_strong_explicit(
                    &ctx->downlink_control.playback_ready_tts_generation, &expected, 0,
                    memory_order_acq_rel, memory_order_acquire);
        }
    }
    portEXIT_CRITICAL(&s_turn_lock);
    if (!playback_ready) {
        voice_invalidate_downlink(ctx);
        ctx->speaking = false;
        return false;
    }
    mosaico_voice_downlink_wake(ctx->downlink);
    return true;
}

void voice_tts_resync(voice_context_t *ctx, const char *stage, esp_err_t err)
{
    /* A TTS protocol failure may overlap a replacement uplink. Preserve its
     * delivery summary before transport teardown clears session accounting. */
    if (ctx->tx_active) {
        mosaico_voice_uplink_log_abort(ctx->uplink, ctx->tx_local_wake,
                                   ctx->tx_read_seq - ctx->tx_press_seq, stage, err);
    }
    voice_error(ctx, stage, err);
    voice_cancel_pending_turn(ctx);
    voice_disconnect(ctx);
    if (ctx->network_online) {
        voice_schedule_retry(ctx, false);
    }
}

void voice_release_tts_abort_barrier(voice_context_t *ctx,
                                     const char *reason)
{
    ESP_LOGW(TAG, "TTS abort STOP missing; settled locally (%s)", reason);
    if (mosaico_voice_response_view(ctx->response).barrier_generation != 0) {
        voice_tts_wire_abandon_generation(ctx, mosaico_voice_response_view(ctx->response).barrier_generation);
    }
    mosaico_voice_response_release_barrier(ctx->response);
}

void voice_finish_tts_after_silence(voice_context_t *ctx)
{
    if (ctx->realtime_session_active) {
        ESP_LOGW(TAG, "TTS STOP missing; settled locally after guarded audio silence");
        uint32_t generation = atomic_load_explicit(
                &ctx->downlink_control.accepted_tts_generation, memory_order_acquire);
        voice_tts_wire_abandon_generation(ctx, generation);
        ctx->speaking = false;
        mosaico_voice_response_tts_finished(ctx->response, esp_timer_get_time(), true);
        atomic_store_explicit(&ctx->downlink_control.rx_drain_generation, generation,
                              memory_order_release);
        mosaico_voice_downlink_wake(ctx->downlink);
        return;
    }
    if (ctx->transport_connected) {
        uint32_t generation = atomic_load_explicit(
                &ctx->downlink_control.accepted_tts_generation, memory_order_acquire);
        voice_tts_wire_abandon_generation(ctx, generation);
        if (!voice_claim_manual_close(ctx, true, false)) {
            return;
        }
    }
    ESP_LOGW(TAG, "TTS STOP missing; settled locally after guarded audio silence");
    voice_invalidate_downlink(ctx);
    ctx->speaking = false;
    mosaico_voice_response_tts_finished(ctx->response, 0, false);
    if (ctx->transport_connected) {
        /* Completed or aged XiaoZhi audio sessions are not reliable for a
         * later MANUAL turn. Keep the chat transport, but negotiate a fresh
         * audio session for the next turn even when STOP was lost. */
        voice_close_audio(ctx);
        ESP_LOGI(TAG, "completed inferred response; audio session closed for next turn");
        voice_status(ctx, MOSAICO_VOICE_STATUS_READY, "按住即可说话");
    } else {
        voice_tts_wire_reset(ctx);
    }
}

void voice_drain_tts(voice_context_t *ctx)
{
    uint32_t overflow = mosaico_voice_tts_take_overflow(ctx->tts);
    if (overflow > 0) {
        ESP_LOGE(TAG, "TTS transition queue overflowed %u time(s)", (unsigned)overflow);
        voice_tts_resync(ctx, "TTS 状态拥塞", ESP_ERR_NO_MEM);
        return;
    }

    mosaico_voice_tts_message_t message;
    uint32_t current_epoch = mosaico_voice_events_epoch(ctx->events);
    uint32_t current_audio_generation = atomic_load_explicit(
            &ctx->current_audio_session_generation, memory_order_acquire);
    for (unsigned count = 0; count < VOICE_TTS_QUEUE_DEPTH; count++) {
        if (!mosaico_voice_tts_pop(ctx->tts, &message)) break;
        if (!ctx->transport_connected || message.epoch != current_epoch ||
                message.audio_generation != current_audio_generation) {
            uint32_t pending = message.generation;
            (void)atomic_compare_exchange_strong_explicit(
                    &ctx->downlink_control.pending_tts_generation, &pending, 0,
                    memory_order_acq_rel, memory_order_acquire);
            continue;
        }

        if (message.started) {
            if (mosaico_voice_response_view(ctx->response).barrier_active) {
                /* START is generation-tagged even though STOP is not. It is
                 * safe to accept the replacement response after abandoning
                 * the old STOP association; downlink epoch/generation checks
                 * still reject every packet from the interrupted response. */
                voice_release_tts_abort_barrier(ctx, "replacement response started");
            }
            if (!voice_tts_phase_accepts_response(ctx)) {
                ESP_LOGW(TAG, "out-of-phase TTS start generation=%u",
                         (unsigned)message.generation);
                /* A late response to the aborted turn can race physical
                 * key-down. It has no accepted generation and its audio is
                 * discarded, so keep the healthy MQTT transport. */
                uint32_t pending = message.generation;
                (void)atomic_compare_exchange_strong_explicit(
                        &ctx->downlink_control.pending_tts_generation, &pending, 0,
                        memory_order_acq_rel, memory_order_acquire);
                atomic_store_explicit(&ctx->downlink_control.rx_stage_epoch_plus_one, 0,
                                      memory_order_release);
                mosaico_voice_downlink_wake(ctx->downlink);
                continue;
            }
            (void)voice_accept_tts_start(ctx, message.generation,
                                         message.control_seq,
                                         message.start_pcm_seq,
                                         message.guard_epoch);
            continue;
        }

        const mosaico_voice_response_view_t response =
                mosaico_voice_response_view(ctx->response);
        const bool barrier_quiet = response.barrier_active &&
                (response.barrier_generation == 0 ||
                 response.barrier_generation == message.generation) &&
                voice_tts_wire_is_quiet(ctx);
        uint32_t accepted = atomic_load_explicit(
                &ctx->downlink_control.accepted_tts_generation, memory_order_acquire);
        mosaico_voice_response_stop_t stop = mosaico_voice_response_tts_stopped(
                ctx->response, message.generation, accepted, ctx->speaking,
                barrier_quiet, esp_timer_get_time());
        if (stop == MOSAICO_RESPONSE_STOP_BARRIER_HELD) {
            ESP_LOGD(TAG, "kept TTS abort barrier=%u after stop=%u",
                     (unsigned)response.barrier_generation, (unsigned)message.generation);
            continue;
        }
        if (stop == MOSAICO_RESPONSE_STOP_BARRIER_RELEASED) continue;
        if (stop == MOSAICO_RESPONSE_STOP_UNMATCHED) {
            ESP_LOGD(TAG, "ignored unmatched TTS stop generation=%u",
                     (unsigned)message.generation);
            continue;
        }
        ctx->speaking = false;
        atomic_store_explicit(&ctx->downlink_control.rx_drain_generation, message.generation,
                              memory_order_release);
        mosaico_voice_downlink_wake(ctx->downlink);
    }
}

#endif
