/**
 * The voice owner's context and the calls between the owner's files.
 *
 * One owner task (voice_owner_task() in mosaico_voice.c) serializes every
 * XiaoZhi call and the session state below. The owner is split by concern:
 * mosaico_voice.c keeps the task, the lifecycle, the public API and the
 * status, admission, connection and turn-request helpers the others share;
 * mosaico_voice_session.c owns the audio session and the uplink turn,
 * mosaico_voice_realtime_session.c the realtime lease,
 * mosaico_voice_tts_flow.c the TTS accept, drain and resync flow, and
 * mosaico_voice_protocol.c the SDK callbacks and the protocol mailboxes
 * they feed. The private owners (mosaico_voice_<owner>.c) never see this
 * context.
 *
 * Only the owner task touches the plain fields of voice_context_t;
 * producers publish through its atomics and the owners' mailboxes.
 * s_turn_lock is the short turn and admission lock the owner shares with
 * the realtime, TTS and turn owners.
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_event.h"
#include "esp_xiaozhi_chat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mosaico_voice.h"
#include "mosaico_voice_codec.h"
#include "mosaico_voice_downlink.h"
#include "mosaico_voice_events.h"
#include "mosaico_voice_pcm.h"
#include "mosaico_voice_provision.h"
#include "mosaico_voice_realtime.h"
#include "mosaico_voice_response.h"
#include "mosaico_voice_transport.h"
#include "mosaico_voice_tts.h"
#include "mosaico_voice_turn.h"
#include "mosaico_voice_uplink.h"

/* These integer symbols are hidden when their wake feature is disabled and
 * are therefore absent from sdkconfig.h. Keep the PCM ring calculation valid
 * for reusable voice-only builds; the matching gates remain disabled. */
#ifndef CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS
#define CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS 256
#endif
#ifndef CONFIG_MOSAICO_WAKE_BARGE_WARMUP_MS
#define CONFIG_MOSAICO_WAKE_BARGE_WARMUP_MS 512
#endif
#ifndef CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS
#define CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS 96
#endif
#ifndef CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS
#define CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS 960
#endif
#ifndef CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS
#define CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS 160
#endif
#ifndef CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS
#define CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS 10000
#endif
#ifndef CONFIG_MOSAICO_WAKE_CONTINUOUS_SESSION_MAX_SECONDS
#define CONFIG_MOSAICO_WAKE_CONTINUOUS_SESSION_MAX_SECONDS 180
#endif
#ifndef CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE
#define CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE 0
#endif

#define VOICE_FRAME_MS MOSAICO_VOICE_UPLINK_FRAME_MS
#define VOICE_FRAME_SAMPLES ((MOSAICO_VOICE_SAMPLE_RATE_HZ * VOICE_FRAME_MS) / 1000u)
#define VOICE_POSTROLL_SAMPLES ((MOSAICO_VOICE_SAMPLE_RATE_HZ * 20u) / 1000u)
#define VOICE_POSTROLL_TIMEOUT_US (100LL * 1000LL)
#define VOICE_BOUNDARY_WAIT_US (200LL * 1000LL)
#define VOICE_PROTOCOL_QUEUE_DEPTH 12u
#define VOICE_TTS_QUEUE_DEPTH MOSAICO_VOICE_TTS_QUEUE_DEPTH
#define VOICE_DETAIL_MAX 160u
#define VOICE_CONNECT_TIMEOUT_US (30LL * 1000LL * 1000LL)
#define VOICE_RESPONSE_TIMEOUT_US MOSAICO_VOICE_RESPONSE_WAIT_US
/* 上行结束后服务器首个回执（STT 转写/回答/MCP 任一）的封顶等待。打断后的
 * 残响误判会上传一段近乎纯静音的回合，服务器对其不发任何消息；没有这层
 * 早退，用户要对着沉默的设备干等满 15 秒。 */
#define VOICE_STT_TIMEOUT_US MOSAICO_VOICE_RESPONSE_RECEIPT_US
#define VOICE_REALTIME_IDLE_US \
        ((int64_t)CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS * 1000LL + \
         VOICE_STT_TIMEOUT_US)
