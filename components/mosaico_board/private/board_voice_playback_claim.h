/**
 * Tokenized ownership for one serialized board playback claim.
 *
 * The board turn mutex owns every operation on this state. A token prevents a
 * preempted caller from releasing a later claim that happens to use the same
 * owner enum value.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t generation;
    uint64_t active_token;
} board_voice_playback_claim_t;

static inline uint64_t board_voice_playback_claim_begin(
        board_voice_playback_claim_t *claim)
{
    uint64_t token = claim->generation + 1u;
    if (token == 0) token = 1;
    claim->generation = token;
    claim->active_token = token;
    return token;
}

static inline void board_voice_playback_claim_invalidate(
        board_voice_playback_claim_t *claim)
{
    claim->active_token = 0;
}

static inline bool board_voice_playback_claim_release(
        board_voice_playback_claim_t *claim, uint64_t token)
{
    if (token == 0 || claim->active_token != token) return false;
    claim->active_token = 0;
    return true;
}
