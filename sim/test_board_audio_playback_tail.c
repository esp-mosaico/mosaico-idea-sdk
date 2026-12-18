#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "board_audio_playback_tail.h"

static void test_tail_waits_for_deadline(void)
{
    board_audio_playback_tail_state_t state = {0};
    uint64_t token = 0;
    board_audio_playback_tail_schedule(&state, UINT64_C(0x101), 100, 9);
    assert(!board_audio_playback_tail_take_due(&state, 108, &token));
    assert(state.token == UINT64_C(0x101));
    assert(board_audio_playback_tail_take_due(&state, 109, &token));
    assert(token == UINT64_C(0x101));
    assert(state.token == 0);
}

static void test_replacement_and_cancel_are_token_safe(void)
{
    board_audio_playback_tail_state_t state = {0};
    uint64_t token = 0;
    board_audio_playback_tail_schedule(&state, UINT64_C(0x201), 200, 5);
    board_audio_playback_tail_schedule(&state, UINT64_C(0x202), 202, 10);
    assert(!board_audio_playback_tail_take_due(&state, 205, &token));
    assert(board_audio_playback_tail_take_due(&state, 212, &token));
    assert(token == UINT64_C(0x202));

    board_audio_playback_tail_schedule(&state, UINT64_C(0x203), 300, 10);
    board_audio_playback_tail_cancel(&state);
    assert(!board_audio_playback_tail_take_due(&state, 400, &token));
}

static void test_deadline_handles_tick_wrap(void)
{
    board_audio_playback_tail_state_t state = {0};
    uint64_t token = 0;
    board_audio_playback_tail_schedule(
            &state, UINT64_C(0x301), UINT32_MAX - 4u, 10u);
    assert(!board_audio_playback_tail_take_due(&state, 4u, &token));
    assert(board_audio_playback_tail_take_due(&state, 5u, &token));
    assert(token == UINT64_C(0x301));
}

int main(void)
{
    test_tail_waits_for_deadline();
    test_replacement_and_cancel_are_token_safe();
    test_deadline_handles_tick_wrap();
    puts("board audio playback tail tests passed");
    return 0;
}
