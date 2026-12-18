/**
 * The voice owner's realtime lease.
 *
 * A wake-originated turn holds one REALTIME audio generation for the whole
 * hands-free conversation. The initial capture hands its encoder cursor to
 * the continuous pump (voice_promote_realtime_stream()), which keeps the
 * 60 ms media clock and sends zeros whenever the realtime owner's guard
 * holds the media (voice_pump_realtime()). The owner applies the local
 * barge and follow-up admissions and expiries the realtime owner
 * publishes, and ends the lease at its idle or hard deadline, on a
 * protocol rejection or when the transport goes away, always through the
 * close claim that callback admission respects.
 */
#include "mosaico_voice_owner.h"

#include <inttypes.h>
#include <stdatomic.h>

#include "esp_log.h"
#include "esp_timer.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

static const char *TAG = "mosaico_voice";

void voice_promote_realtime_stream(voice_context_t *ctx)
{
    const mosaico_voice_uplink_stats_t uplink_stats = mosaico_voice_uplink_stats(ctx->uplink, false);
    if (!ctx->realtime_session_active || ctx->realtime_stream_active) {
        return;
    }

    const uint32_t captured_samples = ctx->tx_read_seq - ctx->tx_press_seq;
    ctx->realtime_read_seq = ctx->tx_read_seq;
    mosaico_voice_uplink_promote(ctx->uplink);
    ctx->realtime_stream_active = true;
    ctx->tx_local_wake = false;
    ctx->tx_active = false;
    voice_forget_tx_claim(ctx);
    ctx->tx_stop_pending = false;
    ctx->tx_deadline_us = 0;
    ctx->tx_release_deadline_us = 0;
    mosaico_voice_uplink_stop_manual(ctx->uplink);

    uint32_t rx_epoch = atomic_load_explicit(&ctx->downlink_control.rx_epoch,
                                             memory_order_acquire);
    atomic_store_explicit(&ctx->downlink_control.rx_stage_epoch_plus_one,
                          mosaico_voice_downlink_stage_token(rx_epoch),
                          memory_order_release);
    const int64_t now = esp_timer_get_time();
    ctx->awaiting_response = true;
    mosaico_voice_response_await_reply(ctx->response, now, false);
    atomic_store_explicit(&ctx->mcp_activity_signal, false,
                          memory_order_release);
    atomic_store_explicit(&ctx->mcp_activity_audio_generation, 0,
                          memory_order_relaxed);
    ctx->realtime_idle_deadline_us = 0;
    ESP_LOGI(TAG, "wake uplink entered continuous realtime stream "
             "captured_samples=%" PRIu32 " frames=%" PRIu32 "/%" PRIu32
             " dropped=%" PRIu32,
             captured_samples, uplink_stats.sent, uplink_stats.attempts,
             uplink_stats.drops);
    voice_status(ctx, MOSAICO_VOICE_STATUS_PROCESSING, "思考中");
}

void voice_finish_realtime_session(voice_context_t *ctx,
                                   const char *reason,
                                   bool send_stop)
{
    const mosaico_voice_uplink_stats_t uplink_stats = mosaico_voice_uplink_stats(ctx->uplink, true);
    const uint32_t attempts = uplink_stats.attempts;
    const uint32_t sent = uplink_stats.sent;
    const uint32_t drops = uplink_stats.drops;
    const uint32_t guarded = uplink_stats.guarded;
    const uint32_t barge_releases = ctx->realtime_barge_releases;
    /* Freeze the media pump before the control boundary. close_audio() then
     * clears the callback generation before it closes the UDP/audio channel. */
    ctx->realtime_stream_active = false;
    if (send_stop && mosaico_voice_transport_exists(ctx->transport) && ctx->audio_open) {
        esp_err_t err = mosaico_voice_transport_stop_listening(ctx->transport);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "stop realtime listening: %s",
                     esp_err_to_name(err));
        }
    }
    ESP_LOGI(TAG, "realtime session ended reason=%s frames=%" PRIu32
             "/%" PRIu32 " dropped=%" PRIu32 " guarded=%" PRIu32
             " barges=%" PRIu32,
             reason, sent, attempts, drops, guarded, barge_releases);
    /* Do not clear the producer queue here. A physical press or a new wake can
     * race the timeout after the owner reconciled mailboxes; that boundary
     * belongs to the next audio generation and must survive this close. */
    voice_close_audio(ctx);
    if (ctx->transport_connected) {
        voice_status(ctx, MOSAICO_VOICE_STATUS_READY, "按住即可说话");
    }
}

