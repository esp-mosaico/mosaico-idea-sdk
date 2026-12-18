/**
 * Lock-free playback admission generation.
 *
 * Bit zero records whether the current generation is admitted and bit one is
 * a sticky codec-mute request. The remaining bits advance for every prepare or
 * cancel transition. Playback tokens exclude the sticky bit, so applying a
 * pending mute never invalidates the current admitted generation and a later
 * prepare cannot hide a mute that still has to drain old DMA samples.
 */
#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>

typedef uint32_t board_audio_playback_epoch_t;

#define BOARD_AUDIO_PLAYBACK_EPOCH_INVALID UINT32_C(0)
#define BOARD_AUDIO_PLAYBACK_EPOCH_ALLOWED UINT32_C(1)
#define BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED UINT32_C(2)
#define BOARD_AUDIO_PLAYBACK_EPOCH_GENERATION_SHIFT 2u
#define BOARD_AUDIO_PLAYBACK_EPOCH_GENERATION_MAX \
    (UINT32_MAX >> BOARD_AUDIO_PLAYBACK_EPOCH_GENERATION_SHIFT)

typedef struct {
    _Atomic uint32_t state;
} board_audio_playback_epoch_state_t;

static inline uint32_t board_audio_playback_epoch_next(uint32_t current,
                                                       bool allowed,
                                                       bool request_mute)
{
    uint32_t generation =
            (current >> BOARD_AUDIO_PLAYBACK_EPOCH_GENERATION_SHIFT) + 1u;
    if (generation == 0 ||
            generation > BOARD_AUDIO_PLAYBACK_EPOCH_GENERATION_MAX) {
        generation = 1;
    }
    uint32_t flags = allowed ? BOARD_AUDIO_PLAYBACK_EPOCH_ALLOWED : 0u;
    if (request_mute ||
            (current & BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED) != 0) {
        flags |= BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED;
    }
    return (generation << BOARD_AUDIO_PLAYBACK_EPOCH_GENERATION_SHIFT) |
           flags;
}

static inline uint32_t board_audio_playback_epoch_transition(
        board_audio_playback_epoch_state_t *state,
        bool allowed,
        bool request_mute)
{
    uint32_t current = atomic_load_explicit(&state->state,
                                            memory_order_acquire);
    uint32_t next;
    do {
        next = board_audio_playback_epoch_next(current, allowed,
                                                request_mute);
    } while (!atomic_compare_exchange_weak_explicit(
            &state->state, &current, next,
            memory_order_acq_rel, memory_order_acquire));
    return next;
}

static inline board_audio_playback_epoch_t board_audio_playback_epoch_begin(
        board_audio_playback_epoch_state_t *state)
{
    return board_audio_playback_epoch_transition(state, true, false) &
           ~BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED;
}

static inline void board_audio_playback_epoch_cancel(
        board_audio_playback_epoch_state_t *state)
{
    (void)board_audio_playback_epoch_transition(state, false, true);
}

/* Cancel only the exact admitted generation. This is the safe primitive for
 * delayed cleanup: a replacement TTS/product generation must remain untouched
 * even if the old caller resumes after that replacement was admitted. */
static inline bool board_audio_playback_epoch_cancel_if_matches(
        board_audio_playback_epoch_state_t *state,
        board_audio_playback_epoch_t epoch)
{
    uint32_t current = atomic_load_explicit(&state->state,
                                            memory_order_acquire);
    for (;;) {
        if (epoch == BOARD_AUDIO_PLAYBACK_EPOCH_INVALID ||
                (epoch & BOARD_AUDIO_PLAYBACK_EPOCH_ALLOWED) == 0 ||
                (current & ~BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED) !=
                        epoch) {
            return false;
        }
        uint32_t next = board_audio_playback_epoch_next(current, false, true);
        if (atomic_compare_exchange_weak_explicit(
                    &state->state, &current, next,
                    memory_order_acq_rel, memory_order_acquire)) {
            return true;
        }
    }
}

static inline bool board_audio_playback_epoch_matches(
        const board_audio_playback_epoch_state_t *state,
        board_audio_playback_epoch_t epoch)
{
    uint32_t current = atomic_load_explicit(&state->state,
                                            memory_order_acquire);
    return epoch != BOARD_AUDIO_PLAYBACK_EPOCH_INVALID &&
           (epoch & BOARD_AUDIO_PLAYBACK_EPOCH_ALLOWED) != 0 &&
           (current & ~BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED) == epoch;
}

static inline bool board_audio_playback_epoch_is_allowed(
        const board_audio_playback_epoch_state_t *state)
{
    return (atomic_load_explicit(&state->state, memory_order_acquire) &
            BOARD_AUDIO_PLAYBACK_EPOCH_ALLOWED) != 0;
}

static inline bool board_audio_playback_epoch_mute_requested(
        const board_audio_playback_epoch_state_t *state)
{
    return (atomic_load_explicit(&state->state, memory_order_acquire) &
            BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED) != 0;
}

static inline bool board_audio_playback_epoch_take_mute_request(
        board_audio_playback_epoch_state_t *state)
{
    uint32_t current = atomic_load_explicit(&state->state,
                                            memory_order_acquire);
    while ((current & BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED) != 0) {
        uint32_t cleared =
                current & ~BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED;
        if (atomic_compare_exchange_weak_explicit(
                    &state->state, &current, cleared,
                    memory_order_acq_rel, memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

static inline void board_audio_playback_epoch_restore_mute_request(
        board_audio_playback_epoch_state_t *state)
{
    atomic_fetch_or_explicit(&state->state,
                             BOARD_AUDIO_PLAYBACK_EPOCH_MUTE_REQUESTED,
                             memory_order_acq_rel);
}
