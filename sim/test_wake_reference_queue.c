#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "mosaico_wake_reference_envelope.h"
#include "mosaico_wake_reference_queue.h"

#define FEED_SAMPLES 320u
#define FETCH_SAMPLES 512u

static mosaico_wake_reference_metadata_t metadata(
        uint32_t level,
        size_t sample_count,
        uint32_t playback_epoch,
        bool playback_active,
        uint32_t policy_epoch,
        bool policy_allowed,
        uint32_t capture_generation)
{
    return (mosaico_wake_reference_metadata_t) {
        .microphone_level = level * 2u + 1u,
        .reference_level = level,
        .echo_correlation_q15 = (uint16_t)level,
        .echo_correlation_lag_samples = (uint16_t)(level % 321u),
        .echo_correlation_compute_us = level + 100u,
        .playback_epoch = playback_epoch,
        .speech_barge_epoch = policy_epoch,
        .capture_reset_generation = capture_generation,
        .sample_count = sample_count,
        .playback_active = playback_active,
        .speech_barge_allowed = policy_allowed,
        .echo_correlation_valid = true,
    };
}

static void publish(mosaico_wake_reference_queue_t *queue,
                    mosaico_wake_reference_metadata_t value)
{
    mosaico_wake_reference_queue_token_t token = {0};
    assert(mosaico_wake_reference_queue_reserve(queue, &value, &token));
    assert(token.valid);
    mosaico_wake_reference_queue_commit(queue, &token, true);
    assert(!token.valid);
}

static mosaico_wake_reference_queue_t new_queue(void)
{
    mosaico_wake_reference_queue_t queue;
    assert(mosaico_wake_reference_queue_init(&queue, FETCH_SAMPLES, 1));
    return queue;
}

static mosaico_wake_reference_queue_status_t consume(
        mosaico_wake_reference_queue_t *queue,
        uint32_t reset_serial,
        uint32_t capture_generation,
        size_t sample_count,
        mosaico_wake_reference_metadata_t *result)
{
    return mosaico_wake_reference_queue_consume(
            queue, reset_serial, capture_generation, sample_count, result);
}

typedef struct {
    mosaico_wake_reference_queue_t *queue;
    mosaico_wake_reference_queue_token_t *token;
    unsigned calls;
    unsigned commit_on_call;
    unsigned reset_on_call;
    unsigned timeout_on_call;
    unsigned signals;
} pending_commit_fixture_t;

static bool wait_for_pending_feed(void *context)
{
    pending_commit_fixture_t *fixture = context;
    fixture->calls++;
    if (fixture->calls == fixture->reset_on_call) {
        mosaico_wake_reference_queue_producer_reset(fixture->queue, 2);
    }
    if (fixture->calls == fixture->commit_on_call) {
        mosaico_wake_reference_queue_commit(
                fixture->queue, fixture->token, true);
    }
    return fixture->calls != fixture->timeout_on_call;
}

static void record_pending_signal(void *context)
{
    pending_commit_fixture_t *fixture = context;
    fixture->signals++;
}

static void test_equal_feed_and_fetch_chunks(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    publish(&queue, metadata(1200, FEED_SAMPLES, 3, true, 7, true, 1));

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.reference_level == 1200);
    assert(result.microphone_level == 2401);
    assert(result.echo_correlation_valid);
    assert(result.echo_correlation_q15 == 1200);
    assert(result.echo_correlation_lag_samples == 237);
    assert(result.echo_correlation_compute_us == 1300);
    assert(result.sample_count == FEED_SAMPLES);
    assert(result.playback_epoch == 3);
    assert(result.speech_barge_epoch == 7);
    assert(result.playback_active);
    assert(result.speech_barge_allowed);
}

