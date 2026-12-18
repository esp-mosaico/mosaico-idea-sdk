#include "mosaico_wake_reference_envelope.h"

#include <string.h>

static size_t add_saturating_to_limit(size_t value,
                                      size_t increment,
                                      size_t limit)
{
    if (value >= limit || increment >= limit - value) {
        return limit;
    }
    return value + increment;
}

static void advance_envelope(mosaico_wake_reference_envelope_t *envelope,
                             size_t sample_count)
{
    if (envelope->level == 0 || sample_count == 0) return;

    if (envelope->hold_samples_remaining != 0) {
        const size_t held_samples = sample_count <
                envelope->hold_samples_remaining
                ? sample_count : envelope->hold_samples_remaining;
        envelope->hold_samples_remaining -= held_samples;
        sample_count -= held_samples;
    }
    if (sample_count == 0) return;

    envelope->release_samples_elapsed = add_saturating_to_limit(
            envelope->release_samples_elapsed, sample_count,
            MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_SAMPLES);
    const size_t remaining =
            MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_SAMPLES -
            envelope->release_samples_elapsed;
    envelope->level = (uint32_t)(
            ((uint64_t)envelope->release_peak_level * remaining) /
            MOSAICO_WAKE_REFERENCE_ENVELOPE_RELEASE_SAMPLES);
}

void mosaico_wake_reference_envelope_reset(
        mosaico_wake_reference_envelope_t *envelope)
{
    if (envelope != NULL) {
        memset(envelope, 0, sizeof(*envelope));
    }
}

uint32_t mosaico_wake_reference_envelope_process(
        mosaico_wake_reference_envelope_t *envelope,
        uint32_t reference_level,
        size_t sample_count)
{
    if (envelope == NULL) return 0;

    advance_envelope(envelope, sample_count);
    if (reference_level != 0 && reference_level >= envelope->level) {
        envelope->level = reference_level;
        envelope->release_peak_level = reference_level;
        envelope->hold_samples_remaining =
                MOSAICO_WAKE_REFERENCE_ENVELOPE_HOLD_SAMPLES;
        envelope->release_samples_elapsed = 0;
    }
    return envelope->level;
}
