/* Owns: the product's continuous audio stream.
 * Tested by: board_source_contracts (its source); product_audio_admission and
 * product_audio_cleanup (its private headers); hardware. */
/**
 * Bounded continuous product-audio stream.
 *
 * The product owns decoding and mixing. This module only buffers fixed 20 ms
 * mono periods in PSRAM and serializes them through the board voice-focus
 * owner. No resource is allocated until a product opens the single stream.
 */
#include "board_voice_media.h"
#include "board_internal.h"
#include "board_product_audio_admission.h"
#include "board_product_audio_cleanup.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "product_audio";

#define PRODUCT_AUDIO_TASK_STACK_BYTES 4096u
/* Pin to Core 0 at Prio 8: strictly above mp_ncm/mp_ncm_rx/mosaico_mic (Prio 4-5)
 * while staying off Core 1 so shared I2C0 unmute calls never starve Core 1 sensor/touch
 * polls (esp_gsp Prio 5) during track start. */
#define PRODUCT_AUDIO_TASK_PRIORITY 8u
#define PRODUCT_AUDIO_TASK_CORE 0
#define PRODUCT_AUDIO_RECEIVE_WAIT_MS 25u
#define PRODUCT_AUDIO_CLOSE_WAIT_MS 1000u

typedef struct {
    uint32_t lifecycle_epoch;
    uint32_t focus_epoch;
    int16_t samples[MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES];
} product_audio_period_t;

static _Atomic(SemaphoreHandle_t) s_stream_lock;
static _Atomic bool s_service_ready;
static _Atomic(QueueHandle_t) s_stream_queue;
static _Atomic(TaskHandle_t) s_stream_task;
static _Atomic bool s_task_handle_published;
static _Atomic bool s_stream_task_exited;
static _Atomic bool s_stream_running;
static _Atomic bool s_stream_open;
static _Atomic bool s_stream_reserved;
static _Atomic bool s_focus_available = true;
static _Atomic uint32_t s_focus_epoch;
static _Atomic uint8_t s_stream_state =
        MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING;
static _Atomic uint32_t s_stream_handle;
static _Atomic uint32_t s_lifecycle_epoch;
static _Atomic uint32_t s_focus_callbacks;
static _Atomic uint32_t s_writers;
static _Atomic uint32_t s_underruns;
static _Atomic uint32_t s_preemptions;
static uint32_t s_generation;

static TickType_t ticks_for_ms(uint32_t timeout_ms)
{
    if (timeout_ms == 0) return 0;
    TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    return ticks != 0 ? ticks : 1;
}

bool board_product_audio_service_init(void)
{
    atomic_store_explicit(&s_focus_available, true, memory_order_release);
    atomic_store_explicit(&s_service_ready, true, memory_order_release);
    return true;
}

