#include "mosaico_wake_reference_queue.h"

#include <limits.h>
#include <string.h>

enum {
    REFERENCE_SLOT_PENDING = 1,
    REFERENCE_SLOT_COMMITTED,
    REFERENCE_SLOT_SKIPPED,
};

typedef struct {
    bool have_metadata;
    bool boundary;
    uint64_t weighted_microphone_sum;
    uint64_t weighted_reference_sum;
    uint16_t maximum_echo_correlation_q15;
    uint16_t maximum_echo_correlation_lag_samples;
    bool echo_correlation_valid;
    size_t consumed_samples;
    mosaico_wake_reference_metadata_t metadata;
} reference_accumulator_t;

static bool add_size_checked(size_t left, size_t right, size_t *sum)
{
    if (sum == NULL || right > SIZE_MAX - left) return false;
    *sum = left + right;
    return true;
}

static bool metadata_matches(
        const mosaico_wake_reference_metadata_t *left,
        const mosaico_wake_reference_metadata_t *right)
{
    return left->playback_epoch == right->playback_epoch &&
            left->speech_barge_epoch == right->speech_barge_epoch &&
            left->capture_reset_generation ==
                    right->capture_reset_generation &&
            left->playback_active == right->playback_active &&
            left->speech_barge_allowed == right->speech_barge_allowed;
}

static bool accumulate_reference(
        reference_accumulator_t *accumulator,
        const mosaico_wake_reference_metadata_t *metadata,
        size_t sample_count,
        bool correlation_interval_exact)
{
    if (!accumulator->have_metadata) {
        accumulator->metadata = *metadata;
        accumulator->have_metadata = true;
        accumulator->echo_correlation_valid =
                metadata->echo_correlation_valid;
        if (metadata->echo_correlation_valid) {
            accumulator->maximum_echo_correlation_q15 =
                    metadata->echo_correlation_q15;
            accumulator->maximum_echo_correlation_lag_samples =
                    metadata->echo_correlation_lag_samples;
        }
    } else if (!metadata_matches(&accumulator->metadata, metadata)) {
        accumulator->boundary = true;
    }
    if (metadata->echo_correlation_compute_us >
            accumulator->metadata.echo_correlation_compute_us) {
        accumulator->metadata.echo_correlation_compute_us =
                metadata->echo_correlation_compute_us;
    }

    if (!metadata->echo_correlation_valid || !correlation_interval_exact) {
        accumulator->echo_correlation_valid = false;
    } else if (metadata->echo_correlation_q15 >
            accumulator->maximum_echo_correlation_q15) {
        accumulator->maximum_echo_correlation_q15 =
                metadata->echo_correlation_q15;
        accumulator->maximum_echo_correlation_lag_samples =
                metadata->echo_correlation_lag_samples;
    }

    if (sample_count != 0) {
        if (metadata->microphone_level >
                (UINT64_MAX - accumulator->weighted_microphone_sum) /
                        sample_count ||
                metadata->reference_level >
                (UINT64_MAX - accumulator->weighted_reference_sum) /
                        sample_count) {
            return false;
        }
        accumulator->weighted_microphone_sum +=
                (uint64_t)metadata->microphone_level * sample_count;
        accumulator->weighted_reference_sum +=
                (uint64_t)metadata->reference_level * sample_count;
    }
    return add_size_checked(accumulator->consumed_samples, sample_count,
                            &accumulator->consumed_samples);
}

static bool wait_for_slot(mosaico_wake_reference_queue_t *queue,
                          const mosaico_wake_reference_queue_slot_t *slot,
                          unsigned *state)
{
    const uint32_t reset_serial = atomic_load_explicit(
            &queue->reset_serial, memory_order_acquire);
    for (;;) {
        *state = atomic_load_explicit(&slot->state, memory_order_acquire);
        if (*state != REFERENCE_SLOT_PENDING) return true;
        if (reset_serial != atomic_load_explicit(
                    &queue->reset_serial, memory_order_acquire) ||
                !atomic_load_explicit(&queue->stream_valid,
                                      memory_order_acquire)) {
            return false;
        }
        if (queue->pending_wait == NULL ||
                !queue->pending_wait(queue->pending_sync_context)) {
            /* The state, not the wake hint, is authoritative. A commit racing
             * the timeout must still be observed before recording debt. */
            *state = atomic_load_explicit(&slot->state, memory_order_acquire);
            return *state != REFERENCE_SLOT_PENDING;
        }
    }
}

