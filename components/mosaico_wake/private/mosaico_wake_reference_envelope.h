#pragma once

#include <stddef.h>
#include <stdint.h>

#define MOSAICO_WAKE_REFERENCE_ENVELOPE_SAMPLE_RATE_HZ 16000u
#define MOSAICO_WAKE_REFERENCE_ENVELOPE_HOLD_MS 192u
#define MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_MS 512u

#define MOSAICO_WAKE_REFERENCE_ENVELOPE_HOLD_SAMPLES \
    ((MOSAICO_WAKE_REFERENCE_ENVELOPE_SAMPLE_RATE_HZ * \
      MOSAICO_WAKE_REFERENCE_ENVELOPE_HOLD_MS) / 1000u)
#define MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_SAMPLES \
    ((MOSAICO_WAKE_REFERENCE_ENVELOPE_SAMPLE_RATE_HZ * \
      MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_MS) / 1000u)

/**
 * Sample-clocked peak envelope for the playback reference.
 *
 * A nonzero reference at or above the current envelope attacks immediately
 * and restarts the peak hold. After the hold expires, the peak releases
 * linearly to zero. A lower live reference floors that release and becomes a
 * new held level when the release reaches it.
 *
 * sample_count is elapsed 16 kHz stream time since the preceding observation,
 * so splitting a constant-level chunk does not change the resulting state.
 * The caller owns serialization.
 */
typedef struct {
    uint32_t level;
    uint32_t release_peak_level;
    size_t hold_samples_remaining;
    size_t release_samples_elapsed;
} mosaico_wake_reference_envelope_t;

/** Clear the envelope immediately. */
void mosaico_wake_reference_envelope_reset(
        mosaico_wake_reference_envelope_t *envelope);

/** Advance the envelope and return the level for the latest observation. */
uint32_t mosaico_wake_reference_envelope_process(
        mosaico_wake_reference_envelope_t *envelope,
        uint32_t reference_level,
        size_t sample_count);