#define VOICE_REALTIME_HARD_US \
        ((int64_t)CONFIG_MOSAICO_WAKE_CONTINUOUS_SESSION_MAX_SECONDS * \
         1000LL * 1000LL)
#define VOICE_RX_CONTROL_LEAD_GRACE_US (1000LL * 1000LL)
#define VOICE_REALTIME_HARD_CLOSE_GRACE_US VOICE_RESPONSE_TIMEOUT_US
#define VOICE_STABLE_CONNECTION_US (30LL * 1000LL * 1000LL)
/* Bounded warm audio session. Armed only by a transport-connect event, never
 * by its own expiry, so an unattended device settles back to transport-only
 * idle instead of cycling hello/goodbye. 0 restores the 2.15.0 lifecycle. */
#define VOICE_WARM_SESSION_US \
        ((int64_t)CONFIG_MOSAICO_VOICE_WARM_SESSION_SECONDS * 1000LL * 1000LL)
#define VOICE_PCM_INGRESS_CHUNK_SAMPLES MOSAICO_VOICE_PCM_INGRESS_CHUNK_SAMPLES
#define VOICE_CONSENT_GUARD_SAMPLES ((MOSAICO_VOICE_SAMPLE_RATE_HZ * 80u) / 1000u)
#define VOICE_BARGE_VAD_ATTACK_MS 128u
#define VOICE_BARGE_FRAME_MARGIN_MS 96u
#define VOICE_BARGE_PREROLL_SAMPLES \
        ((MOSAICO_VOICE_SAMPLE_RATE_HZ * \
          (CONFIG_MOSAICO_WAKE_BARGE_WARMUP_MS + \
           CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS + \
           2u * CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS + \
           VOICE_BARGE_VAD_ATTACK_MS + VOICE_BARGE_FRAME_MARGIN_MS)) / 1000u)
/* Rewind across calibration, local admission, the AFE's 128 ms VAD attack,
 * and a frame margin. Clamping to the active TTS boundary keeps this larger
 * window from ever replaying the preceding user turn. */
#define VOICE_FOLLOWUP_VAD_ATTACK_MS 128u
#define VOICE_FOLLOWUP_FRAME_MARGIN_MS 64u
#define VOICE_FOLLOWUP_PREROLL_SAMPLES \
        ((MOSAICO_VOICE_SAMPLE_RATE_HZ * \
          (CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS + \
           2u * CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS + \
           VOICE_FOLLOWUP_VAD_ATTACK_MS + \
           VOICE_FOLLOWUP_FRAME_MARGIN_MS)) / 1000u)

#define VOICE_PCM_OVERWRITE_GUARD_SAMPLES (VOICE_FRAME_SAMPLES + VOICE_PCM_INGRESS_CHUNK_SAMPLES)

typedef enum {
    VOICE_PROTO_USER_TEXT = 0,
    VOICE_PROTO_ASSISTANT_TEXT,
    VOICE_PROTO_ERROR,
    VOICE_PROTO_SYSTEM_IGNORED,
} voice_protocol_kind_t;

typedef struct {
    voice_protocol_kind_t kind;
    esp_err_t error;
    uint32_t epoch;
    uint32_t audio_generation;
    uint32_t control_seq;
    uint32_t realtime_authorization_id;
    bool realtime_user_text_admitted;
    bool realtime_response_started_after_authorization;
    char detail[VOICE_DETAIL_MAX];
} voice_protocol_event_t;

