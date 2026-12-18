/* Real owner tests: scheduling is explicit, with each call representing one
 * coordinator turn-lock transaction. No mirrored turn state machine is used. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_heap_caps.h"
#include "mosaico_voice_turn.h"

static int allocations;
static int fail_after = -1;
static unsigned allocation_caps[2];
static unsigned allocation_calls;

void *heap_caps_calloc(size_t count, size_t size, unsigned caps)
{
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) ||
           caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (allocation_calls < 2) allocation_caps[allocation_calls] = caps;
    allocation_calls++;
    if (fail_after == 0) return NULL;
    if (fail_after > 0) fail_after--;
    void *pointer = calloc(count, size);
    if (pointer != NULL) allocations++;
    return pointer;
}

void heap_caps_free(void *pointer)
{
    if (pointer != NULL) { allocations--; free(pointer); }
}

static mosaico_voice_turn_t *create(void)
{
    mosaico_voice_turn_t *turn = NULL;
    assert(mosaico_voice_turn_create(&turn) == ESP_OK && turn != NULL);
    return turn;
}

static void empty(mosaico_voice_turn_t *turn)
{
    mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, true);
    assert(!event.have_start && !event.have_stop && !event.consumed_barge);
}

static void consume_barge(mosaico_voice_turn_t *turn, bool replacement)
{
    assert(mosaico_voice_turn_barge_requested(turn));
    mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, true);
    assert(event.consumed_barge && event.replacement_boundary == replacement);
    assert(!event.have_start && !event.have_stop);
    assert(!mosaico_voice_turn_barge_requested(turn));
}

static void allocation_and_mailboxes(void)
{
    assert(mosaico_voice_turn_create(NULL) == ESP_ERR_INVALID_ARG);
    mosaico_voice_turn_t *turn = (void *)1;
    for (int fail_point = 0; fail_point < 2; ++fail_point) {
        fail_after = fail_point;
        allocation_calls = 0;
        assert(mosaico_voice_turn_create(&turn) == ESP_ERR_NO_MEM && turn == NULL);
        assert(allocations == 0);
        assert(allocation_calls == (unsigned)fail_point + 1);
    }
    fail_after = -1;
    mosaico_voice_turn_destroy(NULL);
    allocation_calls = 0;
    turn = create();
    assert(allocation_calls == 2);
    assert(allocation_caps[0] == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    assert(allocation_caps[1] == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(!mosaico_voice_turn_boundary_waiting(turn));
    assert(!mosaico_voice_turn_cancel_requested(turn));
    assert(!mosaico_voice_turn_take_cancel(turn));
    mosaico_voice_turn_request_cancel(turn);
    assert(mosaico_voice_turn_cancel_requested(turn));
    mosaico_voice_turn_reset(turn);
    assert(mosaico_voice_turn_take_cancel(turn));
    assert(!mosaico_voice_turn_take_cancel(turn));
    mosaico_voice_turn_destroy(turn);
}

static void fifo_and_sequence_wrap(void)
{
    mosaico_voice_turn_t *turn = create();
    for (unsigned round = 0; round < 12; ++round) {
        uint32_t start = UINT32_MAX - 90u + round * 20u;
        assert(mosaico_voice_turn_start(turn, start, round + 100));
        assert(mosaico_voice_turn_start(turn, start + 7, 9000));
        mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, true);
        assert(event.have_start && !event.have_stop);
        assert(event.slot.start_seq == start);
        assert(event.slot.start_time_us == round + 100 && !event.slot.local_wake);
        mosaico_voice_turn_stop(turn, start + 120u);
        event = mosaico_voice_turn_poll(turn, false);
        assert(!event.have_start && event.have_stop);
        assert(event.slot.stop_seq == start + 120u);
        empty(turn);
    }
    assert(mosaico_voice_turn_take_overflow(turn) == 0);
    assert(!mosaico_voice_turn_boundary_waiting(turn));
    mosaico_voice_turn_destroy(turn);
}

static void full_queue_preserves_fifo(void)
{
    mosaico_voice_turn_t *turn = create();
    for (unsigned n = 0; n < 7; ++n) {
        assert(mosaico_voice_turn_start(turn, n * 100, n * 10));
        mosaico_voice_turn_stop(turn, n * 100 + 80);
    }
    assert(!mosaico_voice_turn_start(turn, 900, 90));
    assert(!mosaico_voice_turn_start(turn, 1000, 100));
    assert(mosaico_voice_turn_take_overflow(turn) == 2);
    assert(mosaico_voice_turn_take_overflow(turn) == 0);
    for (unsigned n = 0; n < 7; ++n) {
        mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, true);
        assert(event.have_start && event.have_stop && !event.consumed_barge);
        assert(event.slot.start_seq == n * 100 && event.slot.stop_seq == n * 100 + 80);
    }
    empty(turn);
    assert(!mosaico_voice_turn_boundary_waiting(turn));
    mosaico_voice_turn_destroy(turn);
}

static void armed_origin_and_replacement(void)
{
    mosaico_voice_turn_t *turn = create();
    assert(mosaico_voice_turn_start(turn, 10, 10));
    mosaico_voice_turn_stop(turn, 20);
    mosaico_voice_turn_arm(turn, UINT32_MAX - 4, 50, true);
    assert(mosaico_voice_turn_arm_pending(turn));
    assert(mosaico_voice_turn_start(turn, 80, 90));
    mosaico_voice_turn_stop(turn, 100);
    consume_barge(turn, true);
    mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, true);
    assert(event.have_start && event.have_stop && event.slot.local_wake);
    assert(event.slot.start_seq == UINT32_MAX - 4 && event.slot.start_time_us == 50);
    assert(event.slot.stop_seq == 100);
    assert(!mosaico_voice_turn_arm_pending(turn));
    uint32_t pending = mosaico_voice_turn_pending_snapshot(turn);
    assert(pending != 0);
    empty(turn);

    /* An ARM after claim must remain visible until its own claim/disarm. */
    mosaico_voice_turn_arm(turn, 150, 150, false);
    assert(mosaico_voice_turn_arm_pending(turn));
    assert(mosaico_voice_turn_pending_snapshot(turn) == pending);
    mosaico_voice_turn_forget_pending(turn);
    assert(mosaico_voice_turn_arm_pending(turn));
    consume_barge(turn, true);
    assert(mosaico_voice_turn_start(turn, 160, 160));
    event = mosaico_voice_turn_poll(turn, true);
    assert(event.have_start && !event.slot.local_wake && event.slot.start_seq == 150);
    assert(mosaico_voice_turn_pending_snapshot(turn) != pending);
    mosaico_voice_turn_destroy(turn);
}

