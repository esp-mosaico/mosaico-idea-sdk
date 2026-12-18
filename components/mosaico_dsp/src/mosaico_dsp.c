// SPDX-License-Identifier: Apache-2.0
#include "mosaico_dsp.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static inline float dsp_clampf(float v, float lo, float hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline int dsp_clampi(int v, int lo, int hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline int dsp_ifloorf(float x)
{
    int i = (int)x;
    return (x < (float)i) ? (i - 1) : i;
}

/* Fast pure-float IEEE-754 log2f (zero libm transcendentals, zero double).
 * Max error over all positive normal floats < 2e-5 (< 0.024 musical cents). */
static inline float fast_log2f(float x)
{
    if (!(x > 0.0f)) return -128.0f;
    uint32_t bits;
    memcpy(&bits, &x, sizeof(bits));
    int32_t exp = (int32_t)((bits >> 23) & 0xFFu) - 127;
    uint32_t mant_bits = (bits & 0x007FFFFFu) | 0x3F800000u;
    float m;
    memcpy(&m, &mant_bits, sizeof(m));
    float u = (m - 1.0f) / (m + 1.0f);
    float u2 = u * u;
    float p = u * (2.88539008f + u2 * (0.96179669f + u2 * (0.57707802f + u2 * 0.41219858f)));
    return (float)exp + p;
}

static inline float fast_log10f(float x)
{
    return fast_log2f(x) * 0.301029996f;
}

/* Approximate A-weighting gain (linear) across 128 bins of 256-pt FFT @ 16 kHz (62.5 Hz/bin). */
static float a_weight_linear(float f_hz)
{
    if (f_hz < 20.0f) return 0.05f;
    float f2 = f_hz * f_hz;
    float n1 = 12194.0f * 12194.0f;
    float d1 = f2 + 20.6f * 20.6f;
    float d2 = sqrtf((f2 + 107.7f * 107.7f) * (f2 + 737.9f * 737.9f));
    float d3 = f2 + n1;
    float ra = (n1 * f2 * f2) / (d1 * d2 * d3 + 1.0f);
    return ra * 1.2589f; /* normalize 1 kHz to 1.0 */
}

#ifdef ESP_PLATFORM
#define DSP_RING_LOCK(d)   portENTER_CRITICAL(&(d)->ring_lock)
#define DSP_RING_UNLOCK(d) portEXIT_CRITICAL(&(d)->ring_lock)
#else
#define DSP_RING_LOCK(d)   ((void)(d))
#define DSP_RING_UNLOCK(d) ((void)(d))
#endif

void mosaico_dsp_init(mosaico_dsp_t *d, uint16_t a4_hz)
{
    if (!d) return;
    memset(d, 0, sizeof(*d));
#ifdef ESP_PLATFORM
    portMUX_INITIALIZE(&d->ring_lock);
#endif
    d->a4_hz = (a4_hz >= 415 && a4_hz <= 446) ? a4_hz : 440;
    d->last_analyzed_yin = true;
    d->midi_note = -1;
    d->rms_dbfs = -90.0f;
    d->db_fast = 32.0f;
    d->db_slow = 32.0f;
    d->db_max = 32.0f;
    d->db_avg = 32.0f;
    for (unsigned i = 0; i < MOSAICO_DSP_FFT_SIZE; ++i) {
        d->hann_win[i] = 0.5f * (1.0f - cosf(6.28318531f * (float)i / (float)(MOSAICO_DSP_FFT_SIZE - 1u)));
    }
    for (unsigned k = 0; k < MOSAICO_DSP_FFT_SIZE / 2u; ++k) {
        float freq = (float)k * ((float)MOSAICO_DSP_SAMPLE_RATE / (float)MOSAICO_DSP_FFT_SIZE);
        d->a_weight[k] = a_weight_linear(freq);
    }
}

void mosaico_dsp_reset_stats(mosaico_dsp_t *d)
{
    if (!d) return;
    d->db_max = d->db_fast;
    d->db_avg = d->db_fast;
    d->db_avg_n = 1;
}

