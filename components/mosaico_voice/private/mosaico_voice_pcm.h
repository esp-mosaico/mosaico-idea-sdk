/* Capture storage owns its writer mutex, ring and monotonic sequence. */
#pragma once

#include <stdatomic.h>

#include "mosaico_voice.h"

#define MOSAICO_VOICE_PCM_INGRESS_CHUNK_SAMPLES ((MOSAICO_VOICE_SAMPLE_RATE_HZ * 20u) / 1000u)

typedef struct mosaico_voice_pcm mosaico_voice_pcm_t;

esp_err_t mosaico_voice_pcm_create(uint32_t requested_samples,
        uint32_t frame_samples, void (*wake_owner)(void *ctx), void *owner_ctx,
        mosaico_voice_pcm_t **out);
/* Call only after capture producers and the downlink reader are quiescent. */
void mosaico_voice_pcm_destroy(mosaico_voice_pcm_t *pcm);
uint32_t mosaico_voice_pcm_capacity(const mosaico_voice_pcm_t *pcm);
uint32_t mosaico_voice_pcm_cursor(const mosaico_voice_pcm_t *pcm);
/* Borrowed read-only publication point for the downlink's echo-floor result. */
const _Atomic uint32_t *mosaico_voice_pcm_sequence(const mosaico_voice_pcm_t *pcm);
void mosaico_voice_pcm_push(mosaico_voice_pcm_t *pcm,
        const int16_t *samples, size_t sample_count);
/* The session owner checks retention/overwrite guards before each frame read;
 * copies are bounded to ring capacity and never acquire the writer mutex. */
void mosaico_voice_pcm_copy(const mosaico_voice_pcm_t *pcm, uint32_t sequence,
        int16_t *dst, size_t sample_count);