static void active_press_barge_keeps_owner(void)
{
    mosaico_voice_turn_t *turn = create();
    assert(mosaico_voice_turn_start(turn, 100, 10));
    assert(mosaico_voice_turn_poll(turn, true).have_start);
    mosaico_voice_turn_arm(turn, 200, 20, false);
    consume_barge(turn, false);
    assert(mosaico_voice_turn_start(turn, 200, 20));
    empty(turn);
    mosaico_voice_turn_stop(turn, 300);
    mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, false);
    assert(event.have_stop && !event.have_start && event.slot.start_seq == 100);
    assert(event.slot.stop_seq == 300);
    empty(turn);
    mosaico_voice_turn_destroy(turn);
}

static void pending_retirement_fences_old_stop(void)
{
    mosaico_voice_turn_t *turn = create();
    assert(mosaico_voice_turn_start(turn, 10, 10));
    assert(mosaico_voice_turn_poll(turn, true).have_start);
    mosaico_voice_turn_retire_pending(turn);
    empty(turn);
    assert(mosaico_voice_turn_boundary_waiting(turn));
    assert(!mosaico_voice_turn_start(turn, 20, 20));
    assert(mosaico_voice_turn_take_overflow(turn) == 0);
    mosaico_voice_turn_stop(turn, 30);
    assert(!mosaico_voice_turn_boundary_waiting(turn));
    assert(mosaico_voice_turn_start(turn, 40, 40));
    mosaico_voice_turn_stop(turn, 50);
    mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, true);
    assert(event.have_start && event.have_stop && event.slot.start_seq == 40);
    assert(event.slot.stop_seq == 50);
    mosaico_voice_turn_destroy(turn);
}

