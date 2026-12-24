// SPDX-License-Identifier: Apache-2.0
/**
 * 16 kHz mono audio synthesizer, dual-layer procedural ambient noise mixer,
 * on-demand PSRAM resampling PCM stream ring, static clip player, and reentrant
 * multi-slot voice recorder/pitch-shifted player (pure float/int, zero double).
 * Outputs 320-sample (20 ms) frames for mosaico_board_product_audio_stream_*.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef __cplusplus
#include <stdatomic.h>
#define MOSAICO_AUDIO_ATOMIC_BOOL _Atomic bool
#define MOSAICO_AUDIO_ATOMIC_I32  _Atomic int32_t
#define MOSAICO_AUDIO_ATOMIC_U32  _Atomic uint32_t
#else
#define MOSAICO_AUDIO_ATOMIC_BOOL bool
#define MOSAICO_AUDIO_ATOMIC_I32  int32_t
#define MOSAICO_AUDIO_ATOMIC_U32  uint32_t
#endif

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_AUDIO_RATE          16000u
#define MOSAICO_AUDIO_FRAME_SAMPLES 320u /* 20 ms */
#define MOSAICO_AUDIO_VOICES        6u
#define MOSAICO_AUDIO_REC_SLOTS     8u

typedef enum {
    MOSAICO_WAVE_SINE = 0,
    MOSAICO_WAVE_TRI,
    MOSAICO_WAVE_SQUARE,
    MOSAICO_WAVE_ORGAN,
    MOSAICO_WAVE_STRINGS,
    MOSAICO_WAVE_PLUCK,     /* Karplus-Strong plucked string */
    MOSAICO_WAVE_BOWL,      /* Singing bowl inharmonic partials */
    MOSAICO_WAVE_CLICK,     /* Metronome / woodblock impulse */
} mosaico_audio_wave_t;

typedef enum {
    MOSAICO_NOISE_WHITE = 0,
    MOSAICO_NOISE_PINK,
    MOSAICO_NOISE_BROWN,
    MOSAICO_NOISE_RAIN,
    MOSAICO_NOISE_OCEAN,
    MOSAICO_NOISE_COUNT
} mosaico_audio_noise_t;

typedef enum {
    MOSAICO_DRONE_TANPURA = 0,
    MOSAICO_DRONE_ORGAN,
    MOSAICO_DRONE_STRINGS,
    MOSAICO_DRONE_SINE,
} mosaico_audio_drone_t;

typedef enum {
    MOSAICO_SFX_TAP = 0,
    MOSAICO_SFX_CLICK,
    MOSAICO_SFX_SUCCESS,
    MOSAICO_SFX_ERROR,
    MOSAICO_SFX_ALERT,
    MOSAICO_SFX_SHUTTER,
    MOSAICO_SFX_BEAT_ACCENT,
    MOSAICO_SFX_BEAT_NORMAL,
    MOSAICO_SFX_BEAT_SUB,
    MOSAICO_SFX_MOKUGYO,
    MOSAICO_SFX_POP,
    MOSAICO_SFX_SWITCH,
    MOSAICO_SFX_COIN,
} mosaico_audio_sfx_t;

typedef enum {
    MOSAICO_PITCH_NORMAL = 0, /* 1.00x */
    MOSAICO_PITCH_HIGH   = 1, /* 1.35x */
    MOSAICO_PITCH_LOW    = 2, /* 0.78x */
} mosaico_audio_pitch_t;

typedef struct mosaico_audio_voice {
    bool active;
    mosaico_audio_wave_t wave;
    float freq_hz;
    float freq_end_hz;
    uint32_t phase;
    uint32_t phase2;
    uint32_t phase3;
    uint32_t age_samples;
    uint32_t dur_samples;
    float gain;
    /* Compact Karplus-Strong delay line (max lag 256 => >= 62.5 Hz) */
    float ks_buf[256];
    uint16_t ks_len;
    uint16_t ks_pos;
} mosaico_audio_voice_t;

typedef struct mosaico_audio {
#ifdef ESP_PLATFORM
    StaticSemaphore_t lock_buf;
    SemaphoreHandle_t lock;
#endif
    mosaico_audio_voice_t voices[MOSAICO_AUDIO_VOICES];
    uint32_t rng;

    /* Continuous Drone */
    bool drone_on;
    mosaico_audio_drone_t drone_timbre;
    float drone_root_hz;
    float drone_env;
    uint32_t drone_phase[4];
    float drone_pluck_boost[4];

    /* Continuous Morse key sidetone (700 Hz raised cosine) */
    bool morse_key_down;
    float morse_env;
    uint32_t morse_phase;

    /* Dual-layer procedural ambient noise */
    bool noise_on;
    mosaico_audio_noise_t noise_a;
    mosaico_audio_noise_t noise_b;
    float noise_gain_a;
    float noise_gain_b;
    float noise_master; /* 0..1 sleep fade */
    float pink_b[7];
    float brown_state;
    float ocean_lfo_phase[2];
    float rain_drop_env[2];
    uint32_t rain_drop_phase[2];

    /* Singing bowl continuous rub resonance */
    float bowl_rub_energy;
    uint32_t bowl_phase[3];

    /* Multi-slot voice recording & pitch-shifted playback (lazy PSRAM, 10 s/slot) */
    bool rec_recording;
    MOSAICO_AUDIO_ATOMIC_BOOL rec_recording_atomic;
    bool rec_playing;
    int8_t rec_active_slot;
    uint8_t rec_pitch_mode; /* mosaico_audio_pitch_t: 0=1.0x, 1=1.35x, 2=0.78x */
    int16_t *rec_buf[MOSAICO_AUDIO_REC_SLOTS];
    uint32_t rec_len[MOSAICO_AUDIO_REC_SLOTS];
    uint32_t rec_cap_samples;
    float rec_play_pos;
    float rec_level;
    /* Lock-free atomic mirrors for read-only UI getters (updated under lock) */
    MOSAICO_AUDIO_ATOMIC_BOOL rec_playing_atomic;
    MOSAICO_AUDIO_ATOMIC_I32  rec_active_slot_atomic;
    MOSAICO_AUDIO_ATOMIC_U32  rec_len_atomic[MOSAICO_AUDIO_REC_SLOTS];
    MOSAICO_AUDIO_ATOMIC_U32  rec_play_pos_bits_atomic;
    MOSAICO_AUDIO_ATOMIC_U32  rec_level_bits_atomic;
    /* Per-instance mic-path 120 Hz 1st-order HPF + smooth soft noise gate */
    float rec_hpf_x1;
    float rec_hpf_y1;
    float rec_gate_env;
    float rec_gate_gain;

    /* Immutable 16 kHz mono PCM16LE clip */
    const uint8_t *clip_pcm;
    uint32_t clip_remaining;
    uint16_t clip_level;

    /* On-demand PSRAM PCM stream output (16 kHz mono, Radio / Walkie / TTS) */
    int16_t *stream_buf;
    uint32_t stream_cap;
    uint32_t stream_rd;
    uint32_t stream_wr;
    uint32_t stream_prebuf;
    uint32_t stream_phase_q16;
    int16_t stream_prev_s;
    bool stream_open;
    bool stream_paused;
    bool stream_playing;
    bool stream_has_prev;
    float stream_gain_env;
    uint16_t stream_level;
} mosaico_audio_t;