bool voice_realtime_timeout_downlink_idle(voice_context_t *ctx,
                                          int64_t now,
                                          int64_t deadline,
                                          bool wait_for_control_lead,
                                          bool allow_response_tail_retirement)
{
    bool idle = mosaico_voice_downlink_idle(ctx->downlink);
    uint32_t outstanding = mosaico_voice_downlink_outstanding(ctx->downlink);
    uint32_t epoch = atomic_load_explicit(&ctx->downlink_control.rx_epoch,
                                          memory_order_acquire);
    bool stage_armed = atomic_load_explicit(
            &ctx->downlink_control.rx_stage_epoch_plus_one, memory_order_acquire) ==
            mosaico_voice_downlink_stage_token(epoch);
    if (idle && outstanding == 0 &&
            (!wait_for_control_lead || !stage_armed ||
             now >= deadline + VOICE_RX_CONTROL_LEAD_GRACE_US)) {
        return true;
    }
    uint32_t accepted = atomic_load_explicit(
            &ctx->downlink_control.accepted_tts_generation, memory_order_acquire);
    if ((!allow_response_tail_retirement && accepted != 0) ||
            atomic_load_explicit(&ctx->downlink_control.pending_tts_generation,
                                 memory_order_acquire) != 0) {
        return false;
    }
    if (!stage_armed && outstanding == 0 && accepted == 0 &&
            now < deadline + VOICE_RX_CONTROL_LEAD_GRACE_US) {
        /* A feeder-held slot from the retired epoch owns the final reference.
         * It will release asynchronously after the wake; do not churn epochs
         * while waiting for that bounded handoff. */
        mosaico_voice_downlink_wake(ctx->downlink);
        return false;
    }
    /* UDP audio may lead MQTT START. Give that control edge one bounded grace
     * period. Do not invalidate or drain here while callback admission is
     * still open: a legitimate START waiting on the wire mutex could publish
     * a new generation immediately afterward. The close claim performs the
     * orphan cleanup only after it atomically publishes `closing`. */
    return now >= deadline + VOICE_RX_CONTROL_LEAD_GRACE_US;
}

