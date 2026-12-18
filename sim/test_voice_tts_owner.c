/* Real owner tests. RTOS fakes assert the lock/publication contract and inject
 * competing session changes at the actual mutex and queue boundaries. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "test_rtos.h"
#include "mosaico_voice_tts.h"

struct test_queue {
    unsigned depth;
    unsigned count;
    size_t item_size;
    unsigned char data[];
};

struct test_semaphore {
    bool held;
};

static unsigned allocations;
static int fail_allocation = -1;
static bool fail_take;
static bool fail_send;
static unsigned wire_depth;
static unsigned critical_depth;
static void (*on_take)(void);
static void (*on_send)(const mosaico_voice_tts_message_t *);
static _Atomic uint32_t audio_generation;
static _Atomic uint32_t transport_epoch;
static _Atomic uint32_t pending_generation;
static _Atomic bool lease_closing;
static portMUX_TYPE boundary_lock;
static bool blocked;
static bool check_publication;
static unsigned block_checks;
static unsigned commits;
static mosaico_voice_tts_t *owner;

static void *allocate(size_t size)
{
    if (fail_allocation == 0) return NULL;
    if (fail_allocation > 0) fail_allocation--;
    void *p = calloc(1, size);
    assert(p != NULL);
    allocations++;
    return p;
}

static void release(void *p)
{
    if (p == NULL) return;
    assert(allocations > 0);
    allocations--;
    free(p);
}

void *heap_caps_calloc(size_t n, size_t size, unsigned caps)
{
    assert(caps == ((allocations == 0 ? MALLOC_CAP_INTERNAL : MALLOC_CAP_SPIRAM) |
                    MALLOC_CAP_8BIT));
    return allocate(n * size);
}

void heap_caps_free(void *p) { release(p); }

QueueHandle_t xQueueCreateWithCaps(unsigned depth, size_t size, unsigned caps)
{
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(depth == MOSAICO_VOICE_TTS_QUEUE_DEPTH);
    struct test_queue *q = allocate(sizeof(*q) + depth * size);
    if (q != NULL) {
        q->depth = depth;
        q->item_size = size;
    }
    return q;
}

int xQueueSend(QueueHandle_t q, const void *item, TickType_t wait)
{
    assert(q != NULL && wire_depth == 1 && critical_depth == 0 && wait == 0);
    const mosaico_voice_tts_message_t *message = item;
    if (check_publication && message->started) {
        assert(atomic_load(&pending_generation) == message->generation);
        assert(message->start_pcm_seq == 1000u + message->generation);
        assert(message->guard_epoch == 2000u + message->generation);
    }
    if (on_send != NULL) on_send(message);
    if (fail_send) {
        fail_send = false;
        return 0;
    }
    if (q->count == q->depth) return 0;
    memcpy(q->data + q->item_size * q->count++, item, q->item_size);
    return pdTRUE;
}

int xQueueReceive(QueueHandle_t q, void *item, TickType_t wait)
{
    assert(q != NULL && critical_depth == 0 && wait == 0);
    if (q->count == 0) return 0;
    memcpy(item, q->data, q->item_size);
    q->count--;
    memmove(q->data, q->data + q->item_size, q->item_size * q->count);
    return pdTRUE;
}

int xQueueReset(QueueHandle_t q)
{
    assert(q != NULL && wire_depth == 1 && critical_depth == 0);
    q->count = 0;
    return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q)
{
    assert(q != NULL && wire_depth == 1);
    return q->count;
}

void vQueueDeleteWithCaps(QueueHandle_t q) { release(q); }

SemaphoreHandle_t xSemaphoreCreateMutexWithCaps(unsigned caps)
{
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return allocate(sizeof(struct test_semaphore));
}

int xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t wait)
{
    assert(semaphore != NULL && !semaphore->held);
    assert(critical_depth == 0 && wire_depth == 0);
    assert(wait == pdMS_TO_TICKS(10) || wait == portMAX_DELAY);
    if (fail_take) {
        fail_take = false;
        return 0;
    }
    semaphore->held = true;
    wire_depth++;
    if (on_take != NULL) {
        void (*hook)(void) = on_take;
        on_take = NULL;
        hook();
    }
    return pdTRUE;
}

int xSemaphoreGive(SemaphoreHandle_t semaphore)
{
    assert(semaphore != NULL && semaphore->held);
    assert(wire_depth == 1 && critical_depth == 0);
    wire_depth--;
    semaphore->held = false;
    return pdTRUE;
}

void vSemaphoreDeleteWithCaps(SemaphoreHandle_t semaphore)
{
    assert(!semaphore->held);
    release(semaphore);
}

void test_enter_critical(portMUX_TYPE *lock)
{
    assert(lock == &boundary_lock && critical_depth == 0 && wire_depth == 1);
    critical_depth++;
}

void test_exit_critical(portMUX_TYPE *lock)
{
    assert(lock == &boundary_lock && critical_depth == 1 && wire_depth == 1);
    critical_depth--;
}

static bool start_blocked(void *ctx, uint32_t generation)
{
    assert(ctx == &boundary_lock && generation == atomic_load(&audio_generation));
    assert(critical_depth == 1 && wire_depth == 1);
    block_checks++;
    return blocked;
}

static void start_committed(void *ctx, uint32_t generation,
        uint32_t *start_pcm_seq, uint32_t *guard_epoch)
{
    assert(ctx == &boundary_lock && critical_depth == 1 && wire_depth == 1);
    assert(atomic_load(mosaico_voice_tts_generation_sequence(owner)) == generation);
    *start_pcm_seq = 1000u + generation;
    *guard_epoch = 2000u + generation;
    commits++;
}

static mosaico_voice_tts_config_t config(void)
{
    return (mosaico_voice_tts_config_t) {
        .audio_generation = &audio_generation,
        .lease_closing = &lease_closing,
        .transport_epoch = &transport_epoch,
        .pending_generation = &pending_generation,
        .boundary_lock = &boundary_lock,
        .start_blocked_locked = start_blocked,
        .start_committed_locked = start_committed,
        .boundary_ctx = &boundary_lock,
    };
}

static void setup(void)
{
    assert(allocations == 0 && wire_depth == 0 && critical_depth == 0);
    audio_generation = 17;
    transport_epoch = 4;
    pending_generation = 0;
    lease_closing = false;
    fail_allocation = -1;
    fail_take = fail_send = blocked = false;
    on_take = NULL;
    on_send = NULL;
    block_checks = commits = 0;
    check_publication = true;
    mosaico_voice_tts_config_t cfg = config();
    assert(mosaico_voice_tts_create(&cfg, &owner) == ESP_OK);
}

static void teardown(void)
{
    mosaico_voice_tts_destroy(owner);
    owner = NULL;
    assert(allocations == 0 && wire_depth == 0 && critical_depth == 0);
}

static uint32_t start(void)
{
    mosaico_voice_tts_message_t message;
    bool protocol_blocked = true;
    assert(mosaico_voice_tts_start(owner, 17, 123, &message, &protocol_blocked));
    assert(!protocol_blocked && message.started && message.epoch == 4);
    assert(message.audio_generation == 17 && message.control_seq == 123);
    return message.generation;
}

static uint32_t stop(void)
{
    mosaico_voice_tts_message_t message;
    assert(mosaico_voice_tts_stop(owner, 17, 124, &message));
    assert(!message.started && message.control_seq == 124);
    return message.generation;
}

static void pop(bool started, uint32_t generation)
{
    mosaico_voice_tts_message_t message;
    assert(mosaico_voice_tts_pop(owner, &message));
    assert(message.started == started && message.generation == generation);
}

static void abandon(uint32_t generation)
{
    check_publication = false; /* Existing transitions are republished in place. */
    mosaico_voice_tts_abandon_generation(owner, generation);
    check_publication = true;
}

