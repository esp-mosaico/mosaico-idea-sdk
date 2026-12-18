/**
 * One bounded delayed callback owned by the existing board-audio task.
 *
 * Callers serialize this small state externally. The token is carried back to
 * the voice owner so an expired callback can never clear a replacement claim.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t token;
    uint32_t deadline_tick;
} board_audio_playback_tail_state_t;

static inline void board_audio_playback_tail_schedule(
        board_audio_playback_tail_state_t *state,
        uint64_t token,
        uint32_t now_tick,
        uint32_t drain_ticks)
{
    if (state == NULL || token == 0) return;
    state->deadline_tick = now_tick + drain_ticks;
    state->token = token;
}

static inline void board_audio_playback_tail_cancel(
        board_audio_playback_tail_state_t *state)
{
    if (state == NULL) return;
    state->token = 0;
    state->deadline_tick = 0;
}

static inline bool board_audio_playback_tail_take_due(
        board_audio_playback_tail_state_t *state,
        uint32_t now_tick,
        uint64_t *out_token)
{
    if (state == NULL || out_token == NULL || state->token == 0 ||
            (int32_t)(now_tick - state->deadline_tick) < 0) {
        return false;
    }
    *out_token = state->token;
    board_audio_playback_tail_cancel(state);
    return true;
}
