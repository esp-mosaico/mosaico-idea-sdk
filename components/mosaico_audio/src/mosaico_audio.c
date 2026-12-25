// SPDX-License-Identifier: Apache-2.0
#include "mosaico_audio.h"
#include "mosaico_gfx.h"

#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
static void *audio_psram_alloc(size_t n)
{
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
static void audio_psram_free(void *p) { heap_caps_free(p); }
#define AUDIO_LOCK(a)    do { if ((a)->lock) (void)xSemaphoreTake((a)->lock, portMAX_DELAY); } while (0)
#define AUDIO_TRYLOCK_MS(a, ms) ((a)->lock ? (xSemaphoreTake((a)->lock, (pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : (TickType_t)1)) == pdTRUE) : true)
#define AUDIO_UNLOCK(a)  do { if ((a)->lock) (void)xSemaphoreGive((a)->lock); } while (0)
#else
static void *audio_psram_alloc(size_t n) { return malloc(n); }
static void audio_psram_free(void *p) { free(p); }
#define AUDIO_LOCK(a)    ((void)(a))
#define AUDIO_TRYLOCK_MS(a, ms) ((void)(a), (void)(ms), true)
#define AUDIO_UNLOCK(a)  ((void)(a))
#endif

static inline uint32_t audio_float_to_u32(float v)
{
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

static inline float audio_u32_to_float(uint32_t bits)
{
    float v = 0.0f;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

static void rec_mic_dsp_reset(mosaico_audio_t *a)
{
    a->rec_hpf_x1 = 0.0f;
    a->rec_hpf_y1 = 0.0f;
    a->rec_gate_env = 0.0f;
    a->rec_gate_gain = 0.25f;
}

static inline uint32_t xorshift32(uint32_t *s)
{
    uint32_t x = *s;
    if (x == 0u) x = 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static inline float rand_signed(uint32_t *s)
{
    return (float)((int32_t)xorshift32(s)) * (1.0f / 2147483648.0f);
}

static inline uint32_t hz_to_step(float hz)
{
    if (!(hz >= 1.0f)) hz = 1.0f;
    if (hz > 7500.0f) hz = 7500.0f;
    return (uint32_t)(hz * (4294967296.0f / (float)MOSAICO_AUDIO_RATE));
}

static inline float phase_sin(uint32_t p)
{
    return mosaico_sinf((float)(p >> 20) * (6.28318531f / 4096.0f));
}

void mosaico_audio_init(mosaico_audio_t *a)
{
    if (!a) return;
    memset(a, 0, sizeof(*a));
#ifdef ESP_PLATFORM
    a->lock = xSemaphoreCreateMutexStatic(&a->lock_buf);
#endif
    a->rng = 0xC0FFEE42u;
    a->drone_root_hz = 130.81f; /* C3 */
    a->noise_master = 1.0f;
    a->rec_active_slot = -1;
    atomic_init(&a->rec_recording_atomic, false);
    atomic_init(&a->rec_playing_atomic, false);
    atomic_init(&a->rec_active_slot_atomic, -1);
    for (int i = 0; i < (int)MOSAICO_AUDIO_REC_SLOTS; ++i) {
        atomic_init(&a->rec_len_atomic[i], 0u);
    }
    atomic_init(&a->rec_play_pos_bits_atomic, audio_float_to_u32(0.0f));
    atomic_init(&a->rec_level_bits_atomic, audio_float_to_u32(0.0f));
    a->rec_cap_samples = MOSAICO_AUDIO_RATE * 10u; /* 10s * 32 KB/s = 320 KB PSRAM per used slot */
    rec_mic_dsp_reset(a);
}

void mosaico_audio_deinit(mosaico_audio_t *a)
{
    if (!a) return;
    int16_t *to_free[MOSAICO_AUDIO_REC_SLOTS];
    atomic_store_explicit(&a->rec_recording_atomic, false, memory_order_release);
    AUDIO_LOCK(a);
    a->rec_recording = false;
    a->rec_playing = false;
    a->rec_active_slot = -1;
    a->rec_play_pos = 0.0f;
    a->rec_level = 0.0f;
    atomic_store_explicit(&a->rec_playing_atomic, false, memory_order_release);
    atomic_store_explicit(&a->rec_active_slot_atomic, -1, memory_order_release);
    atomic_store_explicit(&a->rec_play_pos_bits_atomic, audio_float_to_u32(0.0f), memory_order_release);
    atomic_store_explicit(&a->rec_level_bits_atomic, audio_float_to_u32(0.0f), memory_order_release);
    for (int i = 0; i < (int)MOSAICO_AUDIO_REC_SLOTS; ++i) {
        to_free[i] = a->rec_buf[i];
        a->rec_buf[i] = NULL;
        a->rec_len[i] = 0u;
        atomic_store_explicit(&a->rec_len_atomic[i], 0u, memory_order_release);
    }
    int16_t *stream_to_free = a->stream_buf;
    a->stream_buf = NULL;
    a->stream_cap = a->stream_rd = a->stream_wr = 0u;
    a->stream_open = a->stream_paused = a->stream_playing = false;
    AUDIO_UNLOCK(a);
    for (int i = 0; i < (int)MOSAICO_AUDIO_REC_SLOTS; ++i) {
        if (to_free[i]) audio_psram_free(to_free[i]);
    }
    if (stream_to_free) audio_psram_free(stream_to_free);
}

void mosaico_audio_note(mosaico_audio_t *a, mosaico_audio_wave_t wave,
                        float hz, float end_hz, uint16_t dur_ms, float gain)
{
    if (!a || dur_ms == 0u) return;
    AUDIO_LOCK(a);
    int slot = 0;
    uint32_t oldest = 0u;
    for (int i = 0; i < (int)MOSAICO_AUDIO_VOICES; ++i) {
        if (!a->voices[i].active) {
            slot = i;
            break;
        }
        if (a->voices[i].age_samples >= oldest) {
            oldest = a->voices[i].age_samples;
            slot = i;
        }
    }
    mosaico_audio_voice_t *v = &a->voices[slot];
    memset(v, 0, sizeof(*v));
    v->active = true;
    v->wave = wave;
    v->freq_hz = hz;
    v->freq_end_hz = (end_hz > 0.0f) ? end_hz : hz;
    v->dur_samples = ((uint32_t)dur_ms * MOSAICO_AUDIO_RATE) / 1000u;
    if (v->dur_samples < 32u) v->dur_samples = 32u;
    v->gain = mosaico_clampf(gain, 0.0f, 1.0f);

    if (wave == MOSAICO_WAVE_PLUCK) {
        int len = (int)((float)MOSAICO_AUDIO_RATE / (hz > 65.0f ? hz : 65.0f));
        if (len < 16) len = 16;
        if (len > 255) len = 255;
        v->ks_len = (uint16_t)len;
        for (int i = 0; i < len; ++i) v->ks_buf[i] = rand_signed(&a->rng);
    }
    AUDIO_UNLOCK(a);
}

void mosaico_audio_sfx(mosaico_audio_t *a, mosaico_audio_sfx_t sfx)
{
    if (!a) return;
    switch (sfx) {
    case MOSAICO_SFX_TAP:         mosaico_audio_note(a, MOSAICO_WAVE_TRI, 420.0f, 520.0f, 28, 0.25f); break;
    case MOSAICO_SFX_CLICK:       mosaico_audio_note(a, MOSAICO_WAVE_CLICK, 900.0f, 450.0f, 18, 0.42f); break;
    case MOSAICO_SFX_SUCCESS:
        mosaico_audio_note(a, MOSAICO_WAVE_SINE, 523.25f, 523.25f, 110, 0.35f);
        mosaico_audio_note(a, MOSAICO_WAVE_SINE, 659.25f, 783.99f, 180, 0.35f);
        break;
    case MOSAICO_SFX_ERROR:       mosaico_audio_note(a, MOSAICO_WAVE_SQUARE, 210.0f, 130.0f, 95, 0.22f); break;
    case MOSAICO_SFX_ALERT:
        mosaico_audio_note(a, MOSAICO_WAVE_BOWL, 660.0f, 660.0f, 550, 0.48f);
        mosaico_audio_note(a, MOSAICO_WAVE_SINE, 990.0f, 990.0f, 380, 0.28f);
        break;
    case MOSAICO_SFX_SHUTTER:     mosaico_audio_note(a, MOSAICO_WAVE_CLICK, 1600.0f, 280.0f, 40, 0.55f); break;
    case MOSAICO_SFX_BEAT_ACCENT: mosaico_audio_note(a, MOSAICO_WAVE_CLICK, 1320.0f, 880.0f, 26, 0.65f); break;
    case MOSAICO_SFX_BEAT_NORMAL: mosaico_audio_note(a, MOSAICO_WAVE_CLICK, 880.0f, 620.0f, 22, 0.48f); break;
    case MOSAICO_SFX_BEAT_SUB:    mosaico_audio_note(a, MOSAICO_WAVE_CLICK, 620.0f, 480.0f, 14, 0.28f); break;
    case MOSAICO_SFX_MOKUGYO:     mosaico_audio_note(a, MOSAICO_WAVE_SINE, 560.0f, 410.0f, 75, 0.55f); break;
    case MOSAICO_SFX_POP:         mosaico_audio_note(a, MOSAICO_WAVE_SINE, 320.0f, 980.0f, 42, 0.45f); break;
    case MOSAICO_SFX_SWITCH:      mosaico_audio_note(a, MOSAICO_WAVE_CLICK, 1150.0f, 700.0f, 16, 0.48f); break;
    case MOSAICO_SFX_COIN:        mosaico_audio_note(a, MOSAICO_WAVE_SINE, 1567.98f, 2093.0f, 160, 0.35f); break;
    }
}

void mosaico_audio_set_drone(mosaico_audio_t *a, bool on, float root_hz,
                             mosaico_audio_drone_t timbre)
{
    if (!a) return;
    AUDIO_LOCK(a);
    a->drone_on = on;
    if (root_hz >= 55.0f && root_hz <= 880.0f) a->drone_root_hz = root_hz;
    a->drone_timbre = timbre;
    AUDIO_UNLOCK(a);
}

void mosaico_audio_pluck_drone_string(mosaico_audio_t *a, int str_idx)
{
    if (!a || str_idx < 0 || str_idx >= 4) return;
    AUDIO_LOCK(a);
    a->drone_pluck_boost[str_idx] = 1.0f;
    AUDIO_UNLOCK(a);
}

void mosaico_audio_set_morse_key(mosaico_audio_t *a, bool down)
{
    if (!a) return;
    AUDIO_LOCK(a);
    a->morse_key_down = down;
    AUDIO_UNLOCK(a);
}

void mosaico_audio_set_bowl_rub(mosaico_audio_t *a, float energy)
{
    if (!a) return;
    AUDIO_LOCK(a);
    a->bowl_rub_energy = mosaico_clampf(energy, 0.0f, 1.0f);
    AUDIO_UNLOCK(a);
}

void mosaico_audio_set_noise(mosaico_audio_t *a, bool on,
                             mosaico_audio_noise_t a_kind, uint8_t mix_a,
                             mosaico_audio_noise_t b_kind, uint8_t mix_b,
                             float fade_scale)
{
    if (!a) return;
    AUDIO_LOCK(a);
    a->noise_on = on;
    a->noise_a = a_kind;
    a->noise_b = b_kind;
    a->noise_gain_a = (float)mix_a * 0.01f;
    a->noise_gain_b = (float)mix_b * 0.01f;
    a->noise_master = mosaico_clampf(fade_scale, 0.0f, 1.0f);
    AUDIO_UNLOCK(a);
}

bool mosaico_audio_is_noise_on(mosaico_audio_t *a)
{
    if (!a) return false;
    AUDIO_LOCK(a);
    bool on = a->noise_on;
    AUDIO_UNLOCK(a);
    return on;
}

bool mosaico_audio_rec_start(mosaico_audio_t *a, int slot)
{
    if (!a || slot < 0 || slot >= (int)MOSAICO_AUDIO_REC_SLOTS) return false;
    int16_t *fresh = NULL;
    AUDIO_LOCK(a);
    bool need_alloc = (a->rec_buf[slot] == NULL);
    uint32_t cap = a->rec_cap_samples;
    AUDIO_UNLOCK(a);

    if (need_alloc) {
        fresh = (int16_t *)audio_psram_alloc((size_t)cap * sizeof(int16_t));
        if (!fresh) return false;
    }

    AUDIO_LOCK(a);
    if (!a->rec_buf[slot]) {
        a->rec_buf[slot] = fresh;
        fresh = NULL;
    }
    a->rec_playing = false;
    a->rec_len[slot] = 0u;
    a->rec_active_slot = (int8_t)slot;
    rec_mic_dsp_reset(a);
    a->rec_recording = true;
    a->rec_level = 0.0f;
    atomic_store_explicit(&a->rec_playing_atomic, false, memory_order_release);
    atomic_store_explicit(&a->rec_len_atomic[slot], 0u, memory_order_release);
    atomic_store_explicit(&a->rec_active_slot_atomic, (int32_t)slot, memory_order_release);
    atomic_store_explicit(&a->rec_level_bits_atomic, audio_float_to_u32(0.0f), memory_order_release);
    atomic_store_explicit(&a->rec_recording_atomic, true, memory_order_release);
    AUDIO_UNLOCK(a);

    if (fresh) audio_psram_free(fresh);
    return true;
}

uint32_t mosaico_audio_rec_stop(mosaico_audio_t *a)
{
    if (!a) return 0u;
    atomic_store_explicit(&a->rec_recording_atomic, false, memory_order_release);
    AUDIO_LOCK(a);
    const bool was_recording = a->rec_recording;
    a->rec_recording = false;
    int slot = a->rec_active_slot;
    uint32_t ds = 0u;
    if (slot >= 0 && slot < (int)MOSAICO_AUDIO_REC_SLOTS) {
        ds = (a->rec_len[slot] * 10u) / MOSAICO_AUDIO_RATE;
        /* Discard sub-100 ms recordings cleanly so no dirty RAM ghost stays behind. */
        if (was_recording && ds == 0u && a->rec_len[slot] > 0u) {
            a->rec_len[slot] = 0u;
            atomic_store_explicit(&a->rec_len_atomic[slot], 0u, memory_order_release);
        }
    }
    AUDIO_UNLOCK(a);
    return ds;
}

bool mosaico_audio_is_recording(const mosaico_audio_t *a)
{
    if (!a) return false;
    return atomic_load_explicit(&a->rec_recording_atomic, memory_order_acquire);
}

bool mosaico_audio_rec_is_playing(mosaico_audio_t *a)
{
    if (!a) return false;
    return atomic_load_explicit(&a->rec_playing_atomic, memory_order_acquire);
}

int mosaico_audio_rec_active_slot(mosaico_audio_t *a)
{
    if (!a) return -1;
    return (int)atomic_load_explicit(&a->rec_active_slot_atomic, memory_order_acquire);
}

uint32_t mosaico_audio_rec_samples(mosaico_audio_t *a, int slot)
{
    if (!a || slot < 0 || slot >= (int)MOSAICO_AUDIO_REC_SLOTS) return 0u;
    return atomic_load_explicit(&a->rec_len_atomic[slot], memory_order_acquire);
}

float mosaico_audio_rec_play_pos(mosaico_audio_t *a)
{
    if (!a) return 0.0f;
    return audio_u32_to_float(
        atomic_load_explicit(&a->rec_play_pos_bits_atomic, memory_order_acquire));
}

float mosaico_audio_rec_level(mosaico_audio_t *a)
{
    if (!a) return 0.0f;
    return audio_u32_to_float(
        atomic_load_explicit(&a->rec_level_bits_atomic, memory_order_acquire));
}

float mosaico_audio_rec_play_level(mosaico_audio_t *a, int slot)
{
    if (!a || slot < 0 || slot >= (int)MOSAICO_AUDIO_REC_SLOTS) return 0.0f;
    AUDIO_LOCK(a);
    if (!a->rec_playing || !a->rec_buf[slot] || a->rec_len[slot] == 0u) {
        AUDIO_UNLOCK(a);
        return 0.0f;
    }
    const int16_t *buf = a->rec_buf[slot];
    uint32_t len = a->rec_len[slot];
    float fpos = mosaico_clampf(a->rec_play_pos, 0.0f, (float)(len - 1u));
    uint32_t pos = (uint32_t)fpos;
    uint32_t peak = 0u;
    uint32_t end = pos + 96u;
    if (end > len) end = len;
    for (uint32_t i = pos; i < end; i += 3u) {
        int32_t s = (int32_t)buf[i];
        uint32_t ab = (uint32_t)(s < 0 ? -s : s);
        if (ab > peak) peak = ab;
    }
    AUDIO_UNLOCK(a);
    return mosaico_clampf((float)peak * (1.0f / 18000.0f), 0.0f, 1.0f);
}

void mosaico_audio_rec_feed_mic(mosaico_audio_t *a, const int16_t *pcm, size_t count)
{
    if (!a || !pcm || count == 0u) return;
    /* Lock-free fast-path when idle; bounded 5 ms lock wait while recording so
     * brief render/UI contention never silently drops a 20 ms mic frame. */
    if (!atomic_load_explicit(&a->rec_recording_atomic, memory_order_acquire)) return;
    if (!AUDIO_TRYLOCK_MS(a, 5)) return;
    if (!a->rec_recording) {
        AUDIO_UNLOCK(a);
        return;
    }
    int slot = a->rec_active_slot;
    if (slot < 0 || slot >= (int)MOSAICO_AUDIO_REC_SLOTS || !a->rec_buf[slot]) {
        AUDIO_UNLOCK(a);
        return;
    }
    uint32_t len = a->rec_len[slot];
    uint32_t peak = 0u;
    for (size_t i = 0; i < count && len < a->rec_cap_samples; ++i) {
        /* 1st-order 120 Hz HPF / DC-blocker + smooth soft noise gate (-12 dB below ~260 LSB). */
        float x = (float)pcm[i];
        float y = x - a->rec_hpf_x1 + 0.953f * a->rec_hpf_y1;
        a->rec_hpf_x1 = x;
        a->rec_hpf_y1 = y;

        float abs_y = (y < 0.0f) ? -y : y;
        float env_alpha = (abs_y > a->rec_gate_env) ? 0.03f : 0.00125f;
        a->rec_gate_env += (abs_y - a->rec_gate_env) * env_alpha;

        float target_gain;
        if (a->rec_gate_env <= 180.0f) {
            target_gain = 0.25f; /* -12 dB attenuation for quiet hiss */
        } else if (a->rec_gate_env >= 340.0f) {
            target_gain = 1.0f;
        } else {
            target_gain = 0.25f + 0.75f * ((a->rec_gate_env - 180.0f) * (1.0f / 160.0f));
        }
        float gain_alpha = (target_gain > a->rec_gate_gain) ? 0.04f : 0.002f;
        a->rec_gate_gain += (target_gain - a->rec_gate_gain) * gain_alpha;

        float gated = mosaico_clampf(y * a->rec_gate_gain, -32767.0f, 32767.0f);
        int16_t s = (int16_t)gated;
        a->rec_buf[slot][len++] = s;
        uint32_t ab = (uint32_t)(s < 0 ? -(int32_t)s : (int32_t)s);
        if (ab > peak) peak = ab;
    }
    a->rec_len[slot] = len;
    a->rec_level = mosaico_clampf((float)peak * (1.0f / 20000.0f), 0.0f, 1.0f);
    atomic_store_explicit(&a->rec_len_atomic[slot], len, memory_order_release);
    atomic_store_explicit(&a->rec_level_bits_atomic,
                          audio_float_to_u32(a->rec_level),
                          memory_order_release);
    if (len >= a->rec_cap_samples) {
        a->rec_recording = false;
        atomic_store_explicit(&a->rec_recording_atomic, false, memory_order_release);
    }
    AUDIO_UNLOCK(a);
}

bool mosaico_audio_rec_play(mosaico_audio_t *a, int slot, uint8_t pitch_mode)
{
    if (!a || slot < 0 || slot >= (int)MOSAICO_AUDIO_REC_SLOTS) return false;
    atomic_store_explicit(&a->rec_recording_atomic, false, memory_order_release);
    AUDIO_LOCK(a);
    if (!a->rec_buf[slot] || a->rec_len[slot] == 0u) {
        AUDIO_UNLOCK(a);
        return false;
    }
    a->rec_recording = false;
    a->rec_active_slot = (int8_t)slot;
    a->rec_pitch_mode = pitch_mode % 3u;
    a->rec_play_pos = 0.0f;
    a->rec_playing = true;
    atomic_store_explicit(&a->rec_active_slot_atomic, (int32_t)slot, memory_order_release);
    atomic_store_explicit(&a->rec_play_pos_bits_atomic, audio_float_to_u32(0.0f), memory_order_release);
    atomic_store_explicit(&a->rec_playing_atomic, true, memory_order_release);
    AUDIO_UNLOCK(a);
    return true;
}

void mosaico_audio_rec_stop_play(mosaico_audio_t *a)
{
    if (!a) return;
    atomic_store_explicit(&a->rec_recording_atomic, false, memory_order_release);
    AUDIO_LOCK(a);
    a->rec_playing = false;
    a->rec_recording = false;
    atomic_store_explicit(&a->rec_playing_atomic, false, memory_order_release);
    AUDIO_UNLOCK(a);
}

void mosaico_audio_rec_delete(mosaico_audio_t *a, int slot)
{
    if (!a || slot < 0 || slot >= (int)MOSAICO_AUDIO_REC_SLOTS) return;
    AUDIO_LOCK(a);
    if (a->rec_active_slot == slot) {
        a->rec_playing = false;
        a->rec_recording = false;
        atomic_store_explicit(&a->rec_playing_atomic, false, memory_order_release);
        atomic_store_explicit(&a->rec_recording_atomic, false, memory_order_release);
    }
    a->rec_len[slot] = 0u;
    atomic_store_explicit(&a->rec_len_atomic[slot], 0u, memory_order_release);
    AUDIO_UNLOCK(a);
}

bool mosaico_audio_rec_load_pcm(mosaico_audio_t *a, int slot,
                                const int16_t *pcm, uint32_t sample_count)
{
    if (!a || slot < 0 || slot >= (int)MOSAICO_AUDIO_REC_SLOTS || !pcm || sample_count == 0u) {
        return false;
    }
    int16_t *fresh = NULL;
    AUDIO_LOCK(a);
    bool need_alloc = (a->rec_buf[slot] == NULL);
    uint32_t cap = a->rec_cap_samples;
    AUDIO_UNLOCK(a);

    if (need_alloc) {
        fresh = (int16_t *)audio_psram_alloc((size_t)cap * sizeof(int16_t));
        if (!fresh) return false;
    }

    AUDIO_LOCK(a);
    if (!a->rec_buf[slot]) {
        a->rec_buf[slot] = fresh;
        fresh = NULL;
    }
    uint32_t n = sample_count;
    if (n > a->rec_cap_samples) n = a->rec_cap_samples;
    memcpy(a->rec_buf[slot], pcm, (size_t)n * sizeof(int16_t));
    a->rec_len[slot] = n;
    atomic_store_explicit(&a->rec_len_atomic[slot], n, memory_order_release);
    AUDIO_UNLOCK(a);

    if (fresh) audio_psram_free(fresh);
    return true;
}

uint32_t mosaico_audio_rec_copy_pcm(mosaico_audio_t *a, int slot,
                                    int16_t *dst, uint32_t cap_samples)
{
    if (!a || slot < 0 || slot >= (int)MOSAICO_AUDIO_REC_SLOTS || !dst || cap_samples == 0u) {
        return 0u;
    }
    AUDIO_LOCK(a);
    uint32_t n = 0u;
    if (a->rec_buf[slot] && a->rec_len[slot] > 0u) {
        n = a->rec_len[slot];
        if (n > cap_samples) n = cap_samples;
        memcpy(dst, a->rec_buf[slot], (size_t)n * sizeof(int16_t));
    }
    AUDIO_UNLOCK(a);
    return n;
}

static float synth_noise_kind(mosaico_audio_t *a, int layer, mosaico_audio_noise_t k,
                              float w, float pink, float brown)
{
    switch (k) {
    case MOSAICO_NOISE_WHITE: return w * 0.28f;
    case MOSAICO_NOISE_PINK:  return pink * 0.42f;
    case MOSAICO_NOISE_BROWN: return brown * 0.65f;
    case MOSAICO_NOISE_RAIN: {
        if ((xorshift32(&a->rng) & 0x3FFu) == 0u) a->rain_drop_env[layer] = 0.35f;
        float drop = a->rain_drop_env[layer] * phase_sin(a->rain_drop_phase[layer]);
        a->rain_drop_phase[layer] += hz_to_step(layer ? 2120.0f : 1850.0f);
        a->rain_drop_env[layer] *= 0.985f;
        return pink * 0.35f + drop;
    }
    case MOSAICO_NOISE_OCEAN: {
        a->ocean_lfo_phase[layer] += layer ? 0.000053f : 0.000045f;
        if (a->ocean_lfo_phase[layer] >= 6.283185f) a->ocean_lfo_phase[layer] -= 6.283185f;
        float wave = 0.55f + 0.45f * mosaico_sinf(a->ocean_lfo_phase[layer]);
        return (brown * 0.55f + pink * 0.25f) * wave;
    }
    default: return 0.0f;
    }
}

void mosaico_audio_set_clip(mosaico_audio_t *a, const uint8_t *pcm, uint32_t samples)
{
    if (!a) return;
    AUDIO_LOCK(a);
    a->clip_pcm = pcm;
    a->clip_remaining = pcm ? samples : 0u;
    a->clip_level = 0u;
    AUDIO_UNLOCK(a);
}

bool mosaico_audio_clip_level(mosaico_audio_t *a, uint16_t *mean)
{
    if (!a || !mean) return false;
    AUDIO_LOCK(a);
    *mean = a->clip_level;
    bool playing = a->clip_remaining != 0u;
    AUDIO_UNLOCK(a);
    return playing;
}

static uint32_t stream_used_locked(const mosaico_audio_t *a)
{
    if (!a || !a->stream_cap) return 0u;
    return (a->stream_wr >= a->stream_rd)
        ? (a->stream_wr - a->stream_rd)
        : (a->stream_cap - a->stream_rd + a->stream_wr);
}

bool mosaico_audio_stream_open(mosaico_audio_t *a, uint32_t cap_samples, uint32_t prebuf_samples)
{
    if (!a || cap_samples < 1024u || cap_samples > 131072u) return false;
    uint32_t alloc_cap = cap_samples + 1u;
    int16_t *buf = (int16_t *)audio_psram_alloc((size_t)alloc_cap * sizeof(int16_t));
    if (!buf) return false;
    AUDIO_LOCK(a);
    int16_t *old = a->stream_buf;
    a->stream_buf = buf;
    a->stream_cap = alloc_cap;
    a->stream_rd = a->stream_wr = 0u;
    a->stream_prebuf = (prebuf_samples < cap_samples) ? prebuf_samples : (cap_samples / 2u);
    a->stream_phase_q16 = 0u;
    a->stream_prev_s = 0;
    a->stream_has_prev = false;
    a->stream_open = true;
    a->stream_paused = false;
    a->stream_playing = false;
    a->stream_gain_env = 0.0f;
    a->stream_level = 0u;
    AUDIO_UNLOCK(a);
    if (old) audio_psram_free(old);
    return true;
}

void mosaico_audio_stream_close(mosaico_audio_t *a)
{
    if (!a) return;
    AUDIO_LOCK(a);
    int16_t *old = a->stream_buf;
    a->stream_buf = NULL;
    a->stream_cap = a->stream_rd = a->stream_wr = a->stream_prebuf = 0u;
    a->stream_open = a->stream_paused = a->stream_playing = a->stream_has_prev = false;
    a->stream_gain_env = 0.0f;
    a->stream_level = 0u;
    AUDIO_UNLOCK(a);
    if (old) audio_psram_free(old);
}

void mosaico_audio_stream_set_paused(mosaico_audio_t *a, bool paused)
{
    if (!a) return;
    AUDIO_LOCK(a);
    a->stream_paused = paused;
    if (paused) a->stream_playing = false;
    AUDIO_UNLOCK(a);
}

void mosaico_audio_stream_flush(mosaico_audio_t *a)
{
    if (!a) return;
    AUDIO_LOCK(a);
    a->stream_rd = a->stream_wr = 0u;
    a->stream_phase_q16 = 0u;
    a->stream_has_prev = false;
    a->stream_playing = false;
    a->stream_level = 0u;
    AUDIO_UNLOCK(a);
}

size_t mosaico_audio_stream_write_resample(mosaico_audio_t *a, const int16_t *pcm,
                                           size_t frames, uint32_t src_rate, uint8_t channels)
{
    if (!a || !pcm || frames == 0u || src_rate < 4000u || src_rate > 96000u) return 0u;
    if (channels == 0u) channels = 1u;
    uint32_t step_q16 = (uint32_t)(((uint64_t)src_rate << 16) / (uint64_t)MOSAICO_AUDIO_RATE);
    if (step_q16 == 0u) step_q16 = 1u;
    size_t consumed = 0u;
    AUDIO_LOCK(a);
    if (!a->stream_open || !a->stream_buf || a->stream_cap < 2u) {
        AUDIO_UNLOCK(a);
        return 0u;
    }
    uint32_t cap = a->stream_cap;
    /* Fast zero-math path when producer already provides native 16 kHz mono PCM:
     * minimizes AUDIO_LOCK hold time and avoids redundant 1-sample interpolation lag. */
    if (src_rate == MOSAICO_AUDIO_RATE && channels == 1u) {
        uint32_t used = stream_used_locked(a);
        uint32_t avail = (cap - 1u) - used;
        if (avail > 0u) {
            size_t to_copy = frames < (size_t)avail ? frames : (size_t)avail;
            uint32_t first = cap - a->stream_wr;
            if ((size_t)first > to_copy) first = (uint32_t)to_copy;
            memcpy(&a->stream_buf[a->stream_wr], pcm, (size_t)first * sizeof(int16_t));
            a->stream_wr += first;
            if (a->stream_wr >= cap) a->stream_wr = 0u;
            size_t rem = to_copy - (size_t)first;
            if (rem > 0u) {
                memcpy(&a->stream_buf[0], pcm + first, rem * sizeof(int16_t));
                a->stream_wr = (uint32_t)rem;
            }
            a->stream_prev_s = pcm[to_copy - 1u];
            a->stream_has_prev = true;
            a->stream_phase_q16 = 0u;
            consumed = to_copy;
        }
        AUDIO_UNLOCK(a);
        return consumed;
    }
    for (; consumed < frames; ++consumed) {
        const int16_t *fp = pcm + consumed * channels;
        int16_t cur = (channels >= 2u)
            ? (int16_t)(((int32_t)fp[0] + (int32_t)fp[1]) >> 1)
            : fp[0];
        if (!a->stream_has_prev) {
            a->stream_prev_s = cur;
            a->stream_has_prev = true;
            a->stream_phase_q16 = 0u;
        }
        bool full = false;
        while (a->stream_phase_q16 < 65536u) {
            uint32_t next_wr = a->stream_wr + 1u;
            if (next_wr >= cap) next_wr = 0u;
            if (next_wr == a->stream_rd) {
                full = true;
                break;
            }
            int32_t p = a->stream_prev_s;
            int32_t diff = (int32_t)cur - p;
            int32_t out_s = p + (int32_t)(((int64_t)diff * (int64_t)a->stream_phase_q16) >> 16);
            a->stream_buf[a->stream_wr] = (int16_t)out_s;
            a->stream_wr = next_wr;
            a->stream_phase_q16 += step_q16;
        }
        if (full) break;
        a->stream_phase_q16 -= 65536u;
        a->stream_prev_s = cur;
    }
    AUDIO_UNLOCK(a);
    return consumed;
}

uint32_t mosaico_audio_stream_buffered(mosaico_audio_t *a)
{
    if (!a) return 0u;
    AUDIO_LOCK(a);
    uint32_t u = a->stream_open ? stream_used_locked(a) : 0u;
    AUDIO_UNLOCK(a);
    return u;
}

uint16_t mosaico_audio_stream_level(mosaico_audio_t *a)
{
    if (!a) return 0u;
    AUDIO_LOCK(a);
    uint16_t lv = a->stream_open ? a->stream_level : 0u;
    AUDIO_UNLOCK(a);
    return lv;
}

bool mosaico_audio_stream_is_playing(mosaico_audio_t *a)
{
    if (!a) return false;
    AUDIO_LOCK(a);
    bool p = a->stream_open && !a->stream_paused && a->stream_playing;
    AUDIO_UNLOCK(a);
    return p;
}

bool mosaico_audio_render_frame(mosaico_audio_t *a,
                                int16_t out[MOSAICO_AUDIO_FRAME_SAMPLES],
                                float master_vol)
{
    if (!a || !out) return false;
    AUDIO_LOCK(a);
    if (a->stream_open && !a->stream_paused && !a->stream_playing &&
        stream_used_locked(a) >= a->stream_prebuf && a->stream_prebuf > 0u) {
        a->stream_playing = true;
    }
    bool stream_active = a->stream_open && ((!a->stream_paused && a->stream_playing) ||
                                            a->stream_gain_env > 0.002f);
    bool any_active = a->clip_remaining || stream_active || a->noise_on || a->drone_on ||
                      a->drone_env > 0.001f || a->morse_key_down || a->morse_env > 0.001f ||
                      a->bowl_rub_energy > 0.002f || a->rec_playing;
    if (!any_active) {
        for (unsigned i = 0; i < MOSAICO_AUDIO_VOICES; ++i) {
            if (a->voices[i].active) {
                any_active = true;
                break;
            }
        }
    }
    float vol = mosaico_clampf(master_vol, 0.0f, 1.0f);
    if (!any_active || (vol <= 0.0005f && !a->rec_playing)) {
        AUDIO_UNLOCK(a);
        memset(out, 0, MOSAICO_AUDIO_FRAME_SAMPLES * sizeof(int16_t));
        return false;
    }
    uint32_t clip_sum = 0u;
    uint32_t stream_sum = 0u;
    uint32_t drone_steps[4] = {
        hz_to_step(a->drone_root_hz),
        hz_to_step(a->drone_root_hz * 1.5f), /* 5th */
        hz_to_step(a->drone_root_hz * 2.0f), /* Octave */
        hz_to_step(a->drone_root_hz * 3.0f), /* 12th */
    };
    uint32_t morse_step = hz_to_step(700.0f);

    for (unsigned n = 0; n < MOSAICO_AUDIO_FRAME_SAMPLES; ++n) {
        float mix = 0.0f;

        /* 1. Polyphonic voices */
        for (unsigned i = 0; i < MOSAICO_AUDIO_VOICES; ++i) {
            mosaico_audio_voice_t *v = &a->voices[i];
            if (!v->active) continue;
            if (v->age_samples >= v->dur_samples) {
                v->active = false;
                continue;
            }
            float t = (float)v->age_samples / (float)v->dur_samples;
            float hz = v->freq_hz + (v->freq_end_hz - v->freq_hz) * t;
            float env = 1.0f;
            if (v->age_samples < 80u) env = (float)v->age_samples * (1.0f / 80.0f);
            float rem = (float)(v->dur_samples - v->age_samples);
            if (rem < 240.0f) {
                float tail = rem * (1.0f / 240.0f);
                if (tail < env) env = tail;
            }
            float sample = 0.0f;
            if (v->wave == MOSAICO_WAVE_PLUCK) {
                uint16_t p0 = v->ks_pos;
                uint16_t p1 = (uint16_t)((p0 + 1u) % v->ks_len);
                sample = v->ks_buf[p0];
                v->ks_buf[p0] = 0.498f * (v->ks_buf[p0] + v->ks_buf[p1]);
                v->ks_pos = p1;
                /* Preserve tail fade-out while keeping crisp pluck attack */
                if (v->age_samples < 80u) env = 1.0f;
            } else {
                v->phase += hz_to_step(hz);
                switch (v->wave) {
                case MOSAICO_WAVE_SINE:
                    sample = phase_sin(v->phase);
                    break;
                case MOSAICO_WAVE_TRI: {
                    float r = (float)(v->phase >> 16) * (1.0f / 65536.0f);
                    sample = (r < 0.5f) ? (4.0f * r - 1.0f) : (3.0f - 4.0f * r);
                    break;
                }
                case MOSAICO_WAVE_SQUARE:
                    sample = (v->phase & 0x80000000u) ? 0.65f : -0.65f;
                    break;
                case MOSAICO_WAVE_ORGAN:
                    sample = 0.55f * phase_sin(v->phase) +
                             0.28f * phase_sin(v->phase * 2u) +
                             0.14f * phase_sin(v->phase * 3u);
                    break;
                case MOSAICO_WAVE_STRINGS:
                    sample = 0.60f * phase_sin(v->phase) +
                             0.25f * phase_sin(v->phase * 2u + 0x10000000u) +
                             0.15f * phase_sin(v->phase * 3u);
                    break;
                case MOSAICO_WAVE_BOWL: {
                    v->phase2 += hz_to_step(hz * 2.756f);
                    v->phase3 += hz_to_step(hz * 5.404f);
                    float decay = 1.0f - t;
                    decay *= decay;
                    sample = (0.60f * phase_sin(v->phase) +
                              0.26f * phase_sin(v->phase2) +
                              0.14f * phase_sin(v->phase3)) * decay;
                    env = 1.0f;
                    break;
                }
                case MOSAICO_WAVE_CLICK: {
                    float decay = 1.0f - t;
                    decay = decay * decay * decay;
                    sample = (0.7f * phase_sin(v->phase) + 0.3f * rand_signed(&a->rng)) * decay;
                    env = 1.0f;
                    break;
                }
                default: break;
                }
            }
            mix += sample * env * v->gain;
            v->age_samples++;
        }

        /* 2. Continuous Drone (zero-click smooth fade) */
        float drone_tgt = a->drone_on ? 1.0f : 0.0f;
        a->drone_env += (drone_tgt - a->drone_env) * 0.0025f;
        if (a->drone_env > 0.0005f) {
            float d = 0.0f;
            for (int k = 0; k < 4; ++k) {
                a->drone_phase[k] += drone_steps[k];
                float boost = 1.0f + a->drone_pluck_boost[k] * 1.4f;
                a->drone_pluck_boost[k] *= 0.9994f;
                float s = phase_sin(a->drone_phase[k]);
                if (a->drone_timbre == MOSAICO_DRONE_TANPURA) {
                    s = 0.6f * s + 0.25f * phase_sin(a->drone_phase[k] * 2u) +
                        0.15f * phase_sin(a->drone_phase[k] * 4u);
                } else if (a->drone_timbre == MOSAICO_DRONE_ORGAN) {
                    s = 0.65f * s + 0.35f * phase_sin(a->drone_phase[k] * 2u);
                } else if (a->drone_timbre == MOSAICO_DRONE_STRINGS) {
                    s = 0.7f * s + 0.3f * phase_sin(a->drone_phase[k] * 3u);
                }
                float w = (k == 0) ? 0.40f : ((k == 1) ? 0.25f : ((k == 2) ? 0.22f : 0.13f));
                d += s * w * boost;
            }
            mix += d * a->drone_env * 0.42f;
        }

        /* 3. Singing Bowl Rub */
        if (a->bowl_rub_energy > 0.002f) {
            a->bowl_phase[0] += hz_to_step(256.0f);
            a->bowl_phase[1] += hz_to_step(705.5f);
            a->bowl_phase[2] += hz_to_step(1382.0f);
            float b = 0.6f * phase_sin(a->bowl_phase[0]) +
                      0.28f * phase_sin(a->bowl_phase[1]) +
                      0.12f * phase_sin(a->bowl_phase[2]);
            mix += b * a->bowl_rub_energy * 0.45f;
            a->bowl_rub_energy *= 0.9995f;
        }

        /* 4. Morse 700 Hz raised-cosine sidetone */
        float mtgt = a->morse_key_down ? 1.0f : 0.0f;
        a->morse_env += (mtgt - a->morse_env) * 0.03f;
        if (a->morse_env > 0.001f) {
            a->morse_phase += morse_step;
            mix += phase_sin(a->morse_phase) * a->morse_env * 0.42f;
        }

        /* 5. Dual-layer procedural ambient noise */
        if (a->noise_on && a->noise_master > 0.001f) {
            float w = rand_signed(&a->rng);
            /* Paul Kellet 7-pole pink noise approximation */
            a->pink_b[0] = 0.99886f * a->pink_b[0] + w * 0.0555179f;
            a->pink_b[1] = 0.99332f * a->pink_b[1] + w * 0.0750759f;
            a->pink_b[2] = 0.96900f * a->pink_b[2] + w * 0.1538520f;
            a->pink_b[3] = 0.86650f * a->pink_b[3] + w * 0.3104856f;
            a->pink_b[4] = 0.55000f * a->pink_b[4] + w * 0.5329522f;
            a->pink_b[5] = -0.7616f * a->pink_b[5] - w * 0.0168980f;
            float pink = (a->pink_b[0] + a->pink_b[1] + a->pink_b[2] + a->pink_b[3] +
                          a->pink_b[4] + a->pink_b[5] + a->pink_b[6] + w * 0.5362f) * 0.11f;
            a->pink_b[6] = w * 0.115926f;
            a->brown_state = mosaico_clampf(a->brown_state * 0.985f + w * 0.06f, -1.0f, 1.0f);

            float na = synth_noise_kind(a, 0, a->noise_a, w, pink, a->brown_state) * a->noise_gain_a;
            float nb = synth_noise_kind(a, 1, a->noise_b, w, pink, a->brown_state) * a->noise_gain_b;
            mix += (na + nb) * a->noise_master;
        }

        /* 6. Multi-slot voice playback with optional pitch shift */
        if (a->rec_playing && a->rec_active_slot >= 0 &&
            a->rec_active_slot < (int)MOSAICO_AUDIO_REC_SLOTS) {
            int s = a->rec_active_slot;
            uint32_t len = a->rec_len[s];
            uint32_t idx = (uint32_t)a->rec_play_pos;
            if (idx + 1u >= len || !a->rec_buf[s]) {
                a->rec_playing = false;
            } else {
                float frac = a->rec_play_pos - (float)idx;
                float s0 = (float)a->rec_buf[s][idx];
                float s1 = (float)a->rec_buf[s][idx + 1u];
                /* 16 ms (256-sample) linear fade-in & fade-out window to prevent clicks. */
                float fade = 1.0f;
                if (a->rec_play_pos < 256.0f) {
                    fade = a->rec_play_pos * (1.0f / 256.0f);
                }
                float rem = (float)(len - 1u) - a->rec_play_pos;
                if (rem < 256.0f) {
                    float tail = (rem > 0.0f) ? (rem * (1.0f / 256.0f)) : 0.0f;
                    if (tail < fade) fade = tail;
                }
                mix += (s0 + (s1 - s0) * frac) * (1.0f / 32768.0f) * 0.95f * fade;
                float rate = (a->rec_pitch_mode == MOSAICO_PITCH_HIGH)
                    ? 1.35f
                    : ((a->rec_pitch_mode == MOSAICO_PITCH_LOW) ? 0.78f : 1.0f);
                a->rec_play_pos += rate;
            }
        }

        /* 7. Immutable 16 kHz mono PCM16LE clip */
        if (a->clip_remaining) {
            int16_t sample;
            memcpy(&sample, a->clip_pcm, sizeof(sample));
            a->clip_pcm += 2;
            if (!--a->clip_remaining) a->clip_pcm = NULL;
            clip_sum += (uint32_t)abs((int)sample);
            mix += (float)sample * (1.0f / 32768.0f);
        }

        /* 8. On-demand PSRAM resampling stream ring */
        if (stream_active) {
            int16_t ss = 0;
            bool want = !a->stream_paused && a->stream_playing && a->stream_buf &&
                        a->stream_rd != a->stream_wr;
            if (want) {
                ss = a->stream_buf[a->stream_rd++];
                if (a->stream_rd >= a->stream_cap) a->stream_rd = 0u;
                a->stream_gain_env += (1.0f - a->stream_gain_env) * 0.03f;
            } else {
                if (!a->stream_paused && a->stream_playing) a->stream_playing = false;
                a->stream_gain_env *= 0.96f;
            }
            stream_sum += (uint32_t)abs((int)ss);
            mix += (float)ss * (1.0f / 32768.0f) * a->stream_gain_env;
        }

        mix = mosaico_clampf(mix * vol, -0.98f, 0.98f);
        out[n] = (int16_t)(mix * 32767.0f);
    }
    a->clip_level = (uint16_t)(clip_sum / MOSAICO_AUDIO_FRAME_SAMPLES);
    a->stream_level = (uint16_t)(stream_sum / MOSAICO_AUDIO_FRAME_SAMPLES);
    atomic_store_explicit(&a->rec_playing_atomic, a->rec_playing, memory_order_release);
    atomic_store_explicit(&a->rec_play_pos_bits_atomic,
                          audio_float_to_u32(a->rec_play_pos),
                          memory_order_release);
    AUDIO_UNLOCK(a);
    return vol > 0.0005f;
}
