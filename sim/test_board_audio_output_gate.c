#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "board_audio_output_gate.h"

static void test_unmuted_pcm_is_expanded_without_gain_change(void)
{
    const int16_t mono[] = { INT16_MIN, -1, 0, 1, INT16_MAX };
    int32_t stereo[sizeof(mono) / sizeof(mono[0]) * 2u] = {0};

    board_audio_output_render_stereo(
            stereo, mono, sizeof(mono) / sizeof(mono[0]), false);

    for (size_t index = 0; index < sizeof(mono) / sizeof(mono[0]); index++) {
        const int32_t expected = (int32_t)mono[index] * 65536;
        assert(stereo[2u * index] == expected);
        assert(stereo[2u * index + 1u] == expected);
    }
}

static void test_master_mute_renders_only_zero_pcm(void)
{
    const int16_t mono[] = { INT16_MIN, -1234, 1234, INT16_MAX };
    int32_t stereo[sizeof(mono) / sizeof(mono[0]) * 2u];

    board_audio_output_render_stereo(
            stereo, mono, sizeof(mono) / sizeof(mono[0]), true);

    for (size_t index = 0; index < sizeof(stereo) / sizeof(stereo[0]); index++) {
        assert(stereo[index] == 0);
    }
}

static void test_late_mute_overwrites_an_already_rendered_chunk(void)
{
    const int16_t mono[] = { 111, -222, 333 };
    int32_t stereo[sizeof(mono) / sizeof(mono[0]) * 2u];

    board_audio_output_render_stereo(
            stereo, mono, sizeof(mono) / sizeof(mono[0]), false);
    board_audio_output_force_silence(
            stereo, sizeof(mono) / sizeof(mono[0]));

    for (size_t index = 0; index < sizeof(stereo) / sizeof(stereo[0]); index++) {
        assert(stereo[index] == 0);
    }
}

int main(void)
{
    test_unmuted_pcm_is_expanded_without_gain_change();
    test_master_mute_renders_only_zero_pcm();
    test_late_mute_overwrites_an_already_rendered_chunk();
    puts("board audio output gate tests passed");
    return 0;
}