static void signal_pending_consumer(mosaico_wake_reference_queue_t *queue)
{
    if (queue != NULL && queue->pending_signal != NULL) {
        queue->pending_signal(queue->pending_sync_context);
    }
}

static bool consume_available(mosaico_wake_reference_queue_t *queue,
                              size_t requested_samples,
                              reference_accumulator_t *accumulator,
                              size_t *remaining_samples)
{
    size_t remaining = requested_samples;
    while (remaining != 0) {
        uint32_t read_sequence = atomic_load_explicit(
                &queue->read_sequence, memory_order_relaxed);
        const uint32_t write_sequence = atomic_load_explicit(
                &queue->write_sequence, memory_order_acquire);
        if (read_sequence == write_sequence) break;

        mosaico_wake_reference_queue_slot_t *slot =
                &queue->slots[read_sequence %
                        MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY];
        unsigned state = REFERENCE_SLOT_PENDING;
        if (!wait_for_slot(queue, slot, &state)) break;
        if (state == REFERENCE_SLOT_SKIPPED) {
            queue->consumer_offset = 0;
            atomic_store_explicit(&queue->read_sequence, read_sequence + 1u,
                                  memory_order_release);
            continue;
        }
        if (state != REFERENCE_SLOT_COMMITTED ||
                slot->metadata.sample_count == 0 ||
                queue->consumer_offset >= slot->metadata.sample_count) {
            mosaico_wake_reference_queue_invalidate(queue);
            break;
        }

        const size_t available = slot->metadata.sample_count -
                queue->consumer_offset;
        const size_t consumed = remaining < available ? remaining : available;
        const bool correlation_interval_exact =
                queue->consumer_offset == 0 &&
                consumed == slot->metadata.sample_count;
        if (accumulator != NULL && !accumulate_reference(
                    accumulator, &slot->metadata, consumed,
                    correlation_interval_exact)) {
            mosaico_wake_reference_queue_invalidate(queue);
            break;
        }
        queue->consumer_offset += consumed;
        remaining -= consumed;
        if (queue->consumer_offset == slot->metadata.sample_count) {
            queue->consumer_offset = 0;
            atomic_store_explicit(&queue->read_sequence, read_sequence + 1u,
                                  memory_order_release);
        }
    }
    *remaining_samples = remaining;
    return remaining == 0;
}

static bool add_consumer_debt(mosaico_wake_reference_queue_t *queue,
                              size_t sample_count)
{
    size_t debt = 0;
    if (!add_size_checked(queue->consumer_debt_samples, sample_count, &debt) ||
            debt > queue->maximum_debt_samples) {
        mosaico_wake_reference_queue_invalidate(queue);
        return false;
    }
    queue->consumer_debt_samples = debt;
    return true;
}

bool mosaico_wake_reference_queue_init(
        mosaico_wake_reference_queue_t *queue,
        size_t maximum_frame_samples,
        uint32_t capture_reset_generation)
{
    if (queue == NULL || maximum_frame_samples == 0 ||
            maximum_frame_samples >
                    SIZE_MAX / MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY) {
        return false;
    }
    memset(queue, 0, sizeof(*queue));
    queue->maximum_debt_samples = maximum_frame_samples *
            MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY;
    atomic_store_explicit(&queue->reset_capture_generation,
                          capture_reset_generation, memory_order_relaxed);
    atomic_store_explicit(&queue->reset_serial, 1u, memory_order_relaxed);
    atomic_store_explicit(&queue->stream_valid, true, memory_order_relaxed);
    queue->consumer_applied_reset_serial = 1u;
    queue->initialized = true;
    return true;
}

void mosaico_wake_reference_queue_set_pending_sync(
        mosaico_wake_reference_queue_t *queue,
        mosaico_wake_reference_queue_wait_fn_t wait_fn,
        mosaico_wake_reference_queue_signal_fn_t signal_fn,
        void *context)
{
    if (queue == NULL || !queue->initialized) return;
    queue->pending_wait = wait_fn;
    queue->pending_signal = signal_fn;
    queue->pending_sync_context = context;
}

void mosaico_wake_reference_queue_invalidate(
        mosaico_wake_reference_queue_t *queue)
{
    if (queue != NULL && queue->initialized) {
        atomic_store_explicit(&queue->stream_valid, false,
                              memory_order_release);
        signal_pending_consumer(queue);
    }
}