static void test_allocation_failures(void)
{
    mosaico_voice_tts_config_t cfg = config();
    assert(mosaico_voice_tts_create(&cfg, NULL) == ESP_ERR_INVALID_ARG);
    for (int failure = 0; failure < 4; failure++) {
        fail_allocation = failure;
        owner = (mosaico_voice_tts_t *)(uintptr_t)1;
        assert(mosaico_voice_tts_create(&cfg, &owner) == ESP_ERR_NO_MEM);
        assert(owner == NULL && allocations == 0);
    }
    assert(mosaico_voice_tts_create(NULL, &owner) == ESP_ERR_INVALID_ARG);
    cfg.pending_generation = NULL;
    assert(mosaico_voice_tts_create(&cfg, &owner) == ESP_ERR_INVALID_ARG);
    mosaico_voice_tts_destroy(NULL);
}

static void test_order_and_fences(void)
{
    setup();
    assert(mosaico_voice_tts_is_quiet(owner));
    uint32_t a = start(), b = start();
    assert(b == a + 1 && stop() == a && stop() == b);
    pop(true, a); pop(true, b); pop(false, a); pop(false, b);
    assert(mosaico_voice_tts_is_quiet(owner));
    bool quiet = false;
    assert(mosaico_voice_tts_begin_fence(owner, &quiet) && quiet);
    assert(wire_depth == 1);
    mosaico_voice_tts_end_fence(owner);
    fail_take = true;
    assert(!mosaico_voice_tts_is_quiet(owner));
    for (unsigned i = 0; i < 3 * MOSAICO_VOICE_TTS_QUEUE_DEPTH; i++) {
        a = start(); pop(true, a);
        assert(stop() == a); pop(false, a);
    }
    assert(mosaico_voice_tts_is_quiet(owner));
    teardown();
}

