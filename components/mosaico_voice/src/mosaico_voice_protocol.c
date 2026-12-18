/**
 * The voice owner's protocol mailboxes.
 *
 * The XiaoZhi SDK calls voice_audio_callback(), voice_chat_callback() and
 * voice_transport_callback() on its own tasks. They only copy: audio into
 * the downlink, TTS transitions onto the TTS wire, transcripts and errors
 * into the bounded protocol queue, MCP activity and transport, audio and
 * goodbye edges into their mailboxes. The owner reconciles those
 * mailboxes (voice_reconcile_protocol_mailboxes()), drains the protocol
 * queue (voice_drain_protocol()) and ends a session after a server goodbye
 * or a product end request once its reply has drained
 * (voice_finish_server_goodbye()).
 */
#include "mosaico_voice_owner.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

static const char *TAG = "mosaico_voice";

static uint32_t voice_next_control_seq(voice_context_t *ctx)
{
    /* TTS ordering uses zero as "no accepted START". Multiple callback tasks
     * can publish concurrently, so skip zero with a CAS rather than a racy
     * fetch/add repair after uint32 wrap. */
    uint32_t observed = atomic_load_explicit(&ctx->control_seq,
                                             memory_order_acquire);
    for (;;) {
        uint32_t next = observed + 1u;
        if (next == 0) next = 1u;
        if (atomic_compare_exchange_weak_explicit(
                    &ctx->control_seq, &observed, next,
                    memory_order_acq_rel, memory_order_acquire)) {
            return next;
        }
    }
}

/* Must be called with s_turn_lock held. The rejection is bound to one exact
 * audio generation and committed after all fail-closed snapshot changes. */

static void voice_reject_dropped_user_text(voice_context_t *ctx, const voice_protocol_event_t *event)
{
    if (event != NULL) mosaico_voice_realtime_reject_dropped_text(ctx->realtime,
            event->audio_generation, event->realtime_authorization_id, event->control_seq);
}

/* Callback-side one-shot claim. The owner creates authorization only after an
 * exact BEGIN admission; merely publishing the BEGIN mailbox never reaches
 * this snapshot. */

static bool voice_post_protocol(voice_context_t *ctx,
                                const voice_protocol_event_t *event)
{
    if (ctx == NULL || ctx->protocol_queue == NULL || event == NULL) {
        return false;
    }
    const bool posted = xQueueSend(ctx->protocol_queue, event, 0) == pdTRUE;
    if (!posted) {
        atomic_fetch_add_explicit(&ctx->protocol_dropped, 1, memory_order_relaxed);
    }
    voice_wake(ctx);
    return posted;
}

/* Normal audio-session closure and server callbacks share this short
 * admission lock. A callback admitted first holds a lease until its queue
 * publication is complete; a close claimed first publishes `closing` and
 * rejects the late callback. Realtime callbacks additionally refresh the
 * activity sequence used by idle close. */

void voice_audio_callback(const uint8_t *data, int len, void *arg)
{
    voice_context_t *ctx = arg;
    if (ctx == NULL || !voice_producer_enter(ctx)) {
        return;
    }
    uint32_t audio_generation = atomic_load_explicit(
            &ctx->current_audio_session_generation, memory_order_acquire);
    bool tracked = false;
    if (data == NULL || len <= 0 || len > (int)MOSAICO_VOICE_RX_PACKET_MAX ||
            audio_generation == 0 ||
            !mosaico_voice_realtime_callback_enter(ctx->realtime, false, &tracked)) {
        mosaico_voice_downlink_reject(ctx->downlink);
    } else {
        mosaico_voice_downlink_receive(ctx->downlink, data, (size_t)len,
                                       audio_generation);
        mosaico_voice_realtime_callback_leave(ctx->realtime, tracked);
    }
    voice_producer_exit(ctx);
}

