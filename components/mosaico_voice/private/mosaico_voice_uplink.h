/* Owner-task-only media transmitter. Session admission and control stay outside. */
#pragma once
#include "mosaico_voice_codec.h"
#include "mosaico_voice_pcm.h"

#define MOSAICO_VOICE_UPLINK_FRAME_MS 60u
#define MOSAICO_VOICE_UPLINK_FRAME_SAMPLES ((MOSAICO_VOICE_SAMPLE_RATE_HZ * MOSAICO_VOICE_UPLINK_FRAME_MS) / 1000u)

typedef struct mosaico_voice_uplink mosaico_voice_uplink_t;
typedef esp_err_t (*mosaico_voice_uplink_send_fn)(const uint8_t *data, size_t size, void *ctx);
typedef struct { uint32_t attempts, sent, drops, guarded; } mosaico_voice_uplink_stats_t;

/* Per-pump value copy of the session's capture boundaries, never shared state. */
typedef struct {
    uint32_t read_seq, release_seq;
    int64_t duration_deadline_us, release_deadline_us;
    bool stop_pending, realtime;
} mosaico_voice_uplink_capture_t;

typedef enum {
    MOSAICO_UPLINK_WAIT = 0,
    MOSAICO_UPLINK_ADVANCED,
    MOSAICO_UPLINK_FINISHED,
    MOSAICO_UPLINK_FAILED,
} mosaico_voice_uplink_action_t;
typedef struct {
    mosaico_voice_uplink_action_t action;
    esp_err_t error;
    const char *stage;
    bool duration_limited;
    bool pressure_limit;
    bool live_audio; /* A full, non-quiet frame reached the realtime transport. */
} mosaico_voice_uplink_result_t;

/* Borrowed PCM/codec/callback resources outlive this owner; destroy only after
 * the session task has stopped pumping. No new task or lock is introduced. */
esp_err_t mosaico_voice_uplink_create(mosaico_voice_pcm_t *pcm,
        mosaico_voice_codec_t *codec, mosaico_voice_uplink_send_fn send,
        void *send_ctx, mosaico_voice_uplink_t **out);
void mosaico_voice_uplink_destroy(mosaico_voice_uplink_t *uplink);
/* Bind the MQTT/UDP return route without consuming microphone PCM. */
esp_err_t mosaico_voice_uplink_prime(mosaico_voice_uplink_t *uplink);
void mosaico_voice_uplink_reset(mosaico_voice_uplink_t *uplink, bool reset_log);
void mosaico_voice_uplink_start(mosaico_voice_uplink_t *uplink, int64_t now);
void mosaico_voice_uplink_promote(mosaico_voice_uplink_t *uplink);
void mosaico_voice_uplink_stop_manual(mosaico_voice_uplink_t *uplink);
void mosaico_voice_uplink_response_seen(mosaico_voice_uplink_t *uplink);
bool mosaico_voice_uplink_degraded(const mosaico_voice_uplink_t *uplink);
mosaico_voice_uplink_stats_t mosaico_voice_uplink_stats(const mosaico_voice_uplink_t *uplink, bool realtime);
void mosaico_voice_uplink_log_abort(const mosaico_voice_uplink_t *uplink,
        bool local_wake, uint32_t captured_samples, const char *stage, esp_err_t err);

/* Exactly one media frame per step. A failed manual tail never submits STOP. */
mosaico_voice_uplink_result_t mosaico_voice_uplink_step(mosaico_voice_uplink_t *uplink,
        mosaico_voice_uplink_capture_t *capture);
/* Realtime admission remains a turn-lock transaction between prepare and send.
 * The caller must finish the exact guard plan before advancing the media clock. */
mosaico_voice_uplink_action_t mosaico_voice_uplink_prepare_realtime(mosaico_voice_uplink_t *uplink, uint32_t *read_seq);
mosaico_voice_uplink_result_t mosaico_voice_uplink_send_realtime(mosaico_voice_uplink_t *uplink,
        uint32_t read_seq, uint32_t live_samples);
void mosaico_voice_uplink_advance_realtime(mosaico_voice_uplink_t *uplink);