static void close_during_wait(void) { atomic_store(&lease_closing, true); }
static void replace_during_wait(void) { atomic_store(&audio_generation, 18); }
static void reject_during_wait(void) { blocked = true; }

static void test_stale_and_rejected_start(void)
{
    setup();
    mosaico_voice_tts_message_t message;
    bool protocol_blocked;
    assert(!mosaico_voice_tts_start(owner, 16, 1, &message, &protocol_blocked));
    on_take = close_during_wait;
    assert(!mosaico_voice_tts_start(owner, 17, 1, &message, &protocol_blocked));
    assert(!protocol_blocked);
    lease_closing = false;
    on_take = replace_during_wait;
    assert(!mosaico_voice_tts_start(owner, 17, 1, &message, &protocol_blocked));
    audio_generation = 17;
    on_take = reject_during_wait;
    assert(!mosaico_voice_tts_start(owner, 17, 1, &message, &protocol_blocked));
    assert(protocol_blocked && block_checks == 1 && commits == 0);
    assert(atomic_load(mosaico_voice_tts_generation_sequence(owner)) == 0);
    assert(atomic_load(&pending_generation) == 0);
    blocked = false;
    fail_take = true;
    assert(!mosaico_voice_tts_start(owner, 17, 1, &message, &protocol_blocked));
    assert(!protocol_blocked && mosaico_voice_tts_is_quiet(owner));
    assert(start() == 1);
    on_take = close_during_wait;
    assert(!mosaico_voice_tts_stop(owner, 17, 1, &message));
    lease_closing = false;
    assert(stop() == 1);
    teardown();
}

static void replace_pending_on_send(const mosaico_voice_tts_message_t *message)
{
    assert(message->started);
    atomic_store(&pending_generation, 99);
}

