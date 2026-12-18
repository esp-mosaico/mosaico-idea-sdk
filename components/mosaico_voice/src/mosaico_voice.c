/**
 * XiaoZhi voice owner: lifecycle, owner task and public API.
 *
 * One owner task (voice_owner_task()) serializes every esp_xiaozhi call:
 * each pass it reconciles the protocol, downlink and request mailboxes,
 * keeps the transport connected, opens the audio session and the turn a
 * physical or wake arm asked for, pumps the uplink and enforces the
 * response and session deadlines. Producers (the board, the capture task
 * and SDK callbacks) only publish through admission-counted calls and
 * mailboxes and wake the owner. The private owners
 * (mosaico_voice_<owner>.c) hold the storage, the wire and the fences;
 * this file also keeps the status, admission, connection and turn-request
 * helpers the rest of the owner shares. The audio session and uplink turn
 * are in mosaico_voice_session.c, the realtime lease in
 * mosaico_voice_realtime_session.c, the TTS flow in
 * mosaico_voice_tts_flow.c and the SDK callbacks and protocol mailboxes in
 * mosaico_voice_protocol.c; private/mosaico_voice_owner.h holds the context
 * they share.
 */
#include "mosaico_voice.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_xiaozhi_chat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/portmacro.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mosaico_voice_codec.h"
#include "mosaico_voice_downlink.h"
#include "mosaico_voice_provision.h"
#include "mosaico_voice_pcm.h"
#include "mosaico_voice_turn.h"
#include "mosaico_voice_tts.h"
#include "mosaico_voice_transport.h"
#include "mosaico_voice_events.h"
#include "mosaico_voice_response.h"
#include "mosaico_voice_uplink.h"
#include "mosaico_voice_realtime.h"
#include "mosaico_voice_owner.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

static const char *TAG = "mosaico_voice";

typedef enum {
    VOICE_LIFECYCLE_INACTIVE = 0,
    VOICE_LIFECYCLE_INITIALIZING,
    VOICE_LIFECYCLE_RUNNING,
    VOICE_LIFECYCLE_STOPPING,
} voice_lifecycle_state_t;

static voice_context_t s_voice;
static atomic_bool s_binding_retry;
portMUX_TYPE s_turn_lock = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_lifecycle_lock = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_network_request_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_voice_initializing;
static voice_lifecycle_state_t s_voice_lifecycle = VOICE_LIFECYCLE_INACTIVE;
static bool s_shutdown_cleanup_claimed;

/* A producer may run on the capture, event-loop, WebSocket, or UI task.
 * Admission and the owner's final close are serialized by the lifecycle lock. */
bool voice_producer_enter(voice_context_t *ctx)
{
    bool admitted = false;
    portENTER_CRITICAL(&s_lifecycle_lock);
    if (atomic_load_explicit(&ctx->initialized, memory_order_relaxed)) {
        atomic_fetch_add_explicit(&ctx->producers, 1, memory_order_relaxed);
        admitted = true;
    }
    portEXIT_CRITICAL(&s_lifecycle_lock);
    return admitted;
}

void voice_producer_exit(voice_context_t *ctx)
{
    atomic_fetch_sub_explicit(&ctx->producers, 1, memory_order_acq_rel);
}

void voice_wake(voice_context_t *ctx)
{
    TaskHandle_t task = ctx->task;
    if (task != NULL) {
        xTaskNotifyGive(task);
    }
}

static void voice_downlink_wake_owner(void *arg)
{
    voice_wake(arg);
}

static void voice_status_publish(voice_context_t *ctx,
                                 mosaico_voice_status_t status,
                                 const char *detail,
                                 bool force)
{
    const char *safe_detail = detail != NULL ? detail : "";
    if (!force && ctx->last_status == status &&
            strncmp(ctx->last_detail, safe_detail,
                    sizeof(ctx->last_detail)) == 0) {
        return;
    }
    ctx->last_status = status;
    snprintf(ctx->last_detail, sizeof(ctx->last_detail), "%s", safe_detail);
    /* A delivered READY is the authoritative recovery acknowledgement. A
     * de-duplicated READY above cannot consume this latch because the board
     * may have closed its wake gate on an unseen offline/disconnect edge. */
    if (status == MOSAICO_VOICE_STATUS_READY) {
        ctx->recovery_ready_pending = false;
    }
    if (ctx->config.status_changed != NULL) {
        ctx->config.status_changed(status, safe_detail, ctx->config.ctx);
    }
}

void voice_status(voice_context_t *ctx,
                  mosaico_voice_status_t status,
                  const char *detail)
{
    voice_status_publish(ctx, status, detail, false);
}

void voice_status_force(voice_context_t *ctx,
                        mosaico_voice_status_t status,
                        const char *detail)
{
    voice_status_publish(ctx, status, detail, true);
}

void voice_error(voice_context_t *ctx, const char *stage, esp_err_t err)
{
    char detail[VOICE_DETAIL_MAX];
    snprintf(detail, sizeof(detail), "%s: %s", stage, esp_err_to_name(err));
    ESP_LOGW(TAG, "%s", detail);
    /* Keep protocol errors compact and deterministic; the precise stage is
     * retained in logs while the conversational font is reserved for text. */
    voice_status(ctx, MOSAICO_VOICE_STATUS_ERROR, esp_err_to_name(err));
}

void voice_invalidate_downlink(voice_context_t *ctx)
{
    atomic_store_explicit(&ctx->downlink_control.accepted_tts_generation, 0, memory_order_release);
    atomic_store_explicit(&ctx->downlink_control.playback_ready_tts_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->downlink_control.pending_tts_generation, 0, memory_order_release);
    atomic_store_explicit(&ctx->downlink_control.rx_drain_generation, 0, memory_order_release);
    atomic_store_explicit(&ctx->downlink_control.rx_stage_epoch_plus_one, 0, memory_order_release);
    atomic_fetch_add_explicit(&ctx->downlink_control.rx_epoch, 1, memory_order_acq_rel);
    mosaico_voice_downlink_set_prebuffering(ctx->downlink, false);
    mosaico_voice_downlink_wake(ctx->downlink);
}

bool voice_session_requested(const voice_context_t *ctx)
{
    return ctx->transport_connected && ctx->network_online &&
           atomic_load_explicit(&ctx->requested_online,
                                memory_order_acquire) &&
           !mosaico_voice_turn_cancel_requested(ctx->turns) &&
           !atomic_load_explicit(&ctx->requested_shutdown,
                                 memory_order_acquire);
}

bool voice_admission_requested(const voice_context_t *ctx)
{
    return voice_session_requested(ctx) &&
           !atomic_load_explicit(&ctx->prompt_pending,
                                 memory_order_acquire);
}

void voice_publish_admission(voice_context_t *ctx)
{
    bool ready = voice_admission_requested(ctx);
    atomic_store_explicit(&ctx->ready_for_ptt, ready, memory_order_release);
    /* A cancel/offline producer also writes false. This second check closes
     * the inverse race where it publishes between our predicate and store. */
    if (ready && !voice_admission_requested(ctx)) {
        atomic_store_explicit(&ctx->ready_for_ptt, false,
                              memory_order_release);
    }
}

/* Must be called with s_turn_lock held. This covers producer state that may be
 * published after the owner last reconciled its mailboxes. */
bool voice_turn_boundary_waiting_locked(const voice_context_t *ctx)
{
    return mosaico_voice_turn_boundary_waiting(ctx->turns) ||
           mosaico_voice_realtime_boundary_waiting_locked(ctx->realtime);
}

static bool voice_recovery_ready_is_idle(voice_context_t *ctx)
{
    if (!voice_admission_requested(ctx) || ctx->realtime_session_active ||
            ctx->realtime_stream_active || ctx->ptt_pressed ||
            ctx->turn_pending || ctx->tx_active || ctx->awaiting_response ||
            atomic_load_explicit(&ctx->prompt_pending,
                                 memory_order_acquire) ||
            ctx->speaking || mosaico_voice_response_view(ctx->response).tool_active ||
            ctx->server_goodbye_pending || mosaico_voice_response_view(ctx->response).barrier_active ||
            mosaico_voice_response_view(ctx->response).settling ||
            atomic_load_explicit(&ctx->requested_session_end,
                                 memory_order_acquire) ||
            atomic_load_explicit(&ctx->downlink_control.pending_tts_generation,
                                 memory_order_acquire) != 0 ||
            atomic_load_explicit(&ctx->downlink_control.playback_ready_tts_generation,
                                 memory_order_acquire) != 0) {
        return false;
    }

    portENTER_CRITICAL(&s_turn_lock);
    bool waiting = voice_turn_boundary_waiting_locked(ctx);
    portEXIT_CRITICAL(&s_turn_lock);
    return !waiting;
}

void voice_publish_recovery_ready(voice_context_t *ctx)
{
    if (!ctx->recovery_ready_pending || !voice_recovery_ready_is_idle(ctx)) {
        return;
    }

    /* Restore producer admission only at the same idle boundary that is safe
     * to expose to the board. The admission helper rechecks request atomics so
     * a concurrent cancel/offline publication remains fail-closed. */
    voice_publish_admission(ctx);
    if (!atomic_load_explicit(&ctx->ready_for_ptt, memory_order_acquire)) {
        return;
    }
    voice_status_force(ctx, MOSAICO_VOICE_STATUS_READY, "AI 小智已连接");
}