bool voice_claim_realtime_close(voice_context_t *ctx,
                                bool require_quiet_callbacks,
                                bool allow_orphan_cleanup,
                                bool retire_preclaim_turns,
                                bool force_response_retirement)
{
    bool tts_quiet = false;
    if (require_quiet_callbacks &&
            (ctx->protocol_queue == NULL ||
             !mosaico_voice_tts_begin_fence(ctx->tts, &tts_quiet))) {
        return false;
    }

    bool claimed = false;
    bool discard_orphan = false;
    portENTER_CRITICAL(&s_turn_lock);
    bool current_initial_capture = retire_preclaim_turns &&
            mosaico_voice_turn_realtime_initial_capture(ctx->turns);
    bool turn_waiting = voice_turn_boundary_waiting_locked(ctx);
    if (retire_preclaim_turns) {
        /* The current unreleased WakeNet slot and local suppression markers
         * belong to this expiring lease. Standard queued/replacement turns are
         * new consent boundaries and must block the hard close instead. */
        turn_waiting = mosaico_voice_turn_hard_close_waiting(
                ctx->turns, ctx->turn_pending);
    }
    bool callbacks_idle = mosaico_voice_realtime_inflight(ctx->realtime) == 0;
    bool control_quiet = !require_quiet_callbacks ||
            force_response_retirement ||
            (tts_quiet &&
             uxQueueMessagesWaiting(ctx->protocol_queue) == 0 &&
             atomic_load_explicit(&ctx->downlink_control.pending_tts_generation,
                                  memory_order_acquire) == 0 &&
             (retire_preclaim_turns ||
              atomic_load_explicit(&ctx->downlink_control.accepted_tts_generation,
                                   memory_order_acquire) == 0));
    bool rx_quiet = mosaico_voice_downlink_outstanding(ctx->downlink) == 0 &&
            !mosaico_voice_downlink_inflight(ctx->downlink);
    bool quiet_boundary = !require_quiet_callbacks ||
            (callbacks_idle && control_quiet &&
             (rx_quiet || allow_orphan_cleanup));
    bool lease_open = mosaico_voice_realtime_active(ctx->realtime) &&
            !mosaico_voice_realtime_closing(ctx->realtime);
    if (ctx->realtime_session_active &&
            (!require_quiet_callbacks ||
             (lease_open && quiet_boundary &&
              !turn_waiting &&
              (retire_preclaim_turns ||
               !mosaico_voice_realtime_activity_pending_locked(ctx->realtime))))) {
        /* With the turn lock held, automatic admission either happened before
         * this check (and blocks it) or will see closing and queue a fresh
         * generation. Callback leases cover the interval through queue
         * publication, and the wire mutex closes the START/STOP FIFO gap. */
        mosaico_voice_realtime_close_admission_locked(ctx->realtime);
        mosaico_voice_realtime_deactivate_locked(ctx->realtime);
        if (retire_preclaim_turns) {
            /* Retire only capture/suppression state owned by this lease. A
             * standard queued turn was rejected above and a turn published
             * after this claim sees closing and survives for the next session. */
            if (current_initial_capture) {
                mosaico_voice_turn_retire_realtime_initial(ctx->turns);
                ctx->turn_pending = false;
                ctx->pending_local_wake = false;
                ctx->ptt_pressed = false;
                ctx->tx_active = false;
            }
            /* Suppressed ARM/START state belongs to an automatic detector
             * triplet already admitted against this lease. Preserve it until
             * the matching START/STOP or DISARM consumes the marker; clearing
             * it here would let that delayed START create a fresh MANUAL slot
             * after the hard close. */
        }
        if (!ctx->realtime_end_seq_published) {
            atomic_fetch_add_explicit(&ctx->session_end_seq, 1u,
                                      memory_order_release);
            ctx->realtime_end_seq_published = true;
        }
        atomic_store_explicit(&ctx->requested_session_end, false,
                              memory_order_release);
        discard_orphan = require_quiet_callbacks && !rx_quiet;
        claimed = true;
    }
    portEXIT_CRITICAL(&s_turn_lock);

    if (claimed && discard_orphan) {
        /* Callback admission is closed and no admitted callback is in flight,
         * so no new-generation packet can appear behind this invalidation. */
        voice_invalidate_downlink(ctx);
    }
    if (require_quiet_callbacks) {
        mosaico_voice_tts_end_fence(ctx->tts);
    }
    if (claimed && discard_orphan) {
        mosaico_voice_downlink_discard(ctx->downlink);
        mosaico_voice_downlink_wake(ctx->downlink);
    }
    return claimed;
}

bool voice_end_realtime_session(voice_context_t *ctx,
                                const char *reason,
                                bool send_stop,
                                bool require_quiet_callbacks,
                                bool allow_orphan_cleanup,
                                bool retire_preclaim_turns,
                                bool force_response_retirement)
{
    if (!voice_claim_realtime_close(ctx, require_quiet_callbacks,
                                    allow_orphan_cleanup,
                                    retire_preclaim_turns,
                                    force_response_retirement)) {
        return false;
    }
    voice_finish_realtime_session(ctx, reason, send_stop);
    return true;
}