void voice_chat_callback(esp_xiaozhi_chat_event_t event, void *event_data, void *arg)
{
    voice_context_t *ctx = arg;
    if (ctx == NULL || !voice_producer_enter(ctx)) {
        return;
    }
    voice_protocol_event_t out = {0};
    bool post = true;
    bool realtime_callback_tracked = false;

    switch (event) {
    case ESP_XIAOZHI_CHAT_EVENT_CHAT_TTS_STATE: {
        const esp_xiaozhi_chat_tts_state_t *tts = event_data;
        uint32_t audio_generation = atomic_load_explicit(
                &ctx->current_audio_session_generation, memory_order_acquire);
        if (tts == NULL || audio_generation == 0 ||
                tts->audio_session_generation != audio_generation) {
            post = false;
            break;
        }
        if (tts->state != ESP_XIAOZHI_CHAT_TTS_STATE_START &&
                tts->state != ESP_XIAOZHI_CHAT_TTS_STATE_STOP) {
            /* CHAT_TEXT is the canonical transcript event; sentence-start
             * carries the same assistant text on current XiaoZhi servers. */
            post = false;
            break;
        }
        if (!mosaico_voice_realtime_callback_enter(ctx->realtime, true, &realtime_callback_tracked)) {
            post = false;
            break;
        }
        uint32_t control_seq = voice_next_control_seq(ctx);
        if (tts->state == ESP_XIAOZHI_CHAT_TTS_STATE_START) {
            ESP_LOGI(TAG, "TTS start");
            mosaico_voice_tts_message_t message;
            bool protocol_blocked = false;
            if (!voice_tts_wire_start(ctx, audio_generation, control_seq,
                                      &message, &protocol_blocked) &&
                    !protocol_blocked &&
                    !mosaico_voice_realtime_closing(ctx->realtime) &&
                    audio_generation == atomic_load_explicit(
                            &ctx->current_audio_session_generation,
                            memory_order_acquire)) {
                mosaico_voice_tts_note_overflow(ctx->tts);
            }
            if (protocol_blocked) {
                ESP_LOGW(TAG,
                         "blocked TTS start by realtime admission fence");
            }
            mosaico_voice_downlink_wake(ctx->downlink);
            post = false;
        } else if (tts->state == ESP_XIAOZHI_CHAT_TTS_STATE_STOP) {
            ESP_LOGI(TAG, "TTS stop");
            mosaico_voice_tts_message_t message;
            if (!voice_tts_wire_stop(ctx, audio_generation, control_seq,
                                     &message) &&
                    !mosaico_voice_realtime_closing(ctx->realtime) &&
                    audio_generation == atomic_load_explicit(
                            &ctx->current_audio_session_generation,
                            memory_order_acquire)) {
                mosaico_voice_tts_note_overflow(ctx->tts);
            }
            mosaico_voice_downlink_wake(ctx->downlink);
            post = false;
        }
        break;
    }
    case ESP_XIAOZHI_CHAT_EVENT_CHAT_TEXT: {
        const esp_xiaozhi_chat_text_data_t *text = event_data;
        uint32_t audio_generation = atomic_load_explicit(
                &ctx->current_audio_session_generation, memory_order_acquire);
        if (text == NULL || text->text == NULL || audio_generation == 0 ||
                text->audio_session_generation != audio_generation) {
            post = false;
            break;
        }
        const bool user_text =
                text->role == ESP_XIAOZHI_CHAT_TEXT_ROLE_USER;
        if (!mosaico_voice_realtime_callback_enter(ctx->realtime, !user_text, &realtime_callback_tracked)) {
            post = false;
            break;
        }
        out.kind = user_text ?
                   VOICE_PROTO_USER_TEXT : VOICE_PROTO_ASSISTANT_TEXT;
        out.audio_generation = audio_generation;
        out.control_seq = voice_next_control_seq(ctx);
        if (out.kind == VOICE_PROTO_USER_TEXT) {
            if (!mosaico_voice_realtime_admit_text(ctx->realtime, audio_generation, out.control_seq,
                        &out.realtime_authorization_id,
                        &out.realtime_response_started_after_authorization)) {
                ESP_LOGW(TAG,
                         "rejected unauthorized realtime user transcript");
                post = false;
                break;
            }
            out.realtime_user_text_admitted = true;
        }
        ESP_LOGI(TAG, "%s transcript received",
                 text->role == ESP_XIAOZHI_CHAT_TEXT_ROLE_USER ? "user" : "assistant");
        snprintf(out.detail, sizeof(out.detail), "%s", text->text);
        break;
    }
    case ESP_XIAOZHI_CHAT_EVENT_CHAT_ERROR: {
        const esp_xiaozhi_chat_error_info_t *error = event_data;
        out.kind = VOICE_PROTO_ERROR;
        out.error = ESP_FAIL;
        if (error != NULL) {
            out.error = error->code;
            snprintf(out.detail, sizeof(out.detail), "%s", error->source != NULL ? error->source : "xiaozhi");
        }
        break;
    }
    case ESP_XIAOZHI_CHAT_EVENT_CHAT_MCP_ACTIVITY: {
        const esp_xiaozhi_chat_mcp_activity_t *activity = event_data;
        uint32_t audio_generation = atomic_load_explicit(
                &ctx->current_audio_session_generation, memory_order_acquire);
        if (activity != NULL && audio_generation != 0 &&
                activity->audio_session_generation == audio_generation) {
            if (!mosaico_voice_realtime_callback_enter(ctx->realtime, true, &realtime_callback_tracked)) {
                post = false;
                break;
            }
            atomic_store_explicit(&ctx->mcp_activity_audio_generation,
                                  audio_generation, memory_order_relaxed);
            atomic_store_explicit(&ctx->mcp_activity_signal,
                                  activity->active, memory_order_release);
            voice_wake(ctx);
        }
        post = false;
        break;
    }
    case ESP_XIAOZHI_CHAT_EVENT_CHAT_SYSTEM_CMD:
        out.kind = VOICE_PROTO_SYSTEM_IGNORED;
        snprintf(out.detail, sizeof(out.detail), "%s", event_data != NULL ? (const char *)event_data : "unknown");
        break;
    case ESP_XIAOZHI_CHAT_EVENT_CHAT_SPEECH_STARTED:
    case ESP_XIAOZHI_CHAT_EVENT_CHAT_SPEECH_STOPPED:
        post = false;
        break;
    case ESP_XIAOZHI_CHAT_EVENT_CHAT_EMOJI:
        if (ctx->config.media_event && event_data)
            ctx->config.media_event(false, event_data, strlen(event_data));
        post = false;
        break;
    case ESP_XIAOZHI_CHAT_EVENT_CHAT_JSON: {
        const esp_xiaozhi_chat_json_t *message = event_data;
        if (ctx->config.media_event && message && message->type && !strcmp(message->type, "notify"))
            ctx->config.media_event(true, message->json, message->length);
        post = false;
        break;
    }
    default:
        post = false;
        break;
    }

    if (post) {
        out.epoch = mosaico_voice_events_epoch(ctx->events);
        const bool posted = voice_post_protocol(ctx, &out);
        if (!posted && out.kind == VOICE_PROTO_USER_TEXT &&
                out.realtime_authorization_id != 0) {
            /* The one-shot authorization was consumed at callback ingress.
             * Without its owner event, a later START must not use it. */
            voice_reject_dropped_user_text(ctx, &out);
        }
    } else {
        voice_wake(ctx);
    }
    mosaico_voice_realtime_callback_leave(ctx->realtime, realtime_callback_tracked);
    voice_producer_exit(ctx);
}

