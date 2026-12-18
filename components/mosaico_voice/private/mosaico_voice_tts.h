/* Ordered START/STOP ownership. Runtime admission and media policy stay with
 * the session coordinator; this owner serializes wire identity/publication. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#define MOSAICO_VOICE_TTS_QUEUE_DEPTH 8u

typedef struct mosaico_voice_tts mosaico_voice_tts_t;

typedef struct {
    uint32_t epoch;
    uint32_t audio_generation;
    uint32_t generation;
    uint32_t control_seq;
    uint32_t start_pcm_seq;
    uint32_t guard_epoch;
    bool started;
} mosaico_voice_tts_message_t;

typedef struct {
    const _Atomic uint32_t *audio_generation;
    const _Atomic bool *lease_closing;
    const _Atomic uint32_t *transport_epoch;
    _Atomic uint32_t *pending_generation;
    portMUX_TYPE *boundary_lock;
    /* Called only while the wire mutex and then boundary_lock are held.
     * These callbacks must not block or reenter this owner. The first repeats
     * session admission; the second publishes the admitted media boundary and
     * returns value metadata, without accessing this owner's mutable state. */
    bool (*start_blocked_locked)(void *ctx, uint32_t audio_generation);
    void (*start_committed_locked)(void *ctx, uint32_t generation,
            uint32_t *start_pcm_seq, uint32_t *guard_epoch);
    void *boundary_ctx;
} mosaico_voice_tts_config_t;

/* Borrowed config references remain valid until destroy. Failure leaves *out
 * NULL. Destroy only after callbacks, queue consumer, and downlink stop using
 * the owner and its read-only generation sequence. NULL destruction is safe. */
esp_err_t mosaico_voice_tts_create(const mosaico_voice_tts_config_t *config,
        mosaico_voice_tts_t **out);
void mosaico_voice_tts_destroy(mosaico_voice_tts_t *tts);
const _Atomic uint32_t *mosaico_voice_tts_generation_sequence(
        const mosaico_voice_tts_t *tts);

/* The caller first applies its ingress fail-closed admission fence. START
 * repeats admission under wire -> boundary lock before assigning identity.
 * pending_generation is published before queue visibility and CAS-cleared on
 * queue failure. Rejected transitions do not consume a generation. */
bool mosaico_voice_tts_start(mosaico_voice_tts_t *tts,
        uint32_t audio_generation, uint32_t control_seq,
        mosaico_voice_tts_message_t *message, bool *protocol_blocked);
bool mosaico_voice_tts_stop(mosaico_voice_tts_t *tts,
        uint32_t audio_generation, uint32_t control_seq,
        mosaico_voice_tts_message_t *message);
bool mosaico_voice_tts_pop(mosaico_voice_tts_t *tts,
        mosaico_voice_tts_message_t *message);
void mosaico_voice_tts_reset(mosaico_voice_tts_t *tts);
void mosaico_voice_tts_abandon_generation(mosaico_voice_tts_t *tts,
        uint32_t generation);
void mosaico_voice_tts_note_overflow(mosaico_voice_tts_t *tts);
uint32_t mosaico_voice_tts_take_overflow(mosaico_voice_tts_t *tts);
bool mosaico_voice_tts_is_quiet(mosaico_voice_tts_t *tts);

/* Session-close transactions use the same wire -> boundary lock order as
 * START. A successful begin pins the returned quiet snapshot until end;
 * acquire the boundary lock only after begin, and release it before end.
 * Neither operation exposes the queue or its lock. */
bool mosaico_voice_tts_begin_fence(mosaico_voice_tts_t *tts, bool *quiet);
void mosaico_voice_tts_end_fence(mosaico_voice_tts_t *tts);
