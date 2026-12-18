#include "mosaico_voice_downlink.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/portmacro.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

static const char *TAG = "voice_downlink";

#define VOICE_RX_PACKET_MAX MOSAICO_VOICE_RX_PACKET_MAX
#if CONFIG_MOSAICO_VOICE_PREBUFFER_TWO
#define VOICE_RX_PREBUFFER_PACKETS 2u
#else
#define VOICE_RX_PREBUFFER_PACKETS 3u
#endif
#define VOICE_RX_UNDERRUN_GAP_US (20LL * 1000LL)

typedef struct {
    uint16_t size;
    uint32_t epoch;
    uint32_t tts_generation;
    uint32_t queued_us;
    uint8_t data[VOICE_RX_PACKET_MAX];
} voice_rx_packet_t;

struct mosaico_voice_downlink {
    mosaico_voice_downlink_config_t config;
    portMUX_TYPE error_lock;
    TaskHandle_t feeder_task;
    QueueHandle_t rx_queue;
    QueueHandle_t rx_free_queue;
    SemaphoreHandle_t feeder_stopped;
    voice_rx_packet_t *rx_slots;
    _Atomic uint32_t rx_dropped;
    _Atomic uint32_t rx_received_total;
    _Atomic uint32_t rx_dropped_total;
    _Atomic uint32_t rx_stale_total;
    _Atomic uint32_t rx_played_total;
    _Atomic uint32_t rx_decode_errors;
    _Atomic uint32_t rx_underflows;
    _Atomic uint32_t rx_queue_peak;
    _Atomic uint32_t rx_play_max_us;
    _Atomic uint32_t rx_gap_max_us;
    _Atomic uint32_t rx_arrival_gap_max_us;
    _Atomic uint32_t rx_dispatch_max_us;
    _Atomic uint32_t rx_arrival_generation;
    _Atomic uint32_t rx_last_arrival_us;
    _Atomic bool rx_prebuffering;
    _Atomic bool rx_inflight;
    _Atomic uint32_t rx_outstanding;
    _Atomic bool feeder_running;
    _Atomic uint32_t rx_last_played_generation;
    _Atomic uint32_t rx_last_echo_floor_seq;
    _Atomic uint32_t rx_play_error_epoch;
    _Atomic uint32_t rx_play_error_generation;
    _Atomic int rx_play_error;
    uint32_t rx_drop_accum;
    int64_t rx_drop_log_due_us;
};

static void voice_release_rx_outstanding(mosaico_voice_downlink_t *ctx);
static void voice_downlink_task(void *arg);

TaskHandle_t mosaico_voice_downlink_task(const mosaico_voice_downlink_t *ctx)
{
    return ctx != NULL ? ctx->feeder_task : NULL;
}

void mosaico_voice_downlink_wake(mosaico_voice_downlink_t *ctx)
{
    if (ctx != NULL && ctx->feeder_task != NULL) {
        xTaskNotifyGive(ctx->feeder_task);
    }
}

void mosaico_voice_downlink_stop(mosaico_voice_downlink_t *ctx)
{
    atomic_store_explicit(&ctx->feeder_running, false, memory_order_release);
    mosaico_voice_downlink_wake(ctx);
    xSemaphoreTake(ctx->feeder_stopped, portMAX_DELAY);
}

void mosaico_voice_downlink_destroy(mosaico_voice_downlink_t *ctx)
{
    if (ctx == NULL) return;
    /* The caller has quiesced producers and joined the suspended worker. */
    if (ctx->feeder_task != NULL) vTaskDeleteWithCaps(ctx->feeder_task);
    if (ctx->rx_queue != NULL) vQueueDeleteWithCaps(ctx->rx_queue);
    if (ctx->rx_free_queue != NULL) vQueueDeleteWithCaps(ctx->rx_free_queue);
    if (ctx->feeder_stopped != NULL) vSemaphoreDelete(ctx->feeder_stopped);
    heap_caps_free(ctx->rx_slots);
    heap_caps_free(ctx);
}

