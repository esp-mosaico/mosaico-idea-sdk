/* Exercise the real event mailbox owner, including publications immediately
 * before lock acquisition and after a consumed snapshot has been released. */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "test_events_fake.h"
#include "mosaico_voice_events.h"

#define CONNECTED MOSAICO_VOICE_TRANSPORT_EVENT_CONNECTED
#define DISCONNECTED MOSAICO_VOICE_TRANSPORT_EVENT_DISCONNECTED
#define NO_TRANSPORT MOSAICO_VOICE_TRANSPORT_EVENT_NONE
#define OPENED MOSAICO_VOICE_AUDIO_EVENT_OPENED
#define CLOSED MOSAICO_VOICE_AUDIO_EVENT_CLOSED
#define NO_AUDIO MOSAICO_VOICE_AUDIO_EVENT_NONE

static pthread_mutex_t native_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local unsigned lock_depth;
static _Thread_local void (*before_lock_hook)(mosaico_voice_events_t *);
static _Thread_local void (*after_unlock_hook)(mosaico_voice_events_t *);
static _Thread_local mosaico_voice_events_t *hook_events;
static int allocations;
static bool fail_allocation;

void *heap_caps_calloc(size_t count, size_t size, unsigned caps)
{
    assert(lock_depth == 0);
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (fail_allocation) return NULL;
    void *pointer = calloc(count, size);
    if (pointer != NULL) allocations++;
    return pointer;
}

void heap_caps_free(void *pointer)
{
    assert(lock_depth == 0);
    if (pointer != NULL) { allocations--; free(pointer); }
}

void test_lock(void *arg)
{
    assert(arg != NULL && lock_depth == 0);
    if (before_lock_hook != NULL) {
        void (*hook)(mosaico_voice_events_t *) = before_lock_hook;
        before_lock_hook = NULL;
        hook(hook_events);
    }
    assert(pthread_mutex_lock(&native_lock) == 0);
    lock_depth = 1;
}

void test_unlock(void *arg)
{
    assert(arg != NULL && lock_depth == 1);
    lock_depth = 0;
    assert(pthread_mutex_unlock(&native_lock) == 0);
    if (after_unlock_hook != NULL) {
        void (*hook)(mosaico_voice_events_t *) = after_unlock_hook;
        after_unlock_hook = NULL;
        hook(hook_events);
    }
}

static mosaico_voice_events_t *create_events(void)
{
    mosaico_voice_events_t *events = NULL;
    assert(mosaico_voice_events_create(&events) == ESP_OK);
    assert(events != NULL);
    return events;
}

static void expect_empty(mosaico_voice_events_t *events)
{
    mosaico_voice_events_transport_t transport =
            mosaico_voice_events_take_transport(events);
    mosaico_voice_events_goodbye_t goodbye = {99, 99};
    assert(!transport.disconnected && transport.event == NO_TRANSPORT);
    assert(!mosaico_voice_events_disconnect_pending(events));
    assert(mosaico_voice_events_take_audio(events, true) == NO_AUDIO);
    assert(!mosaico_voice_events_take_goodbye(events, true, 1, &goodbye));
    assert(goodbye.epoch == 0 && goodbye.audio_generation == 0);
}

static void test_allocation_and_empty_lifetime(void)
{
    assert(mosaico_voice_events_create(NULL) == ESP_ERR_INVALID_ARG);
    mosaico_voice_events_t *events = (mosaico_voice_events_t *)1;
    fail_allocation = true;
    assert(mosaico_voice_events_create(&events) == ESP_ERR_NO_MEM);
    assert(events == NULL && allocations == 0);
    fail_allocation = false;
    events = create_events();
    assert(mosaico_voice_events_epoch(events) == 0);
    assert(atomic_load(mosaico_voice_events_epoch_sequence(events)) == 0);
    expect_empty(events);
    mosaico_voice_events_publish_transport(events, NO_TRANSPORT);
    mosaico_voice_events_publish_transport(events, (mosaico_voice_transport_event_t)99);
    mosaico_voice_events_publish_audio(events, NO_AUDIO);
    mosaico_voice_events_publish_audio(events, (mosaico_voice_audio_event_t)99);
    expect_empty(events);
    mosaico_voice_events_destroy(events);
    mosaico_voice_events_destroy(NULL);
    assert(allocations == 0);
}

