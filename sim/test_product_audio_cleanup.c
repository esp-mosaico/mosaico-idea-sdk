#include <assert.h>
#include <stdio.h>

#include "board_product_audio_cleanup.h"

int main(void)
{
    const uint32_t first_stream = UINT32_C(0x1201);
    board_product_audio_cleanup_state_t state = {
        .service_ready = true,
        .stream_open = true,
        .stream_reserved = false,
        .stream_running = true,
        .worker_live = true,
        .queue_live = true,
        .focus_callbacks = 0,
        .writers = 0,
        .stream_handle = first_stream,
    };

    assert(!board_product_audio_cleanup_matches(&state, first_stream));

    /* The first close invalidates admission but retains identity and storage
     * when its bounded worker join times out. */
    state.stream_reserved = true;
    state.stream_open = false;
    state.stream_running = false;
    assert(board_product_audio_cleanup_matches(&state, first_stream));
    assert(!board_product_audio_cleanup_ready(&state, first_stream));

    /* A writer or focus callback also prevents deletion after worker exit. */
    state.worker_live = false;
    state.writers = 1;
    assert(!board_product_audio_cleanup_ready(&state, first_stream));
    state.writers = 0;
    state.focus_callbacks = 1;
    assert(!board_product_audio_cleanup_ready(&state, first_stream));
    state.focus_callbacks = 0;
    assert(board_product_audio_cleanup_ready(&state, first_stream));

    /* Shutdown must not reinterpret a live or merely public-clean session as
     * reclaimed. Only the post-finalize, admission-closed state is idempotent. */
    assert(!board_product_audio_shutdown_reclaimed(&state));
    state.stream_reserved = false;
    state.stream_handle = 0;
    state.queue_live = false;
    assert(!board_product_audio_shutdown_reclaimed(&state));
    state.service_ready = false;
    assert(board_product_audio_shutdown_reclaimed(&state));
    state.queue_live = true;
    assert(!board_product_audio_shutdown_reclaimed(&state));
    state.queue_live = false;
    state.worker_live = true;
    assert(!board_product_audio_shutdown_reclaimed(&state));
    state.worker_live = false;
    assert(board_product_audio_shutdown_reclaimed(&state));
    state.focus_callbacks = 1;
    assert(!board_product_audio_shutdown_reclaimed(&state));
    state.focus_callbacks = 0;
    assert(board_product_audio_shutdown_reclaimed(&state));

    /* Successful retry cleanup releases the reservation. A later open gets a
     * different generation and cannot be mistaken for the timed-out close. */
    assert(!board_product_audio_cleanup_matches(&state, first_stream));
    const uint32_t second_stream = UINT32_C(0x1301);
    state.service_ready = true;
    state.stream_open = true;
    state.stream_running = true;
    state.worker_live = true;
    state.queue_live = true;
    state.stream_handle = second_stream;
    assert(!board_product_audio_cleanup_matches(&state, first_stream));

    puts("product audio cleanup tests passed");
    return 0;
}
