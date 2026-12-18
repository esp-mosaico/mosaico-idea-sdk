/* Owns: the board's metrics: dropped events and the MEM report.
 * Tested by: board_source_contracts; the firmware build; the MEM lines on
 * hardware (docs/SRAM-OPTIMIZATION.md). */
/* The board's metrics with the ESP-GSP UI. GSP renders and presents on its
 * own task, and its frame timing is not collected here yet (the development
 * gesture suite, board_perf_gsp.c, reads GSP's own counters).
 * What the services report still counts: events dropped by a full UI queue.
 * The public metrics API answers "not available". Hardware measurement is
 * documented in docs/PERFORMANCE-BASELINE.md. */
#include "board_metrics.h"

#include <stdatomic.h>
#include <string.h>

#include "mosaico_board.h"

static _Atomic uint32_t s_queue_dropped;

void board_metrics_queue_dropped(void)
{
    atomic_fetch_add_explicit(&s_queue_dropped, 1u, memory_order_relaxed);
}

uint32_t board_metrics_gsp_dropped(void)
{
    return atomic_load_explicit(&s_queue_dropped, memory_order_relaxed);
}

bool mosaico_board_get_metrics(mosaico_board_metrics_t *out)
{
    if (out != NULL) memset(out, 0, sizeof *out);
    return false;
}

uint32_t mosaico_board_metrics_violations(const mosaico_board_metrics_t *metrics)
{
    (void)metrics;
    return 0;
}

void mosaico_board_reset_metrics(void) {}

#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
#include "board_internal.h"
#include "esp_heap_caps.h"
#include "esp_ipc.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/freertos_debug.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#define MEM_PHASES 16
#define MEM_TASKS 48
#define MEM_FIRST_REPORT_MS 20000
#define MEM_REPORT_PERIOD_MS 60000
#define MEM_TASKS_EVERY 10   /* reports: the task table again every 10 minutes */
#define MEM_REPORT_STACK_BYTES 4096
#define MEM_REPORT_CORE 0    /* pinned: the task table parks the other core */

static const char *MEM_TAG = "mosaico_board";

static struct {
    const char *name;
    uint32_t free, largest, minimum, dma_minimum;
} s_mem_phase[MEM_PHASES];
static unsigned s_mem_phases;

void board_metrics_gsp_mem_phase(const char *phase)
{
    if (s_mem_phases >= MEM_PHASES) return;
    s_mem_phase[s_mem_phases].name = phase;
    s_mem_phase[s_mem_phases].free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_mem_phase[s_mem_phases].largest =
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_mem_phase[s_mem_phases].minimum =
        heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_mem_phase[s_mem_phases].dma_minimum =
        heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    s_mem_phases++;
}

