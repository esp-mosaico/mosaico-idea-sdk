#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

#include "board_product_stream_playback_admission.h"

int main(void)
{
    board_product_stream_playback_admission_t admission = {0};
    const board_audio_playback_epoch_t first_playback = 5;
    const board_audio_playback_epoch_t replacement_playback = 9;

    board_product_stream_playback_admission_record(
            &admission, first_playback, 10, 20);
    assert(board_product_stream_playback_admission_matches(
            &admission, 10, 20));
    assert(board_product_stream_playback_admission_take_if_matches(
            &admission, 10, 21) == BOARD_AUDIO_PLAYBACK_EPOCH_INVALID);
    assert(board_product_stream_playback_admission_matches(
            &admission, 10, 20));

    board_product_stream_playback_admission_record(
            &admission, replacement_playback, 11, 22);
    /* Delayed cleanup from the old lifecycle/focus pair is a no-op. */
    assert(board_product_stream_playback_admission_take_if_matches(
            &admission, 10, 20) == BOARD_AUDIO_PLAYBACK_EPOCH_INVALID);
    assert(board_product_stream_playback_admission_matches(
            &admission, 11, 22));
    assert(board_product_stream_playback_admission_take_if_matches(
            &admission, 11, 22) == replacement_playback);
    assert(!board_product_stream_playback_admission_matches(
            &admission, 11, 22));

    puts("board product stream playback admission tests passed");
    return 0;
}
