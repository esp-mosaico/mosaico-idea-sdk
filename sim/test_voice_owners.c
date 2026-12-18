/* Test the production owners with deterministic allocation/queue scheduling.
 * Playback is deliberately not simulated: the worker is parked until stop,
 * which exercises its real stop/drain path and isolates ingress accounting. */
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "test_rtos.h"
#include "mosaico_voice_downlink.h"
#include "mosaico_voice_pcm.h"

static int allocations;
static int fail_after = -1;
static unsigned wake_count;
static bool run_worker;
static jmp_buf suspended;
static TaskHandle_t current_task;
struct test_queue { unsigned capacity, count, read, write; uint16_t items[96]; };
struct test_semaphore { unsigned value; };
struct test_task { void (*entry)(void *); void *arg; bool parked; };

void *heap_caps_calloc(size_t n, size_t size, unsigned caps)
{
    if (fail_after == 0) return NULL;
    if (fail_after > 0) fail_after--;
    void *p = calloc(n, size);
    if (p != NULL) allocations++;
    return p;
}
void heap_caps_free(void *p)
{
    if (p != NULL) { allocations--; free(p); }
}
QueueHandle_t xQueueCreateWithCaps(unsigned depth, size_t size, unsigned caps)
{
    assert(depth <= 96 && size == sizeof(uint16_t));
    QueueHandle_t q = heap_caps_calloc(1, sizeof(*q), caps);
    if (q != NULL) q->capacity = depth;
    return q;
}
int xQueueSend(QueueHandle_t q, const void *item, TickType_t wait)
{
    if (q->count == q->capacity) return 0;
    q->items[q->write] = *(const uint16_t *)item;
    q->write = (q->write + 1) % q->capacity;
    q->count++;
    return pdTRUE;
}
int xQueueReceive(QueueHandle_t q, void *item, TickType_t wait)
{
    if (q->count == 0) return 0;
    *(uint16_t *)item = q->items[q->read];
    q->read = (q->read + 1) % q->capacity;
    q->count--;
    return pdTRUE;
}
void vQueueDeleteWithCaps(QueueHandle_t q) { heap_caps_free(q); }
SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    return heap_caps_calloc(1, sizeof(struct test_semaphore), 0);
}
SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    SemaphoreHandle_t s = xSemaphoreCreateBinary();
    if (s != NULL) s->value = 1;
    return s;
}
int xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    if (s->value == 0) return 0;
    s->value--; return pdTRUE;
}
int xSemaphoreGive(SemaphoreHandle_t s) { s->value++; return pdTRUE; }
void vSemaphoreDelete(SemaphoreHandle_t s) { heap_caps_free(s); }
int xTaskCreatePinnedToCoreWithCaps(void (*entry)(void *), const char *name,
        unsigned stack, void *arg, unsigned priority, TaskHandle_t *out,
        unsigned core, unsigned caps)
{
    *out = heap_caps_calloc(1, sizeof(**out), 0);
    if (*out == NULL) return 0;
    (*out)->entry = entry; (*out)->arg = arg;
    return pdPASS;
}
void xTaskNotifyGive(TaskHandle_t task)
{
    if (!run_worker) return;
    current_task = task;
    if (setjmp(suspended) == 0) task->entry(task->arg);
    current_task = NULL;
}
unsigned ulTaskNotifyTake(int clear, TickType_t wait)
{
    assert(!"playback worker must remain parked in this ingress-only test");
    return 0;
}
void vTaskSuspend(void *unused)
{
    current_task->parked = true;
    longjmp(suspended, 1);
}
void vTaskDeleteWithCaps(TaskHandle_t task)
{
    assert(task->parked);
    heap_caps_free(task);
}
int64_t esp_timer_get_time(void) { static int64_t t; return ++t; }
const char *esp_err_to_name(esp_err_t error) { return "test"; }
esp_err_t mosaico_voice_codec_reset_decoder(mosaico_voice_codec_t *codec)
{
    assert(!"decoder is outside the ingress-only test"); return ESP_FAIL;
}
esp_err_t mosaico_voice_codec_decode(mosaico_voice_codec_t *codec,
        const uint8_t *encoded, size_t size, const int16_t **pcm, size_t *samples)
{
    assert(!"decoder is outside the ingress-only test"); return ESP_FAIL;
}
static void wake_owner(void *arg) { wake_count++; }