void voice_transport_callback(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)base;
    voice_context_t *ctx = arg;
    if (ctx == NULL || !voice_producer_enter(ctx)) {
        return;
    }
    switch (event_id) {
    case ESP_XIAOZHI_CHAT_EVENT_CONNECTED:
        mosaico_voice_events_publish_transport(ctx->events,
                MOSAICO_VOICE_TRANSPORT_EVENT_CONNECTED);
        break;
    case ESP_XIAOZHI_CHAT_EVENT_DISCONNECTED:
        mosaico_voice_events_publish_transport(ctx->events,
                MOSAICO_VOICE_TRANSPORT_EVENT_DISCONNECTED);
        break;
    case ESP_XIAOZHI_CHAT_EVENT_AUDIO_CHANNEL_OPENED:
        mosaico_voice_events_publish_audio(ctx->events, MOSAICO_VOICE_AUDIO_EVENT_OPENED);
        break;
    case ESP_XIAOZHI_CHAT_EVENT_AUDIO_CHANNEL_CLOSED:
        mosaico_voice_events_publish_audio(ctx->events, MOSAICO_VOICE_AUDIO_EVENT_CLOSED);
        break;
    case ESP_XIAOZHI_CHAT_EVENT_SERVER_GOODBYE:
        if (event_data != NULL) {
            uint32_t audio_generation = 0;
            memcpy(&audio_generation, event_data, sizeof(audio_generation));
            mosaico_voice_events_publish_goodbye(ctx->events, audio_generation);
        } else {
            ESP_LOGW(TAG, "ignored server goodbye without audio-session generation");
        }
        break;
    default:
        break;
    }
    voice_wake(ctx);
    voice_producer_exit(ctx);
}

