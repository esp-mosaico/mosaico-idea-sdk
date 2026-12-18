#include "mosaico_voice_tts.h"

#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

typedef struct {
    uint32_t epoch;
    uint32_t audio_generation;
    uint32_t generation;
} voice_tts_wire_entry_t;

/* XiaoZhi supplies untagged START/STOP edges. Keep the oldest unclosed START
 * identity separately from the transition queue so delayed STOPs cannot close
 * a replacement generation. All FIFO state is protected by wire_lock. */
struct mosaico_voice_tts {
    mosaico_voice_tts_config_t config;
    SemaphoreHandle_t wire_lock;
    QueueHandle_t queue;
    voice_tts_wire_entry_t *slots;
    uint8_t read_index;
    uint8_t write_index;
    uint8_t count;
    uint8_t ignored_stop_count;
    bool detached_stop_valid;
    voice_tts_wire_entry_t detached_stop;
    _Atomic uint32_t generation;
    _Atomic uint32_t overflow;
};

void mosaico_voice_tts_destroy(mosaico_voice_tts_t *tts)
{
    if (tts == NULL) return;
    if (tts->queue != NULL) vQueueDeleteWithCaps(tts->queue);
    if (tts->wire_lock != NULL) vSemaphoreDeleteWithCaps(tts->wire_lock);
    heap_caps_free(tts->slots);
    heap_caps_free(tts);
}