void voice_disconnect(voice_context_t *ctx)
{
    ctx->warm_open_requested = false;
    /* Local teardown is also a transport generation boundary. A subsequent
     * asynchronous DISCONNECTED callback may advance it once more; monotonic
     * epochs are intentional and make every pre-teardown mailbox stale. */
    mosaico_voice_events_advance_epoch(ctx->events);
    ctx->transport_connected = false;
    ctx->server_goodbye_pending = false;
    voice_close_audio(ctx);
    mosaico_voice_transport_disconnect(ctx->transport, esp_timer_get_time());
    ctx->connect_deadline_us = 0;
    if (ctx->protocol_queue != NULL) {
        xQueueReset(ctx->protocol_queue);
    }
    voice_tts_wire_reset(ctx);
}

static void voice_provision_activation_status(const char *detail, void *arg)
{
    voice_status(arg, MOSAICO_VOICE_STATUS_ACTIVATION, detail);
}

static esp_err_t voice_connect(voice_context_t *ctx, bool *activation_wait)
{
    *activation_wait = false;
    /* A failed attempt publishes ERROR, which lets the board restore modem
     * power save. Re-enter CONNECTING for every transport retry so the next
     * TLS handshake reacquires the realtime Wi-Fi policy. Keep ACTIVATION
     * visible while its code is being polled; that state already holds the
     * same realtime policy. */
    if (ctx->last_status != MOSAICO_VOICE_STATUS_ACTIVATION) {
        voice_status(ctx, MOSAICO_VOICE_STATUS_CONNECTING, "连接 AI 小智");
    }
    mosaico_voice_transport_selection_t transport;
    esp_err_t err = mosaico_voice_provision_resolve(
            voice_provision_activation_status, ctx, activation_wait, &transport);
    if (err != ESP_OK) return err;

    err = mosaico_voice_transport_connect(ctx->transport,
            transport.use_mqtt, transport.use_websocket);
    if (err != ESP_OK) {
        if (mosaico_voice_transport_exists(ctx->transport)) voice_disconnect(ctx);
        mosaico_voice_binding_mark_error();
        return err;
    }

    ctx->connect_deadline_us = esp_timer_get_time() + VOICE_CONNECT_TIMEOUT_US;
    voice_status(ctx, MOSAICO_VOICE_STATUS_CONNECTING, "连接 AI 小智");
    return ESP_OK;
}

bool voice_barge_requested(const voice_context_t *ctx)
{
    return mosaico_voice_turn_barge_requested(ctx->turns);
}

void voice_forget_pending_claim(voice_context_t *ctx)
{
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_turn_forget_pending(ctx->turns);
    portEXIT_CRITICAL(&s_turn_lock);
}

void voice_forget_tx_claim(voice_context_t *ctx)
{
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_turn_forget_tx(ctx->turns);
    portEXIT_CRITICAL(&s_turn_lock);
}


void voice_clear_turn_requests(voice_context_t *ctx)
{
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_turn_reset(ctx->turns);
    atomic_store_explicit(&ctx->requested_barge_tts_generation, 0,
                          memory_order_release);
    portEXIT_CRITICAL(&s_turn_lock);
    ctx->turn_pending = false;
    ctx->pending_local_wake = false;
    ctx->tx_local_wake = false;
    ctx->ptt_pressed = false;
    atomic_store_explicit(&ctx->prompt_pending, false,
                          memory_order_release);
}

static void voice_cancel_active_turn(voice_context_t *ctx)
{
    uint32_t accepted_generation = atomic_load_explicit(
            &ctx->downlink_control.accepted_tts_generation, memory_order_acquire);
    bool response_in_flight = ctx->speaking || ctx->awaiting_response ||
                              accepted_generation != 0;

    /* Screen interaction is a full turn dismissal, not an endpoint that asks
     * the server to transcribe and answer the captured audio. Abort a response
     * first, then close only the audio session; the transport remains alive. */
    if (response_in_flight && ctx->audio_open && mosaico_voice_transport_exists(ctx->transport)) {
        esp_err_t err = mosaico_voice_transport_abort_response(ctx->transport);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "abort response on screen interaction: %s",
                     esp_err_to_name(err));
        }
    }

    voice_clear_turn_requests(ctx);
    voice_close_audio(ctx);
    voice_tts_wire_reset(ctx);
    if (ctx->protocol_queue != NULL) {
        xQueueReset(ctx->protocol_queue);
    }
    ctx->server_goodbye_pending = false;
    /* The board names the actual origin (touch, no-speech, capture loss,
     * policy) at its call sites; this owner-side log stays source-neutral. */
    ESP_LOGI(TAG, "voice turn cancelled by board request");
    if (ctx->transport_connected) {
        voice_status(ctx, MOSAICO_VOICE_STATUS_READY, "按住即可说话");
    } else if (ctx->network_online) {
        voice_status(ctx, MOSAICO_VOICE_STATUS_CONNECTING, "重新连接 AI 小智");
    } else {
        voice_status(ctx, MOSAICO_VOICE_STATUS_OFFLINE, NULL);
    }
}

typedef struct {
    bool online;
    uint32_t generation;
    uint32_t offline_generation;
} voice_network_request_t;

static voice_network_request_t voice_network_request_snapshot(
        const voice_context_t *ctx)
{
    voice_network_request_t request;
    /* Network callbacks are short task-context publishers. Sharing this lock
     * with them makes value + generations one coherent mailbox snapshot even
     * if two external callers report edges concurrently. */
    portENTER_CRITICAL(&s_network_request_lock);
    request.online = atomic_load_explicit(&ctx->requested_online,
                                          memory_order_acquire);
    request.generation = atomic_load_explicit(
            &ctx->requested_network_generation, memory_order_acquire);
    request.offline_generation = atomic_load_explicit(
            &ctx->requested_network_offline_generation,
            memory_order_acquire);
    portEXIT_CRITICAL(&s_network_request_lock);
    return request;
}

static void voice_set_network(voice_context_t *ctx, bool online)
{
    if (ctx->network_online == online) {
        return;
    }
    ctx->network_online = online;
    ctx->retry_ms = 1000;
    ctx->retry_due_us = 0;
    if (!online) {
        ctx->recovery_ready_pending = false;
        voice_clear_turn_requests(ctx);
        voice_disconnect(ctx);
        if (!mosaico_voice_binding_is_ready()) {
            mosaico_voice_binding_transition(MOSAICO_VOICE_BINDING_WAITING_NETWORK);
        }
        voice_status(ctx, MOSAICO_VOICE_STATUS_OFFLINE, NULL);
    } else if (!mosaico_voice_transport_exists(ctx->transport)) {
        if (!mosaico_voice_binding_is_ready()) {
            mosaico_voice_binding_transition(MOSAICO_VOICE_BINDING_CHECKING);
        }
        voice_status(ctx, MOSAICO_VOICE_STATUS_CONNECTING, "连接 AI 小智");
    }
}

static void voice_apply_start(voice_context_t *ctx, uint32_t start_seq,
                              int64_t start_time_us, bool local_wake)
{
    /* The ordered slot queue normally exposes STOP(n) before START(n+1).
     * This fallback only protects against a corrupt/out-of-contract caller. */
    if (ctx->tx_active && !ctx->tx_stop_pending) {
        ctx->tx_release_seq = start_seq;
        ctx->tx_stop_pending = true;
        ctx->tx_release_deadline_us = esp_timer_get_time();
    }
    ctx->ptt_pressed = true;
    ctx->turn_pending = true;
    ctx->pending_local_wake = local_wake;
    ctx->realtime_end_seq_published = false;
    ctx->pending_start_seq = start_seq;
    ctx->pending_start_time_us = start_time_us;
    ctx->pending_stop_seq = start_seq;
    mosaico_voice_response_drain_finished(ctx->response);
    ctx->warm_session_due_us = 0;   /* a turn consumes the warm session */
}

static void voice_apply_stop(voice_context_t *ctx, uint32_t stop_seq)
{
    ctx->ptt_pressed = false;
    ctx->pending_stop_seq = stop_seq + VOICE_POSTROLL_SAMPLES;
    if (ctx->tx_active && !ctx->tx_stop_pending) {
        ctx->tx_stop_pending = true;
        ctx->tx_release_seq = ctx->pending_stop_seq;
        ctx->tx_release_deadline_us = esp_timer_get_time() + VOICE_POSTROLL_TIMEOUT_US;
    } else if (!ctx->transport_connected) {
        /* Never upload a completed offline press after a later reconnect. */
        ctx->turn_pending = false;
    }
}