static void stale_tx_claim_cannot_retire_reused_slot(void)
{
    mosaico_voice_turn_t *turn = create();
    assert(mosaico_voice_turn_start(turn, 100, 1));
    assert(mosaico_voice_turn_poll(turn, true).have_start);
    mosaico_voice_turn_promote_pending(turn);
    mosaico_voice_turn_stop(turn, 200);
    assert(mosaico_voice_turn_poll(turn, false).have_stop);
    /* Wrap the eight-entry ring and deliberately reuse the exact sample
     * sequence: an index + uint32 sample-only identity would now alias. */
    for (unsigned n = 0; n < 7; ++n) {
        assert(mosaico_voice_turn_start(turn, 100, n + 2));
        mosaico_voice_turn_stop(turn, 200);
        mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, true);
        assert(event.have_start && event.have_stop);
    }
    assert(mosaico_voice_turn_start(turn, 100, 10));
    assert(mosaico_voice_turn_poll(turn, true).have_start);
    mosaico_voice_turn_retire_tx(turn);
    mosaico_voice_turn_stop(turn, 300);
    mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, false);
    assert(event.have_stop && event.slot.stop_seq == 300);
    empty(turn);
    mosaico_voice_turn_destroy(turn);
}

static void tx_retirement_leaves_queued_replacement(void)
{
    mosaico_voice_turn_t *turn = create();
    assert(mosaico_voice_turn_start(turn, 10, 10));
    assert(mosaico_voice_turn_poll(turn, true).have_start);
    mosaico_voice_turn_promote_pending(turn);
    mosaico_voice_turn_stop(turn, 20);
    mosaico_voice_turn_arm(turn, 30, 30, false);
    assert(mosaico_voice_turn_start(turn, 40, 40));
    consume_barge(turn, true);
    assert(mosaico_voice_turn_poll(turn, true).slot.start_seq == 30);
    mosaico_voice_turn_retire_tx(turn);
    mosaico_voice_turn_stop(turn, 50);
    mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, false);
    assert(event.have_stop && event.slot.stop_seq == 50);
    assert(!mosaico_voice_turn_boundary_waiting(turn));
    mosaico_voice_turn_destroy(turn);
}

static void realtime_hard_close_and_suppression(void)
{
    mosaico_voice_turn_t *turn = create();
    mosaico_voice_turn_arm(turn, 10, 10, true);
    assert(!mosaico_voice_turn_suppress_arm(turn));
    assert(mosaico_voice_turn_start(turn, 20, 20));
    consume_barge(turn, true);
    assert(mosaico_voice_turn_poll(turn, true).have_start);
    mosaico_voice_turn_promote_pending(turn);
    mosaico_voice_turn_bind_realtime_initial(turn);
    mosaico_voice_turn_forget_tx(turn);
    assert(mosaico_voice_turn_realtime_initial_capture(turn));
    assert(!mosaico_voice_turn_hard_close_waiting(turn, false));
    assert(mosaico_voice_turn_hard_close_waiting(turn, true));
    assert(!mosaico_voice_turn_suppress_arm(turn));
    mosaico_voice_turn_retire_realtime_initial(turn);
    assert(!mosaico_voice_turn_realtime_initial_capture(turn));
    assert(!mosaico_voice_turn_start(turn, 30, 30));
    mosaico_voice_turn_stop(turn, 40);
    assert(!mosaico_voice_turn_boundary_waiting(turn));

    assert(mosaico_voice_turn_suppress_arm(turn));
    assert(mosaico_voice_turn_boundary_waiting(turn));
    assert(!mosaico_voice_turn_hard_close_waiting(turn, false));
    mosaico_voice_turn_retire_realtime_initial(turn);
    assert(mosaico_voice_turn_start(turn, 50, 50));
    assert(mosaico_voice_turn_start(turn, 55, 55));
    empty(turn);
    mosaico_voice_turn_stop(turn, 60);
    assert(!mosaico_voice_turn_boundary_waiting(turn));
    assert(mosaico_voice_turn_suppress_arm(turn));
    mosaico_voice_turn_disarm(turn);
    assert(!mosaico_voice_turn_boundary_waiting(turn));
    mosaico_voice_turn_destroy(turn);
}

