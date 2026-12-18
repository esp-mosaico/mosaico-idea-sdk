/** Pure fixed-period RMNM feature extraction used by the capture owner. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_MICROPHONE_FEATURE_CHANNELS 2u
#define BOARD_MICROPHONE_RMNM_CHANNELS 2u  /* [MOSAICO] interleaved MR */

typedef struct {
    uint16_t microphone_rms_pcm[BOARD_MICROPHONE_FEATURE_CHANNELS];
    uint16_t microphone_peak_pcm[BOARD_MICROPHONE_FEATURE_CHANNELS];
    uint16_t reference_rms_pcm;
} board_microphone_features_t;

/**
 * Calculate DC-removed features from fixed-order RMNM PCM16 frames.
 *
 * Microphone slots are indices 1 and 3. Playback reference is index 0.
 */
bool board_microphone_features_calculate(
        const int16_t *rmnm,
        size_t sample_count,
        board_microphone_features_t *out);

#ifdef __cplusplus
}
#endif
