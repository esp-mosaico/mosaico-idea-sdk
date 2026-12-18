#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include "board_voice_wake_admission.h"

static void test_phase_admission(void)
{
    /* A wake word is accepted while idle, blocked while processing, and may
     * replace a reply only after the speaking phase authorizes it. */
    assert(board_voice_wake_phase_allows(false, false, false));
    assert(!board_voice_wake_phase_allows(false, true, false));
    assert(board_voice_wake_phase_allows(false, true, true));

    /* A delayed arbitrary-speech callback must never open an idle turn, even
     * if it retained either half of an older SPEAKING snapshot. */
    assert(!board_voice_wake_phase_allows(true, false, false));
    assert(!board_voice_wake_phase_allows(true, false, true));
    assert(!board_voice_wake_phase_allows(true, true, false));
    assert(board_voice_wake_phase_allows(true, true, true));
}

static void test_each_origin_has_its_own_permission(void)
{
    /* The lock-key hold is a manual request. */
    assert(board_voice_wake_origin_allowed(
            BOARD_VOICE_WAKE_ORIGIN_MANUAL, false, true));
    assert(!board_voice_wake_origin_allowed(
            BOARD_VOICE_WAKE_ORIGIN_MANUAL, true, false));
    /* The detectors run under the wake-word permission. */
    assert(board_voice_wake_origin_allowed(
            BOARD_VOICE_WAKE_ORIGIN_KEYWORD, true, false));
    assert(!board_voice_wake_origin_allowed(
            BOARD_VOICE_WAKE_ORIGIN_KEYWORD, false, true));
    assert(board_voice_wake_origin_allowed(
            BOARD_VOICE_WAKE_ORIGIN_SPEECH_BARGE, true, false));
    assert(!board_voice_wake_origin_allowed(
            BOARD_VOICE_WAKE_ORIGIN_SPEECH_BARGE, false, true));
}

static void test_wake_denied_product_keeps_only_the_lock_key_gate(void)
{
    /* Idle and ready. */
    board_voice_wake_gates_t gates = board_voice_wake_gates(
            true, false, false, true, false, false, true);
    assert(!gates.wake && !gates.speech_barge && gates.manual);
    /* A replaceable reply. */
    gates = board_voice_wake_gates(false, true, true, true, false, false, true);
    assert(!gates.wake && !gates.speech_barge && gates.manual);
    /* Processing, a capture owner, a stopped service or no XiaoZhi. */
    gates = board_voice_wake_gates(true, true, false, true, false, false, true);
    assert(!gates.manual);
    gates = board_voice_wake_gates(true, false, false, true, true, false, true);
    assert(!gates.manual);
    gates = board_voice_wake_gates(true, false, false, false, false, false, true);
    assert(!gates.manual);
    gates = board_voice_wake_gates(false, false, false, true, false, false, true);
    assert(!gates.manual);
}

static void test_wake_gate_is_unchanged_and_gates_agree(void)
{
    for (unsigned state = 0; state < 128u; state++) {
        const bool voice_ready = (state & 1u) != 0;
        const bool busy = (state & 2u) != 0;
        const bool barge = (state & 4u) != 0;
        const bool service = (state & 8u) != 0;
        const bool owner_blocks = (state & 16u) != 0;
        const bool wake_allowed = (state & 32u) != 0;
        const bool manual_allowed = (state & 64u) != 0;
        const board_voice_wake_gates_t gates = board_voice_wake_gates(
                voice_ready, busy, barge, service, owner_blocks,
                wake_allowed, manual_allowed);
        /* The formula the board used before the lock-key gate existed. */
        const bool previous_wake =
                ((voice_ready && !busy) || barge) && service &&
                wake_allowed && !owner_blocks;
        assert(gates.wake == previous_wake);
        assert(gates.speech_barge == (busy && barge && previous_wake));
        /* With the same permission both gates open and close together. */
        if (wake_allowed == manual_allowed) {
            assert(gates.manual == gates.wake);
        }
        if (!manual_allowed) assert(!gates.manual);
        if (!wake_allowed) assert(!gates.wake && !gates.speech_barge);
    }
}

int main(void)
{
    test_phase_admission();
    test_each_origin_has_its_own_permission();
    test_wake_denied_product_keeps_only_the_lock_key_gate();
    test_wake_gate_is_unchanged_and_gates_agree();
    puts("board voice wake admission tests passed");
    return 0;
}