void voice_reconcile_protocol_mailboxes(voice_context_t *ctx)
{
    const mosaico_voice_events_transport_t transport =
            mosaico_voice_events_take_transport(ctx->events);
    if (transport.disconnected) {
        /* An unseen disconnect remains terminal even when CONNECTED has
         * already replaced the latest mailbox value. Retire the old session
         * before publishing any recovery state from this snapshot. */
        ctx->transport_connected = false;
        ctx->warm_open_requested = false;
        ctx->warm_open_in_progress = false;
        ctx->connect_deadline_us = 0;
        ctx->connected_since_us = 0;
        /* Retire the callback/admission lease at the same linearization point
         * used by timeout close. Leaving the atomics active would make the
         * first wake after reconnect look like a duplicate realtime ARM and
         * silently suppress it. voice_begin_turn() reopens admission for the
         * next exact audio generation. */
        portENTER_CRITICAL(&s_turn_lock);
        mosaico_voice_realtime_close_admission_locked(ctx->realtime);
        mosaico_voice_realtime_deactivate_locked(ctx->realtime);
        portEXIT_CRITICAL(&s_turn_lock);
        voice_cancel_pending_turn(ctx);
        voice_invalidate_downlink(ctx);
        voice_tts_wire_reset(ctx);
        /* Queued callbacks from the retired audio generation cannot
         * repopulate the cleared wire FIFO after this owner boundary. */
        atomic_store_explicit(&ctx->current_audio_session_generation, 0,
                              memory_order_release);
        atomic_store_explicit(&ctx->mcp_activity_signal, false,
                              memory_order_release);
        atomic_store_explicit(&ctx->mcp_activity_audio_generation, 0,
                              memory_order_relaxed);
        ctx->audio_open = false;
        atomic_store_explicit(&ctx->ready_for_ptt, false, memory_order_release);
        ctx->tx_active = false;
        ctx->tx_stop_pending = false;
        ctx->realtime_session_active = false;
        ctx->realtime_stream_active = false;
        ctx->realtime_read_seq = 0;
        ctx->realtime_idle_deadline_us = 0;
        ctx->realtime_hard_deadline_us = 0;
        ctx->realtime_barge_releases = 0;
        mosaico_voice_realtime_reset(ctx->realtime);
        /* Uplink accounting is generation-local and must not leak into a
         * turn after reconnect. */
        mosaico_voice_uplink_reset(ctx->uplink, false);
        ctx->tx_deadline_us = 0;
        ctx->tx_release_deadline_us = 0;
        ctx->awaiting_response = false;
        mosaico_voice_response_reset(ctx->response);
        ctx->speaking = false;
        ctx->warm_session_due_us = 0;
        ctx->server_goodbye_pending = false;
        ctx->server_goodbye_audio_generation = 0;

        /* The latest transport mailbox can already contain CONNECTED. Publish
         * the unseen disconnect as a terminal board boundary first so stale
         * conversation ownership is cancelled before any recovery READY. */
        if (ctx->network_online &&
                atomic_load_explicit(&ctx->requested_online,
                                     memory_order_acquire)) {
            voice_status_force(ctx, MOSAICO_VOICE_STATUS_CONNECTING,
                               "重新连接 AI 小智");
        } else {
            voice_status_force(ctx, MOSAICO_VOICE_STATUS_OFFLINE, NULL);
        }
    }

    /* A board status callback above may block while another transport event
     * arrives. Keep that newer terminal edge pending for the next pass; this
     * snapshot must not restore READY after it has been superseded. */
    if (!mosaico_voice_events_transport_current(ctx->events, &transport)) {
        return;
    }
    if (transport.event != MOSAICO_VOICE_TRANSPORT_EVENT_NONE) {
        const mosaico_voice_transport_event_t event = transport.event;
        if (event == MOSAICO_VOICE_TRANSPORT_EVENT_CONNECTED) {
            ctx->transport_connected = true;
            mosaico_voice_provision_transport_connected();
            /* Flag only. voice_open_audio() re-enters this drain and can
             * voice_disconnect() the chat object being drained here, so the
             * open itself stays at the owner loop's single call site. */
            ctx->warm_open_requested = !ctx->warm_open_failed;
            voice_publish_admission(ctx);
            ctx->connect_deadline_us = 0;
            ctx->connected_since_us = esp_timer_get_time();
            ESP_LOGI(TAG, "XiaoZhi transport connected");
            mosaico_voice_binding_publish(MOSAICO_VOICE_BINDING_READY, NULL, NULL);
            /* CONNECTED is also the board's fail-closed WakeNet recovery edge.
             * Queue a one-shot forced READY, but do not expose it through an
             * arm, post-TTS settle, abort barrier, or active session. */
            ctx->recovery_ready_pending = true;
            voice_publish_recovery_ready(ctx);
        } else if (event == MOSAICO_VOICE_TRANSPORT_EVENT_DISCONNECTED) {
            ctx->warm_open_requested = false;
            /* esp_xiaozhi's selected transport owns transient reconnects.
             * Keep the chat object alive, invalidate every session-scoped
             * boundary, and wait for its next CONNECTED event. Destroying the
             * object here races the transport's own reconnect worker and was
             * observed as duplicate reconnect churn on the device. */
            ctx->transport_connected = false;
            atomic_store_explicit(&ctx->ready_for_ptt, false, memory_order_release);
            ctx->connect_deadline_us = 0;
            ctx->connected_since_us = 0;
            voice_tts_wire_reset(ctx);
            ESP_LOGW(TAG, "XiaoZhi transport disconnected; waiting for transport reconnect");
            if (ctx->network_online) {
                voice_status(ctx, MOSAICO_VOICE_STATUS_CONNECTING, "重新连接 AI 小智");
            } else {
                voice_status(ctx, MOSAICO_VOICE_STATUS_OFFLINE, NULL);
            }
        }
    }

    const mosaico_voice_audio_event_t audio_event =
            mosaico_voice_events_take_audio(ctx->events, ctx->transport_connected);
    if (audio_event == MOSAICO_VOICE_AUDIO_EVENT_CLOSED && !ctx->tx_active &&
            !ctx->turn_pending && !ctx->awaiting_response && !ctx->speaking) {
        /* Synchronous owner calls publish audio_open. An old CLOSED
         * acknowledgement must never overwrite a newer successful open. */
        voice_publish_admission(ctx);
    }

    mosaico_voice_events_goodbye_t goodbye;
    if (mosaico_voice_events_take_goodbye(ctx->events,
                ctx->transport_connected && ctx->audio_open,
                atomic_load_explicit(&ctx->current_audio_session_generation,
                                     memory_order_acquire), &goodbye)) {
        /* Keep the accepted identity until ordered TTS and queued audio have
         * drained. A newer audio generation can never inherit this goodbye. */
        ctx->server_goodbye_pending = true;
        ctx->server_goodbye_epoch = goodbye.epoch;
        ctx->server_goodbye_audio_generation = goodbye.audio_generation;
        ctx->server_goodbye_drain_deadline_us = esp_timer_get_time();
    }
}

