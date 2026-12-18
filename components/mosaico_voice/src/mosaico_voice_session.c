/**
 * The voice owner's audio session and uplink turn.
 *
 * voice_open_audio() negotiates an audio session (server hello, UDP media
 * and the session key) on the live transport; voice_begin_turn() starts one
 * listen at the consent boundary of the pending turn, MANUAL or REALTIME;
 * voice_pump_uplink() encodes and sends the captured PCM on the 60 ms media
 * clock until the release boundary and its post-roll; and
 * voice_close_audio() retires the session and every session-scoped fence.
 * The claims below close a failed or finished manual session at the same
 * turn-lock boundary that callback admission uses.
 */
#include "mosaico_voice_owner.h"

#include <inttypes.h>
#include <stdatomic.h>

#include "esp_log.h"
#include "esp_timer.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

static const char *TAG = "mosaico_voice";

void voice_close_audio(voice_context_t *ctx)
{
    /* Publish the closing boundary before touching the SDK. An automatic
     * detector racing this close must queue a fresh turn rather than attach
     * itself to a realtime lease that is about to disappear. */
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_realtime_close_admission_locked(ctx->realtime);
    mosaico_voice_realtime_deactivate_locked(ctx->realtime);
    bool end_superseded = false;
    if (atomic_exchange_explicit(&ctx->requested_session_end, false,
                                 memory_order_acq_rel)) {
        end_superseded = voice_turn_boundary_waiting_locked(ctx);
        if (!end_superseded && !ctx->realtime_end_seq_published) {
            atomic_fetch_add_explicit(&ctx->session_end_seq, 1u,
                                      memory_order_release);
            ctx->realtime_end_seq_published = true;
        }
    }
    portEXIT_CRITICAL(&s_turn_lock);
    if (end_superseded) {
        ESP_LOGI(TAG, "retired session-end request before queued replacement turn");
    }
    voice_invalidate_downlink(ctx);
    /* Reject direct TTS/STT callbacks as soon as teardown begins. A successful
     * open publishes the SDK's next exact audio-session generation. */
    atomic_store_explicit(&ctx->current_audio_session_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->mcp_activity_signal, false,
                          memory_order_release);
    atomic_store_explicit(&ctx->mcp_activity_audio_generation, 0,
                          memory_order_relaxed);
    if (mosaico_voice_transport_exists(ctx->transport) && ctx->audio_open) {
        esp_err_t err = mosaico_voice_transport_close_audio(ctx->transport);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "close audio channel: %s", esp_err_to_name(err));
        }
    }
    /* Consume goodbye callbacks already delivered for this channel. A callback
     * still queued in esp_event is rejected later by its copied audio-session
     * generation, even though the MQTT transport epoch remains unchanged. */
    mosaico_voice_events_discard_goodbye(ctx->events);
    ctx->server_goodbye_pending = false;
    ctx->server_goodbye_audio_generation = 0;
    ctx->server_goodbye_drain_deadline_us = 0;
    /* Drop control frames published while the channel was closing. They are
     * not valid input for the next audio-session generation. */
    voice_tts_wire_reset(ctx);
    ctx->audio_open = false;
    ctx->audio_session_local_wake = false;
    /* A close can linearize before a freshly queued replacement turn. Keep
     * that owner-local pending binding intact so the next loop reopens a new
     * audio generation with the original wake/manual origin. */
    if (!ctx->turn_pending) {
        ctx->pending_local_wake = false;
        voice_forget_pending_claim(ctx);
    }
    ctx->tx_local_wake = false;
    ctx->tx_active = false;
    voice_forget_tx_claim(ctx);
    ctx->tx_stop_pending = false;
    mosaico_voice_uplink_reset(ctx->uplink, true);
    ctx->realtime_session_active = false;
    ctx->realtime_stream_active = false;
    ctx->realtime_read_seq = 0;
    ctx->realtime_idle_deadline_us = 0;
    ctx->realtime_hard_deadline_us = 0;
    ctx->realtime_barge_releases = 0;
    mosaico_voice_realtime_reset(ctx->realtime);
    ctx->awaiting_response = false;
    mosaico_voice_response_reset(ctx->response);
    ctx->speaking = false;
    ctx->warm_open_in_progress = false;
    ctx->warm_session_due_us = 0;
    ctx->accepted_tts_start_control_seq = 0;
    ctx->tx_deadline_us = 0;
    ctx->tx_release_deadline_us = 0;
    ctx->echo_floor_valid = false;
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_realtime_open_admission_locked(ctx->realtime);
    portEXIT_CRITICAL(&s_turn_lock);
    /* A closed audio session is not a disconnected AI transport. The next
     * physical arm can reopen it without forcing the board/UI gate into a
     * state from which no PTT request can ever reach the owner. */
    voice_publish_admission(ctx);
}

