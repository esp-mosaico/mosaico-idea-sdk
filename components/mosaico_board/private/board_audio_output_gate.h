/**
 * Software master-mute gate for the board playback path.
 *
 * Codec volume remains the normal hardware gain control, but an I2C failure
 * must not turn a logical volume of zero into audible output.  The playback
 * owner therefore renders silence into the exact DMA buffer that would have
 * carried PCM while master mute is active.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline void board_audio_output_render_stereo(
        int32_t *stereo,
        const int16_t *mono,
        size_t frame_count,
        bool master_muted)
{
    for (size_t index = 0; index < frame_count; index++) {
        const int32_t sample = master_muted ? 0 :
                (int32_t)mono[index] * 65536;
        stereo[2u * index] = sample;
        stereo[2u * index + 1u] = sample;
    }
}

static inline void board_audio_output_force_silence(
        int32_t *stereo,
        size_t frame_count)
{
    for (size_t index = 0; index < frame_count * 2u; index++) {
        stereo[index] = 0;
    }
}