esp_err_t mosaico_voice_downlink_create(
        const mosaico_voice_downlink_config_t *config,
        mosaico_voice_downlink_t **out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (config == NULL || config->control == NULL || config->codec == NULL ||
            config->audio_generation == NULL || config->lease_closing == NULL ||
            config->wire_generation == NULL || config->pcm_write_seq == NULL ||
            config->wake_owner == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The spinlock and hot mailboxes stay internal; packet payloads live in
     * PSRAM and queues retain their original internal-memory placement. */
    mosaico_voice_downlink_t *ctx = heap_caps_calloc(
            1, sizeof(*ctx), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (ctx == NULL) return ESP_ERR_NO_MEM;
    ctx->config = *config;
    ctx->error_lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    ctx->rx_slots = heap_caps_calloc(CONFIG_MOSAICO_VOICE_RX_QUEUE_PACKETS,
                                     sizeof(*ctx->rx_slots),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ctx->rx_queue = xQueueCreateWithCaps(CONFIG_MOSAICO_VOICE_RX_QUEUE_PACKETS,
                                        sizeof(uint16_t),
                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ctx->rx_free_queue = xQueueCreateWithCaps(CONFIG_MOSAICO_VOICE_RX_QUEUE_PACKETS,
                                             sizeof(uint16_t),
                                             MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ctx->feeder_stopped = xSemaphoreCreateBinary();
    if (ctx->rx_slots == NULL || ctx->rx_queue == NULL ||
            ctx->rx_free_queue == NULL || ctx->feeder_stopped == NULL) {
        mosaico_voice_downlink_destroy(ctx);
        return ESP_ERR_NO_MEM;
    }
    for (uint16_t i = 0; i < CONFIG_MOSAICO_VOICE_RX_QUEUE_PACKETS; i++) {
        if (xQueueSend(ctx->rx_free_queue, &i, 0) != pdTRUE) {
            mosaico_voice_downlink_destroy(ctx);
            return ESP_FAIL;
        }
    }
    atomic_store_explicit(&ctx->feeder_running, true, memory_order_release);
    if (xTaskCreatePinnedToCoreWithCaps(voice_downlink_task,
                                        "mosaico_feeder",
                                        CONFIG_MOSAICO_VOICE_FEEDER_TASK_STACK_SIZE,
                                        ctx,
                                        CONFIG_MOSAICO_VOICE_FEEDER_TASK_PRIORITY,
                                        &ctx->feeder_task,
                                        CONFIG_MOSAICO_VOICE_FEEDER_TASK_CORE,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        atomic_store_explicit(&ctx->feeder_running, false, memory_order_release);
        mosaico_voice_downlink_destroy(ctx);
        return ESP_ERR_NO_MEM;
    }
    *out = ctx;
    return ESP_OK;
}

void mosaico_voice_downlink_discard(mosaico_voice_downlink_t *ctx)
{
    if (ctx->rx_queue == NULL || ctx->rx_free_queue == NULL) {
        return;
    }
    uint16_t slot_index;
    while (xQueueReceive(ctx->rx_queue, &slot_index, 0) == pdTRUE) {
        (void)xQueueSend(ctx->rx_free_queue, &slot_index, 0);
        voice_release_rx_outstanding(ctx);
        atomic_fetch_add_explicit(&ctx->rx_stale_total, 1, memory_order_relaxed);
    }
}

bool mosaico_voice_downlink_idle(const mosaico_voice_downlink_t *ctx)
{
    if (ctx->rx_queue == NULL) {
        return true;
    }

    /* A callback publishes pending before its START queue entry. Treat that
     * control handoff as busy even while the preceding accepted generation
     * has already drained. The owner will accept it on the next pass. */
    bool pending = atomic_load_explicit(&ctx->config.control->pending_tts_generation,
                                        memory_order_acquire) != 0;
    if (pending) {
        return false;
    }

    uint32_t accepted = atomic_load_explicit(&ctx->config.control->accepted_tts_generation,
                                             memory_order_acquire);
    if (accepted != 0) {
        return atomic_load_explicit(&ctx->rx_outstanding,
                                    memory_order_acquire) == 0;
    }

    /* A bare pre-START admission arm is permission for future UDP, not queued
     * work. Counting it as active made realtime idle/hard timeout and goodbye
     * impossible after every completed response. Unclaimed packets from a
     * closed generation are bounded and are filtered by the feeder when a
     * later generation becomes playable. */
    return !atomic_load_explicit(&ctx->rx_inflight, memory_order_acquire);
}

static void voice_record_rx_drop(mosaico_voice_downlink_t *ctx)
{
    atomic_fetch_add_explicit(&ctx->rx_dropped, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&ctx->rx_dropped_total, 1, memory_order_relaxed);
}

static void voice_release_rx_outstanding(mosaico_voice_downlink_t *ctx)
{
    uint32_t previous = atomic_fetch_sub_explicit(&ctx->rx_outstanding, 1,
                                                  memory_order_acq_rel);
    if (previous == 0) {
        atomic_store_explicit(&ctx->rx_outstanding, 0, memory_order_release);
        ESP_LOGE(TAG, "incoming Opus outstanding accounting underflow");
    }
}

static void voice_update_atomic_max(_Atomic uint32_t *value, uint32_t sample)
{
    uint32_t current = atomic_load_explicit(value, memory_order_relaxed);
    while (sample > current &&
            !atomic_compare_exchange_weak_explicit(value, &current, sample,
                                                   memory_order_relaxed,
                                                   memory_order_relaxed)) {
    }
}

static void voice_update_rx_queue_peak(mosaico_voice_downlink_t *ctx)
{
    uint32_t depth = atomic_load_explicit(&ctx->rx_outstanding,
                                          memory_order_relaxed);
    voice_update_atomic_max(&ctx->rx_queue_peak, depth);
}

void mosaico_voice_downlink_receive(mosaico_voice_downlink_t *ctx,
                                     const uint8_t *data, size_t len,
                                     uint32_t audio_generation)
{
    atomic_fetch_add_explicit(&ctx->rx_received_total, 1, memory_order_relaxed);
    if (data == NULL || len == 0 || len > MOSAICO_VOICE_RX_PACKET_MAX) {
        voice_record_rx_drop(ctx);
        return;
    }
    uint16_t slot_index = 0;
    if (xQueueReceive(ctx->rx_free_queue, &slot_index, 0) != pdTRUE) {
        /* Keep real-time playback close to the live stream. When every slot is
         * occupied, replace the oldest queued packet instead of preserving up
         * to a second of stale audio and dropping the newest speech. A slot
         * currently owned by the feeder is never present in this queue. */
        if (xQueueReceive(ctx->rx_queue, &slot_index, 0) != pdTRUE) {
            voice_record_rx_drop(ctx);
            return;
        }
        voice_record_rx_drop(ctx);
    } else {
        /* Reserve the slot before publishing it to close the queue-receive /
         * inflight accounting window observed by the owner task. */
        atomic_fetch_add_explicit(&ctx->rx_outstanding, 1, memory_order_acq_rel);
    }
    uint32_t epoch = atomic_load_explicit(&ctx->config.control->rx_epoch, memory_order_acquire);
    voice_rx_packet_t *packet = &ctx->rx_slots[slot_index];
    packet->size = (uint16_t)len;
    packet->epoch = epoch;
    uint32_t accepted_generation = atomic_load_explicit(
            &ctx->config.control->accepted_tts_generation, memory_order_acquire);
    uint32_t pending_generation = atomic_load_explicit(
            &ctx->config.control->pending_tts_generation, memory_order_acquire);
    if (pending_generation != 0) {
        /* TTS START is published by the control callback before the owner can
         * switch generations. Prefer that pending replacement so its leading
         * UDP packets are never mislabeled as the response being interrupted. */
        packet->tts_generation = pending_generation;
    } else if (accepted_generation != 0) {
        packet->tts_generation = accepted_generation;
    } else if (atomic_load_explicit(&ctx->config.control->rx_stage_epoch_plus_one,
                                    memory_order_acquire) ==
                       mosaico_voice_downlink_stage_token(epoch)) {
        /* UDP audio may lead MQTT TTS START. Generation zero means this packet
         * is staged for the response already opened by stop-listening. */
        packet->tts_generation = 0;
    } else {
        packet->tts_generation = atomic_load_explicit(ctx->config.wire_generation,
                                                       memory_order_acquire);
    }
    packet->queued_us = (uint32_t)esp_timer_get_time();
    uint32_t previous_generation = atomic_load_explicit(&ctx->rx_arrival_generation,
                                                        memory_order_relaxed);
    uint32_t previous_arrival = atomic_load_explicit(&ctx->rx_last_arrival_us,
                                                     memory_order_relaxed);
    if (packet->tts_generation != 0 && previous_generation == packet->tts_generation &&
            previous_arrival != 0) {
        voice_update_atomic_max(&ctx->rx_arrival_gap_max_us,
                                packet->queued_us - previous_arrival);
    }
    atomic_store_explicit(&ctx->rx_last_arrival_us, packet->queued_us,
                          memory_order_relaxed);
    atomic_store_explicit(&ctx->rx_arrival_generation, packet->tts_generation,
                          memory_order_relaxed);
    memcpy(packet->data, data, (size_t)len);
    if (audio_generation != atomic_load_explicit(
                                    ctx->config.audio_generation,
                                    memory_order_acquire) ||
            atomic_load_explicit(ctx->config.lease_closing,
                                 memory_order_acquire) ||
            epoch != atomic_load_explicit(&ctx->config.control->rx_epoch, memory_order_acquire) ||
            xQueueSend(ctx->rx_queue, &slot_index, 0) != pdTRUE) {
        (void)xQueueSend(ctx->rx_free_queue, &slot_index, 0);
        voice_release_rx_outstanding(ctx);
        voice_record_rx_drop(ctx);
    } else {
        /* Reusing a queued slot transfers its existing outstanding ownership;
         * a newly acquired free slot was reserved above. */
        voice_update_rx_queue_peak(ctx);
        mosaico_voice_downlink_wake(ctx);
        ctx->config.wake_owner(ctx->config.owner_ctx);
    }
}

bool mosaico_voice_downlink_token_matches(const mosaico_voice_downlink_t *ctx,
                                   uint32_t epoch,
                                   uint32_t generation)
{
    uint32_t pending = atomic_load_explicit(&ctx->config.control->pending_tts_generation,
                                            memory_order_acquire);
    return generation != 0 &&
           (pending == 0 || pending == generation) &&
           generation == atomic_load_explicit(&ctx->config.control->accepted_tts_generation,
                                              memory_order_acquire) &&
           generation == atomic_load_explicit(
                   &ctx->config.control->playback_ready_tts_generation,
                   memory_order_acquire) &&
           epoch == atomic_load_explicit(&ctx->config.control->rx_epoch, memory_order_acquire);
}

static void voice_return_rx_slot(mosaico_voice_downlink_t *ctx, uint16_t slot_index)
{
    if (xQueueSend(ctx->rx_free_queue, &slot_index, 0) != pdTRUE) {
        ESP_LOGE(TAG, "incoming Opus slot accounting failed");
    }
    voice_release_rx_outstanding(ctx);
}

static void voice_report_play_error(mosaico_voice_downlink_t *ctx,
                                    uint32_t epoch,
                                    uint32_t generation,
                                    esp_err_t err)
{
    bool published = false;
    portENTER_CRITICAL(&ctx->error_lock);
    if (atomic_load_explicit(&ctx->rx_play_error, memory_order_relaxed) == ESP_OK) {
        atomic_store_explicit(&ctx->rx_play_error_epoch, epoch, memory_order_relaxed);
        atomic_store_explicit(&ctx->rx_play_error_generation, generation,
                              memory_order_relaxed);
        atomic_store_explicit(&ctx->rx_play_error, err, memory_order_release);
        published = true;
    }
    portEXIT_CRITICAL(&ctx->error_lock);
    if (published) {
        ctx->config.wake_owner(ctx->config.owner_ctx);
    }
}

static bool voice_packet_matches_stream(const voice_rx_packet_t *packet,
                                        uint32_t epoch,
                                        uint32_t generation)
{
    return packet->epoch == epoch &&
           (packet->tts_generation == generation || packet->tts_generation == 0);
}

typedef enum {
    VOICE_RX_TAKE_EMPTY = 0,
    VOICE_RX_TAKE_MATCH,
    VOICE_RX_TAKE_TOKEN_CHANGED,
} voice_rx_take_result_t;

static bool voice_packet_is_claimable(const mosaico_voice_downlink_t *ctx,
                                      const voice_rx_packet_t *packet)
{
    /* accepted is loaded again after the pending/staged mailboxes. The owner
     * publishes accepted before clearing those two guards, so at least one
     * side of a 0 -> generation handoff remains visible to this reader. */
    uint32_t epoch = atomic_load_explicit(&ctx->config.control->rx_epoch, memory_order_acquire);
    uint32_t accepted = atomic_load_explicit(&ctx->config.control->accepted_tts_generation,
                                             memory_order_acquire);
    uint32_t pending = atomic_load_explicit(&ctx->config.control->pending_tts_generation,
                                            memory_order_acquire);
    bool staged = atomic_load_explicit(&ctx->config.control->rx_stage_epoch_plus_one,
                                       memory_order_acquire) ==
            mosaico_voice_downlink_stage_token(epoch);
    uint32_t accepted_after = atomic_load_explicit(&ctx->config.control->accepted_tts_generation,
                                                   memory_order_acquire);
    uint32_t epoch_after = atomic_load_explicit(&ctx->config.control->rx_epoch, memory_order_acquire);
    if (epoch != epoch_after || packet->epoch != epoch_after) {
        return false;
    }
    if (accepted_after != 0 &&
            (packet->tts_generation == accepted_after || packet->tts_generation == 0)) {
        return true;
    }
    if (accepted != 0 &&
            (packet->tts_generation == accepted || packet->tts_generation == 0)) {
        return true;
    }
    if (pending != 0 &&
            (packet->tts_generation == pending || packet->tts_generation == 0)) {
        return true;
    }
    return staged;
}

static voice_rx_take_result_t voice_take_matching_rx(mosaico_voice_downlink_t *ctx,
                                                       uint32_t epoch,
                                                       uint32_t generation,
                                                       uint16_t *slot_index,
                                                       bool *slot_owned)
{
    *slot_owned = false;
    while (mosaico_voice_downlink_token_matches(ctx, epoch, generation)) {
        /* Publish ownership before removing the queue entry. rx_outstanding is
         * the authoritative idle counter; this flag additionally describes a
         * feeder-held slot to diagnostics and the generation-zero path. */
        atomic_store_explicit(&ctx->rx_inflight, true, memory_order_release);
        if (xQueueReceive(ctx->rx_queue, slot_index, 0) != pdTRUE) {
            atomic_store_explicit(&ctx->rx_inflight, false, memory_order_release);
            return VOICE_RX_TAKE_EMPTY;
        }
        *slot_owned = true;
        voice_rx_packet_t *packet = &ctx->rx_slots[*slot_index];
        if (!mosaico_voice_downlink_token_matches(ctx, epoch, generation)) {
            return VOICE_RX_TAKE_TOKEN_CHANGED;
        }
        if (voice_packet_matches_stream(packet, epoch, generation)) {
            return VOICE_RX_TAKE_MATCH;
        }

        uint32_t pending = atomic_load_explicit(
                &ctx->config.control->pending_tts_generation, memory_order_acquire);
        if (pending != 0 && packet->epoch == epoch &&
                (packet->tts_generation == pending ||
                 packet->tts_generation == 0)) {
            /* A replacement START has been published but not yet accepted by
             * the owner. Preserve its leading packet in the feeder carry slot
             * instead of consuming it as stale audio from the old response. */
            return VOICE_RX_TAKE_TOKEN_CHANGED;
        }

        voice_return_rx_slot(ctx, *slot_index);
        *slot_owned = false;
        atomic_store_explicit(&ctx->rx_inflight, false, memory_order_release);
        atomic_fetch_add_explicit(&ctx->rx_stale_total, 1, memory_order_relaxed);
    }
    atomic_store_explicit(&ctx->rx_inflight, false, memory_order_release);
    return VOICE_RX_TAKE_TOKEN_CHANGED;
}

static void voice_downlink_task(void *arg)
{
    mosaico_voice_downlink_t *ctx = arg;
    uint32_t active_epoch = 0;
    uint32_t active_generation = 0;
    int64_t last_play_end_us = 0;
    bool playback_started = false;
    uint16_t buffered_slots[VOICE_RX_PREBUFFER_PACKETS] = {0};
    uint8_t buffered_count = 0;
    uint8_t buffered_read = 0;
    bool carry_valid = false;
    uint16_t carry_slot = 0;

    while (atomic_load_explicit(&ctx->feeder_running, memory_order_acquire)) {
        uint32_t epoch = atomic_load_explicit(&ctx->config.control->rx_epoch, memory_order_acquire);
        uint32_t generation = atomic_load_explicit(&ctx->config.control->accepted_tts_generation,
                                                   memory_order_acquire);
        if (generation == 0) {
            uint8_t kept = 0;
            for (uint8_t i = buffered_read; i < buffered_count; i++) {
                voice_rx_packet_t *packet = &ctx->rx_slots[buffered_slots[i]];
                if (voice_packet_is_claimable(ctx, packet)) {
                    buffered_slots[kept++] = buffered_slots[i];
                } else {
                    voice_return_rx_slot(ctx, buffered_slots[i]);
                    atomic_fetch_add_explicit(&ctx->rx_stale_total, 1,
                                              memory_order_relaxed);
                }
            }
            buffered_count = kept;
            buffered_read = 0;
            if (carry_valid &&
                    !voice_packet_is_claimable(ctx, &ctx->rx_slots[carry_slot])) {
                voice_return_rx_slot(ctx, carry_slot);
                atomic_fetch_add_explicit(&ctx->rx_stale_total, 1,
                                          memory_order_relaxed);
                carry_valid = false;
            }
            playback_started = false;
            active_epoch = epoch;
            active_generation = 0;
            last_play_end_us = 0;
            atomic_store_explicit(&ctx->rx_prebuffering, false, memory_order_release);
            /* Do not destructively drain the queue here. The owner publishes an
             * accepted generation before clearing pending/staged, and a feeder
             * that sampled zero immediately before that handoff used to erase
             * the complete prebuffer. Stale packets remain bounded and are
             * filtered individually after a generation is accepted. */
            atomic_store_explicit(&ctx->rx_inflight,
                                  buffered_count > 0 || carry_valid,
                                  memory_order_release);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        uint32_t pending_generation = atomic_load_explicit(
                &ctx->config.control->pending_tts_generation, memory_order_acquire);
        if (pending_generation != 0 && pending_generation != generation) {
            /* START for a replacement response is already published. Stop the
             * old decoder before it can consume or play packets tagged for the
             * new generation, and resume when the owner accepts the START. */
            atomic_store_explicit(&ctx->rx_inflight,
                                  buffered_count > 0 || carry_valid,
                                  memory_order_release);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        if (epoch != active_epoch || generation != active_generation) {
            uint8_t kept = 0;
            for (uint8_t i = buffered_read; i < buffered_count; i++) {
                voice_rx_packet_t *packet = &ctx->rx_slots[buffered_slots[i]];
                if (voice_packet_matches_stream(packet, epoch, generation)) {
                    buffered_slots[kept++] = buffered_slots[i];
                } else {
                    voice_return_rx_slot(ctx, buffered_slots[i]);
                    atomic_fetch_add_explicit(&ctx->rx_stale_total, 1,
                                              memory_order_relaxed);
                }
            }
            buffered_count = kept;
            buffered_read = 0;
            if (carry_valid) {
                voice_rx_packet_t *packet = &ctx->rx_slots[carry_slot];
                if (voice_packet_matches_stream(packet, epoch, generation) &&
                        buffered_count < VOICE_RX_PREBUFFER_PACKETS) {
                    buffered_slots[buffered_count++] = carry_slot;
                } else {
                    voice_return_rx_slot(ctx, carry_slot);
                    atomic_fetch_add_explicit(&ctx->rx_stale_total, 1,
                                              memory_order_relaxed);
                }
                carry_valid = false;
            }
            esp_err_t reset_err = mosaico_voice_codec_reset_decoder(ctx->config.codec);
            if (reset_err != ESP_OK) {
                voice_report_play_error(ctx, epoch, generation, reset_err);
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                continue;
            }
            active_epoch = epoch;
            active_generation = generation;
            playback_started = false;
            last_play_end_us = 0;
            atomic_store_explicit(&ctx->rx_prebuffering, true, memory_order_release);
        }

        if (!playback_started) {
            uint32_t required = atomic_load_explicit(&ctx->config.control->rx_drain_generation,
                                                     memory_order_acquire) == generation
                                      ? 1u : VOICE_RX_PREBUFFER_PACKETS;
            while (buffered_count < required) {
                uint16_t slot_index = 0;
                bool slot_owned = false;
                voice_rx_take_result_t take = voice_take_matching_rx(
                        ctx, active_epoch, active_generation, &slot_index, &slot_owned);
                if (take == VOICE_RX_TAKE_MATCH) {
                    buffered_slots[buffered_count++] = slot_index;
                    continue;
                }
                if (slot_owned) {
                    carry_slot = slot_index;
                    carry_valid = true;
                }
                atomic_store_explicit(&ctx->rx_inflight,
                                      buffered_count > 0 || carry_valid,
                                      memory_order_release);
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                goto next_downlink_iteration;
            }
            playback_started = true;
            atomic_store_explicit(&ctx->rx_prebuffering, false, memory_order_release);
        }

        uint16_t slot_index = 0;
        if (buffered_read < buffered_count) {
            slot_index = buffered_slots[buffered_read++];
            if (buffered_read == buffered_count) {
                buffered_read = 0;
                buffered_count = 0;
            }
            atomic_store_explicit(&ctx->rx_inflight, true, memory_order_release);
        } else {
            bool slot_owned = false;
            voice_rx_take_result_t take = voice_take_matching_rx(
                    ctx, active_epoch, active_generation, &slot_index, &slot_owned);
            if (take == VOICE_RX_TAKE_TOKEN_CHANGED) {
                if (slot_owned) {
                    carry_slot = slot_index;
                    carry_valid = true;
                }
                goto next_downlink_iteration;
            }
            if (take == VOICE_RX_TAKE_EMPTY) {
                /* Once playback starves, rebuild a real jitter buffer instead
                 * of playing every isolated arrival immediately. STOP drain
                 * lowers the recovery threshold to one packet. */
                playback_started = false;
                atomic_store_explicit(&ctx->rx_prebuffering, true,
                                      memory_order_release);
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                goto next_downlink_iteration;
            }
        }

        voice_rx_packet_t *packet = &ctx->rx_slots[slot_index];
        if (!voice_packet_matches_stream(packet, active_epoch, active_generation) ||
                !mosaico_voice_downlink_token_matches(ctx, active_epoch, active_generation)) {
            voice_return_rx_slot(ctx, slot_index);
            atomic_store_explicit(&ctx->rx_inflight,
                                  buffered_count > 0 || carry_valid,
                                  memory_order_release);
            atomic_fetch_add_explicit(&ctx->rx_stale_total, 1, memory_order_relaxed);
            goto next_downlink_iteration;
        }

        uint32_t dispatch_us = (uint32_t)esp_timer_get_time() - packet->queued_us;
        voice_update_atomic_max(&ctx->rx_dispatch_max_us, dispatch_us);
        const int16_t *pcm = NULL;
        size_t samples = 0;
        esp_err_t err = mosaico_voice_codec_decode(ctx->config.codec, packet->data, packet->size,
                                                 &pcm, &samples);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "decode incoming Opus: %s", esp_err_to_name(err));
            voice_return_rx_slot(ctx, slot_index);
            atomic_store_explicit(&ctx->rx_inflight,
                                  buffered_count > 0 || carry_valid,
                                  memory_order_release);
            atomic_fetch_add_explicit(&ctx->rx_decode_errors, 1, memory_order_relaxed);
            goto next_downlink_iteration;
        }
        if (!mosaico_voice_downlink_token_matches(ctx, active_epoch, active_generation)) {
            voice_return_rx_slot(ctx, slot_index);
            atomic_store_explicit(&ctx->rx_inflight,
                                  buffered_count > 0 || carry_valid,
                                  memory_order_release);
            atomic_fetch_add_explicit(&ctx->rx_stale_total, 1, memory_order_relaxed);
            goto next_downlink_iteration;
        }

        int64_t play_started_us = esp_timer_get_time();
        if (last_play_end_us != 0 && play_started_us > last_play_end_us) {
            int64_t gap = play_started_us - last_play_end_us;
            uint32_t gap_us = gap > UINT32_MAX ? UINT32_MAX : (uint32_t)gap;
            voice_update_atomic_max(&ctx->rx_gap_max_us, gap_us);
            if (gap >= VOICE_RX_UNDERRUN_GAP_US) {
                atomic_fetch_add_explicit(&ctx->rx_underflows, 1,
                                          memory_order_relaxed);
            }
        }
        if (ctx->config.play_pcm_tagged != NULL) {
            err = ctx->config.play_pcm_tagged(
                    pcm, samples, MOSAICO_VOICE_SAMPLE_RATE_HZ,
                    active_generation, ctx->config.play_ctx);
        } else if (ctx->config.play_pcm != NULL) {
            err = ctx->config.play_pcm(
                    pcm, samples, MOSAICO_VOICE_SAMPLE_RATE_HZ,
                    ctx->config.play_ctx);
        } else {
            err = ESP_OK;
        }
        int64_t play_ended_us = esp_timer_get_time();
        uint32_t play_us = (uint32_t)(play_ended_us - play_started_us);
        voice_update_atomic_max(&ctx->rx_play_max_us, play_us);
        bool still_current = mosaico_voice_downlink_token_matches(ctx, active_epoch, active_generation);
        voice_return_rx_slot(ctx, slot_index);
        atomic_store_explicit(&ctx->rx_inflight,
                              buffered_count > 0 || carry_valid,
                              memory_order_release);
        if (err != ESP_OK) {
            voice_report_play_error(ctx, active_epoch, active_generation, err);
            goto next_downlink_iteration;
        }
        if (!still_current) {
            atomic_fetch_add_explicit(&ctx->rx_stale_total, 1, memory_order_relaxed);
            goto next_downlink_iteration;
        }

        last_play_end_us = play_ended_us;
        atomic_store_explicit(&ctx->rx_last_echo_floor_seq,
                              atomic_load_explicit(ctx->config.pcm_write_seq,
                                                   memory_order_acquire) +
                                  MOSAICO_VOICE_ECHO_GUARD_SAMPLES,
                              memory_order_relaxed);
        atomic_store_explicit(&ctx->rx_last_played_generation, active_generation,
                              memory_order_relaxed);
        atomic_fetch_add_explicit(&ctx->rx_played_total, 1, memory_order_release);
        ctx->config.wake_owner(ctx->config.owner_ctx);

next_downlink_iteration:
        continue;
    }

    for (uint8_t i = buffered_read; i < buffered_count; i++) {
        voice_return_rx_slot(ctx, buffered_slots[i]);
    }
    if (carry_valid) {
        voice_return_rx_slot(ctx, carry_slot);
    }
    mosaico_voice_downlink_discard(ctx);
    atomic_store_explicit(&ctx->rx_inflight, false, memory_order_release);
    xSemaphoreGive(ctx->feeder_stopped);
    vTaskSuspend(NULL);
    abort();
}


void mosaico_voice_downlink_reject(mosaico_voice_downlink_t *ctx)
{
    atomic_fetch_add_explicit(&ctx->rx_received_total, 1, memory_order_relaxed);
    voice_record_rx_drop(ctx);
}

uint32_t mosaico_voice_downlink_outstanding(const mosaico_voice_downlink_t *ctx)
{
    return atomic_load_explicit(&ctx->rx_outstanding, memory_order_acquire);
}

bool mosaico_voice_downlink_inflight(const mosaico_voice_downlink_t *ctx)
{
    return atomic_load_explicit(&ctx->rx_inflight, memory_order_acquire);
}

void mosaico_voice_downlink_set_prebuffering(mosaico_voice_downlink_t *ctx,
                                            bool prebuffering)
{
    atomic_store_explicit(&ctx->rx_prebuffering, prebuffering, memory_order_release);
}

void mosaico_voice_downlink_poll(mosaico_voice_downlink_t *ctx,
                                  mosaico_voice_downlink_feedback_t *feedback)
{
    *feedback = (mosaico_voice_downlink_feedback_t) {
        .played_total = atomic_load_explicit(&ctx->rx_played_total,
                                             memory_order_acquire),
        .played_generation = atomic_load_explicit(&ctx->rx_last_played_generation,
                                                  memory_order_relaxed),
        .echo_floor_seq = atomic_load_explicit(&ctx->rx_last_echo_floor_seq,
                                               memory_order_relaxed),
    };
    portENTER_CRITICAL(&ctx->error_lock);
    feedback->error = (esp_err_t)atomic_load_explicit(&ctx->rx_play_error,
                                                    memory_order_acquire);
    if (feedback->error != ESP_OK) {
        feedback->error_epoch = atomic_load_explicit(&ctx->rx_play_error_epoch,
                                                     memory_order_relaxed);
        feedback->error_generation = atomic_load_explicit(&ctx->rx_play_error_generation,
                                                          memory_order_relaxed);
        atomic_store_explicit(&ctx->rx_play_error, ESP_OK, memory_order_release);
    }
    portEXIT_CRITICAL(&ctx->error_lock);

    int64_t now = esp_timer_get_time();
    ctx->rx_drop_accum += atomic_exchange_explicit(&ctx->rx_dropped, 0,
                                                  memory_order_acq_rel);
    if (ctx->rx_drop_accum > 0 &&
            (ctx->rx_drop_log_due_us == 0 || now >= ctx->rx_drop_log_due_us)) {
        ESP_LOGW(TAG, "dropped %u stale or backpressured Opus packet(s)",
                 (unsigned)ctx->rx_drop_accum);
        ctx->rx_drop_accum = 0;
        ctx->rx_drop_log_due_us = now + 1000LL * 1000LL;
    }
}

void mosaico_voice_downlink_get_stats(const mosaico_voice_downlink_t *ctx,
                                      mosaico_voice_downlink_stats_t *stats)
{
    stats->received_packets = atomic_load_explicit(&ctx->rx_received_total,
                                                   memory_order_relaxed);
    stats->played_packets = atomic_load_explicit(&ctx->rx_played_total,
                                                 memory_order_relaxed);
    stats->dropped_packets = atomic_load_explicit(&ctx->rx_dropped_total,
                                                  memory_order_relaxed);
    stats->stale_packets = atomic_load_explicit(&ctx->rx_stale_total,
                                                memory_order_relaxed);
    stats->decode_errors = atomic_load_explicit(&ctx->rx_decode_errors,
                                                memory_order_relaxed);
    stats->underflows = atomic_load_explicit(&ctx->rx_underflows,
                                             memory_order_relaxed);
    stats->queue_current = atomic_load_explicit(&ctx->rx_outstanding,
                                                memory_order_acquire);
    stats->queue_peak = atomic_load_explicit(&ctx->rx_queue_peak,
                                             memory_order_relaxed);
    stats->queue_capacity = CONFIG_MOSAICO_VOICE_RX_QUEUE_PACKETS;
    stats->play_max_us = atomic_load_explicit(&ctx->rx_play_max_us,
                                              memory_order_relaxed);
    stats->gap_max_us = atomic_load_explicit(&ctx->rx_gap_max_us,
                                             memory_order_relaxed);
    stats->arrival_gap_max_us = atomic_load_explicit(&ctx->rx_arrival_gap_max_us,
                                                     memory_order_relaxed);
    stats->dispatch_max_us = atomic_load_explicit(&ctx->rx_dispatch_max_us,
                                                  memory_order_relaxed);
    stats->prebuffering = atomic_load_explicit(&ctx->rx_prebuffering,
                                               memory_order_relaxed);
}

#endif