/* Must be called with s_turn_lock held. An automatic conversation is ended by
 * READY plus this monotonic sequence, never by an unscoped ERROR callback that
 * could race and release a newly admitted physical replacement on the board. */
static void voice_publish_failed_session_end_locked(voice_context_t *ctx,
                                                    bool automatic_origin)
{
    if (automatic_origin && !ctx->realtime_end_seq_published) {
        atomic_fetch_add_explicit(&ctx->session_end_seq, 1u,
                                  memory_order_release);
        ctx->realtime_end_seq_published = true;
    }
}

static void voice_claim_failed_uplink_close(voice_context_t *ctx)
{
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_realtime_close_admission_locked(ctx->realtime);
    mosaico_voice_realtime_deactivate_locked(ctx->realtime);

    mosaico_voice_turn_retire_tx(ctx->turns);
    if (!ctx->turn_pending) {
        ctx->ptt_pressed = false;
    }
    voice_publish_failed_session_end_locked(
            ctx, ctx->audio_session_local_wake ||
                 ctx->realtime_session_active);
    portEXIT_CRITICAL(&s_turn_lock);
}

void voice_claim_failed_pending_close(voice_context_t *ctx)
{
    const bool automatic_origin = ctx->pending_local_wake;
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_realtime_close_admission_locked(ctx->realtime);
    mosaico_voice_realtime_deactivate_locked(ctx->realtime);
    mosaico_voice_turn_retire_pending(ctx->turns);
    ctx->turn_pending = false;
    ctx->pending_local_wake = false;
    ctx->ptt_pressed = false;
    voice_publish_failed_session_end_locked(ctx, automatic_origin);
    portEXIT_CRITICAL(&s_turn_lock);
}

void voice_fail_uplink_session(voice_context_t *ctx,
                               const char *stage,
                               esp_err_t err)
{
    /* The SDK advances its private session generation before publishing a
     * DISCONNECTED event. A send can therefore fail while the framework still
     * sees the old transport generation. Never deinit chat from this return
     * stack: retire only the audio session and let the SDK own reconnect. */
    voice_reconcile_protocol_mailboxes(ctx);
    if (!ctx->transport_connected) {
        voice_cancel_pending_turn(ctx);
        return;
    }

    mosaico_voice_uplink_log_abort(ctx->uplink, ctx->tx_local_wake,
                                   ctx->tx_read_seq - ctx->tx_press_seq, stage, err);
    voice_claim_failed_uplink_close(ctx);
    voice_error(ctx, stage, err);
    voice_close_audio(ctx);
    if (voice_admission_requested(ctx)) {
        voice_status(ctx, MOSAICO_VOICE_STATUS_READY,
                     "语音上传失败，请重试");
    }
}