static void mem_log_heaps(unsigned seconds)
{
    multi_heap_info_t internal, dma, psram;
    heap_caps_get_info(&internal, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    heap_caps_get_info(&dma, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    heap_caps_get_info(&psram, MALLOC_CAP_SPIRAM);
    ESP_LOGI(MEM_TAG,
             "MEM heap at %us: internal free=%u min=%u largest=%u used=%u | dma free=%u "
             "largest=%u | psram free=%u min=%u largest=%u | dbias=%d",
             seconds, (unsigned)internal.total_free_bytes, (unsigned)internal.minimum_free_bytes,
             (unsigned)internal.largest_free_block, (unsigned)internal.total_allocated_bytes,
             (unsigned)dma.total_free_bytes, (unsigned)dma.largest_free_block,
             (unsigned)psram.total_free_bytes, (unsigned)psram.minimum_free_bytes,
             (unsigned)psram.largest_free_block, board_supply_dbias());
}

typedef struct {
    TaskSnapshot_t snapshot[MEM_TASKS];
    struct {
        char name[configMAX_TASK_NAME_LEN];
        uint32_t size, peak;
        bool internal;
    } row[MEM_TASKS];
} mem_tasks_t;

/* vTaskSuspendAll() stops only the calling core: the other one could still
 * create, delete and free tasks while the table is read (a freed TCB panicked
 * the report on hardware). While the table is read, the other core's IPC task
 * holds that core with its scheduler suspended; interrupts keep running on
 * both cores, and with both schedulers suspended they only append to the
 * pending-ready lists. */
typedef struct {
    atomic_bool parked, release;
} mem_park_t;

#if !CONFIG_FREERTOS_UNICORE
static void mem_park_core(void *arg)
{
    mem_park_t *park = arg;
    vTaskSuspendAll();
    atomic_store(&park->parked, true);
    while (!atomic_load(&park->release)) {
    }
    (void)xTaskResumeAll();
}
#endif

static bool mem_freeze(mem_park_t *park)
{
#if !CONFIG_FREERTOS_UNICORE
    if (esp_ipc_call(!xPortGetCoreID(), mem_park_core, park) != ESP_OK) return false;
    while (!atomic_load(&park->parked)) {
    }
#endif
    vTaskSuspendAll();
    return true;
}

static void mem_thaw(mem_park_t *park)
{
    atomic_store(&park->release, true);
    (void)xTaskResumeAll();
}

static void mem_log_tasks(mem_tasks_t *t)
{
    TaskSnapshot_t *snapshot = t->snapshot;
    __typeof__(t->row[0]) *row = t->row;
    UBaseType_t tcb_bytes = 0, count = 0;
    mem_park_t park = {0};
    /* The IPC task runs the park at this priority (ESP_IPC_USES_CALLERS_PRIORITY),
     * and the handshake must not wait behind the other tasks of this core. */
    const UBaseType_t priority = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 1);
    if (!mem_freeze(&park)) {
        vTaskPrioritySet(NULL, priority);
        ESP_LOGW(MEM_TAG, "MEM tasks not read: the other core did not stop");
        return;
    }
    const int64_t frozen_at = esp_timer_get_time();
    const UBaseType_t snapshots = uxTaskGetSnapshotAll(snapshot, MEM_TASKS, &tcb_bytes);
    for (UBaseType_t i = 0; i < snapshots; i++) {
        TaskHandle_t task = (TaskHandle_t)snapshot[i].pxTCB;
        /* A task readied by an interrupt is on a pending-ready list as well. */
        bool listed = task == NULL;
        for (UBaseType_t j = 0; j < i && !listed; j++) listed = snapshot[j].pxTCB == task;
        if (listed) continue;
        const uint8_t *start = (const uint8_t *)xTaskGetStackStart(task);
        row[count].size = (uint32_t)((const uint8_t *)snapshot[i].pxEndOfStack - start) +
                          sizeof(StackType_t);
        row[count].peak = row[count].size - (uint32_t)uxTaskGetStackHighWaterMark2(task);
        row[count].internal = esp_ptr_internal(start);
        strlcpy(row[count].name, pcTaskGetName(task), sizeof row[count].name);
        count++;
    }
    const unsigned frozen_us = (unsigned)(esp_timer_get_time() - frozen_at);
    mem_thaw(&park);
    vTaskPrioritySet(NULL, priority);
    uint32_t internal_bytes = 0, psram_bytes = 0;
    for (UBaseType_t i = 0; i < count; i++) {
        if (row[i].internal) internal_bytes += row[i].size;
        else psram_bytes += row[i].size;
        ESP_LOGI(MEM_TAG, "MEM task %-16s stack=%6u peak=%6u %s", row[i].name,
                 (unsigned)row[i].size, (unsigned)row[i].peak,
                 row[i].internal ? "internal" : "psram");
    }
    ESP_LOGI(MEM_TAG,
             "MEM tasks=%u stacks internal=%u psram=%u, TCB %u B each (internal), read in %u us",
             (unsigned)count, (unsigned)internal_bytes, (unsigned)psram_bytes,
             (unsigned)tcb_bytes, frozen_us);
}

static void mem_report_task(void *arg)
{
    (void)arg;
    /* The report's tables stay out of internal RAM. */
    mem_tasks_t *tasks = heap_caps_malloc(sizeof *tasks, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    vTaskDelay(pdMS_TO_TICKS(MEM_FIRST_REPORT_MS));
    board_supply_report();
    for (unsigned i = 0; i < s_mem_phases; i++) {
        ESP_LOGI(MEM_TAG, "MEM start %-10s internal free=%u largest=%u min=%u dma_min=%u",
                 s_mem_phase[i].name, (unsigned)s_mem_phase[i].free, (unsigned)s_mem_phase[i].largest,
                 (unsigned)s_mem_phase[i].minimum, (unsigned)s_mem_phase[i].dma_minimum);
    }
    unsigned seconds = MEM_FIRST_REPORT_MS / 1000;
    for (unsigned report = 0;; report++) {
        mem_log_heaps(seconds);
        if (tasks != NULL && report % MEM_TASKS_EVERY == 0) mem_log_tasks(tasks);
        vTaskDelay(pdMS_TO_TICKS(MEM_REPORT_PERIOD_MS));
        seconds += MEM_REPORT_PERIOD_MS / 1000;
    }
}

void board_metrics_gsp_mem_report_start(void)
{
    if (xTaskCreatePinnedToCoreWithCaps(mem_report_task, "mosaico_memrep", MEM_REPORT_STACK_BYTES,
                                        NULL, 1, NULL, MEM_REPORT_CORE,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(MEM_TAG, "MEM report task not started");
    }
}
#endif