static esp_err_t stream_lock_get_or_create(SemaphoreHandle_t *out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (!atomic_load_explicit(&s_service_ready, memory_order_acquire)) {
        return ESP_ERR_INVALID_STATE;
    }

    SemaphoreHandle_t lock = atomic_load_explicit(&s_stream_lock,
                                                   memory_order_acquire);
    if (lock == NULL) {
        SemaphoreHandle_t candidate = xSemaphoreCreateMutexWithCaps(
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (candidate == NULL) {
            ESP_LOGW(TAG, "product audio lock unavailable in PSRAM");
            return ESP_ERR_NO_MEM;
        }
        SemaphoreHandle_t expected = NULL;
        if (!atomic_compare_exchange_strong_explicit(
                    &s_stream_lock, &expected, candidate,
                    memory_order_acq_rel, memory_order_acquire)) {
            vSemaphoreDeleteWithCaps(candidate);
            lock = expected;
        } else {
            lock = candidate;
        }
    }
    *out = lock;
    return ESP_OK;
}

bool board_product_audio_stream_is_open(void)
{
    return atomic_load_explicit(&s_stream_open, memory_order_acquire) ||
           atomic_load_explicit(&s_stream_reserved, memory_order_acquire);
}

bool board_product_audio_focused(void)
{
    return atomic_load_explicit(&s_focus_available, memory_order_acquire);
}

static board_product_audio_cleanup_state_t product_audio_cleanup_state(void)
{
    return (board_product_audio_cleanup_state_t) {
        .service_ready = atomic_load_explicit(&s_service_ready,
                                              memory_order_acquire),
        .stream_open = atomic_load_explicit(&s_stream_open,
                                            memory_order_acquire),
        .stream_reserved = atomic_load_explicit(&s_stream_reserved,
                                                memory_order_acquire),
        .stream_running = atomic_load_explicit(&s_stream_running,
                                               memory_order_acquire),
        .worker_live = atomic_load_explicit(&s_stream_task,
                                            memory_order_acquire) != NULL,
        .queue_live = atomic_load_explicit(&s_stream_queue,
                                           memory_order_acquire) != NULL,
        .focus_callbacks = atomic_load_explicit(&s_focus_callbacks,
                                                memory_order_acquire),
        .writers = atomic_load_explicit(&s_writers, memory_order_acquire),
        .stream_handle = atomic_load_explicit(&s_stream_handle,
                                              memory_order_acquire),
    };
}

/* The caller owns s_stream_lock. Closing publishes stream_open=false before
 * this is reachable, so no new writer can acquire the task handle. Existing
 * writer/focus users must drain before the suspended WithCaps task is deleted. */
static bool product_audio_reap_task_locked(void)
{
    TaskHandle_t task = atomic_load_explicit(&s_stream_task,
                                             memory_order_acquire);
    if (task == NULL) return true;
    if (!atomic_load_explicit(&s_stream_task_exited, memory_order_acquire) ||
            atomic_load_explicit(&s_writers, memory_order_acquire) != 0 ||
            atomic_load_explicit(&s_focus_callbacks,
                                 memory_order_acquire) != 0 ||
            eTaskGetState(task) != eSuspended) {
        return false;
    }

    TaskHandle_t expected = task;
    if (!atomic_compare_exchange_strong_explicit(
                &s_stream_task, &expected, NULL,
                memory_order_acq_rel, memory_order_acquire)) {
        return expected == NULL;
    }
    vTaskDeleteWithCaps(task);
    atomic_store_explicit(&s_task_handle_published, false,
                          memory_order_release);
    atomic_store_explicit(&s_stream_task_exited, false,
                          memory_order_release);
    return true;
}

/* The caller owns s_stream_lock. A closing session keeps its handle and
 * reservation until every queue user has left, making cleanup retryable
 * without exposing a freed queue to a delayed writer or focus callback. */
static bool product_audio_finalize_closing_locked(
        mosaico_board_product_audio_stream_t stream)
{
    board_product_audio_cleanup_state_t state =
            product_audio_cleanup_state();
    if (!board_product_audio_cleanup_ready(&state, stream)) return false;

    QueueHandle_t queue = atomic_exchange_explicit(&s_stream_queue, NULL,
                                                    memory_order_acq_rel);
    if (queue != NULL) vQueueDeleteWithCaps(queue);
    atomic_store_explicit(&s_task_handle_published, false,
                          memory_order_release);
    atomic_store_explicit(&s_stream_handle,
                          MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID,
                          memory_order_release);
    atomic_store_explicit(&s_stream_reserved, false, memory_order_release);
    board_voice_set_product_stream_reference(false);
    return true;
}

static void product_audio_task(void *argument)
{
    (void)argument;
    while (!atomic_load_explicit(&s_task_handle_published,
                                 memory_order_acquire)) {
        vTaskDelay(1);
    }
    QueueHandle_t queue = atomic_load_explicit(&s_stream_queue,
                                               memory_order_acquire);
    product_audio_period_t period;
    int64_t last_play_done_us = 0;
    int64_t last_gap_warn_us = 0;
    uint32_t gap_count = 0;

    while (atomic_load_explicit(&s_stream_running, memory_order_acquire)) {
        if (!atomic_load_explicit(&s_focus_available, memory_order_acquire)) {
            last_play_done_us = 0;
            (void)ulTaskNotifyTake(pdTRUE,
                    ticks_for_ms(PRODUCT_AUDIO_RECEIVE_WAIT_MS));
            continue;
        }

        uint8_t state = atomic_load_explicit(&s_stream_state,
                                             memory_order_acquire);
        if (state == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING) {
            last_play_done_us = 0;
            if (uxQueueMessagesWaiting(queue) <
                    MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIME_PERIODS) {
                (void)ulTaskNotifyTake(pdTRUE,
                        ticks_for_ms(PRODUCT_AUDIO_RECEIVE_WAIT_MS));
                continue;
            }
            atomic_store_explicit(&s_stream_state,
                    MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PLAYING,
                    memory_order_release);
        }

        if (xQueueReceive(queue, &period,
                          ticks_for_ms(PRODUCT_AUDIO_RECEIVE_WAIT_MS)) != pdTRUE) {
            if (atomic_load_explicit(&s_stream_running, memory_order_acquire) &&
                    atomic_load_explicit(&s_focus_available,
                                         memory_order_acquire)) {
                uint32_t lifecycle_epoch = atomic_load_explicit(
                        &s_lifecycle_epoch, memory_order_acquire);
                uint32_t focus_epoch = atomic_load_explicit(
                        &s_focus_epoch, memory_order_acquire);
                atomic_fetch_add_explicit(&s_underruns, 1,
                                          memory_order_relaxed);
                atomic_store_explicit(&s_stream_state,
                        MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING,
                        memory_order_release);
                board_voice_cancel_product_stream_period(lifecycle_epoch,
                                                         focus_epoch);
            }
            continue;
        }
        if (!atomic_load_explicit(&s_stream_running, memory_order_acquire) ||
                !atomic_load_explicit(&s_focus_available,
                                      memory_order_acquire)) {
            continue;
        }
        uint32_t lifecycle_epoch = atomic_load_explicit(
                &s_lifecycle_epoch, memory_order_acquire);
        uint32_t focus_epoch = atomic_load_explicit(&s_focus_epoch,
                                                    memory_order_acquire);
        if (period.lifecycle_epoch != lifecycle_epoch ||
                period.focus_epoch != focus_epoch) {
            /* A queue reset can wake a blocked sender after focus was lost or
             * the stream was closed. Never let that stale period count toward
             * a resumed prime. */
            atomic_store_explicit(&s_stream_state,
                    MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING,
                    memory_order_release);
            board_voice_cancel_product_stream_period(
                    period.lifecycle_epoch, period.focus_epoch);
            continue;
        }

#if CONFIG_MOSAICO_VOICE_NOTIFY
        /* Drop queued notification audio at the next period even if the
         * HTTPS reader is blocked. A later product stream has its own ID. */
        if (board_voice_media_interrupted(atomic_load(&s_stream_handle))) {
            board_voice_cancel_product_stream_period(lifecycle_epoch, focus_epoch);
            continue;
        }
#endif
        /* A pending system cue rides the ambient stream additively instead of
         * preempting it; the slot no-ops when no cue is queued. */
        board_ui_cue_mix_period(period.samples,
                                MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES);
        int64_t play_t0 = esp_timer_get_time();
        esp_err_t error = board_voice_play_product_stream_pcm(
                period.samples,
                MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES,
                period.lifecycle_epoch,
                period.focus_epoch);
        int64_t play_t1 = esp_timer_get_time();
        if (error == ESP_OK) {
            if (last_play_done_us != 0) {
                int64_t dt_us = play_t1 - last_play_done_us;
                if (dt_us > 45000LL) {
                    gap_count++;
                    if (play_t1 - last_gap_warn_us >= 2000000LL) {
                        ESP_LOGW(TAG, "I2S period gap=%ldms write=%ldms q=%u gaps=%lu",
                                 (long)(dt_us / 1000LL),
                                 (long)((play_t1 - play_t0) / 1000LL),
                                 (unsigned)uxQueueMessagesWaiting(queue),
                                 (unsigned long)gap_count);
                        last_gap_warn_us = play_t1;
                    }
                }
            }
            last_play_done_us = play_t1;
        } else {
            last_play_done_us = 0;
        }
        if (error == ESP_ERR_INVALID_STATE) {
            /* The voice owner publishes every focus transition while holding
             * its turn lock. A delayed worker must not overwrite a newer
             * focus=true after its old period is rejected. */
            continue;
        } else if (error != ESP_OK) {
            atomic_fetch_add_explicit(&s_underruns, 1,
                                      memory_order_relaxed);
            atomic_store_explicit(&s_stream_state,
                    MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING,
                    memory_order_release);
            board_voice_cancel_product_stream_period(
                    period.lifecycle_epoch, period.focus_epoch);
        }
    }

    atomic_store_explicit(&s_stream_running, false, memory_order_release);
    atomic_store_explicit(&s_stream_task_exited, true, memory_order_release);
    /* The close/open owner deletes this WithCaps task after all handle users
     * drain and eTaskGetState() confirms the handoff is suspended. */
    vTaskSuspend(NULL);
    abort();
}

static void product_audio_apply_focus(bool available)
{
    uint32_t epoch = atomic_load_explicit(&s_lifecycle_epoch,
                                          memory_order_acquire);
    if (!atomic_load_explicit(&s_stream_open, memory_order_acquire)) return;

    QueueHandle_t queue = atomic_load_explicit(&s_stream_queue,
                                               memory_order_acquire);
    if (!available) {
        uint8_t previous = atomic_exchange_explicit(
                &s_stream_state,
                MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED,
                memory_order_acq_rel);
        if (previous != MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED) {
            atomic_fetch_add_explicit(&s_preemptions, 1,
                                      memory_order_relaxed);
            if (queue != NULL) (void)xQueueReset(queue);
        }
        board_voice_set_product_stream_reference(false);
    } else {
        uint8_t state = atomic_load_explicit(&s_stream_state,
                                             memory_order_acquire);
        if (state == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED) {
            atomic_store_explicit(&s_stream_state,
                    MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING,
                    memory_order_release);
            TaskHandle_t task = atomic_load_explicit(&s_stream_task,
                                                     memory_order_acquire);
            if (task != NULL) xTaskNotifyGive(task);
        }
        if (epoch == atomic_load_explicit(&s_lifecycle_epoch,
                                         memory_order_acquire) &&
                atomic_load_explicit(&s_stream_open, memory_order_acquire)) {
            board_voice_set_product_stream_reference(true);
        }
    }
}

static void product_audio_reconcile_focus(void)
{
    bool applied;
    do {
        applied = atomic_load_explicit(&s_focus_available,
                                       memory_order_acquire);
        product_audio_apply_focus(applied);
        /* If another focus owner published while this state was applied, loop
         * once more so the latest owner always wins even across callbacks. */
    } while (applied != atomic_load_explicit(&s_focus_available,
                                              memory_order_acquire));
}

void board_product_audio_focus_changed(bool available)
{
    bool previous = atomic_exchange_explicit(&s_focus_available, available,
                                             memory_order_acq_rel);
    if (previous && !available) {
        atomic_fetch_add_explicit(&s_focus_epoch, 1, memory_order_acq_rel);
    }
    atomic_fetch_add_explicit(&s_focus_callbacks, 1, memory_order_acq_rel);
    product_audio_reconcile_focus();
    atomic_fetch_sub_explicit(&s_focus_callbacks, 1, memory_order_acq_rel);
}

bool board_product_audio_period_is_current(uint32_t lifecycle_epoch,
                                           uint32_t focus_epoch)
{
    const board_product_audio_admission_state_t state = {
        .stream_open = atomic_load_explicit(&s_stream_open,
                                            memory_order_acquire),
        .stream_running = atomic_load_explicit(&s_stream_running,
                                               memory_order_acquire),
        .focus_available = atomic_load_explicit(&s_focus_available,
                                                memory_order_acquire),
        .lifecycle_epoch = atomic_load_explicit(&s_lifecycle_epoch,
                                                memory_order_acquire),
        .focus_epoch = atomic_load_explicit(&s_focus_epoch,
                                            memory_order_acquire),
    };
    return board_product_audio_admission_allows(
            &state, lifecycle_epoch, focus_epoch);
}

esp_err_t mosaico_board_product_audio_stream_open(
        mosaico_board_product_audio_stream_t *out_stream)
{
    if (out_stream == NULL) return ESP_ERR_INVALID_ARG;
    *out_stream = MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID;
    if (board_audio_speaker() == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    SemaphoreHandle_t stream_lock = NULL;
    esp_err_t lock_error = stream_lock_get_or_create(&stream_lock);
    if (lock_error != ESP_OK) return lock_error;
    if (xSemaphoreTake(stream_lock, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!atomic_load_explicit(&s_service_ready, memory_order_acquire)) {
        xSemaphoreGive(stream_lock);
        return ESP_ERR_INVALID_STATE;
    }
    /* A previous bounded close may have timed out just before its worker
     * exited. Reap that now-quiescent session so products can recover by
     * opening again without requiring a board restart. */
    (void)product_audio_reap_task_locked();
    board_product_audio_cleanup_state_t cleanup_state =
            product_audio_cleanup_state();
    if (board_product_audio_cleanup_matches(&cleanup_state,
                                             cleanup_state.stream_handle) &&
            !product_audio_finalize_closing_locked(
                    cleanup_state.stream_handle)) {
        xSemaphoreGive(stream_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (atomic_load_explicit(&s_stream_open, memory_order_acquire) ||
            atomic_load_explicit(&s_stream_reserved, memory_order_acquire) ||
            atomic_load_explicit(&s_stream_queue, memory_order_acquire) != NULL) {
        xSemaphoreGive(stream_lock);
        return ESP_ERR_INVALID_STATE;
    }
    /* Publish the exclusive product-audio boundary before allocating. A
     * concurrent short-effect call then either linearizes before this open or
     * observes the reservation and is rejected. Focus callbacks still ignore
     * the session until s_stream_open is published with complete resources. */
    atomic_store_explicit(&s_stream_reserved, true, memory_order_release);

    QueueHandle_t queue = xQueueCreateWithCaps(
            MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_QUEUE_PERIODS,
            sizeof(product_audio_period_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (queue == NULL) {
        atomic_store_explicit(&s_stream_reserved, false, memory_order_release);
        xSemaphoreGive(stream_lock);
        return ESP_ERR_NO_MEM;
    }

    uint32_t generation = (s_generation + 1u) & 0x00ffffffu;
    if (generation == 0) generation = 1;
    s_generation = generation;
    mosaico_board_product_audio_stream_t handle =
            (generation << 8) | UINT32_C(1);

    atomic_store_explicit(&s_stream_queue, queue, memory_order_release);
    atomic_store_explicit(&s_underruns, 0, memory_order_relaxed);
    atomic_store_explicit(&s_preemptions, 0, memory_order_relaxed);
    atomic_store_explicit(&s_stream_handle, handle, memory_order_release);
    atomic_fetch_add_explicit(&s_lifecycle_epoch, 1, memory_order_acq_rel);
    atomic_store_explicit(&s_stream_running, true, memory_order_release);
    atomic_store_explicit(&s_task_handle_published, false,
                          memory_order_release);
    atomic_store_explicit(&s_stream_task_exited, false,
                          memory_order_release);
    bool focus_available = atomic_load_explicit(&s_focus_available,
                                                memory_order_acquire);
    atomic_store_explicit(&s_stream_state,
            focus_available ? MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING
                            : MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED,
            memory_order_release);

    TaskHandle_t task = NULL;
    if (xTaskCreatePinnedToCoreWithCaps(
                product_audio_task, "mosaico_paudio",
                PRODUCT_AUDIO_TASK_STACK_BYTES, NULL,
                PRODUCT_AUDIO_TASK_PRIORITY, &task,
                PRODUCT_AUDIO_TASK_CORE,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        atomic_store_explicit(&s_stream_open, false, memory_order_release);
        atomic_store_explicit(&s_stream_running, false, memory_order_release);
        atomic_store_explicit(&s_stream_handle,
                              MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID,
                              memory_order_release);
        atomic_store_explicit(&s_stream_queue, NULL, memory_order_release);
        atomic_store_explicit(&s_stream_reserved, false, memory_order_release);
        vQueueDeleteWithCaps(queue);
        xSemaphoreGive(stream_lock);
        return ESP_ERR_NO_MEM;
    }
    atomic_store_explicit(&s_stream_task, task, memory_order_release);
    atomic_store_explicit(&s_stream_open, true, memory_order_release);
    atomic_store_explicit(&s_stream_reserved, false, memory_order_release);
    /* Reconcile a focus change that may have happened after the snapshot but
     * before stream_open was published. The true path also repairs an initial
     * SUSPENDED state even when the global focus value already changed. */
    product_audio_reconcile_focus();
    /* Release the worker only after every public resource and focus state is
     * complete. A scheduled task cannot observe a partially opened session. */
    atomic_store_explicit(&s_task_handle_published, true,
                          memory_order_release);
    *out_stream = handle;
    xSemaphoreGive(stream_lock);
    return ESP_OK;
}

esp_err_t mosaico_board_product_audio_stream_write(
        mosaico_board_product_audio_stream_t stream,
        const int16_t *mono_pcm,
        size_t sample_count,
        uint32_t timeout_ms)
{
    if (stream == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID || mono_pcm == NULL ||
            sample_count != MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES ||
            timeout_ms >
                MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_WRITE_TIMEOUT_MAX_MS) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!atomic_load_explicit(&s_stream_open, memory_order_acquire) ||
            atomic_load_explicit(&s_stream_handle,
                                 memory_order_acquire) != stream) {
        return ESP_ERR_INVALID_STATE;
    }
    SemaphoreHandle_t stream_lock = atomic_load_explicit(
            &s_stream_lock, memory_order_acquire);
    if (stream_lock == NULL) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(stream_lock, ticks_for_ms(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    bool valid = atomic_load_explicit(&s_stream_open, memory_order_acquire) &&
                 atomic_load_explicit(&s_stream_handle,
                                      memory_order_acquire) == stream;
    bool focused = atomic_load_explicit(&s_focus_available,
                                        memory_order_acquire);
    QueueHandle_t queue = atomic_load_explicit(&s_stream_queue,
                                               memory_order_acquire);
    if (!valid || !focused || queue == NULL) {
        xSemaphoreGive(stream_lock);
        return ESP_ERR_INVALID_STATE;
    }

    product_audio_period_t period;
    period.lifecycle_epoch = atomic_load_explicit(&s_lifecycle_epoch,
                                                  memory_order_acquire);
    period.focus_epoch = atomic_load_explicit(&s_focus_epoch,
                                              memory_order_acquire);
    memcpy(period.samples, mono_pcm, sizeof(period.samples));
    uint32_t epoch = period.lifecycle_epoch;
    atomic_fetch_add_explicit(&s_writers, 1, memory_order_acq_rel);
    xSemaphoreGive(stream_lock);
    BaseType_t sent = xQueueSend(queue, &period, ticks_for_ms(timeout_ms));
    bool still_valid = sent == pdTRUE &&
            epoch == atomic_load_explicit(&s_lifecycle_epoch,
                                          memory_order_acquire) &&
            period.focus_epoch == atomic_load_explicit(
                    &s_focus_epoch, memory_order_acquire) &&
            atomic_load_explicit(&s_focus_available, memory_order_acquire) &&
            atomic_load_explicit(&s_stream_open, memory_order_acquire) &&
            atomic_load_explicit(&s_stream_handle,
                                 memory_order_acquire) == stream;
    if (still_valid) {
        TaskHandle_t task = atomic_load_explicit(&s_stream_task,
                                                 memory_order_acquire);
        if (task != NULL) xTaskNotifyGive(task);
    }
    atomic_fetch_sub_explicit(&s_writers, 1, memory_order_acq_rel);
    if (sent != pdTRUE) return ESP_ERR_TIMEOUT;
    return still_valid ? ESP_OK : ESP_ERR_INVALID_STATE;
}

bool mosaico_board_product_audio_stream_snapshot(
        mosaico_board_product_audio_stream_t stream,
        mosaico_board_product_audio_stream_snapshot_t *out)
{
    if (stream == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID || out == NULL ||
            atomic_load_explicit(&s_stream_lock,
                                 memory_order_acquire) == NULL) {
        return false;
    }
    SemaphoreHandle_t stream_lock = atomic_load_explicit(
            &s_stream_lock, memory_order_acquire);
    if (xSemaphoreTake(stream_lock, portMAX_DELAY) != pdTRUE) return false;
    bool valid = atomic_load_explicit(&s_stream_open, memory_order_acquire) &&
                 atomic_load_explicit(&s_stream_handle,
                                      memory_order_acquire) == stream;
    if (!valid) {
        xSemaphoreGive(stream_lock);
        return false;
    }
    QueueHandle_t queue = atomic_load_explicit(&s_stream_queue,
                                               memory_order_acquire);
    UBaseType_t queued_periods =
            queue != NULL ? uxQueueMessagesWaiting(queue) : 0;
    *out = (mosaico_board_product_audio_stream_snapshot_t) {
        .valid = true,
        .state = atomic_load_explicit(&s_stream_state, memory_order_acquire),
        .queued_samples = (uint16_t)(queued_periods *
                MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES),
        .underruns = atomic_load_explicit(&s_underruns,
                                          memory_order_relaxed),
        .preemptions = atomic_load_explicit(&s_preemptions,
                                            memory_order_relaxed),
    };
    xSemaphoreGive(stream_lock);
    return true;
}

esp_err_t mosaico_board_product_audio_stream_close(
        mosaico_board_product_audio_stream_t stream)
{
    if (stream == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID) {
        return ESP_ERR_INVALID_ARG;
    }
    SemaphoreHandle_t stream_lock = atomic_load_explicit(
            &s_stream_lock, memory_order_acquire);
    if (stream_lock == NULL ||
            xSemaphoreTake(stream_lock, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    board_product_audio_cleanup_state_t cleanup_state =
            product_audio_cleanup_state();
    bool initiating_close = cleanup_state.stream_open &&
            cleanup_state.stream_handle == stream;
    bool retrying_close = board_product_audio_cleanup_matches(
            &cleanup_state, stream);
    if (!initiating_close && !retrying_close) {
        xSemaphoreGive(stream_lock);
        return ESP_ERR_INVALID_STATE;
    }

    if (initiating_close) {
        /* Keep reservation and handle published while CLOSING. The handle is
         * invalidated only by final cleanup, so a timeout can be retried by
         * close(), shutdown(), or a later open(). */
        atomic_store_explicit(&s_stream_reserved, true, memory_order_release);
        atomic_store_explicit(&s_stream_open, false, memory_order_release);
        atomic_fetch_add_explicit(&s_lifecycle_epoch, 1,
                                  memory_order_acq_rel);
        atomic_store_explicit(&s_stream_running, false,
                              memory_order_release);
        /* Serialize revocation with the final in-lock stream admission. If a
         * period linearized first, this call barges it before close can return;
         * otherwise the new lifecycle epoch makes that period inadmissible. */
        board_voice_stop_product_stream();
        board_voice_set_product_stream_reference(false);
    }
    QueueHandle_t queue = atomic_load_explicit(&s_stream_queue,
                                               memory_order_acquire);
    if (queue != NULL) (void)xQueueReset(queue);
    TaskHandle_t task = atomic_load_explicit(&s_stream_task,
                                             memory_order_acquire);
    if (task != NULL) xTaskNotifyGive(task);
    xSemaphoreGive(stream_lock);

    TickType_t started = xTaskGetTickCount();
    TickType_t timeout = ticks_for_ms(PRODUCT_AUDIO_CLOSE_WAIT_MS);
    cleanup_state = product_audio_cleanup_state();
    while (board_product_audio_cleanup_matches(&cleanup_state, stream) &&
           !board_product_audio_cleanup_ready(&cleanup_state, stream) &&
           (xTaskGetTickCount() - started) < timeout) {
        if (xSemaphoreTake(stream_lock, portMAX_DELAY) == pdTRUE) {
            (void)product_audio_reap_task_locked();
            xSemaphoreGive(stream_lock);
        }
        vTaskDelay(1);
        cleanup_state = product_audio_cleanup_state();
    }
    if (board_product_audio_cleanup_matches(&cleanup_state, stream) &&
            !board_product_audio_cleanup_ready(&cleanup_state, stream)) {
        ESP_LOGE(TAG, "product audio worker did not stop; resources retained");
        return ESP_ERR_TIMEOUT;
    }

    if (xSemaphoreTake(stream_lock, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    (void)product_audio_reap_task_locked();
    cleanup_state = product_audio_cleanup_state();
    bool already_finalized = cleanup_state.stream_handle != stream;
    bool finalized = already_finalized ||
            product_audio_finalize_closing_locked(stream);
    xSemaphoreGive(stream_lock);
    return finalized ? ESP_OK : ESP_ERR_TIMEOUT;
}

static bool product_audio_confirm_shutdown_reclaimed(
        SemaphoreHandle_t stream_lock)
{
    if (stream_lock != NULL &&
            xSemaphoreTake(stream_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    board_product_audio_cleanup_state_t state =
            product_audio_cleanup_state();
    bool reclaimed = board_product_audio_shutdown_reclaimed(&state);
    if (stream_lock != NULL) xSemaphoreGive(stream_lock);
    return reclaimed;
}

bool board_product_audio_shutdown(void)
{
    atomic_store_explicit(&s_service_ready, false, memory_order_release);
    SemaphoreHandle_t stream_lock = atomic_load_explicit(
            &s_stream_lock, memory_order_acquire);
    if (stream_lock != NULL &&
            xSemaphoreTake(stream_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    mosaico_board_product_audio_stream_t stream = atomic_load_explicit(
            &s_stream_handle, memory_order_acquire);
    QueueHandle_t queue = atomic_load_explicit(&s_stream_queue,
                                               memory_order_acquire);
    if (stream_lock != NULL) xSemaphoreGive(stream_lock);
    if (stream == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID) {
        board_voice_set_product_stream_reference(false);
        /* Final cleanup clears the queue before publishing an invalid handle.
         * Keep this bounded check defensive against an overlapping cleanup or
         * a future ordering change. */
        TickType_t started = xTaskGetTickCount();
        TickType_t timeout = ticks_for_ms(PRODUCT_AUDIO_CLOSE_WAIT_MS);
        while (queue != NULL &&
               (xTaskGetTickCount() - started) < timeout) {
            vTaskDelay(1);
            queue = atomic_load_explicit(&s_stream_queue,
                                         memory_order_acquire);
        }
        return queue == NULL &&
               product_audio_confirm_shutdown_reclaimed(stream_lock);
    }
    esp_err_t close_error = mosaico_board_product_audio_stream_close(stream);
    if (close_error == ESP_OK) return true;
    if (close_error != ESP_ERR_INVALID_STATE) return false;

    /* A concurrent product close can finalize after the snapshot above but
     * before close(stream) acquires the lifecycle lock. Treat that stale-handle
     * result as idempotent success only after proving shutdown owns admission
     * and no worker, writer, queue, reservation or generation remains. */
    return product_audio_confirm_shutdown_reclaimed(stream_lock);
}