void mosaico_dsp_feed(mosaico_dsp_t *d, const int16_t *pcm, size_t count)
{
    if (!d || !pcm || count == 0u) return;
    DSP_RING_LOCK(d);
    uint16_t pos = d->write_pos;
    for (size_t i = 0; i < count; ++i) {
        d->ring[pos] = pcm[i];
        pos = (uint16_t)((pos + 1u) & (MOSAICO_DSP_WIN_SIZE - 1u));
    }
    d->write_pos = pos;
    d->sample_seq += (uint32_t)count;
    DSP_RING_UNLOCK(d);
}

static void fft_256(float *re, float *im)
{
    /* Bit reversal */
    unsigned j = 0;
    for (unsigned i = 1; i < MOSAICO_DSP_FFT_SIZE; ++i) {
        unsigned bit = MOSAICO_DSP_FFT_SIZE >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }
    for (unsigned len = 2; len <= MOSAICO_DSP_FFT_SIZE; len <<= 1) {
        float ang = -6.28318531f / (float)len;
        float wlen_r = cosf(ang);
        float wlen_i = sinf(ang);
        unsigned half = len >> 1;
        for (unsigned i = 0; i < MOSAICO_DSP_FFT_SIZE; i += len) {
            float wr = 1.0f, wi = 0.0f;
            for (unsigned k = 0; k < half; ++k) {
                float ur = re[i + k], ui = im[i + k];
                float vr = re[i + k + half] * wr - im[i + k + half] * wi;
                float vi = re[i + k + half] * wi + im[i + k + half] * wr;
                re[i + k] = ur + vr;
                im[i + k] = ui + vi;
                re[i + k + half] = ur - vr;
                im[i + k + half] = ui - vi;
                float nwr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
            }
        }
    }
}

void mosaico_dsp_analyze(mosaico_dsp_t *d)
{
    mosaico_dsp_analyze_ex(d, true);
}

