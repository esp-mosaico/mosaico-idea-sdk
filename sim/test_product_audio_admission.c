#include <assert.h>
#include <stdio.h>

#include "board_product_audio_admission.h"

int main(void)
{
    board_product_audio_admission_state_t state = {
        .stream_open = true,
        .stream_running = true,
        .focus_available = true,
        .lifecycle_epoch = 17,
        .focus_epoch = 41,
    };

    assert(board_product_audio_admission_allows(&state, 17, 41));

    /* The worker observed epoch 41, then a complete false->true focus cycle
     * happened before voice-lock admission. Availability alone is not enough. */
    state.focus_available = false;
    state.focus_epoch++;
    state.focus_available = true;
    assert(!board_product_audio_admission_allows(&state, 17, 41));
    assert(board_product_audio_admission_allows(&state, 17, 42));

    /* A close invalidates an already dequeued period. A later reopen may be
     * available, but it belongs to a different lifecycle. */
    state.stream_open = false;
    state.stream_running = false;
    state.lifecycle_epoch++;
    assert(!board_product_audio_admission_allows(&state, 17, 42));
    state.stream_open = true;
    state.stream_running = true;
    assert(!board_product_audio_admission_allows(&state, 17, 42));
    assert(board_product_audio_admission_allows(&state, 18, 42));

    puts("product audio admission tests passed");
    return 0;
}