static void test_queue_failure_and_generation_publication(void)
{
    setup();
    mosaico_voice_tts_message_t message;
    bool protocol_blocked;
    fail_send = true;
    assert(!mosaico_voice_tts_start(owner, 17, 1, &message, &protocol_blocked));
    assert(message.generation == 1 && atomic_load(&pending_generation) == 0);
    assert(!mosaico_voice_tts_is_quiet(owner)); /* Unclosed wire identity survives. */
    mosaico_voice_tts_reset(owner);
    fail_send = true;
    on_send = replace_pending_on_send;
    assert(!mosaico_voice_tts_start(owner, 17, 1, &message, &protocol_blocked));
    assert(message.generation == 2 && atomic_load(&pending_generation) == 99);
    on_send = NULL;
    mosaico_voice_tts_reset(owner);
    for (unsigned i = 0; i < MOSAICO_VOICE_TTS_QUEUE_DEPTH; i++) (void)start();
    uint32_t full_generation = atomic_load(mosaico_voice_tts_generation_sequence(owner));
    assert(!mosaico_voice_tts_start(owner, 17, 1, &message, &protocol_blocked));
    assert(atomic_load(mosaico_voice_tts_generation_sequence(owner)) == full_generation);
    /* Failed STOP publication still consumes its wire edge, as before. */
    assert(!mosaico_voice_tts_stop(owner, 17, 1, &message));
    pop(true, 3);
    assert(stop() == 4);
    mosaico_voice_tts_note_overflow(owner);
    mosaico_voice_tts_note_overflow(owner);
    assert(mosaico_voice_tts_take_overflow(owner) == 2);
    assert(mosaico_voice_tts_take_overflow(owner) == 0);
    teardown();
}

static void test_ambiguous_stop_paths(void)
{
    setup();
    abandon(0); abandon(0); /* Repeated unknown abandonment reserves one STOP. */
    uint32_t a = start();
    assert(stop() == 0);
    pop(true, a); pop(false, 0);
    assert(!mosaico_voice_tts_is_quiet(owner));
    assert(stop() == a); pop(false, a);
    assert(mosaico_voice_tts_is_quiet(owner));
    abandon(0);
    a = start();
    assert(stop() == 0);
    uint32_t b = start();
    assert(stop() == b); /* New START discards the detached candidate. */
    pop(true, a); pop(false, 0); pop(true, b); pop(false, b);
    assert(mosaico_voice_tts_is_quiet(owner));
    teardown();
}

static void test_abandon_preserves_replacement_and_queue_order(void)
{
    setup();
    /* Move the ring head near its wrap before compaction. */
    for (unsigned i = 0; i < MOSAICO_VOICE_TTS_QUEUE_DEPTH - 1; i++) {
        uint32_t generation = start(); pop(true, generation);
        assert(stop() == generation); pop(false, generation);
    }
    uint32_t a = start(), b = start(), c = start();
    abandon(b);
    pop(true, a); pop(true, c);
    assert(stop() == 0); pop(false, 0);
    assert(stop() == a); pop(false, a);
    assert(stop() == c); pop(false, c);
    assert(mosaico_voice_tts_is_quiet(owner));
    a = start(); b = start();
    assert(stop() == a);
    abandon(a); /* Already-closed START does not reserve an ambiguous STOP. */
    pop(true, b);
    assert(stop() == b); pop(false, b);
    assert(mosaico_voice_tts_is_quiet(owner));
    a = start(); b = start();
    fail_send = true;
    abandon(a); /* The actual survivor-republication failure is accounted. */
    assert(mosaico_voice_tts_take_overflow(owner) == 1);
    teardown();
}

static void test_reset_retires_all_protocol_storage(void)
{
    setup();
    abandon(0);
    uint32_t a = start();
    assert(stop() == 0);
    mosaico_voice_tts_reset(owner);
    assert(mosaico_voice_tts_is_quiet(owner));
    assert(atomic_load(&pending_generation) == 0);
    assert(start() == a + 1);
    assert(stop() == a + 1);
    teardown();
}

int main(void)
{
    test_allocation_failures();
    test_order_and_fences();
    test_stale_and_rejected_start();
    test_queue_failure_and_generation_publication();
    test_ambiguous_stop_paths();
    test_abandon_preserves_replacement_and_queue_order();
    test_reset_retires_all_protocol_storage();
    puts("TTS owner: 7 production-C scenarios passed");
    return 0;
}
