/**
 * Pure admission predicate for one continuous product-audio period.
 *
 * The device implementation takes this snapshot while holding the voice turn
 * lock. Keeping the predicate target-neutral lets the simulator exercise the
 * false->true focus and close/reopen interleavings without FreeRTOS mocks.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool stream_open;
    bool stream_running;
    bool focus_available;
    uint32_t lifecycle_epoch;
    uint32_t focus_epoch;
} board_product_audio_admission_state_t;

static inline bool board_product_audio_admission_allows(
        const board_product_audio_admission_state_t *state,
        uint32_t expected_lifecycle_epoch,
        uint32_t expected_focus_epoch)
{
    return state != NULL && state->stream_open && state->stream_running &&
           state->focus_available &&
           state->lifecycle_epoch == expected_lifecycle_epoch &&
           state->focus_epoch == expected_focus_epoch;
}