static void test_disconnect_survives_reconnect_coalescing(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_publish_transport(events, CONNECTED);
    assert(mosaico_voice_events_epoch(events) == 0);
    assert(!mosaico_voice_events_disconnect_pending(events));
    mosaico_voice_events_publish_transport(events, DISCONNECTED);
    mosaico_voice_events_publish_transport(events, CONNECTED);
    mosaico_voice_events_publish_transport(events, DISCONNECTED);
    mosaico_voice_events_publish_transport(events, CONNECTED);
    assert(mosaico_voice_events_disconnect_pending(events));
    assert(mosaico_voice_events_disconnect_pending(events));
    mosaico_voice_events_transport_t snapshot = mosaico_voice_events_take_transport(events);
    assert(snapshot.disconnected && snapshot.event == CONNECTED && snapshot.epoch == 2);
    expect_empty(events);
    mosaico_voice_events_destroy(events);
}

static void publish_reconnect(mosaico_voice_events_t *events)
{
    mosaico_voice_events_publish_transport(events, DISCONNECTED);
    mosaico_voice_events_publish_transport(events, CONNECTED);
}

static void test_transport_tuple_is_read_after_lock_acquisition(void)
{
    mosaico_voice_events_t *events = create_events();
    hook_events = events;
    before_lock_hook = publish_reconnect;
    mosaico_voice_events_transport_t snapshot = mosaico_voice_events_take_transport(events);
    assert(snapshot.disconnected && snapshot.event == CONNECTED && snapshot.epoch == 1);
    expect_empty(events);
    mosaico_voice_events_destroy(events);
}

static void test_new_transport_after_take_remains_pending(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_publish_transport(events, CONNECTED);
    hook_events = events;
    after_unlock_hook = publish_reconnect;
    mosaico_voice_events_transport_t snapshot = mosaico_voice_events_take_transport(events);
    assert(!snapshot.disconnected && snapshot.event == CONNECTED && snapshot.epoch == 0);
    assert(mosaico_voice_events_disconnect_pending(events));
    snapshot = mosaico_voice_events_take_transport(events);
    assert(snapshot.disconnected && snapshot.event == CONNECTED && snapshot.epoch == 1);
    expect_empty(events);
    mosaico_voice_events_destroy(events);
}

static void test_disconnect_probe_never_consumes(void)
{
    mosaico_voice_events_t *events = create_events();
    hook_events = events;
    before_lock_hook = publish_reconnect;
    assert(mosaico_voice_events_disconnect_pending(events));
    assert(mosaico_voice_events_disconnect_pending(events));
    mosaico_voice_events_transport_t snapshot = mosaico_voice_events_take_transport(events);
    assert(snapshot.disconnected && snapshot.event == CONNECTED);
    assert(!mosaico_voice_events_disconnect_pending(events));
    mosaico_voice_events_destroy(events);
}