void mosaico_wake_reference_queue_producer_reset(
        mosaico_wake_reference_queue_t *queue,
        uint32_t capture_reset_generation)
{
    if (queue == NULL || !queue->initialized) return;
    atomic_store_explicit(&queue->stream_valid, false, memory_order_release);
    const uint32_t boundary = atomic_load_explicit(
            &queue->write_sequence, memory_order_acquire);
    atomic_store_explicit(&queue->reset_boundary_sequence, boundary,
                          memory_order_relaxed);
    atomic_store_explicit(&queue->reset_capture_generation,
                          capture_reset_generation, memory_order_relaxed);
    atomic_fetch_add_explicit(&queue->reset_serial, 1u, memory_order_release);
    atomic_store_explicit(&queue->stream_valid, true, memory_order_release);
    signal_pending_consumer(queue);
}

bool mosaico_wake_reference_queue_reserve(
        mosaico_wake_reference_queue_t *queue,
        const mosaico_wake_reference_metadata_t *metadata,
        mosaico_wake_reference_queue_token_t *token)
{
    if (token != NULL) memset(token, 0, sizeof(*token));
    if (queue == NULL || !queue->initialized || metadata == NULL ||
            metadata->sample_count == 0 || token == NULL) {
        mosaico_wake_reference_queue_invalidate(queue);
        return false;
    }
    const uint32_t write_sequence = atomic_load_explicit(
            &queue->write_sequence, memory_order_relaxed);
    const uint32_t read_sequence = atomic_load_explicit(
            &queue->read_sequence, memory_order_acquire);
    if ((uint32_t)(write_sequence - read_sequence) >=
            MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY) {
        mosaico_wake_reference_queue_invalidate(queue);
        return false;
    }

    mosaico_wake_reference_queue_slot_t *slot =
            &queue->slots[write_sequence %
                    MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY];
    slot->metadata = *metadata;
    atomic_store_explicit(&slot->state, REFERENCE_SLOT_PENDING,
                          memory_order_relaxed);
    atomic_store_explicit(&queue->write_sequence, write_sequence + 1u,
                          memory_order_release);
    token->sequence = write_sequence;
    token->valid = true;
    return true;
}

void mosaico_wake_reference_queue_commit(
        mosaico_wake_reference_queue_t *queue,
        mosaico_wake_reference_queue_token_t *token,
        bool feed_complete)
{
    if (queue == NULL || !queue->initialized || token == NULL ||
            !token->valid) {
        mosaico_wake_reference_queue_invalidate(queue);
        return;
    }
    mosaico_wake_reference_queue_slot_t *slot =
            &queue->slots[token->sequence %
                    MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY];
    atomic_store_explicit(&slot->state,
                          feed_complete ? REFERENCE_SLOT_COMMITTED
                                        : REFERENCE_SLOT_SKIPPED,
                          memory_order_release);
    token->valid = false;
    if (!feed_complete) {
        atomic_store_explicit(&queue->stream_valid, false,
                              memory_order_release);
    }
    signal_pending_consumer(queue);
}

uint32_t mosaico_wake_reference_queue_reset_serial(
        const mosaico_wake_reference_queue_t *queue)
{
    if (queue == NULL || !queue->initialized) return 0;
    return atomic_load_explicit(&queue->reset_serial, memory_order_acquire);
}