void voice_reconcile_mcp_activity(voice_context_t *ctx, int64_t now)
{
    bool signaled_active = atomic_load_explicit(&ctx->mcp_activity_signal,
                                                memory_order_acquire);
    uint32_t signaled_generation = atomic_load_explicit(
            &ctx->mcp_activity_audio_generation, memory_order_relaxed);
    uint32_t current_generation = atomic_load_explicit(
            &ctx->current_audio_session_generation, memory_order_acquire);
    bool signal_is_current = current_generation != 0 &&
                             signaled_generation == current_generation;

    mosaico_voice_response_tool_t result = mosaico_voice_response_tool_activity(
            ctx->response, signaled_active && signal_is_current,
            ctx->awaiting_response, now);
    if (result == MOSAICO_RESPONSE_TOOL_STARTED) {
        ESP_LOGI(TAG, "MCP tool activity started generation=%" PRIu32,
                 current_generation);
    } else if (result == MOSAICO_RESPONSE_TOOL_FINISHED) {
        ESP_LOGI(TAG, "MCP tool activity completed; awaiting final response");
    }
}

static bool voice_control_seq_after(uint32_t lhs, uint32_t rhs)
{
    return (int32_t)(lhs - rhs) > 0;
}

static bool voice_consume_realtime_user_text_authorization(
        voice_context_t *ctx, const voice_protocol_event_t *event)
{
    if (!ctx->realtime_session_active) return true;
    if (!event->realtime_user_text_admitted) return false;
    if (event->realtime_authorization_id == 0) return false;

    return mosaico_voice_realtime_consume_text(ctx->realtime, event->audio_generation,
            event->realtime_authorization_id, event->control_seq);
}