typedef struct {
    mosaico_voice_config_t config;
    mosaico_voice_downlink_t *downlink;
    mosaico_voice_downlink_control_t downlink_control;
    TaskHandle_t task;
    QueueHandle_t protocol_queue;
    mosaico_voice_tts_t *tts;
    SemaphoreHandle_t stopped;
    mosaico_voice_codec_t *codec;
    mosaico_voice_turn_t *turns;
    mosaico_voice_pcm_t *pcm;
    mosaico_voice_uplink_t *uplink;
    mosaico_voice_realtime_t *realtime;
    mosaico_voice_events_t *events;
    mosaico_voice_response_t *response;
    _Atomic uint32_t producers;
    _Atomic bool initialized;
    _Atomic bool ready_for_ptt;
    _Atomic bool requested_online;
    _Atomic uint32_t requested_network_generation;
    _Atomic uint32_t requested_network_offline_generation;
    _Atomic bool requested_session_end;
    _Atomic uint32_t session_end_seq;
    _Atomic bool requested_shutdown;
    _Atomic uint32_t requested_barge_tts_generation;
    _Atomic uint32_t control_seq;
    _Atomic uint32_t protocol_dropped;
    _Atomic uint32_t current_audio_session_generation;
    _Atomic uint32_t mcp_activity_audio_generation;
    _Atomic bool mcp_activity_signal;
    _Atomic bool prompt_pending;

    bool shutdown_requested;
    bool network_online;
    bool transport_connected;
    mosaico_voice_transport_t *transport;

    bool ptt_pressed;
    bool turn_pending;
    bool pending_local_wake;
    bool tx_local_wake;
    bool tx_active;
    bool tx_stop_pending;
    bool realtime_session_active;
    bool realtime_stream_active;
    bool realtime_end_seq_published;
    bool awaiting_response;
    bool speaking;
    bool audio_open;
    bool audio_session_local_wake;
    /* One-shot open of an idle warm session after transport connect, and the
     * one-strike-per-boot latch that keeps a failing warm open from turning
     * into a reconnect storm. Owner-task only. */
    bool warm_open_requested;
    bool warm_open_in_progress;
    bool warm_open_failed;
    bool server_goodbye_pending;
    bool recovery_ready_pending;
    bool echo_floor_valid;
    uint32_t observed_network_generation;
    uint32_t observed_network_offline_generation;
    uint32_t server_goodbye_epoch;
    uint32_t server_goodbye_audio_generation;
    uint32_t pending_start_seq;
    uint32_t pending_stop_seq;
    int64_t pending_start_time_us;
    uint32_t tx_read_seq;
    uint32_t tx_release_seq;
    uint32_t tx_press_seq;
    uint32_t realtime_read_seq;
    uint32_t echo_floor_seq;
    uint32_t observed_rx_played_total;
    uint32_t accepted_tts_start_control_seq;

    int64_t retry_due_us;
    int64_t connect_deadline_us;
    int64_t tx_deadline_us;
    int64_t tx_release_deadline_us;
    int64_t realtime_idle_deadline_us;
    int64_t realtime_hard_deadline_us;
    int64_t server_goodbye_drain_deadline_us;
    int64_t connected_since_us;
    int64_t warm_session_due_us;   /* close an unused warm session at this us */
    uint32_t retry_ms;
    uint32_t protocol_drop_accum;
    int64_t protocol_drop_log_due_us;
    uint32_t realtime_barge_releases;

    mosaico_voice_status_t last_status;
    char last_detail[VOICE_DETAIL_MAX];
    char prompt[MOSAICO_VOICE_TEXT_PROMPT_MAX_BYTES + 1u];
} voice_context_t;

/* The owner's turn and admission lock (mosaico_voice.c). */
extern portMUX_TYPE s_turn_lock;

/* mosaico_voice.c: producer admission, status, admission and the
 * connection and turn-request helpers of the owner task. */
bool voice_producer_enter(voice_context_t *ctx);
void voice_producer_exit(voice_context_t *ctx);
void voice_wake(voice_context_t *ctx);
void voice_status(voice_context_t *ctx,
                  mosaico_voice_status_t status,
                  const char *detail);
void voice_status_force(voice_context_t *ctx,
                        mosaico_voice_status_t status,
                        const char *detail);
void voice_error(voice_context_t *ctx, const char *stage, esp_err_t err);
void voice_invalidate_downlink(voice_context_t *ctx);
bool voice_session_requested(const voice_context_t *ctx);
esp_err_t voice_begin_prompt(voice_context_t *ctx);
bool voice_admission_requested(const voice_context_t *ctx);
void voice_publish_admission(voice_context_t *ctx);
bool voice_turn_boundary_waiting_locked(const voice_context_t *ctx);
void voice_publish_recovery_ready(voice_context_t *ctx);
void voice_disconnect(voice_context_t *ctx);
bool voice_barge_requested(const voice_context_t *ctx);
void voice_forget_pending_claim(voice_context_t *ctx);
void voice_forget_tx_claim(voice_context_t *ctx);
void voice_clear_turn_requests(voice_context_t *ctx);
void voice_reconcile_requests(voice_context_t *ctx);
void voice_cancel_pending_turn(voice_context_t *ctx);
void voice_schedule_retry(voice_context_t *ctx, bool activation_wait);

