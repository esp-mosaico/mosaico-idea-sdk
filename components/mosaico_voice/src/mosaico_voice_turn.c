#include "mosaico_voice_turn.h"

#include <stdatomic.h>

#include "esp_heap_caps.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

#define TURN_QUEUE_DEPTH 8u
#define BARGE_KEEP_INDEX_MASK 0xffu
#define BARGE_KEEP_VALID (1u << 8)
#define BARGE_GENERATION_SHIFT 9u
#define BARGE_GENERATION_MASK 0x7fffffu

typedef struct {
    mosaico_voice_turn_slot_t value;
    uint64_t identity;
    bool released;
} turn_slot_t;

struct mosaico_voice_turn {
    turn_slot_t *slots;
    _Atomic bool cancel_requested;
    _Atomic bool arm_pending;
    _Atomic uint32_t requested_barge_snapshot;
    _Atomic uint32_t observed_barge_snapshot;
    _Atomic uint32_t pending_barge_snapshot;
    _Atomic uint32_t overflow;
    bool producer_down;
    bool arm_valid;
    bool arm_local_wake;
    bool arm_suppressed;
    bool suppressed_active;
    bool owner_active;
    bool retired_stop_pending;
    uint8_t read_index;
    uint8_t write_index;
    uint8_t owner_index;
    uint32_t arm_seq;
    int64_t arm_time_us;
    uint64_t next_identity;
    uint64_t pending_identity;
    uint64_t tx_identity;
    uint64_t realtime_initial_identity;
};

static uint8_t next_index(uint8_t index)
{
    return (uint8_t)((index + 1u) % TURN_QUEUE_DEPTH);
}