esp_err_t voice_open_audio(voice_context_t *ctx)
{
    if (ctx->audio_open) {
        return ESP_OK;
    }
    if (!ctx->transport_connected || !mosaico_voice_transport_exists(ctx->transport)) {
        return ESP_ERR_INVALID_STATE;
    }

    /* SDK callback-drain admission returns NOT_FINISHED before mutating an
     * audio generation. Every real open attempt advances this generation
     * before it can later be cancelled by a close/disconnect boundary. */
    uint32_t audio_generation_before_open =
            mosaico_voice_transport_audio_generation(ctx->transport);
    esp_err_t err = mosaico_voice_transport_open_audio(ctx->transport);

    /* A successful upstream open is real before its event mailbox is drained.
     * Publish owner-local ownership now (but not readiness) so a cancellation
     * received during the blocking hello can actually close that channel. */
    if (err == ESP_OK) {
        uint32_t audio_generation =
                mosaico_voice_transport_audio_generation(ctx->transport);
        if (audio_generation == 0) {
            (void)mosaico_voice_transport_close_audio(ctx->transport);
            err = ESP_ERR_INVALID_STATE;
        } else {
            atomic_store_explicit(&ctx->current_audio_session_generation,
                                  audio_generation, memory_order_release);
            ctx->audio_open = true;
            /* DISCONNECTED closes callback admission before the owner sees the
             * event. A later successful warm/manual open establishes a fresh
             * exact audio generation even before START_LISTENING, so restore
             * MANUAL callback admission as part of publishing that open. */
            portENTER_CRITICAL(&s_turn_lock);
            mosaico_voice_realtime_open_admission_locked(ctx->realtime);
            mosaico_voice_realtime_deactivate_locked(ctx->realtime);
            portEXIT_CRITICAL(&s_turn_lock);
            /* Publish warm-session validity with the successful open, before
             * the final request drain below. An arm can arrive just after
             * that drain but before the outer owner call resumes; keeping the
             * deadline independent of its later turn snapshot lets the next
             * owner cycle consume this fresh channel instead of closing and
             * reopening it. voice_apply_start() clears the deadline. */
            if (ctx->warm_open_in_progress && VOICE_WARM_SESSION_US > 0) {
                ctx->warm_session_due_us =
                        esp_timer_get_time() + VOICE_WARM_SESSION_US;
            }
        }
    }

    /* open_audio_channel() waits synchronously for server hello. Reconcile
     * callbacks and physical input that arrived while the owner was blocked
     * before publishing the session as usable. */
    voice_reconcile_protocol_mailboxes(ctx);
    voice_reconcile_requests(ctx);
    voice_drain_tts(ctx);
    if (err == ESP_ERR_NOT_FINISHED) {
        uint32_t audio_generation_after_open =
                mosaico_voice_transport_audio_generation(ctx->transport);

        /* The SDK also uses NOT_FINISHED as a short-lived admission fence
         * while a callback from the just-closed audio generation is still
         * returning. Its preflight makes no session mutation; a real attempt
         * advances the SDK audio generation before any later cancellation.
         * Preserve the current turn so the sole owner retries after the old
         * callback releases its lease. */
        const bool callback_drain_busy =
                audio_generation_after_open == audio_generation_before_open &&
                ctx->transport_connected && mosaico_voice_transport_exists(ctx->transport);
        if (callback_drain_busy) {
            if (ctx->warm_open_in_progress) {
                ctx->warm_open_requested = true;
            }
            ESP_LOGD(TAG, "audio callback still draining; deferring channel open");
            return err;
        }

        /* Otherwise a transport boundary cancelled the blocking hello. The
         * SDK owns reconnect; discard the old turn and fail admission closed
         * until the authoritative event restores transport state. */
        voice_clear_turn_requests(ctx);
        if (mosaico_voice_events_disconnect_pending(ctx->events)) {
            ctx->transport_connected = false;
            atomic_store_explicit(&ctx->ready_for_ptt, false,
                                  memory_order_release);
        }
        return err;
    }
    if (err != ESP_OK) {
        /* A sent hello has no client attempt identifier. After any upstream
         * open failure, a late server hello cannot be distinguished from a
         * later retry on this transport. Retire the whole chat epoch before
         * accepting another physical turn. */
        bool retry_transport = ctx->network_online && !ctx->shutdown_requested &&
                atomic_load_explicit(&ctx->requested_online,
                                     memory_order_acquire);
        /* Snapshot before the wipe: a warm open that fails with nothing
         * waiting must not toast an error the user never asked for. The
         * epoch retirement below stays mandatory either way. */
        const bool turn_was_waiting = ctx->turn_pending || ctx->ptt_pressed ||
                mosaico_voice_turn_arm_pending(ctx->turns) ||
                atomic_load_explicit(&ctx->prompt_pending,
                                     memory_order_acquire);
        voice_clear_turn_requests(ctx);
        if (retry_transport && turn_was_waiting) {
            voice_error(ctx, "打开语音通道", err);
        }
        if (mosaico_voice_transport_exists(ctx->transport)) {
            voice_disconnect(ctx);
        }
        if (retry_transport) {
            mosaico_voice_binding_mark_error();
            voice_schedule_retry(ctx, false);
        }
        return err;
    }
    if (ctx->shutdown_requested || !ctx->network_online ||
            !ctx->transport_connected || !mosaico_voice_transport_exists(ctx->transport) ||
            !ctx->audio_open || !voice_session_requested(ctx)) {
        return ESP_ERR_INVALID_STATE;
    }
    voice_publish_admission(ctx);
    return ESP_OK;
}