mosaico_wake_reference_queue_status_t mosaico_wake_reference_queue_consume(
        mosaico_wake_reference_queue_t *queue,
        uint32_t fetch_reset_serial,
        uint32_t expected_capture_reset_generation,
        size_t sample_count,
        mosaico_wake_reference_metadata_t *metadata)
{
    if (metadata != NULL) memset(metadata, 0, sizeof(*metadata));
    if (queue == NULL || !queue->initialized || sample_count == 0 ||
            metadata == NULL || fetch_reset_serial == 0) {
        mosaico_wake_reference_queue_invalidate(queue);
        return MOSAICO_WAKE_REFERENCE_QUEUE_INVALID_ARGUMENT;
    }

    const uint32_t reset_serial = atomic_load_explicit(
            &queue->reset_serial, memory_order_acquire);
    if (fetch_reset_serial != reset_serial) {
        /* This fetch started before the producer published a newer reset
         * boundary. It must not be allowed to invalidate that newer stream;
         * the wake owner will discard the ambiguous DSP result and request a
         * fresh producer-owned AFE reset. */
        return MOSAICO_WAKE_REFERENCE_QUEUE_STALE_FETCH;
    }
    if (queue->consumer_applied_reset_serial != reset_serial) {
        const uint32_t boundary = atomic_load_explicit(
                &queue->reset_boundary_sequence, memory_order_relaxed);
        atomic_store_explicit(&queue->read_sequence, boundary,
                              memory_order_release);
        queue->consumer_offset = 0;
        queue->consumer_debt_samples = 0;
        queue->consumer_applied_reset_serial = reset_serial;
    }

    const bool stream_valid = atomic_load_explicit(
            &queue->stream_valid, memory_order_acquire);
    const bool recovered_debt = queue->consumer_debt_samples != 0;
    if (queue->consumer_debt_samples != 0) {
        size_t debt_remaining = 0;
        (void)consume_available(queue, queue->consumer_debt_samples, NULL,
                                &debt_remaining);
        queue->consumer_debt_samples = debt_remaining;
        if (debt_remaining != 0) {
            if (reset_serial != atomic_load_explicit(
                        &queue->reset_serial, memory_order_acquire)) {
                return MOSAICO_WAKE_REFERENCE_QUEUE_STALE_FETCH;
            }
            if (!atomic_load_explicit(&queue->stream_valid,
                                      memory_order_acquire)) {
                return MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED;
            }
            if (!add_consumer_debt(queue, sample_count)) {
                return MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED;
            }
            return MOSAICO_WAKE_REFERENCE_QUEUE_NOT_READY;
        }
    }

    reference_accumulator_t accumulator = {0};
    size_t remaining = 0;
    if (!consume_available(queue, sample_count, &accumulator, &remaining)) {
        if (reset_serial != atomic_load_explicit(
                    &queue->reset_serial, memory_order_acquire)) {
            return MOSAICO_WAKE_REFERENCE_QUEUE_STALE_FETCH;
        }
        if (!atomic_load_explicit(&queue->stream_valid,
                                  memory_order_acquire)) {
            return MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED;
        }
        if (!add_consumer_debt(queue, remaining)) {
            return MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED;
        }
        return MOSAICO_WAKE_REFERENCE_QUEUE_NOT_READY;
    }
    if (!accumulator.have_metadata ||
            accumulator.consumed_samples != sample_count) {
        mosaico_wake_reference_queue_invalidate(queue);
        return MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED;
    }

    *metadata = accumulator.metadata;
    metadata->sample_count = sample_count;
    metadata->microphone_level = (uint32_t)(
            accumulator.weighted_microphone_sum / sample_count);
    metadata->reference_level = (uint32_t)(
            accumulator.weighted_reference_sum / sample_count);
    metadata->echo_correlation_valid =
            accumulator.echo_correlation_valid;
    metadata->echo_correlation_q15 =
            accumulator.maximum_echo_correlation_q15;
    metadata->echo_correlation_lag_samples =
            accumulator.maximum_echo_correlation_lag_samples;

    if (reset_serial != atomic_load_explicit(
                &queue->reset_serial, memory_order_acquire)) {
        return MOSAICO_WAKE_REFERENCE_QUEUE_STALE_FETCH;
    }
    if (!stream_valid || !atomic_load_explicit(
                &queue->stream_valid, memory_order_acquire)) {
        return MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED;
    }
    if (metadata->capture_reset_generation !=
            expected_capture_reset_generation ||
            expected_capture_reset_generation != atomic_load_explicit(
                &queue->reset_capture_generation, memory_order_relaxed) ||
            accumulator.boundary || recovered_debt) {
        return MOSAICO_WAKE_REFERENCE_QUEUE_DISCONTINUITY;
    }
    return MOSAICO_WAKE_REFERENCE_QUEUE_OK;
}

const char *mosaico_wake_reference_queue_status_name(
        mosaico_wake_reference_queue_status_t status)
{
    switch (status) {
        case MOSAICO_WAKE_REFERENCE_QUEUE_OK: return "ok";
        case MOSAICO_WAKE_REFERENCE_QUEUE_DISCONTINUITY:
            return "discontinuity";
        case MOSAICO_WAKE_REFERENCE_QUEUE_NOT_READY: return "not-ready";
        case MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED: return "invalidated";
        case MOSAICO_WAKE_REFERENCE_QUEUE_STALE_FETCH: return "stale-fetch";
        case MOSAICO_WAKE_REFERENCE_QUEUE_INVALID_ARGUMENT:
            return "invalid-argument";
        default: return "unknown";
    }
}