esp_err_t mosaico_voice_tts_create(const mosaico_voice_tts_config_t *config,
        mosaico_voice_tts_t **out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (config == NULL || config->audio_generation == NULL ||
            config->lease_closing == NULL || config->transport_epoch == NULL ||
            config->pending_generation == NULL || config->boundary_lock == NULL ||
            config->start_blocked_locked == NULL ||
            config->start_committed_locked == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Keep atomics and boundary-lock metadata in internal RAM as before;
     * the ordered slots, mutex and transition queue remain PSRAM-backed. */
    mosaico_voice_tts_t *tts = heap_caps_calloc(
            1, sizeof(*tts), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (tts == NULL) return ESP_ERR_NO_MEM;
    tts->config = *config;
    tts->slots = heap_caps_calloc(MOSAICO_VOICE_TTS_QUEUE_DEPTH,
            sizeof(*tts->slots), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    tts->wire_lock = xSemaphoreCreateMutexWithCaps(
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    tts->queue = xQueueCreateWithCaps(MOSAICO_VOICE_TTS_QUEUE_DEPTH,
            sizeof(mosaico_voice_tts_message_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tts->slots == NULL || tts->wire_lock == NULL || tts->queue == NULL) {
        mosaico_voice_tts_destroy(tts);
        return ESP_ERR_NO_MEM;
    }
    *out = tts;
    return ESP_OK;
}

const _Atomic uint32_t *mosaico_voice_tts_generation_sequence(
        const mosaico_voice_tts_t *tts)
{
    return &tts->generation;
}

static bool voice_tts_session_current(const mosaico_voice_tts_t *tts,
        uint32_t audio_generation)
{
    return audio_generation != 0 &&
            !atomic_load_explicit(tts->config.lease_closing,
                                  memory_order_acquire) &&
            audio_generation == atomic_load_explicit(
                    tts->config.audio_generation, memory_order_acquire);
}

bool mosaico_voice_tts_start(mosaico_voice_tts_t *tts,
        uint32_t audio_generation, uint32_t control_seq,
        mosaico_voice_tts_message_t *message, bool *protocol_blocked)
{
    if (protocol_blocked != NULL) *protocol_blocked = false;
    if (tts == NULL || message == NULL ||
            xSemaphoreTake(tts->wire_lock, pdMS_TO_TICKS(10)) != pdTRUE) {
        return false;
    }

    bool queued = false;
    if (voice_tts_session_current(tts, audio_generation) &&
            tts->count < MOSAICO_VOICE_TTS_QUEUE_DEPTH) {
        bool commit_blocked;
        voice_tts_wire_entry_t entry = {0};
        uint32_t start_pcm_seq = 0;
        uint32_t guard_epoch = 0;
        /* Preserve wire -> turn lock order. This repeats admission after a
         * potentially blocking wire-mutex take and linearizes START against
         * the realtime frame claim and public BEGIN/EXPIRE operations. */
        portENTER_CRITICAL(tts->config.boundary_lock);
        const bool commit_is_current = voice_tts_session_current(
                tts, audio_generation);
        const bool terminal_blocked = commit_is_current &&
                tts->config.start_blocked_locked(
                        tts->config.boundary_ctx, audio_generation);
        commit_blocked = !commit_is_current || terminal_blocked;
        if (terminal_blocked && protocol_blocked != NULL) {
            *protocol_blocked = true;
        }
        if (!commit_blocked) {
            /* A new START proves an earlier detached STOP candidate stale. */
            tts->detached_stop_valid = false;
            uint32_t generation = atomic_fetch_add_explicit(
                    &tts->generation, 1, memory_order_acq_rel) + 1u;
            if (generation == 0) {
                generation = atomic_fetch_add_explicit(
                        &tts->generation, 1, memory_order_acq_rel) + 1u;
            }
            entry = (voice_tts_wire_entry_t) {
                .epoch = atomic_load_explicit(
                        tts->config.transport_epoch, memory_order_acquire),
                .audio_generation = audio_generation,
                .generation = generation,
            };
            tts->config.start_committed_locked(tts->config.boundary_ctx,
                    generation, &start_pcm_seq, &guard_epoch);
        }
        portEXIT_CRITICAL(tts->config.boundary_lock);
        if (!commit_blocked) {
            tts->slots[tts->write_index] = entry;
            tts->write_index = (uint8_t)((tts->write_index + 1u) %
                    MOSAICO_VOICE_TTS_QUEUE_DEPTH);
            tts->count++;
            *message = (mosaico_voice_tts_message_t) {
                .epoch = entry.epoch,
                .audio_generation = entry.audio_generation,
                .generation = entry.generation,
                .control_seq = control_seq,
                .start_pcm_seq = start_pcm_seq,
                .guard_epoch = guard_epoch,
                .started = true,
            };
            /* UDP can lead control. Publish pending before queue visibility:
             * the owner may run between these stores and must defer settling.
             * A failed queue publication clears only this generation. */
            portENTER_CRITICAL(tts->config.boundary_lock);
            atomic_store_explicit(tts->config.pending_generation,
                    entry.generation, memory_order_release);
            portEXIT_CRITICAL(tts->config.boundary_lock);
            queued = xQueueSend(tts->queue, message, 0) == pdTRUE;
            if (!queued) {
                uint32_t expected = entry.generation;
                portENTER_CRITICAL(tts->config.boundary_lock);
                (void)atomic_compare_exchange_strong_explicit(
                        tts->config.pending_generation, &expected, 0,
                        memory_order_acq_rel, memory_order_acquire);
                portEXIT_CRITICAL(tts->config.boundary_lock);
            }
        }
    }
    xSemaphoreGive(tts->wire_lock);
    return queued;
}

static voice_tts_wire_entry_t voice_tts_pop_wire(mosaico_voice_tts_t *tts)
{
    voice_tts_wire_entry_t entry = tts->slots[tts->read_index];
    tts->read_index = (uint8_t)((tts->read_index + 1u) %
            MOSAICO_VOICE_TTS_QUEUE_DEPTH);
    tts->count--;
    return entry;
}

bool mosaico_voice_tts_stop(mosaico_voice_tts_t *tts,
        uint32_t audio_generation, uint32_t control_seq,
        mosaico_voice_tts_message_t *message)
{
    if (tts == NULL || message == NULL ||
            xSemaphoreTake(tts->wire_lock, pdMS_TO_TICKS(10)) != pdTRUE) {
        return false;
    }
    voice_tts_wire_entry_t entry = {
        .epoch = atomic_load_explicit(
                tts->config.transport_epoch, memory_order_acquire),
        .audio_generation = audio_generation,
    };
    if (!voice_tts_session_current(tts, audio_generation)) {
        xSemaphoreGive(tts->wire_lock);
        return false;
    }
    if (tts->ignored_stop_count > 0) {
        /* The first STOP after abandonment is ambiguous. A second STOP before
         * another START closes the detached candidate; START first proves it
         * stale. This keeps late START/STOP pairs from shifting every later
         * response generation. */
        tts->ignored_stop_count--;
        if (tts->count > 0) {
            tts->detached_stop = voice_tts_pop_wire(tts);
            tts->detached_stop_valid = true;
        }
    } else if (tts->detached_stop_valid) {
        entry = tts->detached_stop;
        tts->detached_stop_valid = false;
    } else if (tts->count > 0) {
        entry = voice_tts_pop_wire(tts);
    }
    *message = (mosaico_voice_tts_message_t) {
        .epoch = entry.epoch,
        .audio_generation = entry.audio_generation,
        .generation = entry.generation,
        .control_seq = control_seq,
        .started = false,
    };
    bool queued = xQueueSend(tts->queue, message, 0) == pdTRUE;
    xSemaphoreGive(tts->wire_lock);
    return queued;
}

bool mosaico_voice_tts_pop(mosaico_voice_tts_t *tts,
        mosaico_voice_tts_message_t *message)
{
    return tts != NULL && message != NULL &&
            xQueueReceive(tts->queue, message, 0) == pdTRUE;
}

void mosaico_voice_tts_reset(mosaico_voice_tts_t *tts)
{
    if (tts == NULL) return;
    xSemaphoreTake(tts->wire_lock, portMAX_DELAY);
    tts->read_index = 0;
    tts->write_index = 0;
    tts->count = 0;
    tts->ignored_stop_count = 0;
    tts->detached_stop_valid = false;
    xQueueReset(tts->queue);
    atomic_store_explicit(tts->config.pending_generation, 0, memory_order_release);
    xSemaphoreGive(tts->wire_lock);
}

void mosaico_voice_tts_abandon_generation(mosaico_voice_tts_t *tts,
        uint32_t generation)
{
    if (tts == NULL) return;
    xSemaphoreTake(tts->wire_lock, portMAX_DELAY);
    /* No START was published for generation zero. Reserve one ambiguous STOP
     * before callbacks can associate it with a replacement response. */
    if (generation == 0) {
        if (tts->ignored_stop_count == 0) tts->ignored_stop_count = 1;
        xSemaphoreGive(tts->wire_lock);
        return;
    }
    uint8_t write_index = tts->read_index;
    uint8_t kept = 0;
    bool removed_unclosed_start = false;
    for (uint8_t i = 0; i < tts->count; i++) {
        uint8_t index = (uint8_t)((tts->read_index + i) %
                MOSAICO_VOICE_TTS_QUEUE_DEPTH);
        voice_tts_wire_entry_t entry = tts->slots[index];
        if (entry.generation == generation) {
            removed_unclosed_start = true;
            continue;
        }
        tts->slots[write_index] = entry;
        write_index = (uint8_t)((write_index + 1u) % MOSAICO_VOICE_TTS_QUEUE_DEPTH);
        kept++;
    }
    tts->count = kept;
    tts->write_index = write_index;
    if (tts->detached_stop_valid &&
            tts->detached_stop.generation == generation) {
        tts->detached_stop_valid = false;
    }
    /* Keep only this generation's surviving siblings. Producers share the
     * wire mutex; the session owner is the sole transition consumer. */
    UBaseType_t queued = uxQueueMessagesWaiting(tts->queue);
    for (UBaseType_t i = 0; i < queued; i++) {
        mosaico_voice_tts_message_t message;
        if (xQueueReceive(tts->queue, &message, 0) != pdTRUE) break;
        if (message.generation == generation) continue;
        if (xQueueSend(tts->queue, &message, 0) != pdTRUE) {
            mosaico_voice_tts_note_overflow(tts);
            break;
        }
    }
    /* An already-closed START needs no ambiguity token; its STOP was already
     * queued or consumed. Unclosed STARTs preserve the next STOP as ambiguous. */
    if (removed_unclosed_start && tts->ignored_stop_count < UINT8_MAX) {
        tts->ignored_stop_count++;
    }
    xSemaphoreGive(tts->wire_lock);
}

void mosaico_voice_tts_note_overflow(mosaico_voice_tts_t *tts)
{
    atomic_fetch_add_explicit(&tts->overflow, 1, memory_order_relaxed);
}

uint32_t mosaico_voice_tts_take_overflow(mosaico_voice_tts_t *tts)
{
    return atomic_exchange_explicit(&tts->overflow, 0, memory_order_acq_rel);
}

bool mosaico_voice_tts_begin_fence(mosaico_voice_tts_t *tts, bool *quiet)
{
    if (tts == NULL || quiet == NULL ||
            xSemaphoreTake(tts->wire_lock, pdMS_TO_TICKS(10)) != pdTRUE) {
        return false;
    }
    *quiet = tts->count == 0 && !tts->detached_stop_valid &&
            uxQueueMessagesWaiting(tts->queue) == 0;
    return true;
}

void mosaico_voice_tts_end_fence(mosaico_voice_tts_t *tts)
{
    xSemaphoreGive(tts->wire_lock);
}

bool mosaico_voice_tts_is_quiet(mosaico_voice_tts_t *tts)
{
    bool quiet = false;
    if (mosaico_voice_tts_begin_fence(tts, &quiet)) {
        mosaico_voice_tts_end_fence(tts);
    }
    return quiet;
}

#endif
