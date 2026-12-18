/* Physical consent, ordered capture boundaries and their session bindings. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct mosaico_voice_turn mosaico_voice_turn_t;

typedef struct {
    uint32_t start_seq;
    uint32_t stop_seq;
    int64_t start_time_us;
    bool local_wake;
} mosaico_voice_turn_slot_t;

typedef struct {
    bool consumed_barge;
    bool replacement_boundary;
    bool have_start;
    bool have_stop;
    mosaico_voice_turn_slot_t slot;
} mosaico_voice_turn_event_t;

esp_err_t mosaico_voice_turn_create(mosaico_voice_turn_t **out);
/* Producers and the session owner must be quiescent before destruction. */
void mosaico_voice_turn_destroy(mosaico_voice_turn_t *turn);

/* The following publication/query methods are atomic and may run without the
 * turn lock. A query does not claim a boundary; close/admission transactions
 * must still use the coordinator's shared turn lock. */
void mosaico_voice_turn_request_cancel(mosaico_voice_turn_t *turn);
bool mosaico_voice_turn_cancel_requested(const mosaico_voice_turn_t *turn);
bool mosaico_voice_turn_take_cancel(mosaico_voice_turn_t *turn);
bool mosaico_voice_turn_arm_pending(const mosaico_voice_turn_t *turn);
bool mosaico_voice_turn_barge_requested(const mosaico_voice_turn_t *turn);
uint32_t mosaico_voice_turn_pending_snapshot(const mosaico_voice_turn_t *turn);
uint32_t mosaico_voice_turn_take_overflow(mosaico_voice_turn_t *turn);

/* Every method below requires the coordinator's turn lock. No allocation,
 * blocking, callbacks, or protocol I/O occurs while manipulating boundaries. */
void mosaico_voice_turn_reset(mosaico_voice_turn_t *turn);
bool mosaico_voice_turn_boundary_waiting(const mosaico_voice_turn_t *turn);
/* Reuse of an existing realtime lease swallows a local ARM/START/STOP triplet.
 * The coordinator must check that lease's admission under the same lock. */
bool mosaico_voice_turn_suppress_arm(mosaico_voice_turn_t *turn);
/* Publish this last, after invalidating downlink admission under the lock. */
void mosaico_voice_turn_arm(mosaico_voice_turn_t *turn, uint32_t sequence,
        int64_t time_us, bool local_wake);
bool mosaico_voice_turn_start(mosaico_voice_turn_t *turn, uint32_t sequence,
        int64_t time_us);
void mosaico_voice_turn_disarm(mosaico_voice_turn_t *turn);
void mosaico_voice_turn_stop(mosaico_voice_turn_t *turn, uint32_t sequence);

/* Consume one barge boundary OR an ordered START/STOP pair. A START creates an
 * internal pending claim whose identity survives dequeue and sequence wrap.
 * The session owner decides whether it can accept another pending START. */
mosaico_voice_turn_event_t mosaico_voice_turn_poll(mosaico_voice_turn_t *turn,
        bool allow_start);
void mosaico_voice_turn_forget_pending(mosaico_voice_turn_t *turn);
void mosaico_voice_turn_forget_tx(mosaico_voice_turn_t *turn);
void mosaico_voice_turn_promote_pending(mosaico_voice_turn_t *turn);
/* Retirement affects only the still-current claim. An unreleased retirement
 * fences new STARTs until the legacy, untagged producer STOP is consumed. */
void mosaico_voice_turn_retire_pending(mosaico_voice_turn_t *turn);
void mosaico_voice_turn_retire_tx(mosaico_voice_turn_t *turn);
void mosaico_voice_turn_bind_realtime_initial(mosaico_voice_turn_t *turn);
bool mosaico_voice_turn_realtime_initial_capture(const mosaico_voice_turn_t *turn);
bool mosaico_voice_turn_hard_close_waiting(const mosaico_voice_turn_t *turn,
        bool pending);
void mosaico_voice_turn_retire_realtime_initial(mosaico_voice_turn_t *turn);
