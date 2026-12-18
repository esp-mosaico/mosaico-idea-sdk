/**
 * State and calls shared by the files of the board voice bridge.
 *
 * board_voice.c owns the bridge's lifecycle and the turn mutex,
 * board_voice_turn.c the turn arbiter, board_voice_status.c the status
 * bridge and board_voice_playback.c the PCM that shares the codec with a
 * voice turn. The variables below were file statics of one board_voice.c
 * and keep their names. The turn mutex (turn_lock_take()) guards the plain
 * ones; the atomic ones are also read without it, as the comments at their
 * definitions say.
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_internal.h"
#include "board_playback_reference.h"
#include "board_product_stream_playback_admission.h"
#include "board_voice_conversation.h"
#include "board_voice_playback_claim.h"
#include "board_voice_wake_admission.h"
#include "sdkconfig.h"
#include "mosaico_voice.h"

#ifndef CONFIG_MOSAICO_WAKE_CONTINUOUS_SESSION_MAX_SECONDS
#define CONFIG_MOSAICO_WAKE_CONTINUOUS_SESSION_MAX_SECONDS 180
#endif
#ifndef CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS
#define CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS 10000
#endif
#ifndef CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE
#define CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE 0
#endif
#ifndef CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE
#define CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE 0
#endif

typedef enum {
    BOARD_VOICE_TURN_NONE = 0,
    BOARD_VOICE_TURN_PHYSICAL_ARMED,
    BOARD_VOICE_TURN_PHYSICAL_ACTIVE,
    BOARD_VOICE_TURN_WAKE_ACTIVE,
    BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE,
    BOARD_VOICE_TURN_FOLLOWUP_PENDING,
    BOARD_VOICE_TURN_PROMPT_ACTIVE,
    BOARD_VOICE_TURN_PRODUCT_EFFECT,
    BOARD_VOICE_TURN_PRODUCT_STREAM,
} board_voice_turn_owner_t;

typedef enum {
    BOARD_VOICE_REALTIME_FOLLOWUP_ARM_LOCAL_FAILURE = 0,
    BOARD_VOICE_REALTIME_FOLLOWUP_ARM_SUPERSEDED,
    BOARD_VOICE_REALTIME_FOLLOWUP_ARMED,
} board_voice_realtime_followup_arm_result_t;

/* board_voice.c: the turn mutex. */
bool turn_lock_take(void);
void turn_lock_give(void);

/* board_voice_turn.c: the turn owner and the hands-free conversation. */
extern _Atomic board_voice_turn_owner_t s_turn_owner;
#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
extern atomic_uint s_wake_started_ms;
#endif
extern _Atomic bool s_turn_lock_ready;
extern bool s_voice_turn_busy;
extern bool s_wake_barge_allowed;
extern bool s_physical_replaced_automatic;
extern board_voice_conversation_t s_conversation;
extern board_voice_wake_origin_t s_handsfree_origin;
extern _Atomic bool s_voice_response_active;
extern uint32_t s_realtime_barge_request_id;
extern uint32_t s_realtime_followup_token;
extern bool s_realtime_followup_expiry_pending;

bool replace_armed_realtime_followup_locked(void);
void cancel_conversation_locked(void);
bool voice_service_ready_locked(void);
bool turn_owner_is_product_audio(board_voice_turn_owner_t owner);
void update_product_audio_focus_locked(void);
void update_wake_gate_locked(bool voice_ready);
void release_turn_locked(bool cancel_automatic);
bool arm_followup_locked(void);
board_voice_realtime_followup_arm_result_t
arm_realtime_followup_locked(void);

/* board_voice_status.c: the voice status bridge. */
extern uint32_t s_seen_session_end_seq;
extern bool s_realtime_barge_playback_cancelled;

void status_changed(mosaico_voice_status_t status, const char *detail, void *ctx);
esp_err_t board_search_mcp_register(struct esp_mcp_s *engine);
esp_err_t board_device_mcp_register(struct esp_mcp_s *engine);
esp_err_t board_schedule_mcp_register(struct esp_mcp_s *engine);

/* board_voice_playback.c: the PCM writers and the AEC playback reference. */
extern board_voice_playback_claim_t s_playback_claim;
extern board_voice_playback_claim_t s_product_effect_reference_claim;
extern board_playback_reference_state_t s_playback_reference;
extern _Atomic(board_audio_playback_epoch_t) s_voice_playback_epoch;
extern _Atomic uint32_t s_voice_playback_tts_generation;
extern board_product_stream_playback_admission_t s_product_stream_admission;

bool cancel_product_stream_admission_locked(void);
void apply_playback_reference(bool active, void *context);
void set_playback_reference(uint32_t source, bool active);
void schedule_product_effect_reference_tail_locked(void);
void cancel_product_effect_reference_locked(void);
esp_err_t play_pcm(const int16_t *mono_pcm,
                   size_t sample_count,
                   uint32_t sample_rate_hz,
                   uint32_t tts_generation,
                   void *ctx);