void mosaico_audio_init(mosaico_audio_t *a);
void mosaico_audio_deinit(mosaico_audio_t *a);

/* Polyphonic synth, SFX presets, drone, Morse, bowl rub, ambient noise */
void mosaico_audio_note(mosaico_audio_t *a, mosaico_audio_wave_t wave,
                        float hz, float end_hz, uint16_t dur_ms, float gain);
void mosaico_audio_sfx(mosaico_audio_t *a, mosaico_audio_sfx_t sfx);
void mosaico_audio_set_drone(mosaico_audio_t *a, bool on, float root_hz,
                             mosaico_audio_drone_t timbre);
void mosaico_audio_pluck_drone_string(mosaico_audio_t *a, int str_idx);
void mosaico_audio_set_morse_key(mosaico_audio_t *a, bool down);
void mosaico_audio_set_bowl_rub(mosaico_audio_t *a, float energy);
void mosaico_audio_set_noise(mosaico_audio_t *a, bool on,
                             mosaico_audio_noise_t a_kind, uint8_t mix_a,
                             mosaico_audio_noise_t b_kind, uint8_t mix_b,
                             float fade_scale);
bool mosaico_audio_is_noise_on(mosaico_audio_t *a);

/* Multi-slot voice recording & playback */
bool mosaico_audio_rec_start(mosaico_audio_t *a, int slot);
uint32_t mosaico_audio_rec_stop(mosaico_audio_t *a); /* returns duration_ds */
void mosaico_audio_rec_feed_mic(mosaico_audio_t *a, const int16_t *pcm, size_t count);
bool mosaico_audio_rec_play(mosaico_audio_t *a, int slot, uint8_t pitch_mode);
void mosaico_audio_rec_stop_play(mosaico_audio_t *a);
void mosaico_audio_rec_delete(mosaico_audio_t *a, int slot);
bool mosaico_audio_rec_load_pcm(mosaico_audio_t *a, int slot,
                                const int16_t *pcm, uint32_t sample_count);
uint32_t mosaico_audio_rec_copy_pcm(mosaico_audio_t *a, int slot,
                                    int16_t *dst, uint32_t cap_samples);
bool mosaico_audio_is_recording(const mosaico_audio_t *a);
bool mosaico_audio_rec_is_playing(mosaico_audio_t *a);
int mosaico_audio_rec_active_slot(mosaico_audio_t *a);
uint32_t mosaico_audio_rec_samples(mosaico_audio_t *a, int slot);
float mosaico_audio_rec_play_pos(mosaico_audio_t *a);
float mosaico_audio_rec_level(mosaico_audio_t *a);
float mosaico_audio_rec_play_level(mosaico_audio_t *a, int slot);

/* The PCM is an immutable 16 kHz mono PCM16LE asset. Pass NULL to stop. */
void mosaico_audio_set_clip(mosaico_audio_t *a, const uint8_t *pcm, uint32_t samples);
bool mosaico_audio_clip_level(mosaico_audio_t *a, uint16_t *mean);

/* Streaming PCM output ring (PSRAM-backed while open, 0 B when closed). */
bool mosaico_audio_stream_open(mosaico_audio_t *a, uint32_t cap_samples, uint32_t prebuf_samples);
void mosaico_audio_stream_close(mosaico_audio_t *a);
void mosaico_audio_stream_set_paused(mosaico_audio_t *a, bool paused);
void mosaico_audio_stream_flush(mosaico_audio_t *a);
size_t mosaico_audio_stream_write_resample(mosaico_audio_t *a, const int16_t *pcm,
                                           size_t frames, uint32_t src_rate, uint8_t channels);
uint32_t mosaico_audio_stream_buffered(mosaico_audio_t *a);
uint16_t mosaico_audio_stream_level(mosaico_audio_t *a);
bool mosaico_audio_stream_is_playing(mosaico_audio_t *a);

/* Render one 20ms (320-sample) mono PCM frame. Returns true if non-silent. */
bool mosaico_audio_render_frame(mosaico_audio_t *a,
                                int16_t out[MOSAICO_AUDIO_FRAME_SAMPLES],
                                float master_vol);

#ifdef __cplusplus
}
#endif