static void physical_consent_wins_suppression(void)
{
    mosaico_voice_turn_t *turn = create();
    assert(mosaico_voice_turn_suppress_arm(turn));
    mosaico_voice_turn_arm(turn, 100, 100, false);
    consume_barge(turn, true);
    assert(mosaico_voice_turn_start(turn, 110, 110));
    mosaico_voice_turn_event_t event = mosaico_voice_turn_poll(turn, true);
    assert(event.have_start && !event.slot.local_wake && event.slot.start_seq == 100);
    mosaico_voice_turn_stop(turn, 200);
    assert(mosaico_voice_turn_poll(turn, false).have_stop);
    assert(mosaico_voice_turn_suppress_arm(turn));
    assert(mosaico_voice_turn_start(turn, 220, 220));
    mosaico_voice_turn_arm(turn, 300, 300, false);
    consume_barge(turn, true);
    assert(mosaico_voice_turn_start(turn, 310, 310));
    assert(mosaico_voice_turn_poll(turn, true).slot.start_seq == 300);
    mosaico_voice_turn_stop(turn, 400);
    assert(mosaico_voice_turn_poll(turn, false).have_stop);
    mosaico_voice_turn_destroy(turn);
}

static void reset_clears_bindings_but_keeps_new_arm(void)
{
    mosaico_voice_turn_t *turn = create();
    mosaico_voice_turn_arm(turn, 10, 10, true);
    assert(mosaico_voice_turn_start(turn, 20, 20));
    consume_barge(turn, true);
    assert(mosaico_voice_turn_poll(turn, true).have_start);
    mosaico_voice_turn_promote_pending(turn);
    mosaico_voice_turn_bind_realtime_initial(turn);
    mosaico_voice_turn_retire_tx(turn);
    assert(!mosaico_voice_turn_start(turn, 30, 30));
    mosaico_voice_turn_reset(turn);
    empty(turn);
    assert(!mosaico_voice_turn_boundary_waiting(turn));
    assert(!mosaico_voice_turn_realtime_initial_capture(turn));
    mosaico_voice_turn_arm(turn, 40, 40, false);
    assert(mosaico_voice_turn_arm_pending(turn));
    mosaico_voice_turn_disarm(turn);
    assert(!mosaico_voice_turn_arm_pending(turn));
    consume_barge(turn, true);
    assert(!mosaico_voice_turn_boundary_waiting(turn));
    mosaico_voice_turn_arm(turn, 50, 50, false);
    consume_barge(turn, true);
    assert(mosaico_voice_turn_start(turn, 60, 60));
    assert(mosaico_voice_turn_poll(turn, true).slot.start_seq == 50);
    mosaico_voice_turn_destroy(turn);
}

static void barge_generation_wrap(void)
{
    mosaico_voice_turn_t *turn = create();
    uint32_t before_wrap = 0;
    uint32_t after_wrap = 0;
    /* Exercise the real 23-bit generation boundary through production API. */
    for (uint32_t n = 1; n <= 0x800000u; ++n) {
        mosaico_voice_turn_arm(turn, n, n, false);
        consume_barge(turn, true);
        if (n >= 0x7fffffu) {
            assert(mosaico_voice_turn_start(turn, n, n));
            assert(mosaico_voice_turn_poll(turn, true).have_start);
            uint32_t snapshot = mosaico_voice_turn_pending_snapshot(turn);
            assert(snapshot != 0);
            if (n == 0x7fffffu) before_wrap = snapshot;
            else after_wrap = snapshot;
            mosaico_voice_turn_stop(turn, n + 1);
            assert(mosaico_voice_turn_poll(turn, false).have_stop);
        } else {
            mosaico_voice_turn_disarm(turn);
        }
    }
    assert(before_wrap != after_wrap);
    assert((before_wrap >> 9) == 0x7fffffu && (after_wrap >> 9) == 1);
    mosaico_voice_turn_destroy(turn);
}

int main(void)
{
    allocation_and_mailboxes();
    fifo_and_sequence_wrap();
    full_queue_preserves_fifo();
    armed_origin_and_replacement();
    active_press_barge_keeps_owner();
    pending_retirement_fences_old_stop();
    stale_tx_claim_cannot_retire_reused_slot();
    tx_retirement_leaves_queued_replacement();
    realtime_hard_close_and_suppression();
    physical_consent_wins_suppression();
    reset_clears_bindings_but_keeps_new_arm();
    barge_generation_wrap();
    assert(allocations == 0);
    puts("12 production turn-owner scenarios passed");
    return 0;
}
