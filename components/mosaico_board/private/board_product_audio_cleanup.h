#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool service_ready;
    bool stream_open;
    bool stream_reserved;
    bool stream_running;
    bool worker_live;
    bool queue_live;
    uint32_t focus_callbacks;
    uint32_t writers;
    uint32_t stream_handle;
} board_product_audio_cleanup_state_t;

static inline bool board_product_audio_cleanup_matches(
        const board_product_audio_cleanup_state_t *state,
        uint32_t stream)
{
    return state != NULL && stream != 0 &&
           !state->stream_open && state->stream_reserved &&
           state->stream_handle == stream;
}

static inline bool board_product_audio_cleanup_ready(
        const board_product_audio_cleanup_state_t *state,
        uint32_t stream)
{
    return board_product_audio_cleanup_matches(state, stream) &&
           !state->stream_running && !state->worker_live &&
           state->focus_callbacks == 0 && state->writers == 0;
}

static inline bool board_product_audio_shutdown_reclaimed(
        const board_product_audio_cleanup_state_t *state)
{
    return state != NULL && !state->service_ready &&
           !state->stream_open && !state->stream_reserved &&
           !state->stream_running && !state->worker_live &&
           !state->queue_live && state->focus_callbacks == 0 &&
           state->writers == 0 &&
           state->stream_handle == 0;
}
