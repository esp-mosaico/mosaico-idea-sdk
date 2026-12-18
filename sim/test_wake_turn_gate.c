#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include "mosaico_wake_turn_gate.h"

static void test_lock_key_request_uses_only_the_manual_gate(void)
{
    /* A product that denies the wake word but allows manual turns: the board
     * closes the wake-word gate and opens the manual one. */
    assert(mosaico_wake_turn_gate_open(true, false, true));
    assert(mosaico_wake_turn_gate_open(true, true, true));
    /* The wake-word gate alone never admits a lock-key request. */
    assert(!mosaico_wake_turn_gate_open(true, true, false));
    assert(!mosaico_wake_turn_gate_open(true, false, false));
}

static void test_detectors_use_only_the_wake_word_gate(void)
{
    assert(mosaico_wake_turn_gate_open(false, true, false));
    assert(mosaico_wake_turn_gate_open(false, true, true));
    /* An open manual gate never admits a WakeNet or speech-barge turn. */
    assert(!mosaico_wake_turn_gate_open(false, false, true));
    assert(!mosaico_wake_turn_gate_open(false, false, false));
}

static void test_wakenet_stays_off_behind_a_closed_wake_word_gate(void)
{
    for (unsigned state = 0; state < 8u; state++) {
        const bool turn_active = (state & 1u) != 0;
        const bool followup_pending = (state & 2u) != 0;
        const bool rearm_blocked = (state & 4u) != 0;
        /* Only the manual gate open: the keyword detector stays off in every
         * turn, follow-up and rearm state. */
        assert(!mosaico_wake_wakenet_armed(
                false, turn_active, followup_pending, rearm_blocked));
        /* Behind an open wake-word gate it listens only while idle. */
        assert(mosaico_wake_wakenet_armed(
                       true, turn_active, followup_pending, rearm_blocked) ==
               (!turn_active && !followup_pending && !rearm_blocked));
    }
}

int main(void)
{
    test_lock_key_request_uses_only_the_manual_gate();
    test_detectors_use_only_the_wake_word_gate();
    test_wakenet_stays_off_behind_a_closed_wake_word_gate();
    puts("wake turn gate tests passed");
    return 0;
}