static void voice_apply_barge_request(voice_context_t *ctx,
                                      bool replacement_boundary)
{
    uint32_t interrupted_generation = atomic_exchange_explicit(
            &ctx->requested_barge_tts_generation, 0, memory_order_acq_rel);
    bool response_in_flight = ctx->speaking || ctx->awaiting_response ||
                              interrupted_generation != 0;
    int64_t now = esp_timer_get_time();
    const bool warm_session_reusable = ctx->audio_open &&
            !response_in_flight && !ctx->tx_active &&
            !mosaico_voice_response_view(ctx->response).tool_active && voice_tts_wire_is_quiet(ctx) &&
            ctx->warm_session_due_us != 0 &&
            now < ctx->warm_session_due_us;
    const bool replace_audio_session = replacement_boundary && ctx->audio_open &&
                                       !warm_session_reusable;
    bool stop_already_seen = interrupted_generation != 0 &&
            mosaico_voice_response_stop_seen(ctx->response, interrupted_generation);
    bool stop_is_quiet = stop_already_seen && voice_tts_wire_is_quiet(ctx);
    mosaico_voice_response_interrupt(ctx->response, interrupted_generation,
            response_in_flight, stop_is_quiet, false, now);
    if (response_in_flight && !stop_is_quiet) {
        if (interrupted_generation == 0) {
            voice_tts_wire_abandon_generation(ctx, 0);
        }
    } else if (stop_is_quiet) {
        ctx->speaking = false;
        ctx->awaiting_response = false;
    }
    voice_invalidate_downlink(ctx);
    if (response_in_flight && !stop_is_quiet && ctx->audio_open &&
            mosaico_voice_transport_exists(ctx->transport)) {
        esp_err_t err = mosaico_voice_transport_abort_response(ctx->transport);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "abort response on turn replacement: %s",
                     esp_err_to_name(err));
        }
    }
    ctx->speaking = false;
    ctx->awaiting_response = false;
    mosaico_voice_response_begin_input(ctx->response,
            MOSAICO_RESPONSE_INPUT_INTERRUPTED, esp_timer_get_time());
    if (replace_audio_session) {
        /* Abort must use the old session ID, then this physical boundary
         * retires its UDP channel and ordered TTS state. The replacement slot
         * is applied below, so voice_begin_turn() negotiates a fresh session
         * before sending the next MANUAL listen/start. MQTT/TLS stays warm. */
        voice_close_audio(ctx);
        ESP_LOGI(TAG, "replacement audio session closed before fresh turn");
    }
    if (!replacement_boundary) {
        return;
    }

    /* The old slot may already have left the ring queue and become
     * owner-local state. Discard it without clearing the replacement
     * arm/slot published at or after the keep boundary. */
    ctx->turn_pending = false;
    voice_forget_pending_claim(ctx);
    ctx->pending_local_wake = false;
    ctx->ptt_pressed = false;
    ctx->pending_start_seq = 0;
    ctx->pending_start_time_us = 0;
    ctx->pending_stop_seq = 0;
    ctx->server_goodbye_pending = false;
}

void voice_reconcile_requests(voice_context_t *ctx)
{
    if (atomic_load_explicit(&ctx->requested_shutdown, memory_order_acquire)) {
        ctx->shutdown_requested = true;
    }
    voice_network_request_t network = voice_network_request_snapshot(ctx);
    if (network.generation != ctx->observed_network_generation ||
            network.offline_generation !=
                    ctx->observed_network_offline_generation) {
        const bool unseen_offline = network.offline_generation !=
                ctx->observed_network_offline_generation;
        ctx->observed_network_generation = network.generation;
        ctx->observed_network_offline_generation =
                network.offline_generation;
        /* If false->true coalesced while the owner was blocked, the board has
         * already closed WakeNet even though the final value equals our old
         * state. Remember exactly that unseen edge and republish READY once,
         * but only after all arm/TTS/session barriers become idle. */
        if (unseen_offline && network.online) {
            ctx->recovery_ready_pending = true;
        }
        voice_set_network(ctx, network.online);
    }

    if (mosaico_voice_realtime_take_activity(ctx->realtime)) {
        if (ctx->realtime_session_active) {
            /* Continuous upload already carries the speech. This mailbox only
             * prevents a local idle close from racing an already-admitted
             * automatic detector boundary; it never starts another lease. */
            ctx->realtime_idle_deadline_us =
                    esp_timer_get_time() + VOICE_STT_TIMEOUT_US;
        }
    }

    if (mosaico_voice_turn_take_cancel(ctx->turns)) {
        voice_cancel_active_turn(ctx);
    }

    mosaico_voice_turn_event_t turn_event;
    for (;;) {
        portENTER_CRITICAL(&s_turn_lock);
        /* Barge consumption and queue claim are one admission transaction. */
        turn_event = mosaico_voice_turn_poll(ctx->turns, !ctx->turn_pending);
        portEXIT_CRITICAL(&s_turn_lock);
        if (!turn_event.consumed_barge) break;
        voice_apply_barge_request(ctx, turn_event.replacement_boundary);
    }

    if (ctx->network_online) {
        if (turn_event.have_start) {
            voice_apply_start(ctx, turn_event.slot.start_seq,
                              turn_event.slot.start_time_us,
                              turn_event.slot.local_wake);
        }
        if (turn_event.have_stop) voice_apply_stop(ctx, turn_event.slot.stop_seq);
    } else if (turn_event.have_start || turn_event.have_stop) {
        voice_clear_turn_requests(ctx);
    }

    uint32_t overflow = mosaico_voice_turn_take_overflow(ctx->turns);
    if (overflow > 0) {
        ESP_LOGW(TAG, "PTT boundary queue overflowed %u time(s)", (unsigned)overflow);
        voice_status(ctx, MOSAICO_VOICE_STATUS_ERROR, "PTT busy");
    }
    voice_publish_recovery_ready(ctx);
}

static esp_err_t voice_send_encoded(const uint8_t *data, size_t size, void *arg)
{
    voice_context_t *ctx = arg;
    return mosaico_voice_transport_send_audio(ctx->transport, data, size);
}

static void voice_reconcile_downlink(voice_context_t *ctx)
{
    mosaico_voice_downlink_feedback_t feedback;
    mosaico_voice_downlink_poll(ctx->downlink, &feedback);
    uint32_t played = feedback.played_total;
    if (played != ctx->observed_rx_played_total) {
        ctx->observed_rx_played_total = played;
        uint32_t generation = feedback.played_generation;
        if (mosaico_voice_downlink_token_matches(ctx->downlink,
                                   atomic_load_explicit(&ctx->downlink_control.rx_epoch,
                                                        memory_order_acquire),
                                   generation)) {
            ctx->echo_floor_seq = feedback.echo_floor_seq;
            ctx->echo_floor_valid = true;
            mosaico_voice_response_audio_played(ctx->response, esp_timer_get_time());
        }
    }

    uint32_t epoch = feedback.error_epoch;
    uint32_t generation = feedback.error_generation;
    esp_err_t err = feedback.error;
    if (err != ESP_OK) {
        if (mosaico_voice_downlink_token_matches(ctx->downlink, epoch, generation)) {
            voice_tts_resync(ctx, "播放语音", err);
        }
    }
}

void voice_cancel_pending_turn(voice_context_t *ctx)
{
    voice_clear_turn_requests(ctx);
}

void voice_schedule_retry(voice_context_t *ctx, bool activation_wait)
{
    uint32_t delay_ms = activation_wait ? mosaico_voice_provision_retry_ms() : ctx->retry_ms;
    uint32_t jitter_window_ms = delay_ms / 4u;
    uint32_t jitter_ms = jitter_window_ms > 0 ? esp_random() % (jitter_window_ms + 1u) : 0;
    ctx->retry_due_us = esp_timer_get_time() + (int64_t)(delay_ms + jitter_ms) * 1000;
    if (!activation_wait && ctx->retry_ms < 30000) {
        ctx->retry_ms *= 2;
        if (ctx->retry_ms > 30000) {
            ctx->retry_ms = 30000;
        }
    }
}