static void test_pcm(void)
{
    mosaico_voice_pcm_t *pcm = NULL;
    for (int allocation = 0; allocation < 3; allocation++) {
        fail_after = allocation;
        assert(mosaico_voice_pcm_create(1000, 960, wake_owner, NULL, &pcm) == ESP_ERR_NO_MEM);
        assert(pcm == NULL && allocations == 0);
    }
    fail_after = -1;
    assert(mosaico_voice_pcm_create(0, 960, wake_owner, NULL, &pcm) == ESP_ERR_INVALID_ARG);
    assert(mosaico_voice_pcm_create(1000, 960, wake_owner, NULL, &pcm) == ESP_OK);
    assert(mosaico_voice_pcm_capacity(pcm) == 1024);
    int16_t source[1300], copied[500];
    for (unsigned i = 0; i < 1300; i++) source[i] = (int16_t)i;
    mosaico_voice_pcm_push(pcm, source, 1300);
    assert(mosaico_voice_pcm_cursor(pcm) == 1300);
    assert(atomic_load(mosaico_voice_pcm_sequence(pcm)) == 1300);
    assert(wake_count == 1);
    mosaico_voice_pcm_copy(pcm, 900, copied, 400);
    assert(memcmp(copied, source + 900, 400 * sizeof(*copied)) == 0);
    mosaico_voice_pcm_destroy(pcm);
    assert(allocations == 0);
    /* Small capacities still bound each writer copy to one ring revolution. */
    assert(mosaico_voice_pcm_create(6, 4, wake_owner, NULL, &pcm) == ESP_OK);
    mosaico_voice_pcm_push(pcm, source, 20);
    mosaico_voice_pcm_copy(pcm, 12, copied, 8);
    assert(memcmp(copied, source + 12, 8 * sizeof(*copied)) == 0);
    mosaico_voice_pcm_destroy(pcm);
    assert(allocations == 0);
}

static void test_downlink(void)
{
    mosaico_voice_downlink_control_t control = {0};
    _Atomic uint32_t audio = 7, wire = 0, pcm_sequence = 0;
    _Atomic bool closing = false;
    unsigned fake_codec;
    mosaico_voice_downlink_config_t config = {
        .control = &control, .audio_generation = &audio,
        .lease_closing = &closing, .wire_generation = &wire,
        .pcm_write_seq = &pcm_sequence,
        .codec = (mosaico_voice_codec_t *)&fake_codec,
        .wake_owner = wake_owner,
    };
    mosaico_voice_downlink_t *downlink = NULL;
    for (int allocation = 0; allocation < 6; allocation++) {
        fail_after = allocation;
        assert(mosaico_voice_downlink_create(&config, &downlink) == ESP_ERR_NO_MEM);
        assert(downlink == NULL && allocations == 0);
    }
    fail_after = -1;
    assert(mosaico_voice_downlink_create(&config, &downlink) == ESP_OK);
    assert(mosaico_voice_downlink_idle(downlink));
    const uint8_t payload[] = {1, 2, 3};
    for (int i = 0; i < 7; i++) {
        mosaico_voice_downlink_receive(downlink, payload, sizeof(payload), 7);
    }
    mosaico_voice_downlink_stats_t stats;
    mosaico_voice_downlink_get_stats(downlink, &stats);
    assert(stats.received_packets == 7 && stats.dropped_packets == 3);
    assert(stats.queue_current == 4 && stats.queue_peak == 4);
    assert(mosaico_voice_downlink_outstanding(downlink) == 4);
    atomic_store(&control.pending_tts_generation, 11);
    assert(!mosaico_voice_downlink_idle(downlink));
    atomic_store(&control.accepted_tts_generation, 11);
    assert(!mosaico_voice_downlink_token_matches(downlink, 0, 11));
    atomic_store(&control.playback_ready_tts_generation, 11);
    assert(mosaico_voice_downlink_token_matches(downlink, 0, 11));
    atomic_store(&control.pending_tts_generation, 12);
    assert(!mosaico_voice_downlink_token_matches(downlink, 0, 11));
    atomic_store(&control.pending_tts_generation, 11);
    atomic_fetch_add(&control.rx_epoch, 1);
    assert(!mosaico_voice_downlink_token_matches(downlink, 0, 11));
    assert(mosaico_voice_downlink_stage_token(UINT32_MAX) != 0);
    mosaico_voice_downlink_discard(downlink);
    assert(mosaico_voice_downlink_outstanding(downlink) == 0);
    mosaico_voice_downlink_receive(downlink, payload, sizeof(payload), 6);
    atomic_store(&closing, true);
    mosaico_voice_downlink_receive(downlink, payload, sizeof(payload), 7);
    mosaico_voice_downlink_reject(downlink);
    mosaico_voice_downlink_get_stats(downlink, &stats);
    assert(stats.received_packets == 10 && stats.dropped_packets == 6);
    assert(stats.stale_packets == 4 && stats.queue_current == 0);
    atomic_store(&closing, false);
    mosaico_voice_downlink_receive(downlink, payload, sizeof(payload), 7);
    assert(mosaico_voice_downlink_outstanding(downlink) == 1);
    /* Resume only for stop: the real worker returns all queued slots, signals
     * its stopped semaphore and suspends before owner destruction. */
    run_worker = true;
    mosaico_voice_downlink_stop(downlink);
    assert(mosaico_voice_downlink_task(downlink)->parked);
    assert(mosaico_voice_downlink_outstanding(downlink) == 0);
    mosaico_voice_downlink_destroy(downlink);
    assert(allocations == 0);
}

int main(void)
{
    test_pcm();
    test_downlink();
    puts("voice PCM/downlink owner contracts passed");
    return 0;
}