/* mosaico_voice_session.c: the audio session and the uplink turn. */
void voice_close_audio(voice_context_t *ctx);
void voice_claim_failed_pending_close(voice_context_t *ctx);
void voice_fail_uplink_session(voice_context_t *ctx,
                               const char *stage,
                               esp_err_t err);
esp_err_t voice_open_audio(voice_context_t *ctx);
esp_err_t voice_begin_turn(voice_context_t *ctx);
void voice_pump_uplink(voice_context_t *ctx);
bool voice_claim_manual_close(voice_context_t *ctx,
                              bool allow_orphan_cleanup,
                              bool publish_failed_session_end);

/* mosaico_voice_realtime_session.c: the realtime lease. */
void voice_promote_realtime_stream(voice_context_t *ctx);
void voice_finish_realtime_session(voice_context_t *ctx,
                                   const char *reason,
                                   bool send_stop);
bool voice_realtime_timeout_downlink_idle(voice_context_t *ctx,
                                          int64_t now,
                                          int64_t deadline,
                                          bool wait_for_control_lead,
                                          bool allow_response_tail_retirement);
bool voice_claim_realtime_close(voice_context_t *ctx,
                                bool require_quiet_callbacks,
                                bool allow_orphan_cleanup,
                                bool retire_preclaim_turns,
                                bool force_response_retirement);
bool voice_end_realtime_session(voice_context_t *ctx,
                                const char *reason,
                                bool send_stop,
                                bool require_quiet_callbacks,
                                bool allow_orphan_cleanup,
                                bool retire_preclaim_turns,
                                bool force_response_retirement);
void voice_reconcile_realtime_barge(voice_context_t *ctx);
void voice_reconcile_realtime_barge_finish(voice_context_t *ctx);
void voice_reconcile_realtime_followup_expire(voice_context_t *ctx);
void voice_reconcile_realtime_protocol_reject(voice_context_t *ctx);
void voice_pump_realtime(voice_context_t *ctx);

/* mosaico_voice_tts_flow.c: the TTS wire and the accept, drain and resync
 * flow. */
bool voice_tts_start_blocked_locked(void *arg, uint32_t audio_generation);
void voice_tts_start_committed_locked(void *arg, uint32_t generation,
        uint32_t *start_pcm_seq, uint32_t *guard_epoch);
bool voice_tts_wire_start(voice_context_t *ctx, uint32_t audio_generation,
        uint32_t control_seq, mosaico_voice_tts_message_t *message, bool *protocol_blocked);
bool voice_tts_wire_stop(voice_context_t *ctx,
                         uint32_t audio_generation,
                         uint32_t control_seq,
                         mosaico_voice_tts_message_t *message);
void voice_tts_wire_reset(voice_context_t *ctx);
void voice_tts_wire_abandon_generation(voice_context_t *ctx,
                                       uint32_t generation);
bool voice_tts_wire_is_quiet(voice_context_t *ctx);
void voice_tts_resync(voice_context_t *ctx, const char *stage, esp_err_t err);
void voice_release_tts_abort_barrier(voice_context_t *ctx,
                                     const char *reason);
void voice_finish_tts_after_silence(voice_context_t *ctx);
void voice_drain_tts(voice_context_t *ctx);

/* mosaico_voice_protocol.c: the SDK callbacks and the protocol mailboxes. */
void voice_audio_callback(const uint8_t *data, int len, void *arg);
void voice_chat_callback(esp_xiaozhi_chat_event_t event, void *event_data, void *arg);
void voice_transport_callback(void *arg, esp_event_base_t base, int32_t event_id,
                              void *event_data);
void voice_reconcile_protocol_mailboxes(voice_context_t *ctx);
void voice_reconcile_mcp_activity(voice_context_t *ctx, int64_t now);
void voice_drain_protocol(voice_context_t *ctx);
void voice_finish_server_goodbye(voice_context_t *ctx);