static void test_blocked_terminal_handler_rejects_old_connected_snapshot(void)
{
    mosaico_voice_events_t *events = create_events();
    publish_reconnect(events);
    mosaico_voice_events_transport_t old = mosaico_voice_events_take_transport(events);
    assert(old.disconnected && old.event == CONNECTED);
    assert(mosaico_voice_events_transport_current(events, &old));
    /* The owner is handling the sticky disconnect and its status callback
     * blocks. A second disconnect must veto that earlier CONNECTED/READY. */
    mosaico_voice_events_publish_transport(events, DISCONNECTED);
    assert(!mosaico_voice_events_transport_current(events, &old));
    assert(mosaico_voice_events_disconnect_pending(events));
    mosaico_voice_events_transport_t fresh = mosaico_voice_events_take_transport(events);
    assert(fresh.disconnected && fresh.event == DISCONNECTED && fresh.epoch == old.epoch + 1u);
    assert(mosaico_voice_events_transport_current(events, &fresh));
    assert(!mosaico_voice_events_transport_current(events, NULL));
    mosaico_voice_events_advance_epoch(events);
    assert(!mosaico_voice_events_transport_current(events, &fresh));
    expect_empty(events);
    /* Even CONNECTED -> CONNECTED is a new serial in the same epoch. */
    mosaico_voice_events_publish_transport(events, CONNECTED);
    fresh = mosaico_voice_events_take_transport(events);
    mosaico_voice_events_publish_transport(events, CONNECTED);
    assert(!mosaico_voice_events_transport_current(events, &fresh));
    assert(mosaico_voice_events_take_transport(events).event == CONNECTED);
    mosaico_voice_events_destroy(events);
}

static void test_local_epoch_does_not_fabricate_sdk_events(void)
{
    mosaico_voice_events_t *events = create_events();
    const _Atomic uint32_t *borrowed = mosaico_voice_events_epoch_sequence(events);
    mosaico_voice_events_advance_epoch(events);
    assert(atomic_load(borrowed) == 1);
    expect_empty(events);
    mosaico_voice_events_publish_transport(events, DISCONNECTED);
    assert(atomic_load(borrowed) == 2);
    mosaico_voice_events_transport_t snapshot = mosaico_voice_events_take_transport(events);
    assert(snapshot.disconnected && snapshot.event == DISCONNECTED && snapshot.epoch == 2);
    mosaico_voice_events_advance_epoch(events);
    assert(borrowed == mosaico_voice_events_epoch_sequence(events));
    expect_empty(events);
    mosaico_voice_events_destroy(events);
}

static void test_audio_epoch_and_disabled_consumption(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_publish_audio(events, OPENED);
    mosaico_voice_events_advance_epoch(events);
    assert(mosaico_voice_events_take_audio(events, true) == NO_AUDIO);
    mosaico_voice_events_publish_audio(events, CLOSED);
    assert(mosaico_voice_events_take_audio(events, false) == NO_AUDIO);
    assert(mosaico_voice_events_take_audio(events, true) == NO_AUDIO);
    mosaico_voice_events_publish_audio(events, OPENED);
    mosaico_voice_events_publish_audio(events, CLOSED);
    assert(mosaico_voice_events_take_audio(events, true) == CLOSED);
    assert(mosaico_voice_events_take_audio(events, true) == NO_AUDIO);
    mosaico_voice_events_destroy(events);
}

static void test_transport_take_does_not_observe_other_mailboxes(void)
{
    mosaico_voice_events_t *events = create_events();
    publish_reconnect(events);
    mosaico_voice_events_publish_audio(events, OPENED);
    mosaico_voice_events_publish_goodbye(events, 41);
    mosaico_voice_events_transport_t snapshot = mosaico_voice_events_take_transport(events);
    assert(snapshot.disconnected && snapshot.event == CONNECTED);
    assert(mosaico_voice_events_take_audio(events, true) == OPENED);
    mosaico_voice_events_goodbye_t goodbye;
    assert(mosaico_voice_events_take_goodbye(events, true, 41, &goodbye));
    assert(goodbye.audio_generation == 41 && goodbye.epoch == 1);
    expect_empty(events);
    mosaico_voice_events_destroy(events);
}

static void publish_closed(mosaico_voice_events_t *events)
{
    mosaico_voice_events_publish_audio(events, CLOSED);
}

static void test_audio_tuple_is_read_after_lock_acquisition(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_publish_audio(events, OPENED);
    hook_events = events;
    before_lock_hook = publish_closed;
    assert(mosaico_voice_events_take_audio(events, true) == CLOSED);
    assert(mosaico_voice_events_take_audio(events, true) == NO_AUDIO);
    mosaico_voice_events_publish_audio(events, OPENED);
    before_lock_hook = mosaico_voice_events_advance_epoch;
    assert(mosaico_voice_events_take_audio(events, true) == NO_AUDIO);
    mosaico_voice_events_destroy(events);
}

