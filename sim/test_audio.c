// SPDX-License-Identifier: Apache-2.0
#include "mosaico_audio.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t frame_peak(const int16_t pcm[MOSAICO_AUDIO_FRAME_SAMPLES])
{
    uint32_t peak = 0u;
    for (unsigned i = 0; i < MOSAICO_AUDIO_FRAME_SAMPLES; ++i) {
        uint32_t ab = (uint32_t)abs((int)pcm[i]);
        if (ab > peak) peak = ab;
    }
    return peak;
}

static void test_synth_and_sfx(void)
{
    mosaico_audio_t a;
    mosaico_audio_init(&a);
    int16_t out[MOSAICO_AUDIO_FRAME_SAMPLES];

    /* Idle engine renders silence and returns false */
    assert(!mosaico_audio_render_frame(&a, out, 0.8f));
    assert(frame_peak(out) == 0u);

    /* Exercise every wave type including Karplus-Strong pluck and singing bowl */
    const mosaico_audio_wave_t waves[] = {
        MOSAICO_WAVE_SINE, MOSAICO_WAVE_TRI, MOSAICO_WAVE_SQUARE, MOSAICO_WAVE_ORGAN,
        MOSAICO_WAVE_STRINGS, MOSAICO_WAVE_PLUCK, MOSAICO_WAVE_BOWL, MOSAICO_WAVE_CLICK,
    };
    for (size_t i = 0; i < sizeof(waves) / sizeof(waves[0]); ++i) {
        mosaico_audio_note(&a, waves[i], 440.0f, 330.0f, 60u, 0.6f);
        assert(mosaico_audio_render_frame(&a, out, 0.8f));
        assert(frame_peak(out) > 200u);
    }

    /* All 13 SFX presets execute safely and exercise voice stealing */
    for (int sfx = MOSAICO_SFX_TAP; sfx <= MOSAICO_SFX_COIN; ++sfx) {
        mosaico_audio_sfx(&a, (mosaico_audio_sfx_t)sfx);
        assert(mosaico_audio_render_frame(&a, out, 0.8f));
    }

    /* Drone, bowl rub, Morse sidetone */
    mosaico_audio_set_drone(&a, true, 130.81f, MOSAICO_DRONE_TANPURA);
    mosaico_audio_pluck_drone_string(&a, 0);
    mosaico_audio_set_bowl_rub(&a, 0.7f);
    mosaico_audio_set_morse_key(&a, true);
    assert(mosaico_audio_render_frame(&a, out, 0.8f));
    assert(frame_peak(out) > 500u);
    mosaico_audio_set_drone(&a, false, 130.81f, MOSAICO_DRONE_SINE);
    mosaico_audio_set_morse_key(&a, false);

    /* Dual-layer ambient noise */
    mosaico_audio_set_noise(&a, true, MOSAICO_NOISE_RAIN, 70u, MOSAICO_NOISE_OCEAN, 50u, 1.0f);
    assert(mosaico_audio_is_noise_on(&a));
    assert(mosaico_audio_render_frame(&a, out, 0.8f));
    assert(frame_peak(out) > 100u);
    mosaico_audio_set_noise(&a, false, MOSAICO_NOISE_WHITE, 0u, MOSAICO_NOISE_PINK, 0u, 1.0f);
    assert(!mosaico_audio_is_noise_on(&a));

    mosaico_audio_deinit(&a);
}

static void test_clip_and_stream_resampler(void)
{
    mosaico_audio_t a;
    mosaico_audio_init(&a);
    int16_t out[MOSAICO_AUDIO_FRAME_SAMPLES];

    /* Immutable PCM clip + VU mean */
    int16_t clip_samples[640];
    for (int i = 0; i < 640; ++i) clip_samples[i] = (i & 1) ? 12000 : -12000;
    mosaico_audio_set_clip(&a, (const uint8_t *)clip_samples, 640u);
    uint16_t clip_lvl = 0u;
    assert(mosaico_audio_clip_level(&a, &clip_lvl));
    assert(mosaico_audio_render_frame(&a, out, 1.0f));
    assert(mosaico_audio_clip_level(&a, &clip_lvl));
    assert(clip_lvl > 5000u);
    assert(mosaico_audio_render_frame(&a, out, 1.0f));
    assert(!mosaico_audio_clip_level(&a, &clip_lvl));

    /* Streaming resampler: 48 kHz stereo -> 16 kHz mono (3:1 downsampling) */
    assert(mosaico_audio_stream_open(&a, 4096u, 640u));
    assert(!mosaico_audio_stream_is_playing(&a));
    int16_t stereo48[2400 * 2]; /* 50 ms at 48 kHz -> ~800 samples at 16 kHz */
    for (int i = 0; i < 2400; ++i) {
        int16_t v = (int16_t)(16000.0f * sinf(2.0f * 3.14159265f * 440.0f * (float)i / 48000.0f));
        stereo48[i * 2] = v;
        stereo48[i * 2 + 1] = v;
    }
    size_t consumed = mosaico_audio_stream_write_resample(&a, stereo48, 2400u, 48000u, 2u);
    assert(consumed == 2400u);
    uint32_t buffered = mosaico_audio_stream_buffered(&a);
    assert(buffered >= 780u && buffered <= 820u);

    /* Render crosses prebuffer threshold -> starts playing with non-zero level */
    assert(mosaico_audio_render_frame(&a, out, 0.9f));
    assert(mosaico_audio_stream_is_playing(&a));
    assert(mosaico_audio_stream_level(&a) > 1000u);

    /* Pause / flush / close */
    mosaico_audio_stream_set_paused(&a, true);
    assert(!mosaico_audio_stream_is_playing(&a));
    mosaico_audio_stream_flush(&a);
    assert(mosaico_audio_stream_buffered(&a) == 0u);
    mosaico_audio_stream_close(&a);
    assert(mosaico_audio_stream_buffered(&a) == 0u);

    mosaico_audio_deinit(&a);
}