void voice_reconcile_realtime_barge(voice_context_t *ctx)
{
    const mosaico_voice_realtime_phase_t phase = {
        .stream_ready = ctx->realtime_session_active && ctx->realtime_stream_active && ctx->audio_open,
        .speaking = ctx->speaking, .awaiting_response = ctx->awaiting_response,
        .settling = mosaico_voice_response_view(ctx->response).settling,
    };
    mosaico_voice_realtime_begin_result_t result = mosaico_voice_realtime_consume_begin(
            ctx->realtime, phase, &ctx->realtime_read_seq);
    if (!result.admitted) return;
    const bool followup_request = result.followup;
    const uint32_t serial = result.request_id;
    const uint32_t requested_tts_generation = result.tts_generation;
    const uint32_t requested_guard_epoch = result.guard_epoch;
    const uint32_t requested_followup_token = result.followup_token;

    ctx->realtime_barge_releases++;
    if (followup_request) {
        /* Reuse the bounded local END/CANCEL path after admission. Cloud VAD
         * still owns the protocol turn boundary; no second listen/open occurs. */
        ctx->awaiting_response = true;
        mosaico_voice_response_begin_input(ctx->response,
                MOSAICO_RESPONSE_INPUT_FOLLOWUP, 0);
        ctx->realtime_idle_deadline_us = 0;
        atomic_store_explicit(&ctx->mcp_activity_signal, false,
                              memory_order_release);
        ESP_LOGI(TAG,
                 "realtime follow-up PCM admitted token=%" PRIu32
                 " request=%" PRIu32 " rewind=%" PRIu32,
                 requested_followup_token, serial, ctx->realtime_read_seq);
        return;
    }

    const bool stop_already_quiet =
            mosaico_voice_response_stop_seen(ctx->response, requested_tts_generation) &&
            voice_tts_wire_is_quiet(ctx);
    mosaico_voice_response_interrupt(ctx->response, requested_tts_generation,
            true, stop_already_quiet, true, esp_timer_get_time());
    /* Stop the exact old decoder generation without retiring the realtime
     * audio lease. Old UDP remains generation-tagged and is discarded when the
     * replacement START is accepted. */
    atomic_store_explicit(&ctx->downlink_control.accepted_tts_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->downlink_control.playback_ready_tts_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->downlink_control.rx_drain_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->downlink_control.rx_stage_epoch_plus_one, 0,
                          memory_order_release);
    mosaico_voice_downlink_set_prebuffering(ctx->downlink, false);
    mosaico_voice_downlink_wake(ctx->downlink);
    if (!stop_already_quiet && mosaico_voice_transport_exists(ctx->transport) && ctx->audio_open) {
        esp_err_t abort_err = mosaico_voice_transport_abort_response(ctx->transport);
        if (abort_err != ESP_OK) {
            ESP_LOGW(TAG, "abort response on realtime speech barge: %s",
                     esp_err_to_name(abort_err));
        }
    }
    ctx->speaking = false;
    ctx->awaiting_response = true;
    mosaico_voice_response_begin_input(ctx->response,
            MOSAICO_RESPONSE_INPUT_BARGE, 0);
    ctx->realtime_idle_deadline_us = 0;
    atomic_store_explicit(&ctx->mcp_activity_signal, false,
                          memory_order_release);
    ESP_LOGI(TAG,
             "realtime barge PCM admitted generation=%" PRIu32
             " guard=%" PRIu32 " rewind=%" PRIu32,
             requested_tts_generation, requested_guard_epoch,
             ctx->realtime_read_seq);
    voice_status(ctx, MOSAICO_VOICE_STATUS_PROCESSING, "思考中");
}

void voice_reconcile_realtime_barge_finish(voice_context_t *ctx)
{
    mosaico_voice_realtime_finish_result_t result = mosaico_voice_realtime_consume_finish(
            ctx->realtime, &ctx->realtime_read_seq);
    if (!result.applied) return;
    const voice_realtime_barge_finish_t action = result.action;
    const uint32_t request_id = result.request_id, release_seq = result.release_seq;

    /* BEGIN cleared the response timers while local endpointing owned the
     * utterance. END and CANCEL both return ownership to the cloud boundary;
     * without a fresh receipt deadline a cancelled detector could leave this
     * realtime lease in WAIT_RESPONSE until the conversation hard limit. */
    mosaico_voice_response_input_endpoint(ctx->response, esp_timer_get_time());
    if (action == VOICE_REALTIME_BARGE_FINISH_END) {
        ESP_LOGI(TAG,
                 "realtime barge endpoint request=%" PRIu32
                 " release=%" PRIu32,
                 request_id, release_seq);
    } else {
        ESP_LOGI(TAG, "realtime barge cancelled request=%" PRIu32,
                 request_id);
    }
}