static void test_goodbye_exact_generation_and_zero_fences(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_goodbye_t goodbye;
    mosaico_voice_events_publish_goodbye(events, 41);
    assert(!mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    assert(!mosaico_voice_events_take_goodbye(events, true, 41, &goodbye));
    mosaico_voice_events_publish_goodbye(events, 0);
    assert(!mosaico_voice_events_take_goodbye(events, true, 0, &goodbye));
    mosaico_voice_events_publish_goodbye(events, 41);
    assert(!mosaico_voice_events_take_goodbye(events, false, 41, &goodbye));
    assert(!mosaico_voice_events_take_goodbye(events, true, 41, &goodbye));
    mosaico_voice_events_publish_goodbye(events, 42);
    assert(!mosaico_voice_events_take_goodbye(events, true, 42, NULL));
    assert(mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    assert(goodbye.audio_generation == 42 && goodbye.epoch == 0);
    assert(!mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    assert(goodbye.audio_generation == 0 && goodbye.epoch == 0);
    mosaico_voice_events_destroy(events);
}

static void test_goodbye_transport_epoch_fence(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_goodbye_t goodbye;
    mosaico_voice_events_publish_goodbye(events, 41);
    publish_reconnect(events);
    assert(!mosaico_voice_events_take_goodbye(events, true, 41, &goodbye));
    mosaico_voice_events_publish_goodbye(events, 42);
    assert(mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    assert(goodbye.epoch == 1 && goodbye.audio_generation == 42);
    mosaico_voice_events_publish_goodbye(events, 42);
    hook_events = events;
    before_lock_hook = mosaico_voice_events_advance_epoch;
    assert(!mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    mosaico_voice_events_destroy(events);
}

static void publish_goodbye_42(mosaico_voice_events_t *events)
{
    mosaico_voice_events_publish_goodbye(events, 42);
}

static void test_goodbye_tuple_is_read_after_lock_acquisition(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_goodbye_t goodbye;
    mosaico_voice_events_publish_goodbye(events, 41);
    hook_events = events;
    before_lock_hook = publish_goodbye_42;
    assert(mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    assert(goodbye.audio_generation == 42 && goodbye.epoch == 0);
    assert(!mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    mosaico_voice_events_destroy(events);
}

static void test_close_discards_only_delivered_goodbye(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_goodbye_t goodbye;
    mosaico_voice_events_publish_transport(events, CONNECTED);
    mosaico_voice_events_publish_audio(events, CLOSED);
    mosaico_voice_events_publish_goodbye(events, 41);
    mosaico_voice_events_discard_goodbye(events);
    assert(!mosaico_voice_events_take_goodbye(events, true, 41, &goodbye));
    assert(mosaico_voice_events_take_transport(events).event == CONNECTED);
    assert(mosaico_voice_events_take_audio(events, true) == CLOSED);
    /* The old close can leave esp_event deliveries queued. A new open has
     * another exact audio generation, even if the transport is unchanged. */
    mosaico_voice_events_publish_goodbye(events, 41);
    assert(!mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    mosaico_voice_events_publish_goodbye(events, 42);
    assert(mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    mosaico_voice_events_destroy(events);
}

static void test_close_discard_is_a_single_locked_boundary(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_goodbye_t goodbye;
    hook_events = events;
    before_lock_hook = publish_goodbye_42;
    mosaico_voice_events_discard_goodbye(events);
    assert(!mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    after_unlock_hook = publish_goodbye_42;
    mosaico_voice_events_discard_goodbye(events);
    assert(mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    mosaico_voice_events_destroy(events);
}

static void test_new_goodbye_after_take_remains_pending(void)
{
    mosaico_voice_events_t *events = create_events();
    mosaico_voice_events_goodbye_t goodbye;
    mosaico_voice_events_publish_goodbye(events, 41);
    hook_events = events;
    after_unlock_hook = publish_goodbye_42;
    assert(mosaico_voice_events_take_goodbye(events, true, 41, &goodbye));
    assert(goodbye.audio_generation == 41);
    assert(mosaico_voice_events_take_goodbye(events, true, 42, &goodbye));
    assert(goodbye.audio_generation == 42);
    expect_empty(events);
    mosaico_voice_events_destroy(events);
}

typedef struct {
    mosaico_voice_events_t *events;
    _Atomic bool done;
} concurrent_t;

#define STRESS_EPOCHS 100000u

static void *publish_concurrently(void *arg)
{
    concurrent_t *run = arg;
    for (uint32_t epoch = 1; epoch <= STRESS_EPOCHS; epoch++) {
        publish_reconnect(run->events);
        mosaico_voice_events_publish_audio(run->events, OPENED);
        /* Only this thread advances epoch, so the copied generation and
         * epoch must agree whenever a consumer accepts this identity. */
        mosaico_voice_events_publish_goodbye(run->events, epoch);
        if ((epoch & 127u) == 0) sched_yield();
    }
    atomic_store_explicit(&run->done, true, memory_order_release);
    return NULL;
}

static void test_concurrent_publication_and_consumption(void)
{
    concurrent_t run = {.events = create_events()};
    pthread_t producer;
    assert(pthread_create(&producer, NULL, publish_concurrently, &run) == 0);
    uint32_t observed_epoch = 0;
    do {
        mosaico_voice_events_transport_t snapshot =
                mosaico_voice_events_take_transport(run.events);
        assert(snapshot.epoch >= observed_epoch);
        assert(snapshot.disconnected == (snapshot.epoch != observed_epoch));
        if (snapshot.disconnected) assert(snapshot.event != NO_TRANSPORT);
        observed_epoch = snapshot.epoch;
        mosaico_voice_audio_event_t audio = mosaico_voice_events_take_audio(run.events, true);
        assert(audio == OPENED || audio == NO_AUDIO);
        uint32_t epoch = mosaico_voice_events_epoch(run.events);
        mosaico_voice_events_goodbye_t goodbye;
        if (mosaico_voice_events_take_goodbye(run.events, true, epoch, &goodbye)) {
            assert(goodbye.epoch == epoch && goodbye.audio_generation == epoch);
        }
    } while (!atomic_load_explicit(&run.done, memory_order_acquire));
    assert(pthread_join(producer, NULL) == 0);
    mosaico_voice_events_transport_t final = mosaico_voice_events_take_transport(run.events);
    assert(final.epoch == STRESS_EPOCHS);
    assert(final.disconnected == (final.epoch != observed_epoch));
    mosaico_voice_events_take_audio(run.events, true);
    mosaico_voice_events_goodbye_t goodbye;
    mosaico_voice_events_take_goodbye(run.events, true, STRESS_EPOCHS, &goodbye);
    expect_empty(run.events);
    mosaico_voice_events_destroy(run.events);
}

int main(void)
{
    test_allocation_and_empty_lifetime();
    test_disconnect_survives_reconnect_coalescing();
    test_transport_tuple_is_read_after_lock_acquisition();
    test_new_transport_after_take_remains_pending();
    test_disconnect_probe_never_consumes();
    test_blocked_terminal_handler_rejects_old_connected_snapshot();
    test_local_epoch_does_not_fabricate_sdk_events();
    test_audio_epoch_and_disabled_consumption();
    test_transport_take_does_not_observe_other_mailboxes();
    test_audio_tuple_is_read_after_lock_acquisition();
    test_goodbye_exact_generation_and_zero_fences();
    test_goodbye_transport_epoch_fence();
    test_goodbye_tuple_is_read_after_lock_acquisition();
    test_close_discards_only_delivered_goodbye();
    test_close_discard_is_a_single_locked_boundary();
    test_new_goodbye_after_take_remains_pending();
    test_concurrent_publication_and_consumption();
    assert(allocations == 0 && lock_depth == 0);
    puts("17 production event-owner scenarios passed");
    return 0;
}
