#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

#include "board_audio_playback_epoch.h"

static void test_cancel_then_prepare_does_not_revive_old_caller(void)
{
    board_audio_playback_epoch_state_t state = {0};
    board_audio_playback_epoch_t first =
            board_audio_playback_epoch_begin(&state);
    assert(board_audio_playback_epoch_matches(&state, first));

    board_audio_playback_epoch_cancel(&state);
    assert(!board_audio_playback_epoch_matches(&state, first));
    assert(!board_audio_playback_epoch_is_allowed(&state));
    assert(board_audio_playback_epoch_mute_requested(&state));

    board_audio_playback_epoch_t replacement =
            board_audio_playback_epoch_begin(&state);
    assert(replacement != first);
    assert(board_audio_playback_epoch_is_allowed(&state));
    assert(board_audio_playback_epoch_matches(&state, replacement));
    assert(!board_audio_playback_epoch_matches(&state, first));
    assert(board_audio_playback_epoch_mute_requested(&state));
    assert(board_audio_playback_epoch_take_mute_request(&state));
    assert(!board_audio_playback_epoch_mute_requested(&state));
    assert(!board_audio_playback_epoch_take_mute_request(&state));
    assert(board_audio_playback_epoch_matches(&state, replacement));

    board_audio_playback_epoch_restore_mute_request(&state);
    assert(board_audio_playback_epoch_mute_requested(&state));
    assert(board_audio_playback_epoch_matches(&state, replacement));
}

static void test_one_epoch_supports_continuous_tts_chunks(void)
{
    board_audio_playback_epoch_state_t state = {0};
    board_audio_playback_epoch_t tts =
            board_audio_playback_epoch_begin(&state);
    for (unsigned chunk = 0; chunk < 128; chunk++) {
        assert(board_audio_playback_epoch_matches(&state, tts));
    }

    board_audio_playback_epoch_t next_turn =
            board_audio_playback_epoch_begin(&state);
    assert(next_turn != tts);
    assert(!board_audio_playback_epoch_matches(&state, tts));
    assert(board_audio_playback_epoch_matches(&state, next_turn));
}

static void test_delayed_conditional_cancel_cannot_stop_replacement(void)
{
    board_audio_playback_epoch_state_t state = {0};
    board_audio_playback_epoch_t old =
            board_audio_playback_epoch_begin(&state);
    board_audio_playback_epoch_t replacement =
            board_audio_playback_epoch_begin(&state);

    assert(!board_audio_playback_epoch_cancel_if_matches(&state, old));
    assert(board_audio_playback_epoch_matches(&state, replacement));
    assert(!board_audio_playback_epoch_mute_requested(&state));
    assert(board_audio_playback_epoch_cancel_if_matches(&state, replacement));
    assert(!board_audio_playback_epoch_matches(&state, replacement));
    assert(board_audio_playback_epoch_mute_requested(&state));
    assert(!board_audio_playback_epoch_cancel_if_matches(
            &state, BOARD_AUDIO_PLAYBACK_EPOCH_INVALID));
}

static void test_generation_wrap_never_uses_the_invalid_epoch(void)
{
    board_audio_playback_epoch_state_t state = {
        .state = ATOMIC_VAR_INIT(UINT32_MAX),
    };
    board_audio_playback_epoch_t wrapped =
            board_audio_playback_epoch_begin(&state);
    assert(wrapped != BOARD_AUDIO_PLAYBACK_EPOCH_INVALID);
    assert(wrapped != UINT32_MAX);
    assert(board_audio_playback_epoch_matches(&state, wrapped));
}

int main(void)
{
    test_cancel_then_prepare_does_not_revive_old_caller();
    test_one_epoch_supports_continuous_tts_chunks();
    test_delayed_conditional_cancel_cannot_stop_replacement();
    test_generation_wrap_never_uses_the_invalid_epoch();
    puts("board audio playback epoch tests passed");
    return 0;
}