static void test_recorder_and_reentrancy(void)
{
    mosaico_audio_t a, b;
    mosaico_audio_init(&a);
    mosaico_audio_init(&b);
    int16_t out[MOSAICO_AUDIO_FRAME_SAMPLES];

    /* Independent instances do not share mic HPF/gate state */
    assert(mosaico_audio_rec_start(&a, 0));
    assert(mosaico_audio_is_recording(&a));
    assert(!mosaico_audio_is_recording(&b));

    int16_t mic[320];
    for (int i = 0; i < 320; ++i) {
        mic[i] = (int16_t)(14000.0f * sinf(2.0f * 3.14159265f * 500.0f * (float)i / 16000.0f));
    }
    for (int k = 0; k < 20; ++k) mosaico_audio_rec_feed_mic(&a, mic, 320u);
    assert(mosaico_audio_rec_level(&a) > 0.2f);
    uint32_t dur_ds = mosaico_audio_rec_stop(&a);
    assert(!mosaico_audio_is_recording(&a));
    assert(dur_ds == 4u); /* 6400 samples = 0.4 s */
    assert(mosaico_audio_rec_samples(&a, 0) == 6400u);

    /* Playback + pitch modes + lock-protected level queries */
    assert(mosaico_audio_rec_play(&a, 0, MOSAICO_PITCH_HIGH));
    assert(mosaico_audio_rec_is_playing(&a));
    assert(mosaico_audio_rec_active_slot(&a) == 0);
    assert(mosaico_audio_rec_play_level(&a, 0) > 0.1f);
    assert(mosaico_audio_render_frame(&a, out, 0.8f));
    assert(mosaico_audio_rec_play_pos(&a) > 320.0f); /* 1.35x advances >320 samples/frame */
    assert(frame_peak(out) > 1000u);

    /* Load / copy / delete */
    int16_t copied[1024];
    assert(mosaico_audio_rec_copy_pcm(&a, 0, copied, 1024u) == 1024u);
    assert(mosaico_audio_rec_load_pcm(&b, 2, copied, 1024u));
    assert(mosaico_audio_rec_samples(&b, 2) == 1024u);
    mosaico_audio_rec_delete(&b, 2);
    assert(mosaico_audio_rec_samples(&b, 2) == 0u);
    mosaico_audio_rec_stop_play(&a);
    assert(!mosaico_audio_rec_is_playing(&a));

    /* Short (<100 ms) recording returns ds == 0 and leaves no dirty RAM ghost */
    assert(mosaico_audio_rec_start(&a, 1));
    assert(mosaico_audio_rec_active_slot(&a) == 1);
    for (int k = 0; k < 3; ++k) mosaico_audio_rec_feed_mic(&a, mic, 320u); /* 60 ms = 960 samples */
    assert(mosaico_audio_rec_samples(&a, 1) == 960u);
    assert(mosaico_audio_rec_stop(&a) == 0u);
    assert(!mosaico_audio_is_recording(&a));
    assert(mosaico_audio_rec_samples(&a, 1) == 0u);
    assert(!mosaico_audio_rec_play(&a, 1, MOSAICO_PITCH_NORMAL));
    assert(mosaico_audio_rec_copy_pcm(&a, 1, copied, 1024u) == 0u);

    /* Exact 100 ms boundary (1600 samples) returns ds == 1 and stays playable */
    assert(mosaico_audio_rec_start(&a, 1));
    for (int k = 0; k < 5; ++k) mosaico_audio_rec_feed_mic(&a, mic, 320u); /* 100 ms = 1600 samples */
    assert(mosaico_audio_rec_stop(&a) == 1u);
    assert(mosaico_audio_rec_samples(&a, 1) == 1600u);
    assert(mosaico_audio_rec_play(&a, 1, MOSAICO_PITCH_NORMAL));
    mosaico_audio_rec_stop_play(&a);

    mosaico_audio_deinit(&a);
    mosaico_audio_deinit(&b);
}

int main(void)
{
    test_synth_and_sfx();
    test_clip_and_stream_resampler();
    test_recorder_and_reentrancy();
    puts("mosaico_audio_test: PASS");
    return 0;
}