void voice_reconcile_realtime_followup_expire(voice_context_t *ctx)
{
    const bool stream_ready = ctx->realtime_session_active && ctx->realtime_stream_active && ctx->audio_open;
    uint32_t token = mosaico_voice_realtime_consume_expire(
            ctx->realtime, stream_ready, &ctx->realtime_read_seq);
    if (token == 0) return;

    /* Drive the existing owner-only idle close immediately. Its close claim
     * retries while callbacks drain and still yields to a newer physical turn. */
    ctx->realtime_idle_deadline_us = esp_timer_get_time();
    ESP_LOGI(TAG, "realtime follow-up expired token=%" PRIu32, token);
}

void voice_reconcile_realtime_protocol_reject(voice_context_t *ctx)
{
    if (mosaico_voice_realtime_rejection_ready(ctx->realtime, ctx->realtime_session_active) == 0) return;

    /* The callback already closed media. Retry the generation-scoped lease
     * retirement until that callback and any earlier decoder reference drain. */
    if (voice_end_realtime_session(
                ctx, "unauthorized realtime transcript", true, true, true,
                true, true)) {
        mosaico_voice_realtime_rejection_retired(ctx->realtime);
        ESP_LOGW(TAG,
                 "retired realtime lease after unauthorized user transcript");
    }
}

void voice_pump_realtime(voice_context_t *ctx)
{
    if (!ctx->realtime_session_active || !ctx->realtime_stream_active) {
        return;
    }
    if (!ctx->audio_open || !mosaico_voice_transport_exists(ctx->transport) || !ctx->transport_connected) {
        (void)voice_end_realtime_session(
                ctx, "transport unavailable", false, false, false, false,
                false);
        return;
    }

    mosaico_voice_uplink_action_t prepared = mosaico_voice_uplink_prepare_realtime(
            ctx->uplink, &ctx->realtime_read_seq);
    if (prepared == MOSAICO_UPLINK_WAIT) return;
    if (prepared == MOSAICO_UPLINK_FAILED) {
        voice_error(ctx, "实时语音采样区间反转", ESP_ERR_INVALID_SIZE);
        (void)voice_end_realtime_session(ctx, "PCM sequence reversal", false,
                false, false, false, false);
        return;
    }

    mosaico_voice_realtime_guard_plan_t guard_plan;
    portENTER_CRITICAL(&s_turn_lock);
    guard_plan = mosaico_voice_realtime_plan_locked(ctx->realtime, ctx->realtime_read_seq, VOICE_FRAME_SAMPLES);
    portEXIT_CRITICAL(&s_turn_lock);
    mosaico_voice_uplink_result_t sent = mosaico_voice_uplink_send_realtime(
            ctx->uplink, ctx->realtime_read_seq, guard_plan.live_samples);
    if (sent.action == MOSAICO_UPLINK_FAILED) {
        voice_error(ctx, sent.stage, sent.error);
        (void)voice_end_realtime_session(ctx,
                sent.pressure_limit ? "sustained transient uplink failure" : "fatal uplink error",
                sent.pressure_limit, false, false, false, false);
        return;
    }
    if (sent.live_audio && ctx->awaiting_response && !ctx->speaking) {
        mosaico_voice_response_realtime_audio(ctx->response, esp_timer_get_time());
    }
    ctx->realtime_read_seq += VOICE_FRAME_SAMPLES;
    if (guard_plan.catch_up_after_send) {
        const uint32_t live_write_seq = mosaico_voice_pcm_cursor(ctx->pcm);
        portENTER_CRITICAL(&s_turn_lock);
        mosaico_voice_realtime_finish_frame_locked(
                ctx->realtime, &guard_plan, live_write_seq,
                &ctx->realtime_read_seq);
        portEXIT_CRITICAL(&s_turn_lock);
    }
    mosaico_voice_uplink_advance_realtime(ctx->uplink);
}

#endif