static void voice_handle_protocol(voice_context_t *ctx, const voice_protocol_event_t *event)
{
    switch (event->kind) {
    case VOICE_PROTO_USER_TEXT:
        if (!voice_consume_realtime_user_text_authorization(ctx, event)) {
            /* Do not promote, clear a timer, extend a deadline, or publish text
             * until the exact callback-side claim reaches its owner. */
            ESP_LOGW(TAG,
                     "ignored unadmitted realtime user transcript request=%" PRIu32,
                     event->realtime_authorization_id);
            mosaico_voice_realtime_reject(ctx->realtime, event->audio_generation);
            break;
        }
        /* 服务器已听到并转写了这轮语音；剩余等待交还 15 秒回答封顶。 */
        if (ctx->realtime_session_active && ctx->tx_active) {
            /* Server VAD can finish before the conservative local endpoint.
             * Promote first, then clear the receipt timer below; otherwise a
             * later local STOP would incorrectly restart the 6 s STT timer. */
            voice_promote_realtime_stream(ctx);
        }
        mosaico_voice_response_receipt_finished(ctx->response);
        if (ctx->realtime_session_active) {
            ctx->realtime_idle_deadline_us = 0;
            /* TTS and transcript callbacks have one wire-order sequence even
             * though they use separate bounded queues. A user transcript that
             * predates the accepted START belongs to that response. A later
             * transcript is server-confirmed barge/follow-up speech and must
             * keep the replacement response bounded even if old TTS is still
             * draining or was processed first by this owner pass. */
            bool predates_current_response =
                    event->realtime_response_started_after_authorization ||
                    (ctx->accepted_tts_start_control_seq != 0 &&
                     !voice_control_seq_after(
                             event->control_seq,
                             ctx->accepted_tts_start_control_seq));
            if (!predates_current_response) {
                const int64_t now = esp_timer_get_time();
                ctx->awaiting_response = true;
                mosaico_voice_response_user_reply(ctx->response, now);
                if (!ctx->speaking) {
                    voice_status(ctx, MOSAICO_VOICE_STATUS_PROCESSING, "思考中");
                } else {
                    ESP_LOGI(TAG, "server accepted realtime barge-in speech");
                }
            }
        }
        voice_status(ctx, MOSAICO_VOICE_STATUS_USER_TEXT, event->detail);
        break;
    case VOICE_PROTO_ASSISTANT_TEXT:
        mosaico_voice_response_assistant_text(ctx->response, ctx->speaking);
        voice_status(ctx, MOSAICO_VOICE_STATUS_ASSISTANT_TEXT, event->detail);
        break;
    case VOICE_PROTO_ERROR:
        voice_error(ctx, event->detail[0] != '\0' ? event->detail : "AI 小智", event->error);
        break;
    case VOICE_PROTO_SYSTEM_IGNORED:
        ESP_LOGW(TAG, "ignored untrusted server system command: %s", event->detail);
        break;
    }
}

