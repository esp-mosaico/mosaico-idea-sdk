/* Downlink owns packet storage, feeder lifetime, decoding and playback results.
 * The protocol owner publishes generation fences through the control mailbox;
 * neither side exposes its ordinary task-local state to the other. */
#pragma once

#include <stdatomic.h>

#include "mosaico_voice.h"
#include "mosaico_voice_codec.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MOSAICO_VOICE_RX_PACKET_MAX 1536u
#define MOSAICO_VOICE_ECHO_GUARD_SAMPLES ((MOSAICO_VOICE_SAMPLE_RATE_HZ * 80u) / 1000u)

typedef struct mosaico_voice_downlink mosaico_voice_downlink_t;

/* Atomics preserve the existing callback/owner publication order. The owner
 * serializes compound protocol transitions with its turn lock. Downlink only
 * reads this mailbox; publication is followed by downlink_wake when required. */
typedef struct {
    _Atomic uint32_t rx_epoch;
    _Atomic uint32_t rx_drain_generation;
    _Atomic uint32_t rx_stage_epoch_plus_one;
    _Atomic uint32_t pending_tts_generation;
    _Atomic uint32_t accepted_tts_generation;
    _Atomic uint32_t playback_ready_tts_generation;
} mosaico_voice_downlink_control_t;

typedef struct {
    const mosaico_voice_downlink_control_t *control;
    const _Atomic uint32_t *audio_generation;
    const _Atomic bool *lease_closing;
    const _Atomic uint32_t *wire_generation;
    const _Atomic uint32_t *pcm_write_seq;
    mosaico_voice_codec_t *codec;
    mosaico_voice_play_pcm_cb_t play_pcm;
    mosaico_voice_play_pcm_tagged_cb_t play_pcm_tagged;
    void *play_ctx;
    void (*wake_owner)(void *ctx);
    void *owner_ctx;
} mosaico_voice_downlink_config_t;

typedef struct {
    uint32_t played_total;
    uint32_t played_generation;
    uint32_t echo_floor_seq;
    esp_err_t error;
    uint32_t error_epoch;
    uint32_t error_generation;
} mosaico_voice_downlink_feedback_t;

/* All borrowed pointers/callbacks must remain valid until destroy. A successful
 * create owns the worker and buffers; failure leaves *out NULL. The caller
 * quiesces producer callbacks before stop, and keeps the codec until stop. */
esp_err_t mosaico_voice_downlink_create(
        const mosaico_voice_downlink_config_t *config,
        mosaico_voice_downlink_t **out);
void mosaico_voice_downlink_stop(mosaico_voice_downlink_t *downlink);
/* Call after stop and after the worker has suspended. The init-failure path
 * may pass NULL. Keeping deletion separate preserves public shutdown timeouts. */
void mosaico_voice_downlink_destroy(mosaico_voice_downlink_t *downlink);
TaskHandle_t mosaico_voice_downlink_task(const mosaico_voice_downlink_t *downlink);
void mosaico_voice_downlink_wake(mosaico_voice_downlink_t *downlink);

/* receive requires the caller's admitted producer/audio-generation lease.
 * reject counts a callback that could not obtain that lease or valid payload. */
void mosaico_voice_downlink_receive(mosaico_voice_downlink_t *downlink,
        const uint8_t *data, size_t len, uint32_t audio_generation);
void mosaico_voice_downlink_reject(mosaico_voice_downlink_t *downlink);
void mosaico_voice_downlink_discard(mosaico_voice_downlink_t *downlink);
bool mosaico_voice_downlink_idle(const mosaico_voice_downlink_t *downlink);
bool mosaico_voice_downlink_token_matches(const mosaico_voice_downlink_t *downlink,
        uint32_t epoch, uint32_t generation);
uint32_t mosaico_voice_downlink_outstanding(const mosaico_voice_downlink_t *downlink);
bool mosaico_voice_downlink_inflight(const mosaico_voice_downlink_t *downlink);
void mosaico_voice_downlink_set_prebuffering(mosaico_voice_downlink_t *downlink,
        bool prebuffering);
/* Owner-only consumer: acknowledges playback errors and rate-limits drop logs. */
void mosaico_voice_downlink_poll(mosaico_voice_downlink_t *downlink,
        mosaico_voice_downlink_feedback_t *feedback);
void mosaico_voice_downlink_get_stats(const mosaico_voice_downlink_t *downlink,
        mosaico_voice_downlink_stats_t *stats);

static inline uint32_t mosaico_voice_downlink_stage_token(uint32_t epoch)
{
    /* Keep staging armed even at the generation wrap boundary. */
    return epoch == UINT32_MAX ? 1u : epoch + 1u;
}
