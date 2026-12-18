/**
 * Turn-lock-owned identity for one continuous-product playback admission.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_audio_playback_epoch.h"

typedef struct {
    board_audio_playback_epoch_t playback_epoch;
    uint32_t lifecycle_epoch;
    uint32_t focus_epoch;
} board_product_stream_playback_admission_t;

static inline void board_product_stream_playback_admission_record(
        board_product_stream_playback_admission_t *admission,
        board_audio_playback_epoch_t playback_epoch,
        uint32_t lifecycle_epoch,
        uint32_t focus_epoch)
{
    admission->playback_epoch = playback_epoch;
    admission->lifecycle_epoch = lifecycle_epoch;
    admission->focus_epoch = focus_epoch;
}

static inline bool board_product_stream_playback_admission_matches(
        const board_product_stream_playback_admission_t *admission,
        uint32_t lifecycle_epoch,
        uint32_t focus_epoch)
{
    return admission->playback_epoch != BOARD_AUDIO_PLAYBACK_EPOCH_INVALID &&
           admission->lifecycle_epoch == lifecycle_epoch &&
           admission->focus_epoch == focus_epoch;
}

static inline board_audio_playback_epoch_t
board_product_stream_playback_admission_take(
        board_product_stream_playback_admission_t *admission)
{
    board_audio_playback_epoch_t playback_epoch = admission->playback_epoch;
    admission->playback_epoch = BOARD_AUDIO_PLAYBACK_EPOCH_INVALID;
    admission->lifecycle_epoch = 0;
    admission->focus_epoch = 0;
    return playback_epoch;
}

static inline board_audio_playback_epoch_t
board_product_stream_playback_admission_take_if_matches(
        board_product_stream_playback_admission_t *admission,
        uint32_t lifecycle_epoch,
        uint32_t focus_epoch)
{
    if (!board_product_stream_playback_admission_matches(
                admission, lifecycle_epoch, focus_epoch)) {
        return BOARD_AUDIO_PLAYBACK_EPOCH_INVALID;
    }
    return board_product_stream_playback_admission_take(admission);
}