void voice_drain_protocol(voice_context_t *ctx)
{
    voice_protocol_event_t event;
    for (unsigned count = 0; count < 4 &&
            xQueueReceive(ctx->protocol_queue, &event, 0) == pdTRUE; count++) {
        uint32_t current_audio_generation = atomic_load_explicit(
                &ctx->current_audio_session_generation, memory_order_acquire);
        if (event.epoch == mosaico_voice_events_epoch(ctx->events) &&
                (event.audio_generation == 0 ||
                 event.audio_generation == current_audio_generation)) {
            voice_handle_protocol(ctx, &event);
        }
    }
}

void voice_finish_server_goodbye(voice_context_t *ctx)
{
    /* A product-requested end ("退下" MCP tool) is authoritative regardless
     * of audio-session generation: it rides the same ordered shutdown as a
     * server goodbye so any farewell TTS finishes first. */
    const bool local_end = atomic_load_explicit(&ctx->requested_session_end,
                                                memory_order_acquire);
    if (!ctx->server_goodbye_pending && !local_end) {
        return;
    }
    if (ctx->server_goodbye_drain_deadline_us == 0) {
        ctx->server_goodbye_drain_deadline_us = esp_timer_get_time();
    }
    if (local_end && !ctx->audio_open && !ctx->tx_active &&
            !ctx->turn_pending && !ctx->speaking) {
        /* Nothing left to shut down (session already closed); publish the
         * end signal so the board conversation stops listening. A timeout may
         * already have published the same logical end while this request was
         * pending, so preserve the one-signal-per-session contract. */
        portENTER_CRITICAL(&s_turn_lock);
        bool replacement_waiting = voice_turn_boundary_waiting_locked(ctx);
        atomic_store_explicit(&ctx->requested_session_end, false,
                              memory_order_release);
        if (!replacement_waiting && !ctx->realtime_end_seq_published) {
            atomic_fetch_add_explicit(&ctx->session_end_seq, 1u,
                                      memory_order_release);
            ctx->realtime_end_seq_published = true;
        }
        portEXIT_CRITICAL(&s_turn_lock);
        if (replacement_waiting) {
            ctx->server_goodbye_drain_deadline_us = 0;
            ESP_LOGI(TAG, "closed-session end superseded by queued turn");
            return;
        }
        voice_status(ctx, MOSAICO_VOICE_STATUS_READY, "按住即可说话");
        return;
    }

    uint32_t current_epoch = mosaico_voice_events_epoch(ctx->events);
    uint32_t current_audio_generation = atomic_load_explicit(
            &ctx->current_audio_session_generation, memory_order_acquire);
    if (!local_end &&
            (!ctx->transport_connected || !ctx->audio_open ||
            ctx->server_goodbye_epoch != current_epoch ||
            ctx->server_goodbye_audio_generation == 0 ||
            ctx->server_goodbye_audio_generation != current_audio_generation)) {
        ctx->server_goodbye_pending = false;
        ctx->server_goodbye_audio_generation = 0;
        ctx->server_goodbye_drain_deadline_us = 0;
        return;
    }

    /* Do not tear down an upload or truncate the tail of a queued response.
     * The pending bit remains set and the owner retries after those ordered
     * boundaries settle. An awaiting response with no TTS is safe to finish:
     * server goodbye is authoritative that no answer will follow. */
    int64_t now = esp_timer_get_time();
    if (ctx->tx_active || ctx->turn_pending || ctx->ptt_pressed || ctx->speaking ||
            (local_end && ctx->awaiting_response) ||
            mosaico_voice_response_view(ctx->response).settling ||
            !voice_realtime_timeout_downlink_idle(
                    ctx, now, ctx->server_goodbye_drain_deadline_us, true,
                    false) ||
            mosaico_voice_turn_arm_pending(ctx->turns)) {
        return;
    }

    bool answer_missing = ctx->awaiting_response;
    if (ctx->realtime_session_active &&
            !voice_claim_realtime_close(ctx, true, true, false, false)) {
        /* A callback or automatic turn won the boundary. Keep the goodbye
         * pending and retry after its queue publication has been reconciled. */
        return;
    }
    if (!ctx->realtime_session_active &&
            !voice_claim_manual_close(ctx, true, false)) {
        /* A callback or a fresh turn crossed the goodbye boundary. Its queue
         * publication wins; keep the terminal request pending for the next
         * owner pass instead of erasing a valid final response. */
        return;
    }
    if (!ctx->realtime_session_active) {
        /* Linearize a MANUAL goodbye/end before publishing READY. An ARM that
         * was already queued supersedes a product request; an ARM arriving
         * after the close claim belongs to the next generation and may still
         * supersede the old conversation-end notification. In either case the
         * claimed old audio session must close; never leave `closing` latched
         * without completing teardown. */
        portENTER_CRITICAL(&s_turn_lock);
        bool replacement_waiting = voice_turn_boundary_waiting_locked(ctx);
        atomic_store_explicit(&ctx->requested_session_end, false,
                              memory_order_release);
        if (!replacement_waiting && !ctx->realtime_end_seq_published) {
            atomic_fetch_add_explicit(&ctx->session_end_seq, 1u,
                                      memory_order_release);
            ctx->realtime_end_seq_published = true;
        }
        portEXIT_CRITICAL(&s_turn_lock);
        if (replacement_waiting) {
            ESP_LOGI(TAG, "manual session end superseded by queued turn");
        }
    }
    ctx->server_goodbye_pending = false;
    ctx->server_goodbye_audio_generation = 0;
    ctx->server_goodbye_drain_deadline_us = 0;
    atomic_store_explicit(&ctx->requested_session_end, false,
                          memory_order_release);
    ESP_LOGI(TAG, "%s ended audio session; transport remains ready%s",
             local_end ? "product request" : "server goodbye",
             answer_missing ? " without an answer" : "");
    if (ctx->realtime_session_active) {
        voice_finish_realtime_session(
                ctx, local_end ? "product request" : "server goodbye",
                local_end);
        if (ctx->transport_connected && answer_missing) {
            voice_status(ctx, MOSAICO_VOICE_STATUS_READY,
                         "本轮未收到回答，请重试");
        }
        return;
    }
    /* Close the local UDP socket too. Clearing audio_open alone leaks the old
     * socket when the next hello creates a replacement. */
    voice_close_audio(ctx);
    voice_status(ctx, MOSAICO_VOICE_STATUS_READY,
                 answer_missing ? "本轮未收到回答，请重试" : "按住即可说话");
}

#endif
