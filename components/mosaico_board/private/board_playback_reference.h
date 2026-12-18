/**
 * Multi-source playback-reference arbitration for the shared AFE input.
 *
 * Source updates are atomic because stream focus callbacks and short product
 * effects can run on different cores. The sink is notified only when the
 * aggregate active state changes. Publishing is repeated if the source mask
 * changes while the sink is being updated, so a stale false/true value cannot
 * become the final AFE state.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

#define BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT UINT32_C(1)
#define BOARD_PLAYBACK_REFERENCE_PRODUCT_STREAM UINT32_C(2)
/* XiaoZhi TTS response playback: keeps AEC live for WakeNet so the
 * wake word can barge into a speaking reply. */
#define BOARD_PLAYBACK_REFERENCE_VOICE UINT32_C(4)

typedef struct {
    _Atomic uint32_t sources;
} board_playback_reference_state_t;

typedef void (*board_playback_reference_apply_t)(bool active, void *context);

static inline uint32_t board_playback_reference_sources(
        const board_playback_reference_state_t *state)
{
    return atomic_load_explicit(&state->sources, memory_order_acquire);
}

static inline void board_playback_reference_set(
        board_playback_reference_state_t *state,
        uint32_t source,
        bool active,
        board_playback_reference_apply_t apply,
        void *context)
{
    uint32_t previous_sources;
    uint32_t updated_sources;
    if (active) {
        previous_sources = atomic_fetch_or_explicit(
                &state->sources, source, memory_order_acq_rel);
        updated_sources = previous_sources | source;
    } else {
        previous_sources = atomic_fetch_and_explicit(
                &state->sources, ~source, memory_order_acq_rel);
        updated_sources = previous_sources & ~source;
    }

    if ((previous_sources != 0) == (updated_sources != 0)) {
        return;
    }

    uint32_t applied_sources;
    do {
        applied_sources = board_playback_reference_sources(state);
        apply(applied_sources != 0, context);
    } while (applied_sources != board_playback_reference_sources(state));
}
