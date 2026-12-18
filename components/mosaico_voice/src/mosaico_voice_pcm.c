#include "mosaico_voice_pcm.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

struct mosaico_voice_pcm {
    SemaphoreHandle_t writer_lock;
    int16_t *samples;
    uint32_t capacity;
    uint32_t frame_samples;
    _Atomic uint32_t write_seq;
    void (*wake_owner)(void *ctx);
    void *owner_ctx;
};

void mosaico_voice_pcm_destroy(mosaico_voice_pcm_t *pcm)
{
    if (pcm == NULL) return;
    if (pcm->writer_lock != NULL) vSemaphoreDelete(pcm->writer_lock);
    heap_caps_free(pcm->samples);
    heap_caps_free(pcm);
}

esp_err_t mosaico_voice_pcm_create(uint32_t requested_samples,
        uint32_t frame_samples, void (*wake_owner)(void *ctx), void *owner_ctx,
        mosaico_voice_pcm_t **out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (requested_samples == 0 || requested_samples > (UINT32_MAX >> 1) ||
            frame_samples == 0 || wake_owner == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    mosaico_voice_pcm_t *pcm = heap_caps_calloc(
            1, sizeof(*pcm), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (pcm == NULL) return ESP_ERR_NO_MEM;
    pcm->capacity = 1;
    while (pcm->capacity < requested_samples) pcm->capacity <<= 1;
    /* A power of two divides 2^32, so the ring remains continuous when the
     * absolute sample sequence wraps. */
    pcm->samples = heap_caps_calloc(pcm->capacity, sizeof(*pcm->samples),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    pcm->writer_lock = xSemaphoreCreateMutex();
    if (pcm->samples == NULL || pcm->writer_lock == NULL) {
        mosaico_voice_pcm_destroy(pcm);
        return ESP_ERR_NO_MEM;
    }
    pcm->frame_samples = frame_samples;
    pcm->wake_owner = wake_owner;
    pcm->owner_ctx = owner_ctx;
    *out = pcm;
    return ESP_OK;
}

uint32_t mosaico_voice_pcm_capacity(const mosaico_voice_pcm_t *pcm)
{
    return pcm->capacity;
}

uint32_t mosaico_voice_pcm_cursor(const mosaico_voice_pcm_t *pcm)
{
    return atomic_load_explicit(&pcm->write_seq, memory_order_acquire);
}

const _Atomic uint32_t *mosaico_voice_pcm_sequence(const mosaico_voice_pcm_t *pcm)
{
    return &pcm->write_seq;
}

void mosaico_voice_pcm_copy(const mosaico_voice_pcm_t *pcm, uint32_t sequence,
                             int16_t *dst, size_t sample_count)
{
    size_t pos = sequence & (pcm->capacity - 1u);
    size_t first = sample_count;
    if (first > pcm->capacity - pos) first = pcm->capacity - pos;
    memcpy(dst, pcm->samples + pos, first * sizeof(*dst));
    if (first < sample_count) {
        memcpy(dst + first, pcm->samples, (sample_count - first) * sizeof(*dst));
    }
}

void mosaico_voice_pcm_push(mosaico_voice_pcm_t *pcm,
                             const int16_t *samples, size_t sample_count)
{
    if (samples == NULL) return;
    while (sample_count > 0) {
        size_t chunk = sample_count > MOSAICO_VOICE_PCM_INGRESS_CHUNK_SAMPLES
                ? MOSAICO_VOICE_PCM_INGRESS_CHUNK_SAMPLES : sample_count;
        if (chunk > pcm->capacity) chunk = pcm->capacity;
        /* Serialize one bounded chunk so capture tasks publish a linear
         * cursor without disabling interrupts across copies into PSRAM. */
        if (xSemaphoreTake(pcm->writer_lock, portMAX_DELAY) != pdTRUE) break;
        uint32_t sequence = atomic_load_explicit(&pcm->write_seq,
                                                 memory_order_relaxed);
        size_t pos = sequence & (pcm->capacity - 1u);
        size_t first = chunk;
        if (first > pcm->capacity - pos) first = pcm->capacity - pos;
        memcpy(pcm->samples + pos, samples, first * sizeof(*samples));
        if (first < chunk) {
            memcpy(pcm->samples, samples + first,
                   (chunk - first) * sizeof(*samples));
        }
        uint32_t next_sequence = sequence + (uint32_t)chunk;
        atomic_store_explicit(&pcm->write_seq, next_sequence,
                              memory_order_release);
        xSemaphoreGive(pcm->writer_lock);
        if ((sequence / pcm->frame_samples) !=
                (next_sequence / pcm->frame_samples)) {
            pcm->wake_owner(pcm->owner_ctx);
        }
        samples += chunk;
        sample_count -= chunk;
    }
}

#endif