esp_err_t mosaico_voice_turn_create(mosaico_voice_turn_t **out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    *out = heap_caps_calloc(1, sizeof(**out),
                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (*out == NULL) return ESP_ERR_NO_MEM;
    /* Keep the ordered queue in PSRAM, preserving the voice resource policy;
     * only the small hot admission state occupies internal SRAM. */
    (*out)->slots = heap_caps_calloc(TURN_QUEUE_DEPTH, sizeof(*(*out)->slots),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if ((*out)->slots == NULL) {
        mosaico_voice_turn_destroy(*out);
        *out = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void mosaico_voice_turn_destroy(mosaico_voice_turn_t *turn)
{
    if (turn == NULL) return;
    heap_caps_free(turn->slots);
    heap_caps_free(turn);
}

void mosaico_voice_turn_request_cancel(mosaico_voice_turn_t *turn)
{
    atomic_store_explicit(&turn->cancel_requested, true, memory_order_release);
}

bool mosaico_voice_turn_cancel_requested(const mosaico_voice_turn_t *turn)
{
    return turn != NULL && atomic_load_explicit(&turn->cancel_requested,
                                               memory_order_acquire);
}

bool mosaico_voice_turn_take_cancel(mosaico_voice_turn_t *turn)
{
    return atomic_exchange_explicit(&turn->cancel_requested, false,
                                    memory_order_acq_rel);
}

bool mosaico_voice_turn_arm_pending(const mosaico_voice_turn_t *turn)
{
    return turn != NULL && atomic_load_explicit(&turn->arm_pending,
                                               memory_order_acquire);
}

bool mosaico_voice_turn_barge_requested(const mosaico_voice_turn_t *turn)
{
    return turn != NULL && atomic_load_explicit(&turn->requested_barge_snapshot,
                                               memory_order_acquire) !=
            atomic_load_explicit(&turn->observed_barge_snapshot,
                                  memory_order_acquire);
}

uint32_t mosaico_voice_turn_pending_snapshot(const mosaico_voice_turn_t *turn)
{
    return atomic_load_explicit(&turn->pending_barge_snapshot,
                                memory_order_acquire);
}

uint32_t mosaico_voice_turn_take_overflow(mosaico_voice_turn_t *turn)
{
    return atomic_exchange_explicit(&turn->overflow, 0, memory_order_acq_rel);
}

void mosaico_voice_turn_reset(mosaico_voice_turn_t *turn)
{
    turn->read_index = turn->write_index;
    turn->producer_down = false;
    turn->arm_valid = false;
    turn->arm_local_wake = false;
    turn->arm_suppressed = false;
    turn->suppressed_active = false;
    turn->owner_active = false;
    turn->pending_identity = 0;
    turn->tx_identity = 0;
    turn->realtime_initial_identity = 0;
    turn->retired_stop_pending = false;
    atomic_store_explicit(&turn->arm_pending, false, memory_order_release);
    uint32_t snapshot = atomic_load_explicit(&turn->requested_barge_snapshot,
                                             memory_order_relaxed);
    atomic_store_explicit(&turn->observed_barge_snapshot, snapshot,
                          memory_order_release);
    atomic_store_explicit(&turn->pending_barge_snapshot, snapshot,
                          memory_order_release);
}

bool mosaico_voice_turn_boundary_waiting(const mosaico_voice_turn_t *turn)
{
    return mosaico_voice_turn_arm_pending(turn) ||
            mosaico_voice_turn_barge_requested(turn) || turn->arm_valid ||
            turn->producer_down || turn->arm_suppressed ||
            turn->suppressed_active || turn->read_index != turn->write_index;
}

bool mosaico_voice_turn_suppress_arm(mosaico_voice_turn_t *turn)
{
    if (turn->producer_down || turn->arm_valid ||
            mosaico_voice_turn_arm_pending(turn)) return false;
    turn->arm_suppressed = true;
    return true;
}

void mosaico_voice_turn_arm(mosaico_voice_turn_t *turn, uint32_t sequence,
                             int64_t time_us, bool local_wake)
{
    bool armed = false;
    const uint8_t keep_index = turn->write_index;
    if (!turn->producer_down) {
        /* An admitted replacement, whether key or keyword, supersedes passive
         * lease reuse. Otherwise its START could be swallowed by an old hint. */
        turn->arm_suppressed = false;
        turn->suppressed_active = false;
        turn->arm_seq = sequence;
        turn->arm_time_us = time_us;
        turn->arm_valid = true;
        turn->arm_local_wake = local_wake;
        armed = true;
        atomic_store_explicit(&turn->arm_pending, true, memory_order_release);
    }
    uint32_t previous = atomic_load_explicit(&turn->requested_barge_snapshot,
                                             memory_order_relaxed);
    uint32_t generation = ((previous >> BARGE_GENERATION_SHIFT) + 1u) &
                           BARGE_GENERATION_MASK;
    if (generation == 0) generation = 1;
    uint32_t snapshot = (generation << BARGE_GENERATION_SHIFT) |
            (armed ? BARGE_KEEP_VALID | keep_index : 0u);
    atomic_store_explicit(&turn->requested_barge_snapshot, snapshot,
                          memory_order_release);
}

bool mosaico_voice_turn_start(mosaico_voice_turn_t *turn, uint32_t sequence,
                               int64_t time_us)
{
    if (!turn->retired_stop_pending) {
        if (turn->arm_suppressed) {
            turn->arm_suppressed = false;
            turn->suppressed_active = true;
            return true;
        }
        if (turn->suppressed_active || turn->producer_down) return true;
        uint8_t next = next_index(turn->write_index);
        if (next != turn->read_index) {
            turn_slot_t *slot = &turn->slots[turn->write_index];
            slot->value.start_seq = turn->arm_valid ? turn->arm_seq : sequence;
            slot->value.start_time_us = turn->arm_valid ? turn->arm_time_us : time_us;
            slot->value.stop_seq = slot->value.start_seq;
            slot->value.local_wake = turn->arm_valid && turn->arm_local_wake;
            slot->released = false;
            if (++turn->next_identity == 0) ++turn->next_identity;
            slot->identity = turn->next_identity;
            turn->write_index = next;
            turn->producer_down = true;
            turn->arm_valid = false;
            turn->arm_local_wake = false;
            return true;
        }
        atomic_fetch_add_explicit(&turn->overflow, 1, memory_order_relaxed);
    }
    /* Rejection and arm cleanup share one lock transaction; a concurrent ARM
     * must not be accidentally cleared after this failed START returns. */
    turn->arm_valid = false;
    turn->arm_local_wake = false;
    atomic_store_explicit(&turn->arm_pending, false, memory_order_release);
    return false;
}

void mosaico_voice_turn_disarm(mosaico_voice_turn_t *turn)
{
    bool canceled = false;
    if (turn->arm_suppressed) {
        turn->arm_suppressed = false;
        canceled = true;
    } else if (!turn->producer_down && turn->arm_valid) {
        turn->arm_valid = false;
        turn->arm_local_wake = false;
        canceled = true;
    }
    if (canceled) {
        atomic_store_explicit(&turn->arm_pending, false, memory_order_release);
    }
}

void mosaico_voice_turn_stop(mosaico_voice_turn_t *turn, uint32_t sequence)
{
    if (turn->retired_stop_pending) {
        turn->retired_stop_pending = false;
        turn->producer_down = false;
    } else if (turn->suppressed_active) {
        turn->suppressed_active = false;
    } else if (turn->producer_down) {
        uint8_t index = (uint8_t)((turn->write_index + TURN_QUEUE_DEPTH - 1u) %
                                  TURN_QUEUE_DEPTH);
        turn->slots[index].value.stop_seq = sequence;
        turn->slots[index].released = true;
        turn->producer_down = false;
    }
}

static void advance_owner(mosaico_voice_turn_t *turn)
{
    if (turn->realtime_initial_identity == turn->slots[turn->owner_index].identity) {
        turn->realtime_initial_identity = 0;
    }
    turn->read_index = next_index(turn->read_index);
    turn->owner_active = false;
}

mosaico_voice_turn_event_t mosaico_voice_turn_poll(mosaico_voice_turn_t *turn,
                                                   bool allow_start)
{
    mosaico_voice_turn_event_t event = {0};
    uint32_t snapshot = atomic_load_explicit(&turn->requested_barge_snapshot,
                                             memory_order_acquire);
    if (snapshot != atomic_load_explicit(&turn->observed_barge_snapshot,
                                         memory_order_relaxed)) {
        event.consumed_barge = true;
        event.replacement_boundary = (snapshot & BARGE_KEEP_VALID) != 0;
        if (event.replacement_boundary) {
            if (turn->realtime_initial_identity ==
                    turn->slots[turn->owner_index].identity) {
                turn->realtime_initial_identity = 0;
            }
            turn->read_index = (uint8_t)(snapshot & BARGE_KEEP_INDEX_MASK);
            turn->owner_active = false;
        }
        atomic_store_explicit(&turn->observed_barge_snapshot, snapshot,
                              memory_order_release);
        return event;
    }
    if (!turn->owner_active && allow_start && turn->read_index != turn->write_index) {
        turn->owner_index = turn->read_index;
        turn->owner_active = true;
        turn->pending_identity = turn->slots[turn->owner_index].identity;
        event.slot = turn->slots[turn->owner_index].value;
        event.have_start = true;
        atomic_store_explicit(&turn->arm_pending, false, memory_order_release);
        atomic_store_explicit(&turn->pending_barge_snapshot, snapshot,
                              memory_order_release);
    }
    if (turn->owner_active && turn->slots[turn->owner_index].released) {
        event.slot = turn->slots[turn->owner_index].value;
        event.have_stop = true;
        advance_owner(turn);
    }
    return event;
}

void mosaico_voice_turn_forget_pending(mosaico_voice_turn_t *turn)
{
    turn->pending_identity = 0;
}

void mosaico_voice_turn_forget_tx(mosaico_voice_turn_t *turn)
{
    turn->tx_identity = 0;
}

void mosaico_voice_turn_promote_pending(mosaico_voice_turn_t *turn)
{
    turn->tx_identity = turn->pending_identity;
    turn->pending_identity = 0;
}

static void retire_identity(mosaico_voice_turn_t *turn, uint64_t identity)
{
    if (identity == 0 || !turn->owner_active ||
            turn->owner_index != turn->read_index ||
            turn->slots[turn->owner_index].identity != identity) return;
    bool stop_pending = !turn->slots[turn->owner_index].released;
    advance_owner(turn);
    if (stop_pending) turn->retired_stop_pending = true;
}

void mosaico_voice_turn_retire_pending(mosaico_voice_turn_t *turn)
{
    retire_identity(turn, turn->pending_identity);
    turn->pending_identity = 0;
}

void mosaico_voice_turn_retire_tx(mosaico_voice_turn_t *turn)
{
    retire_identity(turn, turn->tx_identity);
    turn->tx_identity = 0;
}

void mosaico_voice_turn_bind_realtime_initial(mosaico_voice_turn_t *turn)
{
    if (turn->owner_active && turn->owner_index == turn->read_index &&
            !turn->slots[turn->owner_index].released) {
        turn->realtime_initial_identity = turn->slots[turn->owner_index].identity;
    }
}

bool mosaico_voice_turn_realtime_initial_capture(const mosaico_voice_turn_t *turn)
{
    return turn->realtime_initial_identity != 0 && turn->owner_active &&
            turn->producer_down && !turn->retired_stop_pending &&
            turn->slots[turn->owner_index].identity == turn->realtime_initial_identity &&
            turn->owner_index == turn->read_index &&
            next_index(turn->read_index) == turn->write_index;
}

bool mosaico_voice_turn_hard_close_waiting(const mosaico_voice_turn_t *turn,
                                          bool pending)
{
    return mosaico_voice_turn_arm_pending(turn) ||
            mosaico_voice_turn_barge_requested(turn) || turn->arm_valid || pending ||
            (!mosaico_voice_turn_realtime_initial_capture(turn) &&
             (turn->producer_down || turn->read_index != turn->write_index));
}

void mosaico_voice_turn_retire_realtime_initial(mosaico_voice_turn_t *turn)
{
    if (mosaico_voice_turn_realtime_initial_capture(turn)) {
        retire_identity(turn, turn->realtime_initial_identity);
    }
    /* Suppressed ARM/START must survive this retirement until DISARM or STOP;
     * a late detector START must never become fresh physical consent. */
}

#endif