static void voice_owner_task(void *arg)
{
    voice_context_t *ctx = arg;
    ctx->retry_ms = 1000;
    ctx->last_status = (mosaico_voice_status_t)-1;
    voice_status(ctx, MOSAICO_VOICE_STATUS_OFFLINE, NULL);

    while (!ctx->shutdown_requested) {
        voice_reconcile_protocol_mailboxes(ctx);
        voice_reconcile_downlink(ctx);
        voice_reconcile_requests(ctx);
        voice_reconcile_realtime_protocol_reject(ctx);
        voice_reconcile_realtime_barge(ctx);
        voice_reconcile_realtime_barge_finish(ctx);
        voice_reconcile_realtime_followup_expire(ctx);
        voice_drain_tts(ctx);
        voice_drain_protocol(ctx);
        voice_finish_server_goodbye(ctx);
        if (ctx->shutdown_requested) {
            break;
        }

        int64_t now = esp_timer_get_time();
        if (mosaico_voice_transport_cleanup_pending(ctx->transport) &&
                !mosaico_voice_transport_poll_cleanup(ctx->transport, now)) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
            continue;
        }
        if (atomic_exchange(&s_binding_retry, false) && ctx->network_online &&
            !mosaico_voice_transport_exists(ctx->transport)) {
            ctx->retry_due_us = 0;
        }
        if (ctx->network_online && !mosaico_voice_transport_exists(ctx->transport) && (ctx->retry_due_us == 0 || now >= ctx->retry_due_us)) {
            bool activation_wait = false;
            esp_err_t err = voice_connect(ctx, &activation_wait);
            if (err != ESP_OK) {
                if (!activation_wait) {
                    voice_error(ctx, "连接 AI 小智", err);
                }
                voice_schedule_retry(ctx, activation_wait);
            }
        }

        if (mosaico_voice_transport_exists(ctx->transport) && !ctx->transport_connected && ctx->connect_deadline_us != 0 &&
                now >= ctx->connect_deadline_us) {
            voice_error(ctx, "AI 小智连接超时", ESP_ERR_TIMEOUT);
            voice_disconnect(ctx);
            mosaico_voice_binding_mark_error();
            voice_schedule_retry(ctx, false);
        }

        bool arm_open_requested = mosaico_voice_turn_arm_pending(ctx->turns);
        const bool warm_open_requested = ctx->warm_open_requested &&
                VOICE_WARM_SESSION_US > 0;
        if ((arm_open_requested || warm_open_requested) &&
                ctx->transport_connected &&
                !ctx->audio_open && !ctx->turn_pending && !ctx->tx_active) {
            const bool warm_only = !arm_open_requested;
            ctx->warm_open_requested = false;
            ctx->warm_open_in_progress = warm_only;
            esp_err_t err = voice_open_audio(ctx);
            ctx->warm_open_in_progress = false;
            const bool turn_waiting = ctx->turn_pending || ctx->tx_active ||
                    mosaico_voice_turn_arm_pending(ctx->turns);
            if (err == ESP_ERR_NOT_FINISHED) {
                /* A transport boundary cancelled the blocked open. Its
                 * DISCONNECTED/CONNECTED mailbox owns the next UI state. */
            } else if (err != ESP_OK && ctx->transport_connected) {
                ESP_LOGW(TAG, "audio session open failed: %s", esp_err_to_name(err));
                if (!turn_waiting) {
                    voice_status(ctx, MOSAICO_VOICE_STATUS_READY,
                                 "按住即可说话");
                }
            } else if (err == ESP_OK) {
                if (warm_only && !turn_waiting) {
                    ESP_LOGI(TAG, "audio session warmed after transport connect");
                } else {
                    ESP_LOGI(TAG, "audio session opened for armed PTT");
                }
                /* open_audio_channel() is blocking and reconciles input that
                 * arrived meanwhile. Do not publish a stale idle state over
                 * the LISTENING transition of that newly queued turn. */
                if (!turn_waiting) {
                    voice_status(ctx, MOSAICO_VOICE_STATUS_READY,
                                 "按住即可说话");
                }
            }
            if (warm_only && err != ESP_OK && !ctx->warm_open_requested) {
                /* One strike per boot: a second failing warm open would cost
                 * another forced reconnect with nothing waiting on it. */
                ctx->warm_open_failed = true;
            }
        }

        if (atomic_load_explicit(&ctx->prompt_pending,
                                 memory_order_acquire) &&
                ctx->transport_connected && !ctx->tx_active) {
            esp_err_t err = voice_begin_prompt(ctx);
            if (err != ESP_OK && err != ESP_ERR_NOT_FINISHED &&
                    err != ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "text prompt failed: %s", esp_err_to_name(err));
            }
        }

        if (ctx->turn_pending && ctx->transport_connected && !ctx->tx_active) {
            esp_err_t err = voice_begin_turn(ctx);
            if (err != ESP_OK && err != ESP_ERR_NOT_FINISHED) {
                if (!ctx->transport_connected) {
                    /* A disconnect may arrive while open_audio_channel() is
                     * blocked. Its mailbox has already invalidated this turn;
                     * do not issue another close against the reconnecting
                     * transport. */
                    voice_cancel_pending_turn(ctx);
                } else if (mosaico_voice_response_view(ctx->response).barrier_active || !voice_tts_wire_is_quiet(ctx)) {
                    voice_tts_resync(ctx, "打开语音通道", err);
                } else {
                    voice_claim_failed_pending_close(ctx);
                    voice_error(ctx, "打开语音通道", err);
                    voice_close_audio(ctx);
                    if (ctx->transport_connected) {
                        voice_status(ctx, MOSAICO_VOICE_STATUS_READY,
                                     "请重试");
                    }
                }
            }
        }

        voice_pump_uplink(ctx);
        voice_pump_realtime(ctx);

        now = esp_timer_get_time();
        uint32_t protocol_dropped = atomic_exchange_explicit(&ctx->protocol_dropped, 0,
                                                              memory_order_acq_rel);
        ctx->protocol_drop_accum += protocol_dropped;
        if (ctx->protocol_drop_accum > 0 &&
                (ctx->protocol_drop_log_due_us == 0 || now >= ctx->protocol_drop_log_due_us)) {
            ESP_LOGW(TAG, "dropped %u transcript/error event(s)",
                     (unsigned)ctx->protocol_drop_accum);
            ctx->protocol_drop_accum = 0;
            ctx->protocol_drop_log_due_us = now + 1000LL * 1000LL;
        }
        if (ctx->transport_connected && ctx->connected_since_us != 0 &&
                now - ctx->connected_since_us >= VOICE_STABLE_CONNECTION_US) {
            ctx->retry_ms = 1000;
            ctx->connected_since_us = 0;
        }
        voice_reconcile_mcp_activity(ctx, now);
        mosaico_voice_response_arm_idle_barrier(ctx->response,
                !ctx->tx_active && !ctx->turn_pending && !ctx->ptt_pressed &&
                !mosaico_voice_turn_arm_pending(ctx->turns), now);
        if (ctx->awaiting_response &&
                (mosaico_voice_response_due(ctx->response, now) &
                 MOSAICO_RESPONSE_DUE_RECEIPT)) {
            if (!mosaico_voice_response_view(ctx->response).barrier_active) {
                if (ctx->realtime_session_active &&
                        voice_claim_realtime_close(ctx, true, true, false,
                                                   false)) {
                    mosaico_voice_response_receipt_finished(ctx->response);
                    const char *detail = mosaico_voice_uplink_degraded(ctx->uplink)
                            ? "语音上传失败，请重试" : "没听清，请再说一次";
                    voice_error(ctx, detail, ESP_ERR_TIMEOUT);
                    voice_finish_realtime_session(
                            ctx,
                            mosaico_voice_uplink_degraded(ctx->uplink)
                            ? "degraded initial uplink" : "no server receipt",
                            true);
                } else if (!ctx->realtime_session_active &&
                           mosaico_voice_uplink_degraded(ctx->uplink) &&
                           voice_claim_manual_close(ctx, true, true)) {
                    mosaico_voice_response_receipt_finished(ctx->response);
                    ESP_LOGW(TAG, "no server receipt after degraded uplink; retiring audio session");
                    voice_fail_uplink_session(ctx, "语音上传失败，请重试",
                                              ESP_ERR_TIMEOUT);
                } else if (!ctx->realtime_session_active &&
                           voice_claim_manual_close(ctx, true, true)) {
                    mosaico_voice_response_receipt_finished(ctx->response);
                    voice_error(ctx, "没听清，请再说一次", ESP_ERR_TIMEOUT);
                    voice_close_audio(ctx);
                    if (ctx->transport_connected) {
                        ESP_LOGI(TAG, "silent turn closed early (no server receipt in stt window)");
                        voice_status(ctx, MOSAICO_VOICE_STATUS_READY, "请重试");
                    }
                }
            }
        }
        if (mosaico_voice_response_due(ctx->response, now) & MOSAICO_RESPONSE_DUE_REPLY) {
            if (mosaico_voice_response_due(ctx->response, now) & MOSAICO_RESPONSE_DUE_TOOL) {
                ESP_LOGW(TAG, "MCP tool activity exceeded bounded deadline");
            }
            if (mosaico_voice_response_view(ctx->response).barrier_active || !voice_tts_wire_is_quiet(ctx)) {
                voice_tts_resync(ctx, "等待回答状态失同步", ESP_ERR_TIMEOUT);
            } else if (ctx->realtime_session_active &&
                       voice_claim_realtime_close(ctx, true, true, false,
                                                  false)) {
                voice_error(ctx, "等待回答超时", ESP_ERR_TIMEOUT);
                voice_finish_realtime_session(ctx, "response timeout", true);
            } else {
                if (!ctx->realtime_session_active &&
                        voice_claim_manual_close(ctx, true, true)) {
                    voice_error(ctx, "等待回答超时", ESP_ERR_TIMEOUT);
                    /* A timed-out server session must not be reused. The old
                     * implementation left audio_open set and every retry was sent
                     * into the same dead session until server goodbye arrived. */
                    voice_close_audio(ctx);
                    if (ctx->transport_connected) {
                        ESP_LOGI(TAG, "unanswered audio session closed before retry");
                        voice_status(ctx, MOSAICO_VOICE_STATUS_READY, "请重试");
                    }
                }
            }
        }
        const mosaico_voice_response_tts_due_t tts_due = mosaico_voice_response_tts_due(
                ctx->response, now, ctx->speaking,
                mosaico_voice_downlink_idle(ctx->downlink));
        if (tts_due == MOSAICO_RESPONSE_TTS_BARRIER_EXPIRED) {
            voice_release_tts_abort_barrier(ctx, "timeout");
        } else if (tts_due == MOSAICO_RESPONSE_TTS_FIRST_AUDIO_EXPIRED) {
            voice_tts_resync(ctx, "回答音频未到达", ESP_ERR_TIMEOUT);
        } else if (tts_due == MOSAICO_RESPONSE_TTS_SILENCE_FINISHED) {
            /* A lost STOP event previously left the whole interaction stuck in
             * SPEAKING for 60 seconds. The full assistant transcript plus a
             * guarded decoded-audio silence is sufficient to settle locally;
             * keep the healthy TLS transport instead of forcing DNS/TLS churn. */
            voice_finish_tts_after_silence(ctx);
        } else if (tts_due == MOSAICO_RESPONSE_TTS_DURATION_EXPIRED) {
            voice_tts_resync(ctx, "回答时长超限", ESP_ERR_TIMEOUT);
        } else if (tts_due == MOSAICO_RESPONSE_TTS_AMBIGUOUS_EXPIRED) {
            voice_tts_resync(ctx, "回答结束状态不明确", ESP_ERR_TIMEOUT);
        }
        if (ctx->warm_session_due_us != 0 && now >= ctx->warm_session_due_us &&
                ctx->audio_open && !ctx->turn_pending && !ctx->tx_active &&
                !ctx->awaiting_response && !ctx->speaking &&
                !mosaico_voice_response_view(ctx->response).tool_active &&
                !mosaico_voice_turn_arm_pending(ctx->turns) &&
                voice_claim_manual_close(ctx, true, false)) {
            ctx->warm_session_due_us = 0;
            voice_close_audio(ctx);
            ESP_LOGI(TAG,
                     "unused warm audio session closed; transport stays connected");
        }
        const mosaico_voice_response_settle_t settle_due =
                mosaico_voice_response_settle_due(ctx->response, now);
        if (settle_due != MOSAICO_RESPONSE_SETTLE_WAIT &&
                !ctx->turn_pending && !ctx->tx_active &&
                !ctx->awaiting_response && !mosaico_voice_response_view(ctx->response).barrier_active &&
                !mosaico_voice_turn_arm_pending(ctx->turns)) {
            const bool response_tail_idle = mosaico_voice_downlink_idle(ctx->downlink);
            const bool response_settle_forced = settle_due == MOSAICO_RESPONSE_SETTLE_FORCED;
            if (!response_tail_idle && !response_settle_forced) {
                /* The decoder or DMA still owns the final packet. Preserve the
                 * short normal drain, but never let a lost feeder reference
                 * retain the audio generation forever. */
            } else if (!voice_tts_wire_is_quiet(ctx) &&
                       !response_settle_forced) {
                /* START can arrive after this loop drained the TTS queue but
                 * before the settle check. Leave the deadline armed so the
                 * next owner pass accepts that ordered replacement; a live
                 * control transition is not protocol corruption. */
                ESP_LOGD(TAG, "deferred response settle for pending TTS control");
            } else if (response_settle_forced && !response_tail_idle) {
                /* A completed response may leave an orphaned UDP/feeder slot.
                 * MANUAL can retire that exact audio generation. Realtime must
                 * end the whole lease so late UDP cannot be mistaken for the
                 * next follow-up on the same channel. */
                if (ctx->realtime_session_active) {
                    if (voice_end_realtime_session(
                                ctx, "response tail timeout", true, true,
                                true, true, false)) {
                        ESP_LOGW(TAG,
                                 "realtime response tail exceeded bounded drain");
                    }
                } else if (ctx->transport_connected &&
                           voice_claim_manual_close(ctx, true, false)) {
                    mosaico_voice_response_drain_finished(ctx->response);
                    ESP_LOGW(TAG,
                             "manual response tail exceeded bounded drain");
                    voice_close_audio(ctx);
                    voice_status(ctx, MOSAICO_VOICE_STATUS_READY,
                                 "回答已结束");
                }
            } else {
                if (ctx->realtime_session_active && ctx->transport_connected) {
                    const uint32_t write_seq = mosaico_voice_pcm_cursor(ctx->pcm);
                    portENTER_CRITICAL(&s_turn_lock);
                    mosaico_voice_realtime_drain_result_t drained = mosaico_voice_realtime_response_drained_locked(
                            ctx->realtime, voice_turn_boundary_waiting_locked(ctx), write_seq, &ctx->realtime_read_seq);
                    portEXIT_CRITICAL(&s_turn_lock);
                    uint32_t followup_token = drained.token;
                    bool transcript_boundary_rejected = drained.rejected;
                    if (transcript_boundary_rejected) {
                        voice_wake(ctx);
                    }
                    if (followup_token != 0) {
                        mosaico_voice_response_drain_finished(ctx->response);
                        atomic_store_explicit(&ctx->downlink_control.accepted_tts_generation, 0,
                                              memory_order_release);
                        atomic_store_explicit(
                                &ctx->downlink_control.playback_ready_tts_generation, 0,
                                memory_order_release);
                        uint32_t rx_epoch = atomic_load_explicit(
                                &ctx->downlink_control.rx_epoch, memory_order_acquire);
                        atomic_store_explicit(&ctx->downlink_control.rx_stage_epoch_plus_one,
                                              mosaico_voice_downlink_stage_token(rx_epoch),
                                              memory_order_release);
                        ctx->realtime_idle_deadline_us =
                                now + VOICE_REALTIME_IDLE_US;
                        ESP_LOGI(TAG,
                                 "realtime response drained; local follow-up guarded token=%" PRIu32,
                                 followup_token);
                        voice_status(ctx, MOSAICO_VOICE_STATUS_LISTENING,
                                     "可以继续说");
                    }
                } else if (ctx->transport_connected &&
                           voice_claim_manual_close(ctx, true, false)) {
                    mosaico_voice_response_drain_finished(ctx->response);
                    atomic_store_explicit(&ctx->downlink_control.accepted_tts_generation, 0,
                                          memory_order_release);
                    atomic_store_explicit(
                            &ctx->downlink_control.playback_ready_tts_generation, 0,
                            memory_order_release);
                    /* Keep MQTT/TLS warm, but do not reuse a completed or
                     * aged UDP/audio session for another MANUAL turn. */
                    voice_close_audio(ctx);
                    ESP_LOGI(TAG, "completed response; audio session closed for next turn");
                    voice_status(ctx, MOSAICO_VOICE_STATUS_READY,
                                 "按住即可说话");
                }
            }
        }
        now = esp_timer_get_time();
        const bool realtime_hard_force_due =
                ctx->realtime_session_active &&
                ctx->realtime_hard_deadline_us != 0 &&
                now >= ctx->realtime_hard_deadline_us +
                       VOICE_REALTIME_HARD_CLOSE_GRACE_US;
        if (realtime_hard_force_due &&
                voice_end_realtime_session(
                        ctx, "absolute duration limit", true, true, true,
                        true, true)) {
            ESP_LOGW(TAG, "realtime lease exceeded hard-limit grace");
        } else if (ctx->realtime_session_active &&
                ctx->realtime_hard_deadline_us != 0 &&
                now >= ctx->realtime_hard_deadline_us &&
                !ctx->speaking && !ctx->awaiting_response &&
                voice_realtime_timeout_downlink_idle(
                        ctx, now, ctx->realtime_hard_deadline_us, false,
                        true) &&
                voice_end_realtime_session(
                        ctx, "hard duration limit", true, true, true, true,
                        false)) {
        } else if (ctx->realtime_session_active &&
                   ctx->realtime_idle_deadline_us != 0 &&
                   now >= ctx->realtime_idle_deadline_us &&
                   !ctx->speaking && !ctx->awaiting_response &&
                   !mosaico_voice_response_view(ctx->response).settling &&
                   voice_realtime_timeout_downlink_idle(
                           ctx, now, ctx->realtime_idle_deadline_us, false,
                           false) &&
                   voice_end_realtime_session(
                           ctx, "idle follow-up timeout", true, true, true,
                           false, false)) {
        }
        TickType_t wait = (ctx->tx_active || ctx->realtime_stream_active)
                ? pdMS_TO_TICKS(10) : pdMS_TO_TICKS(50);
        ulTaskNotifyTake(pdTRUE, wait);
    }

    portENTER_CRITICAL(&s_lifecycle_lock);
    atomic_store_explicit(&ctx->initialized, false, memory_order_release);
    portEXIT_CRITICAL(&s_lifecycle_lock);
    while (atomic_load_explicit(&ctx->producers, memory_order_acquire) != 0) {
        vTaskDelay(1);
    }
    voice_disconnect(ctx);
    while (mosaico_voice_transport_cleanup_pending(ctx->transport)) {
        if (!mosaico_voice_transport_poll_cleanup(ctx->transport, esp_timer_get_time())) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    /* Final SDK cleanup has released every callback and the borrowed MCP
     * engine before any session-owned buffers or callback state are freed. */
    (void)mosaico_voice_transport_destroy(ctx->transport);
    ctx->transport = NULL;
    mosaico_voice_downlink_stop(ctx->downlink);
    mosaico_voice_response_destroy(ctx->response);
    ctx->response = NULL;
    mosaico_voice_uplink_destroy(ctx->uplink);
    ctx->uplink = NULL;
    mosaico_voice_codec_destroy(ctx->codec);
    ctx->codec = NULL;
    mosaico_voice_turn_destroy(ctx->turns);
    ctx->turns = NULL;
    xSemaphoreGive(ctx->stopped);
    vTaskSuspend(NULL);
    abort();
}