esp_err_t voice_begin_prompt(voice_context_t *ctx)
{
    if (!atomic_load_explicit(&ctx->prompt_pending, memory_order_acquire) ||
            ctx->tx_active || ctx->turn_pending || ctx->ptt_pressed ||
            ctx->awaiting_response || ctx->speaking) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Text turns still need an audio session for the server's TTS response,
     * but they never open microphone capture or upload ambient PCM. */
    mosaico_voice_response_begin_input(ctx->response,
            MOSAICO_RESPONSE_INPUT_TURN, esp_timer_get_time());
    voice_invalidate_downlink(ctx);
    esp_err_t err = voice_open_audio(ctx);
    if (err != ESP_OK) {
        return err;
    }
    if (!atomic_load_explicit(&ctx->prompt_pending, memory_order_acquire) ||
            ctx->shutdown_requested || !ctx->network_online ||
            !ctx->transport_connected || !ctx->audio_open) {
        return ESP_ERR_NOT_FINISHED;
    }

    /* Publish response admission before the socket send. A fast STT/TTS
     * callback may run on another task before the send call returns. */
    const uint32_t rx_epoch = atomic_load_explicit(
            &ctx->downlink_control.rx_epoch, memory_order_acquire);
    atomic_store_explicit(&ctx->downlink_control.rx_stage_epoch_plus_one,
                          mosaico_voice_downlink_stage_token(rx_epoch),
                          memory_order_release);
    ctx->awaiting_response = true;
    mosaico_voice_response_await_reply(ctx->response,
                                      esp_timer_get_time(), true);
    /* Text prompts already carry a complete transcript; apply reply/MCP
     * deadlines rather than microphone silence timeout. */
    mosaico_voice_response_receipt_finished(ctx->response);

    err = mosaico_voice_uplink_prime(ctx->uplink);
    if (err == ESP_OK)
        err = mosaico_voice_transport_send_prompt(ctx->transport, ctx->prompt);
    if (err != ESP_OK) {
        ctx->awaiting_response = false;
        mosaico_voice_response_reset(ctx->response);
        atomic_store_explicit(&ctx->prompt_pending, false,
                              memory_order_release);
        voice_error(ctx, "发送文字提醒", err);
        voice_close_audio(ctx);
        if (ctx->transport_connected) {
            voice_status(ctx, MOSAICO_VOICE_STATUS_READY, "请重试");
        }
        return err;
    }

    atomic_store_explicit(&ctx->prompt_pending, false, memory_order_release);
    voice_status(ctx, MOSAICO_VOICE_STATUS_USER_TEXT, ctx->prompt);
    voice_status(ctx, MOSAICO_VOICE_STATUS_PROCESSING, "思考中");
    ESP_LOGI(TAG, "text prompt submitted bytes=%u",
             (unsigned)strlen(ctx->prompt));
    return ESP_OK;
}