static void test_fetch_spans_and_splits_feed_chunks(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    publish(&queue, metadata(100, FEED_SAMPLES, 1, true, 1, true, 1));
    publish(&queue, metadata(200, FEED_SAMPLES, 1, true, 1, true, 1));

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, FETCH_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.reference_level ==
           (100u * FEED_SAMPLES + 200u * (FETCH_SAMPLES - FEED_SAMPLES)) /
                   FETCH_SAMPLES);
    assert(result.microphone_level ==
           (201u * FEED_SAMPLES + 401u * (FETCH_SAMPLES - FEED_SAMPLES)) /
                   FETCH_SAMPLES);
    assert(!result.echo_correlation_valid);
    assert(consume(&queue, serial, 1,
                   2u * FEED_SAMPLES - FETCH_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.reference_level == 200);
    assert(result.microphone_level == 401);
    assert(!result.echo_correlation_valid);

    publish(&queue, metadata(300, FETCH_SAMPLES, 1, true, 1, true, 1));
    assert(consume(&queue, serial, 1, 160, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(consume(&queue, serial, 1, 160, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(consume(&queue, serial, 1, 192, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.reference_level == 300);
    assert(result.microphone_level == 601);
    assert(!result.echo_correlation_valid);
}

static void test_correlation_spans_fail_closed_and_take_maximum(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    const size_t half_fetch = FETCH_SAMPLES / 2u;
    mosaico_wake_reference_metadata_t first =
            metadata(100, half_fetch, 1, true, 1, true, 1);
    first.echo_correlation_q15 = 24000;
    first.echo_correlation_lag_samples = 80;
    first.echo_correlation_compute_us = 500;
    mosaico_wake_reference_metadata_t second =
            metadata(200, half_fetch, 1, true, 1, true, 1);
    second.echo_correlation_q15 = 12000;
    second.echo_correlation_lag_samples = 40;
    second.echo_correlation_compute_us = 800;
    publish(&queue, first);
    publish(&queue, second);

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, FETCH_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.echo_correlation_valid);
    assert(result.echo_correlation_q15 == 24000);
    assert(result.echo_correlation_lag_samples == 80);
    assert(result.echo_correlation_compute_us == 800);

    queue = new_queue();
    first.echo_correlation_valid = false;
    publish(&queue, first);
    publish(&queue, second);
    assert(consume(&queue,
                   mosaico_wake_reference_queue_reset_serial(&queue),
                   1, FETCH_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(!result.echo_correlation_valid);
}

static void test_policy_boundary_is_consumed_but_never_qualified(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    mosaico_wake_reference_envelope_t envelope = {0};
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    publish(&queue, metadata(12000, FEED_SAMPLES, 5, true, 10, false, 1));
    publish(&queue, metadata(1024, FEED_SAMPLES, 5, true, 11, true, 1));

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, FETCH_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_DISCONTINUITY);
    assert(!result.speech_barge_allowed);
    assert(result.speech_barge_epoch == 10);
    mosaico_wake_reference_envelope_reset(&envelope);

    assert(consume(&queue, serial, 1,
                   2u * FEED_SAMPLES - FETCH_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.reference_level == 1024);
    assert(result.speech_barge_allowed);
    assert(result.speech_barge_epoch == 11);
    assert(mosaico_wake_reference_envelope_process(
            &envelope, result.reference_level, result.sample_count) == 1024);
}

static void test_pending_commit_records_and_repays_sample_debt(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    const mosaico_wake_reference_metadata_t first =
            metadata(1000, FEED_SAMPLES, 1, true, 1, true, 1);
    mosaico_wake_reference_queue_token_t token = {0};
    assert(mosaico_wake_reference_queue_reserve(&queue, &first, &token));

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_NOT_READY);
    assert(queue.consumer_debt_samples == FEED_SAMPLES);

    mosaico_wake_reference_queue_commit(&queue, &token, true);
    publish(&queue, metadata(1100, FEED_SAMPLES, 1, true, 1, true, 1));
    assert(consume(&queue, serial, 1, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_DISCONTINUITY);
    assert(queue.consumer_debt_samples == 0);
    assert(result.reference_level == 1100);

    publish(&queue, metadata(1200, FEED_SAMPLES, 1, true, 1, true, 1));
    assert(consume(&queue, serial, 1, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.reference_level == 1200);
}

static void test_bounded_pending_wait_observes_feed_commit(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    const mosaico_wake_reference_metadata_t value =
            metadata(1400, FEED_SAMPLES, 3, true, 4, true, 1);
    mosaico_wake_reference_queue_token_t token = {0};
    assert(mosaico_wake_reference_queue_reserve(&queue, &value, &token));
    pending_commit_fixture_t fixture = {
        .queue = &queue,
        .token = &token,
        .commit_on_call = 1,
    };
    mosaico_wake_reference_queue_set_pending_sync(
            &queue, wait_for_pending_feed, record_pending_signal, &fixture);

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(fixture.calls == 1);
    assert(fixture.signals == 1);
    assert(!token.valid);
    assert(queue.consumer_debt_samples == 0);
    assert(result.reference_level == 1400);
}

static void test_second_pending_wait_observes_feed_commit(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    const mosaico_wake_reference_metadata_t value =
            metadata(1500, FEED_SAMPLES, 3, true, 4, true, 1);
    mosaico_wake_reference_queue_token_t token = {0};
    assert(mosaico_wake_reference_queue_reserve(&queue, &value, &token));
    pending_commit_fixture_t fixture = {
        .queue = &queue,
        .token = &token,
        .commit_on_call = 2,
    };
    mosaico_wake_reference_queue_set_pending_sync(
            &queue, wait_for_pending_feed, record_pending_signal, &fixture);

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(fixture.calls == 2);
    assert(fixture.signals == 1);
    assert(!token.valid);
    assert(queue.consumer_debt_samples == 0);
    assert(result.reference_level == 1500);
}

static void test_pending_after_all_waits_records_debt(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    const mosaico_wake_reference_metadata_t value =
            metadata(1600, FEED_SAMPLES, 3, true, 4, true, 1);
    mosaico_wake_reference_queue_token_t token = {0};
    assert(mosaico_wake_reference_queue_reserve(&queue, &value, &token));
    pending_commit_fixture_t fixture = {
        .queue = &queue,
        .token = &token,
        .commit_on_call = UINT_MAX,
        .timeout_on_call = 1,
    };
    mosaico_wake_reference_queue_set_pending_sync(
            &queue, wait_for_pending_feed, record_pending_signal, &fixture);

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_NOT_READY);
    assert(fixture.calls == 1);
    assert(fixture.signals == 0);
    assert(token.valid);
    assert(queue.consumer_debt_samples == FEED_SAMPLES);
}

static void test_new_debt_cap_failure_returns_invalidated(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    mosaico_wake_reference_metadata_t result;

    assert(consume(&queue, serial, 1, queue.maximum_debt_samples + 1u,
                   &result) == MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED);
    assert(queue.consumer_debt_samples == 0);
    assert(!atomic_load_explicit(&queue.stream_valid, memory_order_acquire));
}

static void test_existing_debt_cap_failure_returns_invalidated(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    mosaico_wake_reference_metadata_t result;

    queue.consumer_debt_samples = queue.maximum_debt_samples;
    assert(consume(&queue, serial, 1, 1, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED);
    assert(queue.consumer_debt_samples == queue.maximum_debt_samples);
    assert(!atomic_load_explicit(&queue.stream_valid, memory_order_acquire));
}

static void test_reset_during_pending_wait_returns_stale_without_debt(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    const mosaico_wake_reference_metadata_t value =
            metadata(1700, FEED_SAMPLES, 3, true, 4, true, 1);
    mosaico_wake_reference_queue_token_t token = {0};
    assert(mosaico_wake_reference_queue_reserve(&queue, &value, &token));
    pending_commit_fixture_t fixture = {
        .queue = &queue,
        .token = &token,
        .commit_on_call = UINT_MAX,
        .reset_on_call = 1,
    };
    mosaico_wake_reference_queue_set_pending_sync(
            &queue, wait_for_pending_feed, record_pending_signal, &fixture);

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 2, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_STALE_FETCH);
    assert(fixture.calls == 1);
    assert(fixture.signals == 1);
    assert(token.valid);
    assert(queue.consumer_debt_samples == 0);
}

static void test_failed_feed_invalidates_until_successful_reset(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    const mosaico_wake_reference_metadata_t failed =
            metadata(900, FEED_SAMPLES, 1, true, 1, true, 1);
    mosaico_wake_reference_queue_token_t token = {0};
    assert(mosaico_wake_reference_queue_reserve(&queue, &failed, &token));
    mosaico_wake_reference_queue_commit(&queue, &token, false);
    publish(&queue, metadata(1000, FEED_SAMPLES, 1, true, 1, true, 1));

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED);

    mosaico_wake_reference_queue_producer_reset(&queue, 2);
    serial = mosaico_wake_reference_queue_reset_serial(&queue);
    publish(&queue, metadata(1100, FEED_SAMPLES, 2, true, 2, true, 2));
    assert(consume(&queue, serial, 2, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.capture_reset_generation == 2);
    assert(result.reference_level == 1100);
}

static void test_reset_discards_partial_old_slot_without_oob(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    uint32_t serial = mosaico_wake_reference_queue_reset_serial(&queue);
    publish(&queue, metadata(9000, FETCH_SAMPLES, 1, true, 1, true, 1));

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, serial, 1, 160, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(queue.consumer_offset == 160);

    mosaico_wake_reference_queue_producer_reset(&queue, 2);
    serial = mosaico_wake_reference_queue_reset_serial(&queue);
    publish(&queue, metadata(1000, FEED_SAMPLES, 2, true, 2, true, 2));
    assert(consume(&queue, serial, 2, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.reference_level == 1000);
    assert(queue.consumer_offset == 0);
}

static void test_stale_fetch_and_full_queue_fail_closed(void)
{
    mosaico_wake_reference_queue_t queue = new_queue();
    const uint32_t stale_serial =
            mosaico_wake_reference_queue_reset_serial(&queue);
    mosaico_wake_reference_queue_producer_reset(&queue, 2);
    publish(&queue, metadata(1000, FEED_SAMPLES, 2, true, 2, true, 2));

    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue, stale_serial, 2, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_STALE_FETCH);
    assert(consume(&queue,
                   mosaico_wake_reference_queue_reset_serial(&queue),
                   2, FEED_SAMPLES, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_OK);
    assert(result.capture_reset_generation == 2);
    assert(result.reference_level == 1000);

    queue = new_queue();
    for (size_t index = 0;
            index < MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY; index++) {
        publish(&queue, metadata((uint32_t)index + 1u, 1,
                                 1, true, 1, true, 1));
    }
    mosaico_wake_reference_queue_token_t token = {0};
    const mosaico_wake_reference_metadata_t extra =
            metadata(1000, 1, 1, true, 1, true, 1);
    assert(!mosaico_wake_reference_queue_reserve(&queue, &extra, &token));
    assert(!token.valid);
    assert(consume(&queue,
                   mosaico_wake_reference_queue_reset_serial(&queue),
                   1, 1, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED);
}

static void test_invalid_arguments_and_status_names(void)
{
    mosaico_wake_reference_queue_t queue;
    assert(!mosaico_wake_reference_queue_init(NULL, 1, 1));
    assert(!mosaico_wake_reference_queue_init(&queue, 0, 1));
    assert(!mosaico_wake_reference_queue_init(
            &queue, SIZE_MAX / MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY + 1u, 1));
    queue = new_queue();
    mosaico_wake_reference_metadata_t result;
    assert(consume(&queue,
                   mosaico_wake_reference_queue_reset_serial(&queue),
                   1, 0, &result) ==
           MOSAICO_WAKE_REFERENCE_QUEUE_INVALID_ARGUMENT);
    assert(mosaico_wake_reference_queue_reset_serial(NULL) == 0);
    assert(mosaico_wake_reference_queue_status_name(
            MOSAICO_WAKE_REFERENCE_QUEUE_NOT_READY) != NULL);
    assert(mosaico_wake_reference_queue_status_name(
            (mosaico_wake_reference_queue_status_t)UINT_MAX) != NULL);
}

int main(void)
{
    test_equal_feed_and_fetch_chunks();
    test_fetch_spans_and_splits_feed_chunks();
    test_correlation_spans_fail_closed_and_take_maximum();
    test_policy_boundary_is_consumed_but_never_qualified();
    test_pending_commit_records_and_repays_sample_debt();
    test_bounded_pending_wait_observes_feed_commit();
    test_second_pending_wait_observes_feed_commit();
    test_pending_after_all_waits_records_debt();
    test_new_debt_cap_failure_returns_invalidated();
    test_existing_debt_cap_failure_returns_invalidated();
    test_reset_during_pending_wait_returns_stale_without_debt();
    test_failed_feed_invalidates_until_successful_reset();
    test_reset_discards_partial_old_slot_without_oob();
    test_stale_fetch_and_full_queue_fail_closed();
    test_invalid_arguments_and_status_names();
    puts("wake reference queue tests passed");
    return 0;
}