esp_err_t mosaico_voice_init(const mosaico_voice_config_t *config)
{
    if (config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_lifecycle_lock);
    if (s_voice_lifecycle != VOICE_LIFECYCLE_INACTIVE ||
            s_voice_initializing ||
            atomic_load_explicit(&s_voice.initialized, memory_order_relaxed) ||
            s_voice.stopped != NULL) {
        portEXIT_CRITICAL(&s_lifecycle_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_voice_initializing = true;
    s_voice_lifecycle = VOICE_LIFECYCLE_INITIALIZING;
    s_shutdown_cleanup_claimed = false;
    memset(&s_voice, 0, sizeof(s_voice));
    portEXIT_CRITICAL(&s_lifecycle_lock);

    atomic_store(&s_binding_retry, false);
    mosaico_voice_provision_reset();
    /* Upstream INFO messages print the full MCP payload, including the
     * short-lived vision credential. Keep protocol errors while preventing
     * credentials from being copied into normal production serial logs. */
    esp_log_level_set("ESP_XIAOZHI_CHAT", ESP_LOG_WARN);
    esp_log_level_set("esp_mcp_mgr", ESP_LOG_WARN);
    /* The pinned XiaoZhi revision has one MCP warning and emits it for an
     * ESP_OK response with an empty payload. Keep its real parse failures,
     * which are logged at ERROR, without printing a false failure per hello. */
    esp_log_level_set("ESP_XIAOZHI_MCP", ESP_LOG_ERROR);
    esp_err_t err = ESP_OK;
    s_voice.config = *config;
    err = mosaico_voice_events_create(&s_voice.events);
    if (err != ESP_OK) goto no_mem;
    const mosaico_voice_transport_config_t transport_config = {
        .audio_callback = voice_audio_callback,
        .chat_callback = voice_chat_callback,
        .transport_callback = voice_transport_callback,
        .callback_ctx = &s_voice,
        .register_mcp_tools = config->register_mcp_tools,
        .mcp_ctx = config->mcp_ctx,
        .sample_rate_hz = MOSAICO_VOICE_SAMPLE_RATE_HZ,
        .frame_ms = VOICE_FRAME_MS,
    };
    err = mosaico_voice_response_create(&s_voice.response);
    if (err != ESP_OK) goto no_mem;
    err = mosaico_voice_transport_create(&transport_config, &s_voice.transport);
    if (err != ESP_OK) goto no_mem;
    err = mosaico_voice_pcm_create(
            CONFIG_MOSAICO_VOICE_PCM_RING_SECONDS * MOSAICO_VOICE_SAMPLE_RATE_HZ,
            VOICE_FRAME_SAMPLES, voice_downlink_wake_owner, &s_voice, &s_voice.pcm);
    if (err != ESP_OK) goto no_mem;
    err = mosaico_voice_turn_create(&s_voice.turns);
    if (err != ESP_OK) goto no_mem;
    const mosaico_voice_realtime_config_t realtime_config = {
        .lock = &s_turn_lock,
        .audio_generation = &s_voice.current_audio_session_generation,
        .downlink_control = &s_voice.downlink_control, .pcm = s_voice.pcm,
        .wake_owner = voice_downlink_wake_owner, .owner_ctx = &s_voice,
        .barge_preroll_samples = VOICE_BARGE_PREROLL_SAMPLES,
        .followup_preroll_samples = VOICE_FOLLOWUP_PREROLL_SAMPLES,
    };
    err = mosaico_voice_realtime_create(&realtime_config, &s_voice.realtime);
    if (err != ESP_OK) goto no_mem;
    const mosaico_voice_tts_config_t tts_config = {
        .audio_generation = &s_voice.current_audio_session_generation,
        .lease_closing = mosaico_voice_realtime_closing_sequence(s_voice.realtime),
        .transport_epoch = mosaico_voice_events_epoch_sequence(s_voice.events),
        .pending_generation = &s_voice.downlink_control.pending_tts_generation,
        .boundary_lock = &s_turn_lock,
        .start_blocked_locked = voice_tts_start_blocked_locked,
        .start_committed_locked = voice_tts_start_committed_locked,
        .boundary_ctx = &s_voice,
    };
    err = mosaico_voice_tts_create(&tts_config, &s_voice.tts);
    if (err != ESP_OK) goto no_mem;
    s_voice.protocol_queue = xQueueCreateWithCaps(VOICE_PROTOCOL_QUEUE_DEPTH,
                                                  sizeof(voice_protocol_event_t),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_voice.stopped = xSemaphoreCreateBinary();

    if (s_voice.turns == NULL ||
            s_voice.protocol_queue == NULL ||
            s_voice.stopped == NULL) {
        goto no_mem;
    }
    err = mosaico_voice_codec_create(&s_voice.codec);
    if (err != ESP_OK) {
        goto codec_failed;
    }

    err = mosaico_voice_uplink_create(s_voice.pcm, s_voice.codec,
            voice_send_encoded, &s_voice, &s_voice.uplink);
    if (err != ESP_OK) goto codec_failed;

    const mosaico_voice_downlink_config_t downlink_config = {
        .control = &s_voice.downlink_control,
        .audio_generation = &s_voice.current_audio_session_generation,
        .lease_closing = mosaico_voice_realtime_closing_sequence(s_voice.realtime),
        .wire_generation = mosaico_voice_tts_generation_sequence(s_voice.tts),
        .pcm_write_seq = mosaico_voice_pcm_sequence(s_voice.pcm),
        .codec = s_voice.codec,
        .play_pcm = config->play_pcm,
        .play_pcm_tagged = config->play_pcm_tagged,
        .play_ctx = config->ctx,
        .wake_owner = voice_downlink_wake_owner,
        .owner_ctx = &s_voice,
    };
    err = mosaico_voice_downlink_create(&downlink_config, &s_voice.downlink);
    if (err != ESP_OK) {
        goto codec_failed;
    }

    if (xTaskCreatePinnedToCoreWithCaps(voice_owner_task,
                                        "mosaico_voice",
                                        CONFIG_MOSAICO_VOICE_TASK_STACK_SIZE,
                                        &s_voice,
                                        CONFIG_MOSAICO_VOICE_TASK_PRIORITY,
                                        &s_voice.task,
                                        CONFIG_MOSAICO_VOICE_TASK_CORE,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        mosaico_voice_downlink_stop(s_voice.downlink);
        TaskHandle_t feeder_task = mosaico_voice_downlink_task(s_voice.downlink);
        while (eTaskGetState(feeder_task) != eSuspended) {
            vTaskDelay(1);
        }
        mosaico_voice_downlink_destroy(s_voice.downlink);
        s_voice.downlink = NULL;
        goto codec_failed;
    }
    mosaico_voice_binding_publish(MOSAICO_VOICE_BINDING_WAITING_NETWORK, NULL, NULL);
    portENTER_CRITICAL(&s_lifecycle_lock);
    atomic_store_explicit(&s_voice.initialized, true, memory_order_release);
    s_voice_initializing = false;
    s_voice_lifecycle = VOICE_LIFECYCLE_RUNNING;
    portEXIT_CRITICAL(&s_lifecycle_lock);
    ESP_LOGI(TAG, "voice ready: PCM ring=%us/%u samples, Opus=16k/mono/60ms/24kbps, owner=%uB feeder=%uB PSRAM",
             (unsigned)CONFIG_MOSAICO_VOICE_PCM_RING_SECONDS,
             (unsigned)mosaico_voice_pcm_capacity(s_voice.pcm),
             (unsigned)CONFIG_MOSAICO_VOICE_TASK_STACK_SIZE,
             (unsigned)CONFIG_MOSAICO_VOICE_FEEDER_TASK_STACK_SIZE);
    return ESP_OK;

codec_failed:
    mosaico_voice_uplink_destroy(s_voice.uplink);
    s_voice.uplink = NULL;
    mosaico_voice_codec_destroy(s_voice.codec);
    s_voice.codec = NULL;
no_mem:
    mosaico_voice_response_destroy(s_voice.response);
    (void)mosaico_voice_transport_destroy(s_voice.transport);
    mosaico_voice_uplink_destroy(s_voice.uplink);
    mosaico_voice_turn_destroy(s_voice.turns);
    mosaico_voice_tts_destroy(s_voice.tts);
    mosaico_voice_events_destroy(s_voice.events);
    mosaico_voice_realtime_destroy(s_voice.realtime);
    mosaico_voice_pcm_destroy(s_voice.pcm);
    if (s_voice.protocol_queue != NULL) {
        vQueueDeleteWithCaps(s_voice.protocol_queue);
    }
    if (s_voice.stopped != NULL) {
        vSemaphoreDelete(s_voice.stopped);
    }
    mosaico_voice_binding_publish(MOSAICO_VOICE_BINDING_UNAVAILABLE, NULL, NULL);
    portENTER_CRITICAL(&s_lifecycle_lock);
    memset(&s_voice, 0, sizeof(s_voice));
    s_voice_initializing = false;
    s_voice_lifecycle = VOICE_LIFECYCLE_INACTIVE;
    s_shutdown_cleanup_claimed = false;
    portEXIT_CRITICAL(&s_lifecycle_lock);
    return err == ESP_OK ? ESP_ERR_NO_MEM : err;
}

bool mosaico_voice_binding_retry(void)
{
    if (!voice_producer_enter(&s_voice)) return false;
    atomic_store(&s_binding_retry, true);
    voice_wake(&s_voice);
    voice_producer_exit(&s_voice);
    return true;
}

void mosaico_voice_network_changed(bool online)
{
    if (!voice_producer_enter(&s_voice)) return;
    portENTER_CRITICAL(&s_network_request_lock);
    /* Request-first/ready-last closes the admission race with the owner's
     * optimistic true publication. The edge generations retain a coalesced
     * false->true pair while this owner is blocked in a protocol call. */
    atomic_store_explicit(&s_voice.requested_online, online,
                          memory_order_release);
    if (!online) {
        atomic_fetch_add_explicit(
                &s_voice.requested_network_offline_generation, 1u,
                memory_order_release);
    }
    atomic_fetch_add_explicit(&s_voice.requested_network_generation, 1u,
                              memory_order_release);
    if (!online) {
        atomic_store_explicit(&s_voice.ready_for_ptt, false,
                              memory_order_release);
    }
    portEXIT_CRITICAL(&s_network_request_lock);
    voice_wake(&s_voice);
    voice_producer_exit(&s_voice);
}

static void voice_arm_turn_ex(bool local_wake, uint32_t preroll_samples,
                              bool reuse_realtime)
{
    if (!voice_producer_enter(&s_voice)) return;

    if (local_wake && reuse_realtime) {
        bool reused_realtime_lease = false;
        portENTER_CRITICAL(&s_turn_lock);
        if (mosaico_voice_realtime_active(s_voice.realtime) &&
                !mosaico_voice_realtime_closing(s_voice.realtime) &&
                mosaico_voice_turn_suppress_arm(s_voice.turns)) {
            /* The server realtime lease already receives post-AEC PCM. Swallow
             * a passive ARM/START/STOP triplet as an activity hint; publishing
             * a replacement boundary here would erase TTS and reopen UDP. */
            mosaico_voice_realtime_note_activity(s_voice.realtime);
            reused_realtime_lease = true;
        }
        portEXIT_CRITICAL(&s_turn_lock);
        if (reused_realtime_lease) {
            voice_wake(&s_voice);
            voice_producer_exit(&s_voice);
            return;
        }
    }

    /* Exclude capture DMA and the current read, which may contain samples from
     * before physical key-down but are not published to the ring yet. */
    uint32_t sequence = mosaico_voice_pcm_cursor(s_voice.pcm) +
                        VOICE_CONSENT_GUARD_SAMPLES;
    if (preroll_samples > 0) {
        /* A speech-triggered turn is published after its confirmation window,
         * so the utterance onset is already in the echo-cancelled ring. Keep
         * the historical half-ring bound, expanding it for whichever detector
         * admitted this turn. The overwrite guard still leaves one complete
         * encoder frame plus one ingress chunk outside the rewind window. */
        uint32_t limit = mosaico_voice_pcm_capacity(s_voice.pcm) / 2u;
        const uint32_t retained_samples =
                mosaico_voice_pcm_capacity(s_voice.pcm) > VOICE_PCM_OVERWRITE_GUARD_SAMPLES
                ? mosaico_voice_pcm_capacity(s_voice.pcm) - VOICE_PCM_OVERWRITE_GUARD_SAMPLES
                : 0;
        if (limit < preroll_samples) limit = preroll_samples;
        if (limit > retained_samples) limit = retained_samples;
        if (preroll_samples > limit) preroll_samples = limit;
        sequence = mosaico_voice_pcm_cursor(s_voice.pcm) -
                   preroll_samples;
    }
    int64_t arm_time_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_turn_lock);
    /* Serialize physical admission with the owner's final playback-ready
     * publication. Clearing accepted before ready ensures the feeder can
     * never claim a generation after this consent boundary wins. */
    uint32_t interrupted_generation = atomic_exchange_explicit(
            &s_voice.downlink_control.accepted_tts_generation, 0, memory_order_acq_rel);
    atomic_store_explicit(&s_voice.downlink_control.playback_ready_tts_generation, 0,
                          memory_order_release);
    if (interrupted_generation != 0) {
        atomic_store_explicit(&s_voice.requested_barge_tts_generation,
                              interrupted_generation, memory_order_release);
    }
    /* A consent boundary invalidates any pre-START staging permission. Clear
     * it explicitly before the epoch wraps UINT32_MAX -> 0; both endpoint
     * epochs otherwise map to token 1 and could alias across the boundary. */
    atomic_store_explicit(&s_voice.downlink_control.rx_stage_epoch_plus_one, 0,
                          memory_order_release);
    atomic_fetch_add_explicit(&s_voice.downlink_control.rx_epoch, 1, memory_order_acq_rel);
    /* Publish after downlink invalidation so replacement claims acquire
     * one coherent physical-consent boundary. */
    mosaico_voice_turn_arm(s_voice.turns, sequence, arm_time_us, local_wake);
    portEXIT_CRITICAL(&s_turn_lock);
    voice_wake(&s_voice);
    voice_producer_exit(&s_voice);
}

void mosaico_voice_ptt_arm(void)
{
    voice_arm_turn_ex(false, 0, false);
}

void mosaico_voice_wake_arm(void)
{
    /* An admitted keyword is explicit consent to replace the current turn,
     * including TTS on an existing realtime lease. Keep the wake origin so
     * the replacement session still selects realtime listening. */
    voice_arm_turn_ex(true, 0, false);
}

uint32_t mosaico_voice_realtime_barge_begin(void)
{
    if (!voice_producer_enter(&s_voice)) return 0;
    uint32_t result = mosaico_voice_realtime_request_barge(s_voice.realtime);
    voice_producer_exit(&s_voice);
    return result;
}

static bool voice_publish_realtime_barge_finish(uint32_t request_id, voice_realtime_barge_finish_t action)
{
    if (request_id == 0 || action == VOICE_REALTIME_BARGE_FINISH_NONE ||
            !voice_producer_enter(&s_voice)) return false;
    bool result = mosaico_voice_realtime_request_finish(s_voice.realtime, request_id, action);
    voice_producer_exit(&s_voice);
    return result;
}

bool mosaico_voice_realtime_barge_end(uint32_t request_id)
{
    return voice_publish_realtime_barge_finish(
            request_id, VOICE_REALTIME_BARGE_FINISH_END);
}

void mosaico_voice_realtime_barge_cancel(uint32_t request_id)
{
    (void)voice_publish_realtime_barge_finish(
            request_id, VOICE_REALTIME_BARGE_FINISH_CANCEL);
}

uint32_t mosaico_voice_realtime_followup_arm(void)
{
    if (!voice_producer_enter(&s_voice)) return 0;
    uint32_t result = mosaico_voice_realtime_followup_token(s_voice.realtime);
    voice_producer_exit(&s_voice);
    return result;
}

uint32_t mosaico_voice_realtime_followup_begin(uint32_t token)
{
    if (token == 0 || !voice_producer_enter(&s_voice)) return 0;
    uint32_t result = mosaico_voice_realtime_request_followup(s_voice.realtime, token);
    voice_producer_exit(&s_voice);
    return result;
}

bool mosaico_voice_realtime_followup_expire(uint32_t token)
{
    if (token == 0 || !voice_producer_enter(&s_voice)) return 0;
    bool result = mosaico_voice_realtime_request_expire(s_voice.realtime, token);
    voice_producer_exit(&s_voice);
    return result;
}

void mosaico_voice_barge_arm(void)
{
    /* The derived pre-roll covers barge evidence, bounded gaps, VAD attack,
     * and one ingress-frame margin (672 ms in the reference profile). */
    voice_arm_turn_ex(true, VOICE_BARGE_PREROLL_SAMPLES, true);
}

void mosaico_voice_followup_arm(void)
{
    voice_arm_turn_ex(true, VOICE_FOLLOWUP_PREROLL_SAMPLES, true);
}

bool mosaico_voice_ptt_start_checked(void)
{
    if (!voice_producer_enter(&s_voice)) return false;
    uint32_t sequence = mosaico_voice_pcm_cursor(s_voice.pcm);
    int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_turn_lock);
    bool queued = mosaico_voice_turn_start(s_voice.turns, sequence, now_us);
    portEXIT_CRITICAL(&s_turn_lock);
    voice_wake(&s_voice);
    voice_producer_exit(&s_voice);
    return queued;
}

bool mosaico_voice_prompt(const char *utf8_text)
{
    if (utf8_text == NULL || utf8_text[0] == '\0' ||
            strnlen(utf8_text, MOSAICO_VOICE_TEXT_PROMPT_MAX_BYTES + 1u) >
                    MOSAICO_VOICE_TEXT_PROMPT_MAX_BYTES ||
            !voice_producer_enter(&s_voice)) {
        return false;
    }

    bool queued = false;
    portENTER_CRITICAL(&s_turn_lock);
    if (atomic_load_explicit(&s_voice.ready_for_ptt,
                             memory_order_acquire) &&
            !atomic_load_explicit(&s_voice.prompt_pending,
                                  memory_order_relaxed) &&
            !voice_turn_boundary_waiting_locked(&s_voice)) {
        const size_t bytes = strlen(utf8_text);
        memcpy(s_voice.prompt, utf8_text, bytes + 1u);
        atomic_store_explicit(&s_voice.prompt_pending, true,
                              memory_order_release);
        atomic_store_explicit(&s_voice.ready_for_ptt, false,
                              memory_order_release);
        queued = true;
    }
    portEXIT_CRITICAL(&s_turn_lock);

    if (queued) {
        voice_wake(&s_voice);
    }
    voice_producer_exit(&s_voice);
    return queued;
}

void mosaico_voice_ptt_disarm(void)
{
    if (!voice_producer_enter(&s_voice)) return;
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_turn_disarm(s_voice.turns);
    portEXIT_CRITICAL(&s_turn_lock);
    voice_wake(&s_voice);
    voice_producer_exit(&s_voice);
}

void mosaico_voice_ptt_stop(void)
{
    if (!voice_producer_enter(&s_voice)) return;
    uint32_t sequence = mosaico_voice_pcm_cursor(s_voice.pcm);
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_turn_stop(s_voice.turns, sequence);
    portEXIT_CRITICAL(&s_turn_lock);
    voice_wake(&s_voice);
    voice_producer_exit(&s_voice);
}

void mosaico_voice_cancel_turn(void)
{
    if (!voice_producer_enter(&s_voice)) return;
    /* Close admission synchronously. The owner restores readiness only after
     * it has consumed this cancellation and closed the old audio session, so
     * a new START cannot be queued and then erased by voice_clear_turn_requests.
     * The turn lock also serializes this publication with a START's final
     * playback-ready commit. */
    portENTER_CRITICAL(&s_turn_lock);
    mosaico_voice_turn_request_cancel(s_voice.turns);
    atomic_store_explicit(&s_voice.ready_for_ptt, false,
                          memory_order_release);
    portEXIT_CRITICAL(&s_turn_lock);
    voice_wake(&s_voice);
    voice_producer_exit(&s_voice);
}

void mosaico_voice_request_session_end(void)
{
    if (!voice_producer_enter(&s_voice)) return;
    atomic_store_explicit(&s_voice.requested_session_end, true,
                          memory_order_release);
    voice_wake(&s_voice);
    voice_producer_exit(&s_voice);
}

uint32_t mosaico_voice_session_end_seq(void)
{
    if (!voice_producer_enter(&s_voice)) return 0;
    uint32_t sequence = atomic_load_explicit(&s_voice.session_end_seq,
                                             memory_order_acquire);
    voice_producer_exit(&s_voice);
    return sequence;
}

void mosaico_voice_push_pcm(const int16_t *samples, size_t sample_count)
{
    if (samples == NULL || sample_count == 0 || !voice_producer_enter(&s_voice)) {
        return;
    }
    mosaico_voice_pcm_push(s_voice.pcm, samples, sample_count);
    voice_producer_exit(&s_voice);
}

esp_err_t mosaico_voice_shutdown(uint32_t timeout_ms)
{
    TaskHandle_t caller = xTaskGetCurrentTaskHandle();
    TickType_t started = xTaskGetTickCount();
    TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    if (timeout_ms > 0 && timeout_ticks == 0) {
        timeout_ticks = 1;
    }

    bool cleanup_claimed = false;
    for (;;) {
        bool wake_owner = false;
        portENTER_CRITICAL(&s_lifecycle_lock);
        if (s_voice_lifecycle == VOICE_LIFECYCLE_INITIALIZING ||
                s_voice_initializing) {
            portEXIT_CRITICAL(&s_lifecycle_lock);
            return ESP_ERR_INVALID_STATE;
        }
        if (s_voice_lifecycle == VOICE_LIFECYCLE_INACTIVE) {
            portEXIT_CRITICAL(&s_lifecycle_lock);
            return ESP_OK;
        }
        /* status_changed executes on the owner and play_pcm executes on the
         * feeder. Either task waiting for its own stop handshake deadlocks. */
        if (caller == s_voice.task || caller == mosaico_voice_downlink_task(s_voice.downlink)) {
            portEXIT_CRITICAL(&s_lifecycle_lock);
            return ESP_ERR_INVALID_STATE;
        }
        if (s_voice_lifecycle == VOICE_LIFECYCLE_RUNNING) {
            s_voice_lifecycle = VOICE_LIFECYCLE_STOPPING;
            atomic_store_explicit(&s_voice.initialized, false,
                                  memory_order_release);
            atomic_store_explicit(&s_voice.requested_shutdown, true,
                                  memory_order_release);
            wake_owner = true;
        }
        if (!s_shutdown_cleanup_claimed) {
            s_shutdown_cleanup_claimed = true;
            cleanup_claimed = true;
        }
        portEXIT_CRITICAL(&s_lifecycle_lock);

        if (wake_owner) {
            voice_wake(&s_voice);
        }
        if (cleanup_claimed) {
            break;
        }

        TickType_t elapsed = xTaskGetTickCount() - started;
        if (elapsed >= timeout_ticks) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }

    TickType_t elapsed = xTaskGetTickCount() - started;
    TickType_t remaining = elapsed < timeout_ticks ? timeout_ticks - elapsed : 0;
    SemaphoreHandle_t stopped = s_voice.stopped;
    if (stopped == NULL || xSemaphoreTake(stopped, remaining) != pdTRUE) {
        /* The owner/feeder may still be blocked inside an application callback.
         * Keep every shared object alive and let a later caller resume cleanup. */
        portENTER_CRITICAL(&s_lifecycle_lock);
        if (s_voice_lifecycle == VOICE_LIFECYCLE_STOPPING) {
            s_shutdown_cleanup_claimed = false;
        }
        portEXIT_CRITICAL(&s_lifecycle_lock);
        return stopped == NULL ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
    }

    TaskHandle_t task = s_voice.task;
    TaskHandle_t feeder_task = mosaico_voice_downlink_task(s_voice.downlink);
    while (((task != NULL && eTaskGetState(task) != eSuspended) ||
            (feeder_task != NULL &&
             eTaskGetState(feeder_task) != eSuspended)) &&
            (xTaskGetTickCount() - started) < timeout_ticks) {
        vTaskDelay(1);
    }
    if ((task != NULL && eTaskGetState(task) != eSuspended) ||
            (feeder_task != NULL &&
             eTaskGetState(feeder_task) != eSuspended)) {
        /* Preserve the stop token and every referenced object so another
         * caller can retry after both WithCaps workers finish parking. */
        xSemaphoreGive(stopped);
        portENTER_CRITICAL(&s_lifecycle_lock);
        if (s_voice_lifecycle == VOICE_LIFECYCLE_STOPPING) {
            s_shutdown_cleanup_claimed = false;
        }
        portEXIT_CRITICAL(&s_lifecycle_lock);
        return ESP_ERR_TIMEOUT;
    }
    vQueueDeleteWithCaps(s_voice.protocol_queue);
    vSemaphoreDelete(s_voice.stopped);
    /* Other shutdown callers still check the worker identity while STOPPING.
     * Detach the heap owner under their lifecycle lock before freeing it. */
    portENTER_CRITICAL(&s_lifecycle_lock);
    mosaico_voice_downlink_t *downlink = s_voice.downlink;
    s_voice.downlink = NULL;
    portEXIT_CRITICAL(&s_lifecycle_lock);
    mosaico_voice_downlink_destroy(downlink);
    mosaico_voice_tts_destroy(s_voice.tts);
    mosaico_voice_events_destroy(s_voice.events);
    mosaico_voice_realtime_destroy(s_voice.realtime);
    mosaico_voice_pcm_destroy(s_voice.pcm);
    if (task != NULL) {
        vTaskDeleteWithCaps(task);
    }
    mosaico_voice_binding_publish(MOSAICO_VOICE_BINDING_UNAVAILABLE, NULL, NULL);
    portENTER_CRITICAL(&s_lifecycle_lock);
    memset(&s_voice, 0, sizeof(s_voice));
    s_voice_lifecycle = VOICE_LIFECYCLE_INACTIVE;
    s_shutdown_cleanup_claimed = false;
    portEXIT_CRITICAL(&s_lifecycle_lock);
    return ESP_OK;
}

bool mosaico_voice_is_initialized(void)
{
    portENTER_CRITICAL(&s_lifecycle_lock);
    bool initialized = s_voice_lifecycle == VOICE_LIFECYCLE_RUNNING &&
            atomic_load_explicit(&s_voice.initialized, memory_order_relaxed);
    portEXIT_CRITICAL(&s_lifecycle_lock);
    return initialized;
}

bool mosaico_voice_is_ready(void)
{
    portENTER_CRITICAL(&s_lifecycle_lock);
    bool ready = s_voice_lifecycle == VOICE_LIFECYCLE_RUNNING &&
            atomic_load_explicit(&s_voice.initialized, memory_order_relaxed) &&
            atomic_load_explicit(&s_voice.ready_for_ptt, memory_order_relaxed);
    portEXIT_CRITICAL(&s_lifecycle_lock);
    return ready;
}

uint32_t mosaico_voice_active_tts_generation(void)
{
    return atomic_load_explicit(&s_voice.downlink_control.accepted_tts_generation,
                                memory_order_acquire);
}

uint32_t mosaico_voice_stack_min_free_bytes(void)
{
    if (!voice_producer_enter(&s_voice)) return 0;
    TaskHandle_t task = s_voice.task;
    TaskHandle_t feeder_task = mosaico_voice_downlink_task(s_voice.downlink);
    uint32_t owner_free = task != NULL ? (uint32_t)uxTaskGetStackHighWaterMark(task) : 0;
    uint32_t feeder_free = feeder_task != NULL
            ? (uint32_t)uxTaskGetStackHighWaterMark(feeder_task) : 0;
    uint32_t free_bytes = owner_free == 0 ? feeder_free :
                          feeder_free == 0 ? owner_free :
                          (owner_free < feeder_free ? owner_free : feeder_free);
    voice_producer_exit(&s_voice);
    return free_bytes;
}

void mosaico_voice_get_binding_snapshot(mosaico_voice_binding_snapshot_t *snapshot)
{
    mosaico_voice_binding_snapshot(snapshot);
}

void mosaico_voice_get_downlink_stats(mosaico_voice_downlink_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    memset(stats, 0, sizeof(*stats));
    if (!voice_producer_enter(&s_voice)) {
        return;
    }
    mosaico_voice_downlink_get_stats(s_voice.downlink, stats);
    voice_producer_exit(&s_voice);
}

#endif