esp_err_t voice_begin_turn(voice_context_t *ctx)
{
    const uint32_t turn_barge_snapshot = mosaico_voice_turn_pending_snapshot(ctx->turns);
    if (voice_barge_requested(ctx)) {
        return ESP_ERR_NOT_FINISHED;
    }
    if (!ctx->turn_pending || !ctx->transport_connected || !mosaico_voice_transport_exists(ctx->transport)) {
        return ESP_ERR_INVALID_STATE;
    }
    bool local_wake = ctx->pending_local_wake;

    /* A wake conversation owns one server realtime lease for the complete
     * audio-session generation. Handle a delayed duplicate before any capture
     * boundary validation, downlink invalidation, abort, channel open, codec
     * reset, or listen/start side effect. Continuous upload already contains
     * its speech and the server remains the only turn-boundary owner. */
    if (local_wake && ctx->realtime_session_active) {
        ctx->pending_local_wake = false;
        ctx->turn_pending = false;
        ctx->realtime_idle_deadline_us = 0;
        ESP_LOGI(TAG, "realtime listen lease already active; reused session");
        return ESP_OK;
    }

    /* I2S DMA and a capture read may contain audio from before key-down or
     * speaker mute. Wait for the conservative future boundary instead of
     * letting unsigned sequence arithmetic wrap into contaminated PCM. */
    uint32_t now_seq = mosaico_voice_pcm_cursor(ctx->pcm);
    uint32_t required_start_seq = ctx->pending_start_seq;
    int32_t echo_from_now = (int32_t)(ctx->echo_floor_seq - now_seq);
    if (ctx->echo_floor_valid &&
            (int32_t)(ctx->echo_floor_seq - required_start_seq) > 0 &&
            echo_from_now <= (int32_t)MOSAICO_VOICE_ECHO_GUARD_SAMPLES &&
            echo_from_now >= -(int32_t)mosaico_voice_pcm_capacity(ctx->pcm)) {
        required_start_seq = ctx->echo_floor_seq;
    }
    if ((int32_t)(now_seq - required_start_seq) < 0) {
        int64_t boundary_deadline_us = ctx->pending_start_time_us + VOICE_BOUNDARY_WAIT_US;
        return ctx->pending_start_time_us > 0 &&
               esp_timer_get_time() >= boundary_deadline_us
                ? ESP_ERR_TIMEOUT : ESP_ERR_NOT_FINISHED;
    }

    /* A release can precede a later consent/echo floor when capture was
     * backlogged or a very short press interrupted playback. That interval is
     * empty, not a uint32_t-sized recording. Fail closed before opening the
     * channel so no stale ring data can be encoded. */
    if (!ctx->ptt_pressed &&
            (int32_t)(ctx->pending_stop_seq - required_start_seq) <= 0) {
        ESP_LOGI(TAG, "discarding PTT interval before safe capture boundary");
        return ESP_ERR_INVALID_SIZE;
    }

    if ((ctx->speaking || ctx->awaiting_response) && ctx->audio_open) {
        voice_invalidate_downlink(ctx);
        esp_err_t abort_err = mosaico_voice_transport_abort_response(ctx->transport);
        if (abort_err != ESP_OK) {
            ESP_LOGW(TAG, "abort previous response: %s", esp_err_to_name(abort_err));
        }
    }
    ctx->speaking = false;
    ctx->awaiting_response = false;
    mosaico_voice_response_begin_input(ctx->response,
            MOSAICO_RESPONSE_INPUT_TURN, 0);
    voice_invalidate_downlink(ctx);

    if (!ctx->audio_open) {
        esp_err_t err = voice_open_audio(ctx);
        if (err != ESP_OK) {
            if (!ctx->turn_pending ||
                    mosaico_voice_turn_pending_snapshot(ctx->turns) != turn_barge_snapshot ||
                    voice_barge_requested(ctx) ||
                    mosaico_voice_turn_cancel_requested(ctx->turns) ||
                    atomic_load_explicit(&ctx->requested_shutdown,
                                         memory_order_acquire) ||
                    !ctx->network_online ||
                    !atomic_load_explicit(&ctx->requested_online,
                                          memory_order_acquire)) {
                return ESP_ERR_NOT_FINISHED;
            }
            return err;
        }
        if (ctx->shutdown_requested || !ctx->network_online || !ctx->turn_pending ||
                !ctx->transport_connected || !mosaico_voice_transport_exists(ctx->transport) ||
                mosaico_voice_turn_pending_snapshot(ctx->turns) != turn_barge_snapshot ||
                voice_barge_requested(ctx)) {
            return ESP_ERR_NOT_FINISHED;
        }
    }

    int32_t stop_age = (int32_t)(now_seq - ctx->pending_stop_seq);
    if (!ctx->ptt_pressed && stop_age > 0 && (uint32_t)stop_age > mosaico_voice_pcm_capacity(ctx->pcm)) {
        return ESP_ERR_TIMEOUT;
    }

    if (mosaico_voice_turn_pending_snapshot(ctx->turns) != turn_barge_snapshot ||
            voice_barge_requested(ctx)) {
        return ESP_ERR_NOT_FINISHED;
    }
    const bool realtime_requested =
            CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE && local_wake;
    bool callback_admission_published = false;
    esp_err_t err = mosaico_voice_codec_reset_encoder(ctx->codec);
    /* WakeNet stays local-only: the consent boundary starts capture after the
     * phrase, so the server never hears it. A wake-originated turn starts one
     * realtime server lease; key/touch push-to-talk remains discrete MANUAL. */
    if (err == ESP_OK) {
        /* Reset before callback admission: the start-listening send may dispatch
         * USER_TEXT/TTS synchronously from another task. */
        mosaico_voice_realtime_reset(ctx->realtime);
        /* Publish callback admission before the listen/start send. A fast
         * server response may be dispatched from another task before the send
         * call returns; it must already belong to this exact lease. */
        portENTER_CRITICAL(&s_turn_lock);
        mosaico_voice_realtime_prepare_listen_locked(ctx->realtime, realtime_requested);
        portEXIT_CRITICAL(&s_turn_lock);
        callback_admission_published = true;
        err = mosaico_voice_transport_start_listening(
                ctx->transport, realtime_requested);
    }
    if (err != ESP_OK) {
        if (callback_admission_published) {
            portENTER_CRITICAL(&s_turn_lock);
            mosaico_voice_realtime_rollback_listen_locked(ctx->realtime);
            portEXIT_CRITICAL(&s_turn_lock);
        }
        return err;
    }

    /* pending_start_seq is the physical key-down consent boundary captured by
     * mosaico_voice_ptt_arm(); never upload ambient audio from before it. */
    ctx->tx_read_seq = required_start_seq;
    ctx->echo_floor_valid = false;
    if (now_seq - ctx->tx_read_seq > mosaico_voice_pcm_capacity(ctx->pcm)) {
        ctx->tx_read_seq = now_seq - mosaico_voice_pcm_capacity(ctx->pcm);
    }
    ctx->tx_press_seq = ctx->pending_start_seq;
    ctx->tx_local_wake = local_wake;
    ctx->audio_session_local_wake = local_wake;
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_turn_promote_pending(ctx->turns);
    portEXIT_CRITICAL(&s_turn_lock);
    ctx->pending_local_wake = false;
    ctx->tx_active = true;
    ctx->tx_stop_pending = !ctx->ptt_pressed;
    mosaico_voice_uplink_reset(ctx->uplink, true);
    ctx->realtime_session_active = realtime_requested;
    ctx->realtime_end_seq_published = false;
    ctx->realtime_stream_active = false;
    ctx->realtime_read_seq = 0;
    ctx->realtime_idle_deadline_us = 0;
    ctx->realtime_barge_releases = 0;
    if (ctx->realtime_session_active) {
        /* Bind the unreleased producer slot to this lease independently of
         * tx_active. A fast server receipt can promote the continuous stream
         * before the board publishes STOP, but the hard limit must still be
         * able to identify and retire only this initial capture. */
        portENTER_CRITICAL(&s_turn_lock);
        mosaico_voice_turn_bind_realtime_initial(ctx->turns);
        portEXIT_CRITICAL(&s_turn_lock);
        ctx->realtime_hard_deadline_us =
                esp_timer_get_time() + VOICE_REALTIME_HARD_US;
    } else {
        ctx->realtime_hard_deadline_us = 0;
    }
    ctx->tx_release_seq = ctx->tx_stop_pending ? ctx->pending_stop_seq : 0;
    ctx->tx_release_deadline_us = ctx->tx_stop_pending
            ? esp_timer_get_time() + VOICE_POSTROLL_TIMEOUT_US : 0;
    int64_t start_time_us = ctx->pending_start_time_us > 0
            ? ctx->pending_start_time_us : esp_timer_get_time();
    ctx->tx_deadline_us = ctx->realtime_session_active ? 0 :
            start_time_us +
            (int64_t)CONFIG_MOSAICO_VOICE_MAX_PTT_SECONDS * 1000LL * 1000LL;
    mosaico_voice_uplink_start(ctx->uplink, esp_timer_get_time());
    ctx->turn_pending = false;
    voice_forget_pending_claim(ctx);
    voice_status(ctx, MOSAICO_VOICE_STATUS_LISTENING, "聆听中");
    ESP_LOGI(TAG, "%s uplink started mode=%s seq=%" PRIu32
             " stack_hwm=%uB",
             local_wake ? "wake" : "PTT",
             ctx->realtime_session_active ? "realtime" : "manual",
             ctx->tx_read_seq,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return ESP_OK;
}

static void voice_finish_uplink(voice_context_t *ctx)
{
    const mosaico_voice_uplink_stats_t uplink_stats = mosaico_voice_uplink_stats(ctx->uplink, false);
    if (ctx->realtime_session_active) {
        /* The local endpoint only ends the initial capture ownership. Server
         * realtime VAD owns all utterance boundaries, so preserve the partial
         * frame and keep the post-AEC stream/encoder clock continuous. */
        voice_promote_realtime_stream(ctx);
        return;
    }

    uint32_t captured_samples = ctx->tx_read_seq - ctx->tx_press_seq;
    bool local_wake = ctx->tx_local_wake;
    uint32_t rx_epoch = atomic_load_explicit(&ctx->downlink_control.rx_epoch, memory_order_acquire);
    atomic_store_explicit(&ctx->downlink_control.rx_stage_epoch_plus_one,
                          mosaico_voice_downlink_stage_token(rx_epoch),
                          memory_order_release);
    esp_err_t err = mosaico_voice_transport_stop_listening(ctx->transport);
    if (err != ESP_OK) {
        voice_fail_uplink_session(ctx, "停止聆听", err);
        return;
    }
    ctx->tx_local_wake = false;
    ctx->tx_active = false;
    voice_forget_tx_claim(ctx);
    ctx->tx_stop_pending = false;
    ctx->tx_deadline_us = 0;
    ctx->tx_release_deadline_us = 0;
    mosaico_voice_uplink_stop_manual(ctx->uplink);
    ESP_LOGI(TAG, "%s uplink stopped captured_samples=%" PRIu32
             " frames=%" PRIu32 "/%" PRIu32 " dropped=%" PRIu32
             " stack_hwm=%uB",
             local_wake ? "wake" : "PTT", captured_samples,
             uplink_stats.sent, uplink_stats.attempts, uplink_stats.drops,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    int64_t response_started_us = esp_timer_get_time();
    ctx->awaiting_response = true;
    mosaico_voice_response_await_reply(ctx->response, response_started_us, true);
    atomic_store_explicit(&ctx->mcp_activity_signal, false,
                          memory_order_release);
    atomic_store_explicit(&ctx->mcp_activity_audio_generation, 0,
                          memory_order_relaxed);
    voice_status(ctx, MOSAICO_VOICE_STATUS_PROCESSING, "思考中");
}

void voice_pump_uplink(voice_context_t *ctx)
{
    if (!ctx->tx_active) return;
    mosaico_voice_uplink_capture_t capture = {
        .read_seq = ctx->tx_read_seq, .release_seq = ctx->tx_release_seq,
        .duration_deadline_us = ctx->tx_deadline_us,
        .release_deadline_us = ctx->tx_release_deadline_us,
        .stop_pending = ctx->tx_stop_pending,
        .realtime = ctx->realtime_session_active,
    };
    mosaico_voice_uplink_result_t result = mosaico_voice_uplink_step(ctx->uplink, &capture);
    ctx->tx_read_seq = capture.read_seq;
    ctx->tx_release_seq = capture.release_seq;
    ctx->tx_release_deadline_us = capture.release_deadline_us;
    ctx->tx_stop_pending = capture.stop_pending;
    if (result.duration_limited) ctx->ptt_pressed = false;
    if (result.action == MOSAICO_UPLINK_FAILED) {
        voice_fail_uplink_session(ctx, result.stage, result.error);
    } else if (result.action == MOSAICO_UPLINK_FINISHED) {
        voice_finish_uplink(ctx);
    }
}

bool voice_claim_manual_close(voice_context_t *ctx,
                              bool allow_orphan_cleanup,
                              bool publish_failed_session_end)
{
    bool tts_quiet = false;
    if (ctx->protocol_queue == NULL ||
            !mosaico_voice_tts_begin_fence(ctx->tts, &tts_quiet)) {
        return false;
    }

    bool claimed = false;
    bool discard_orphan = false;
    portENTER_CRITICAL(&s_turn_lock);
    const bool callbacks_idle = mosaico_voice_realtime_inflight(ctx->realtime) == 0;
    const bool control_quiet =
            tts_quiet &&
            uxQueueMessagesWaiting(ctx->protocol_queue) == 0 &&
            atomic_load_explicit(&ctx->downlink_control.pending_tts_generation,
                                 memory_order_acquire) == 0;
    const bool rx_quiet = mosaico_voice_downlink_outstanding(ctx->downlink) == 0 &&
            !mosaico_voice_downlink_inflight(ctx->downlink);
    const bool session_open = ctx->audio_open &&
            !ctx->realtime_session_active &&
            atomic_load_explicit(&ctx->current_audio_session_generation,
                                 memory_order_acquire) != 0 &&
            !mosaico_voice_realtime_closing(ctx->realtime);
    if (session_open && callbacks_idle && control_quiet &&
            (rx_quiet || allow_orphan_cleanup) &&
            !voice_turn_boundary_waiting_locked(ctx)) {
        /* Publish while holding the same lock used by callback admission. A
         * callback that completed before this claim is visible in the queues;
         * one arriving afterward observes closing and is rejected. */
        mosaico_voice_realtime_close_admission_locked(ctx->realtime);
        mosaico_voice_realtime_deactivate_locked(ctx->realtime);
        voice_publish_failed_session_end_locked(
                ctx, publish_failed_session_end &&
                     ctx->audio_session_local_wake);
        discard_orphan = !rx_quiet;
        claimed = true;
    }
    portEXIT_CRITICAL(&s_turn_lock);
    mosaico_voice_tts_end_fence(ctx->tts);

    if (claimed && discard_orphan) {
        voice_invalidate_downlink(ctx);
        mosaico_voice_downlink_discard(ctx->downlink);
        mosaico_voice_downlink_wake(ctx->downlink);
    }
    return claimed;
}

#endif
