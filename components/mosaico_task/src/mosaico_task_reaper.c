#include "mosaico_task_reaper.h"

#include <stdatomic.h>
#include "esp_heap_caps.h"

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define MOSAICO_TASK_REAPER_QUEUE_DEPTH 16u
#define MOSAICO_TASK_REAPER_STACK_BYTES 3072u
#define MOSAICO_TASK_REAPER_PRIORITY (tskIDLE_PRIORITY + 1u)

_Static_assert(
        (MOSAICO_TASK_REAPER_STACK_BYTES % sizeof(StackType_t)) == 0,
        "reaper stack byte size must align to StackType_t");

typedef enum {
    REAPER_UNINITIALIZED = 0,
    REAPER_INITIALIZING,
    REAPER_READY,
    REAPER_FAILED,
} reaper_init_state_t;

static StaticQueue_t s_reaper_queue_storage;
static uint8_t s_reaper_queue_items[
        MOSAICO_TASK_REAPER_QUEUE_DEPTH * sizeof(TaskHandle_t)];
static StaticTask_t s_reaper_task_storage;
static StackType_t *s_reaper_task_stack;
static QueueHandle_t s_reaper_queue;
static _Atomic reaper_init_state_t s_reaper_state = REAPER_UNINITIALIZED;

static void task_reaper(void *argument)
{
    QueueHandle_t queue = (QueueHandle_t)argument;
    for (;;) {
        TaskHandle_t completed = NULL;
        if (xQueueReceive(queue, &completed, portMAX_DELAY) != pdTRUE ||
                completed == NULL) {
            continue;
        }

        /* The worker enqueues before suspending, so the reaper can run first.
         * Never delete a still-running task or turn that handoff race into a
         * stack use-after-free. */
        while (eTaskGetState(completed) != eSuspended) {
            vTaskDelay(1);
        }
        vTaskDeleteWithCaps(completed);
    }
}

esp_err_t mosaico_task_reaper_init(void)
{
    for (;;) {
        reaper_init_state_t state = atomic_load_explicit(
                &s_reaper_state, memory_order_acquire);
        if (state == REAPER_READY) {
            return ESP_OK;
        }
        if (state == REAPER_FAILED) {
            return ESP_FAIL;
        }
        if (state == REAPER_INITIALIZING) {
            vTaskDelay(1);
            continue;
        }

        reaper_init_state_t expected = REAPER_UNINITIALIZED;
        if (!atomic_compare_exchange_weak_explicit(
                    &s_reaper_state, &expected, REAPER_INITIALIZING,
                    memory_order_acq_rel, memory_order_acquire)) {
            continue;
        }

        /* The reaper only waits and deletes suspended tasks; it does not call
         * flash, MMU or sleep APIs. Keep its TCB and queue internal, but reserve
         * the process-lifetime stack in PSRAM before publishing READY. */
        s_reaper_task_stack = heap_caps_malloc(MOSAICO_TASK_REAPER_STACK_BYTES,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_reaper_task_stack == NULL) {
            atomic_store_explicit(&s_reaper_state, REAPER_FAILED,
                                  memory_order_release);
            return ESP_ERR_NO_MEM;
        }
        QueueHandle_t queue = xQueueCreateStatic(
                MOSAICO_TASK_REAPER_QUEUE_DEPTH, sizeof(TaskHandle_t),
                s_reaper_queue_items, &s_reaper_queue_storage);
        if (queue == NULL) {
            heap_caps_free(s_reaper_task_stack);
            s_reaper_task_stack = NULL;
            atomic_store_explicit(&s_reaper_state, REAPER_FAILED,
                                  memory_order_release);
            return ESP_FAIL;
        }
        s_reaper_queue = queue;

        TaskHandle_t task = xTaskCreateStaticPinnedToCore(
                task_reaper, "mosaico_reaper", MOSAICO_TASK_REAPER_STACK_BYTES,
                queue, MOSAICO_TASK_REAPER_PRIORITY, s_reaper_task_stack,
                &s_reaper_task_storage, tskNO_AFFINITY);
        if (task == NULL) {
            s_reaper_queue = NULL;
            vQueueDelete(queue);
            heap_caps_free(s_reaper_task_stack);
            s_reaper_task_stack = NULL;
            atomic_store_explicit(&s_reaper_state, REAPER_FAILED,
                                  memory_order_release);
            return ESP_FAIL;
        }

        atomic_store_explicit(&s_reaper_state, REAPER_READY,
                              memory_order_release);
        return ESP_OK;
    }
}

void mosaico_task_reap_current_with_caps(void)
{
    /* Acquire READY before reading the non-atomic published queue pointer. */
    QueueHandle_t queue = NULL;
    if (atomic_load_explicit(&s_reaper_state, memory_order_acquire) ==
                REAPER_READY) {
        queue = s_reaper_queue;
    }
    if (queue != NULL) {
        TaskHandle_t current = xTaskGetCurrentTaskHandle();
        if (current != NULL &&
                xQueueSend(queue, &current, portMAX_DELAY) == pdTRUE) {
            for (;;) {
                vTaskSuspend(NULL);
            }
        }
    }

    /* Initialization failure is fatal to this worker but must not fall back to
     * self-delete. Parking retains a debuggable task instead of corrupting the
     * WithCaps allocation metadata from its own external stack. */
    for (;;) {
        vTaskSuspend(NULL);
    }
}
