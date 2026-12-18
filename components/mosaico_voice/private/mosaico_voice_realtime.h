/* Audio callback leases, realtime authorization and media guard ownership. */
#pragma once
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "mosaico_voice_downlink.h"
#include "mosaico_voice_pcm.h"
#include "mosaico_voice_uplink.h"
#include "mosaico_voice_realtime_guard.h"

typedef struct mosaico_voice_realtime mosaico_voice_realtime_t;
typedef enum {
    VOICE_REALTIME_BARGE_FINISH_NONE = 0,
    VOICE_REALTIME_BARGE_FINISH_END,
    VOICE_REALTIME_BARGE_FINISH_CANCEL,
} voice_realtime_barge_finish_t;
typedef struct {
    portMUX_TYPE *lock;
    const _Atomic uint32_t *audio_generation;
    mosaico_voice_downlink_control_t *downlink_control;
    mosaico_voice_pcm_t *pcm;
    void (*wake_owner)(void *ctx);
    void *owner_ctx;
    uint32_t barge_preroll_samples, followup_preroll_samples;
} mosaico_voice_realtime_config_t;
/* Owner-task phase values. These are input snapshots, never shared storage. */
typedef struct {
    bool stream_ready, speaking, awaiting_response, settling;
} mosaico_voice_realtime_phase_t;
typedef struct {
    bool admitted, followup;
    uint32_t request_id, tts_generation, guard_epoch, followup_token;
} mosaico_voice_realtime_begin_result_t;
typedef struct {
    bool applied;
    voice_realtime_barge_finish_t action;
    uint32_t request_id, release_seq;
} mosaico_voice_realtime_finish_result_t;

/* Config borrows remain valid through destroy. Callback producers must drain
 * first; downlink and TTS must release their read-only closing reference.
 * Methods ending in _locked require the shared turn lock. Other operations
 * take it as needed and never invoke callbacks while holding it. */

typedef struct { uint32_t token; bool rejected; } mosaico_voice_realtime_drain_result_t;
esp_err_t mosaico_voice_realtime_create(const mosaico_voice_realtime_config_t *config, mosaico_voice_realtime_t **out);

void mosaico_voice_realtime_destroy(mosaico_voice_realtime_t *ctx);

void mosaico_voice_realtime_reject(
        mosaico_voice_realtime_t *ctx, uint32_t audio_generation);

bool mosaico_voice_realtime_admit_text(
        mosaico_voice_realtime_t *ctx,
        uint32_t audio_generation,
        uint32_t control_seq,
        uint32_t *authorization_id,
        bool *response_started_after_authorization);

bool mosaico_voice_realtime_callback_enter(mosaico_voice_realtime_t *ctx,
                                          bool publish_activity,
                                          bool *tracked);

void mosaico_voice_realtime_callback_leave(mosaico_voice_realtime_t *ctx, bool tracked);

void mosaico_voice_realtime_reset(mosaico_voice_realtime_t *ctx);

void mosaico_voice_realtime_reject_dropped_text(mosaico_voice_realtime_t *ctx, uint32_t audio_generation, uint32_t authorization_id, uint32_t control_seq);

bool mosaico_voice_realtime_consume_text(mosaico_voice_realtime_t *ctx, uint32_t audio_generation, uint32_t authorization_id, uint32_t control_seq);

uint32_t mosaico_voice_realtime_request_barge(mosaico_voice_realtime_t *ctx);

uint32_t mosaico_voice_realtime_followup_token(mosaico_voice_realtime_t *ctx);

uint32_t mosaico_voice_realtime_request_followup(mosaico_voice_realtime_t *ctx, uint32_t token);

bool mosaico_voice_realtime_request_expire(mosaico_voice_realtime_t *ctx, uint32_t token);

bool mosaico_voice_realtime_request_finish(mosaico_voice_realtime_t *ctx, uint32_t request_id, voice_realtime_barge_finish_t action);