void mosaico_dsp_analyze_ex(mosaico_dsp_t *d, bool run_yin)
{
    if (!d) return;
    float a4 = (d->a4_hz >= 415u && d->a4_hz <= 446u) ? (float)d->a4_hz : 440.0f;

    /* Copy linearized 512-sample window under brief lock; 0-us early exit if unchanged */
    float *x = d->work_x;
    uint32_t seq_snap = 0u;
    DSP_RING_LOCK(d);
    seq_snap = d->sample_seq;
    if (seq_snap == d->last_analyzed_seq && (!run_yin || d->last_analyzed_yin)) {
        DSP_RING_UNLOCK(d);
        d->clap_edge = false;
        return;
    }
    uint16_t start = d->write_pos;
    for (unsigned i = 0; i < MOSAICO_DSP_WIN_SIZE; ++i) {
        x[i] = (float)d->ring[(start + i) & (MOSAICO_DSP_WIN_SIZE - 1u)] * (1.0f / 32768.0f);
    }
    DSP_RING_UNLOCK(d);
    d->last_analyzed_seq = seq_snap;
    d->last_analyzed_yin = run_yin;

    float mean = 0.0f;
    for (unsigned i = 0; i < MOSAICO_DSP_WIN_SIZE; ++i) mean += x[i];
    mean *= (1.0f / (float)MOSAICO_DSP_WIN_SIZE);
    float sum_sq = 0.0f;
    for (unsigned i = 0; i < MOSAICO_DSP_WIN_SIZE; ++i) {
        x[i] -= mean;
        sum_sq += x[i] * x[i];
    }
    float rms = sqrtf(sum_sq * (1.0f / (float)MOSAICO_DSP_WIN_SIZE));
    d->rms_dbfs = (rms > 1e-5f) ? (20.0f * fast_log10f(rms)) : -96.0f;

    /* Save pitch-locked waveform slice (find rising zero-crossing) */
    unsigned trig = MOSAICO_DSP_WIN_SIZE - 192u;
    for (unsigned i = MOSAICO_DSP_WIN_SIZE - 256u; i < MOSAICO_DSP_WIN_SIZE - 129u; ++i) {
        if (x[i] <= 0.0f && x[i + 1u] > 0.0f) { trig = i; break; }
    }
    for (unsigned i = 0; i < 128u; ++i) {
        float s = dsp_clampf(x[trig + i] * 32767.0f, -32767.0f, 32767.0f);
        d->scope_wave[i] = (int16_t)s;
    }

    /* 256-point precomputed Hann-windowed FFT on newest 256 samples */
    float *re = d->work_re;
    float *im = d->work_im;
    for (unsigned i = 0; i < MOSAICO_DSP_FFT_SIZE; ++i) {
        re[i] = x[MOSAICO_DSP_WIN_SIZE - MOSAICO_DSP_FFT_SIZE + i] * d->hann_win[i];
        im[i] = 0.0f;
    }
    fft_256(re, im);

    float aw_energy = 0.0f;
    float flux = 0.0f;
    float inv_a4 = 1.0f / a4;
    memset(d->chroma12, 0, sizeof(d->chroma12));
    for (unsigned b = 0; b < 32u; ++b) d->bands32[b] *= 0.55f;

    for (unsigned k = 1; k < MOSAICO_DSP_FFT_SIZE / 2u; ++k) {
        float mag = sqrtf(re[k] * re[k] + im[k] * im[k]) * (2.0f / (float)MOSAICO_DSP_FFT_SIZE);
        float freq = (float)k * ((float)MOSAICO_DSP_SAMPLE_RATE / (float)MOSAICO_DSP_FFT_SIZE);
        float aw = d->a_weight[k];
        aw_energy += (mag * aw) * (mag * aw);

        float diff = mag - d->prev_mag[k];
        if (diff > 0.0f) flux += diff;
        d->prev_mag[k] = mag;

        /* Map k=1..127 across all 32 visual bands (0..31, no dead band 0) */
        unsigned km1 = k - 1u;
        unsigned band = (km1 < 16u) ? km1 : (16u + ((km1 - 16u) * 16u) / (MOSAICO_DSP_FFT_SIZE / 2u - 17u));
        if (band >= 32u) band = 31u;
        float norm = dsp_clampf(mag * 9.0f, 0.0f, 1.0f);
        if (norm > d->bands32[band]) d->bands32[band] = norm;

        /* Accumulate 12-pitch chroma energy (fast_log2f, zero libm log2f) */
        if (freq >= 60.0f && freq <= 4000.0f && mag > 0.002f) {
            float m = 69.0f + 12.0f * fast_log2f(freq * inv_a4);
            int pc = ((dsp_ifloorf(m + 0.5f) % 12) + 12) % 12;
            d->chroma12[pc] += mag;
        }
    }
    for (unsigned b = 0; b < 32u; ++b) {
        if (d->bands32[b] > d->peaks32[b]) d->peaks32[b] = d->bands32[b];
        else d->peaks32[b] *= 0.94f;
    }

    /* Normalize chroma */
    float cmax = 0.001f;
    for (int i = 0; i < 12; ++i) if (d->chroma12[i] > cmax) cmax = d->chroma12[i];
    float inv_cmax = 1.0f / cmax;
    for (int i = 0; i < 12; ++i) d->chroma12[i] = dsp_clampf(d->chroma12[i] * inv_cmax, 0.0f, 1.0f);

    /* Approximate dB(A) SPL (reference offset calibrated for ES8311 @ 21dB gain) */
    float aw_rms = sqrtf(aw_energy);
    float db_inst = (aw_rms > 1e-6f) ? (96.0f + 20.0f * fast_log10f(aw_rms)) : 28.0f;
    db_inst = dsp_clampf(db_inst, 28.0f, 118.0f);
    d->db_fast = d->db_fast * 0.65f + db_inst * 0.35f;
    d->db_slow = d->db_slow * 0.92f + db_inst * 0.08f;
    if (d->db_fast > d->db_max) d->db_max = d->db_fast;
    d->db_avg_n++;
    d->db_avg += (d->db_fast - d->db_avg) / (float)(d->db_avg_n > 300u ? 300u : d->db_avg_n);

    /* Clap / transient onset detection */
    d->onset_flux = flux;
    d->clap_edge = false;
    if (flux > 0.35f && rms > 0.04f && (seq_snap - d->last_clap_seq) > 2800u) {
        d->clap_edge = true;
        d->last_clap_seq = seq_snap;
    }

    if (!run_yin) return;

    /* YIN Pitch Detection (lags 14..295 => 54 Hz A1 .. 1142 Hz D6) */
    if (rms < 0.008f) {
        d->pitch_hz = 0.0f;
        d->pitch_conf = 0.0f;
        d->midi_note = -1;
        d->cents = 0.0f;
        return;
    }

    enum { YIN_MAX_LAG = MOSAICO_DSP_YIN_MAX_LAG, YIN_W = MOSAICO_DSP_WIN_SIZE - MOSAICO_DSP_YIN_MAX_LAG };
    float *diff_fn = d->work_diff;
    float *cmnd = d->work_cmnd;
    diff_fn[0] = 0.0f;
    cmnd[0] = 1.0f;
    float running = 0.0f;
    int best_tau = -1;
    float best_val = 1.0f;
    bool in_dip = false;

    for (int tau = 1; tau < YIN_MAX_LAG; ++tau) {
        const float *xp = x;
        const float *xt = x + tau;
        float acc0 = 0.0f, acc1 = 0.0f, acc2 = 0.0f, acc3 = 0.0f;
        int i = 0;
        for (; i + 3 < YIN_W; i += 4) {
            float d0 = xp[i]     - xt[i];
            float d1 = xp[i + 1] - xt[i + 1];
            float d2 = xp[i + 2] - xt[i + 2];
            float d3 = xp[i + 3] - xt[i + 3];
            acc0 += d0 * d0;
            acc1 += d1 * d1;
            acc2 += d2 * d2;
            acc3 += d3 * d3;
        }
        float diff_sum = (acc0 + acc1) + (acc2 + acc3);
        for (; i < YIN_W; ++i) {
            float delta = xp[i] - xt[i];
            diff_sum += delta * delta;
        }
        diff_fn[tau] = diff_sum;
        running += diff_sum;
        float cval = (running > 1e-9f) ? (diff_sum * (float)tau / running) : 1.0f;
        cmnd[tau] = cval;

        if (tau >= 14) {
            if (!in_dip) {
                if (tau < YIN_MAX_LAG - 1) {
                    if (cval < 0.14f) {
                        in_dip = true;
                        best_tau = tau;
                        best_val = cval;
                    } else if (cval < best_val) {
                        best_val = cval;
                        best_tau = tau;
                    }
                }
            } else {
                if (tau < YIN_MAX_LAG - 1 && cval < best_val) {
                    best_tau = tau;
                    best_val = cval;
                } else {
                    /* First local minimum < 0.14 confirmed and diff_fn[best_tau + 1] ready */
                    break;
                }
            }
        }
    }

    if (best_tau >= 14 && best_tau < YIN_MAX_LAG - 1 && best_val < 0.25f) {
        /* Parabolic interpolation on raw difference function (de Cheveigne 2002) */
        float s0 = diff_fn[best_tau - 1];
        float s1 = diff_fn[best_tau];
        float s2 = diff_fn[best_tau + 1];
        float denom = 2.0f * (s0 - 2.0f * s1 + s2);
        float shift = (denom > 1e-9f) ? ((s0 - s2) / denom) : 0.0f;
        shift = dsp_clampf(shift, -0.5f, 0.5f);
        float exact_tau = (float)best_tau + shift;
        float hz = (float)MOSAICO_DSP_SAMPLE_RATE / exact_tau;
        float midi_f = 69.0f + 12.0f * fast_log2f(hz * inv_a4);
        int midi_i = dsp_ifloorf(midi_f + 0.5f);
        d->pitch_hz = hz;
        d->pitch_conf = dsp_clampf(1.0f - best_val, 0.0f, 1.0f);
        d->midi_note = (int8_t)dsp_clampi(midi_i, 24, 96);
        d->cents = dsp_clampf((midi_f - (float)midi_i) * 100.0f, -50.0f, 50.0f);
    } else {
        d->pitch_hz = 0.0f;
        d->pitch_conf = 0.0f;
        d->midi_note = -1;
        d->cents = 0.0f;
    }
}

void mosaico_dsp_midi_name(int midi, bool use_flat, char *out, size_t cap)
{
    static const char *const k_sharp[12] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    static const char *const k_flat[12]  = {"C","Db","D","Eb","E","F","Gb","G","Ab","A","Bb","B"};
    if (!out || cap == 0u) return;
    if (midi < 0 || midi > 127) { snprintf(out, cap, "--"); return; }
    int pc = midi % 12;
    int oct = (midi / 12) - 1;
    snprintf(out, cap, "%s%d", use_flat ? k_flat[pc] : k_sharp[pc], oct);
}

float mosaico_dsp_midi_to_hz(float midi, uint16_t a4_hz)
{
    return (float)a4_hz * powf(2.0f, (midi - 69.0f) * (1.0f / 12.0f));
}
