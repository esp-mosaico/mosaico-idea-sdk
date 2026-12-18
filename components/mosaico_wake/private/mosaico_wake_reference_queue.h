#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY 64u

typedef bool (*mosaico_wake_reference_queue_wait_fn_t)(void *context);
typedef void (*mosaico_wake_reference_queue_signal_fn_t)(void *context);

typedef struct {
    uint32_t microphone_level;
    uint32_t reference_level;
    uint16_t echo_correlation_q15;
    uint16_t echo_correlation_lag_samples;
    uint32_t echo_correlation_compute_us;
    uint32_t playback_epoch;
    uint32_t speech_barge_epoch;
    uint32_t capture_reset_generation;
    size_t sample_count;
    bool playback_active;
    bool speech_barge_allowed;
    bool echo_correlation_valid;
} mosaico_wake_reference_metadata_t;

typedef struct {
    uint32_t sequence;
    bool valid;
} mosaico_wake_reference_queue_token_t;

typedef enum {
    MOSAICO_WAKE_REFERENCE_QUEUE_OK = 0,
    MOSAICO_WAKE_REFERENCE_QUEUE_DISCONTINUITY,
    MOSAICO_WAKE_REFERENCE_QUEUE_NOT_READY,
    MOSAICO_WAKE_REFERENCE_QUEUE_INVALIDATED,
    MOSAICO_WAKE_REFERENCE_QUEUE_STALE_FETCH,
    MOSAICO_WAKE_REFERENCE_QUEUE_INVALID_ARGUMENT,
} mosaico_wake_reference_queue_status_t;

typedef struct {
    mosaico_wake_reference_metadata_t metadata;
    _Atomic unsigned state;
} mosaico_wake_reference_queue_slot_t;

/**
 * Bounded single-producer/single-consumer AFE reference sidecar.
 *
 * The capture owner reserves one slot before each AFE feed and commits it only
 * after the complete frame is accepted. The fetch owner consumes the same
 * number of mono samples returned by AFE. Raw microphone and playback-reference
 * levels are sample-weighted across partial and multi-slot fetches. Echo
 * correlation is fail-closed: a fetch is valid only when it covers every
 * contributing slot in full and every slot is valid; a multi-slot fetch reports
 * their maximum correlation and maximum compute time. Any partial-slot fetch
 * reports correlation invalid. Mixed metadata boundaries are consumed but fail
 * admission closed.
 */
typedef struct {
    mosaico_wake_reference_queue_slot_t
            slots[MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY];
    _Atomic uint32_t write_sequence;
    _Atomic uint32_t read_sequence;
    _Atomic uint32_t reset_boundary_sequence;
    _Atomic uint32_t reset_capture_generation;
    _Atomic uint32_t reset_serial;
    _Atomic bool stream_valid;
    size_t consumer_offset;
    size_t consumer_debt_samples;
    size_t maximum_debt_samples;
    uint32_t consumer_applied_reset_serial;
    mosaico_wake_reference_queue_wait_fn_t pending_wait;
    mosaico_wake_reference_queue_signal_fn_t pending_signal;
    void *pending_sync_context;
    bool initialized;
} mosaico_wake_reference_queue_t;

bool mosaico_wake_reference_queue_init(
        mosaico_wake_reference_queue_t *queue,
        size_t maximum_frame_samples,
        uint32_t capture_reset_generation);

/**
 * Configure a bounded producer-completion wait for PENDING slots.
 * Call once before concurrent use. The callbacks must not re-enter this queue;
 * the signal is only a wake hint and slot state remains the synchronization
 * predicate. A true wait result is only a hint and is rechecked; a false result
 * ends the bounded wait after one final acquire load.
 */
void mosaico_wake_reference_queue_set_pending_sync(
        mosaico_wake_reference_queue_t *queue,
        mosaico_wake_reference_queue_wait_fn_t wait_fn,
        mosaico_wake_reference_queue_signal_fn_t signal_fn,
        void *context);

/** Mark the current stream unusable until producer_reset publishes a boundary. */
void mosaico_wake_reference_queue_invalidate(
        mosaico_wake_reference_queue_t *queue);

/** Publish the first metadata boundary after a successful AFE buffer reset. */
void mosaico_wake_reference_queue_producer_reset(
        mosaico_wake_reference_queue_t *queue,
        uint32_t capture_reset_generation);

/** Reserve and publish a PENDING producer slot before calling AFE feed. */
bool mosaico_wake_reference_queue_reserve(
        mosaico_wake_reference_queue_t *queue,
        const mosaico_wake_reference_metadata_t *metadata,
        mosaico_wake_reference_queue_token_t *token);

/** Commit a complete AFE feed, or skip and invalidate a failed feed. */
void mosaico_wake_reference_queue_commit(
        mosaico_wake_reference_queue_t *queue,
        mosaico_wake_reference_queue_token_t *token,
        bool feed_complete);

/** Snapshot the reset serial immediately before entering AFE fetch. */
uint32_t mosaico_wake_reference_queue_reset_serial(
        const mosaico_wake_reference_queue_t *queue);

/** Consume exactly sample_count sidecar samples for one AFE fetch result. */
mosaico_wake_reference_queue_status_t mosaico_wake_reference_queue_consume(
        mosaico_wake_reference_queue_t *queue,
        uint32_t fetch_reset_serial,
        uint32_t expected_capture_reset_generation,
        size_t sample_count,
        mosaico_wake_reference_metadata_t *metadata);

const char *mosaico_wake_reference_queue_status_name(
        mosaico_wake_reference_queue_status_t status);