mosaico_voice_realtime_begin_result_t mosaico_voice_realtime_consume_begin(mosaico_voice_realtime_t *ctx, mosaico_voice_realtime_phase_t phase, uint32_t *read_seq);

mosaico_voice_realtime_finish_result_t mosaico_voice_realtime_consume_finish(mosaico_voice_realtime_t *ctx, uint32_t *read_seq);

uint32_t mosaico_voice_realtime_consume_expire(mosaico_voice_realtime_t *ctx, bool stream_ready, uint32_t *read_seq);

uint32_t mosaico_voice_realtime_rejection_ready(mosaico_voice_realtime_t *ctx, bool session_active);

void mosaico_voice_realtime_rejection_retired(mosaico_voice_realtime_t *ctx);

const _Atomic bool *mosaico_voice_realtime_closing_sequence(const mosaico_voice_realtime_t *ctx);

bool mosaico_voice_realtime_active(const mosaico_voice_realtime_t *ctx);

bool mosaico_voice_realtime_closing(const mosaico_voice_realtime_t *ctx);

uint32_t mosaico_voice_realtime_epoch(const mosaico_voice_realtime_t *ctx);

uint32_t mosaico_voice_realtime_inflight(const mosaico_voice_realtime_t *ctx);

uint32_t mosaico_voice_realtime_published_request(const mosaico_voice_realtime_t *ctx);

void mosaico_voice_realtime_close_admission_locked(mosaico_voice_realtime_t *ctx);

void mosaico_voice_realtime_open_admission_locked(mosaico_voice_realtime_t *ctx);

bool mosaico_voice_realtime_deactivate_locked(mosaico_voice_realtime_t *ctx);

void mosaico_voice_realtime_hold_media_locked(mosaico_voice_realtime_t *ctx);

bool mosaico_voice_realtime_media_held_locked(const mosaico_voice_realtime_t *ctx);

bool mosaico_voice_realtime_start_blocked_locked(const mosaico_voice_realtime_t *ctx, uint32_t audio_generation);

void mosaico_voice_realtime_tts_committed_locked(mosaico_voice_realtime_t *ctx, uint32_t generation, uint32_t *start_pcm_seq, uint32_t *guard_epoch);

bool mosaico_voice_realtime_tts_ingress_locked(mosaico_voice_realtime_t *ctx, uint32_t audio_generation, uint32_t control_seq, bool *protocol_blocked);

bool mosaico_voice_realtime_boundary_waiting_locked(const mosaico_voice_realtime_t *ctx);

bool mosaico_voice_realtime_take_activity(mosaico_voice_realtime_t *ctx);

void mosaico_voice_realtime_note_activity(mosaico_voice_realtime_t *ctx);

void mosaico_voice_realtime_prepare_listen_locked(mosaico_voice_realtime_t *ctx, bool realtime_requested);

void mosaico_voice_realtime_rollback_listen_locked(mosaico_voice_realtime_t *ctx);

void mosaico_voice_realtime_accept_tts_locked(mosaico_voice_realtime_t *ctx, uint32_t generation, uint32_t start_pcm_seq, uint32_t published_guard_epoch);

mosaico_voice_realtime_drain_result_t mosaico_voice_realtime_response_drained_locked(mosaico_voice_realtime_t *ctx, bool turn_waiting, uint32_t write_seq, uint32_t *read_seq);

mosaico_voice_realtime_guard_plan_t mosaico_voice_realtime_plan_locked(mosaico_voice_realtime_t *ctx, uint32_t read_seq, uint32_t samples);

void mosaico_voice_realtime_finish_frame_locked(mosaico_voice_realtime_t *ctx, const mosaico_voice_realtime_guard_plan_t *plan, uint32_t write_seq, uint32_t *read_seq);

bool mosaico_voice_realtime_activity_pending_locked(const mosaico_voice_realtime_t *ctx);
