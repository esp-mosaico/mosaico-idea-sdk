// SPDX-License-Identifier: Apache-2.0
#include "mosaico_jpeg.h"

#include <stdlib.h>
#include <string.h>

static inline uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint16_t pack_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r & 0xF8u) << 8) |
                      ((uint16_t)(g & 0xFCu) << 3) |
                      ((uint16_t)(b >> 3)));
}

bool mosaico_jpeg_get_info(const uint8_t *jpg_data, size_t jpg_len,
                           int *out_w, int *out_h)
{
    if (!jpg_data || jpg_len < 4u || jpg_data[0] != 0xFFu || jpg_data[1] != 0xD8u) {
        return false;
    }
    size_t pos = 2u;
    while (pos < jpg_len) {
        if (jpg_data[pos] != 0xFFu) return false;
        while (pos < jpg_len && jpg_data[pos] == 0xFFu) pos++;
        if (pos >= jpg_len) return false;
        uint8_t marker = jpg_data[pos++];
        if (marker == 0x00u || marker == 0xD9u || marker == 0xDAu) return false;
        if (marker == 0x01u || (marker >= 0xD0u && marker <= 0xD8u)) continue;
        if (pos + 2u > jpg_len) return false;
        uint16_t seg_len = rd_be16(jpg_data + pos);
        if (seg_len < 2u || pos + seg_len > jpg_len) return false;
        if (marker == 0xC0u) {
            if (seg_len < 11u) return false;
            uint8_t prec = jpg_data[pos + 2u];
            uint16_t h = rd_be16(jpg_data + pos + 3u);
            uint16_t w = rd_be16(jpg_data + pos + 5u);
            uint8_t ncomp = jpg_data[pos + 7u];
            if (prec != 8u || w == 0u || h == 0u || (ncomp != 1u && ncomp != 3u)) {
                return false;
            }
            if (out_w) *out_w = (int)w;
            if (out_h) *out_h = (int)h;
            return true;
        }
        /* Reject non-baseline SOF markers explicitly */
        if ((marker >= 0xC1u && marker <= 0xCFu) && marker != 0xC4u &&
            marker != 0xC8u && marker != 0xCCu) {
            return false;
        }
        pos += seg_len;
    }
    return false;
}

#ifdef ESP_PLATFORM
#include "esp32s31/rom/tjpgd.h"
#include "esp_heap_caps.h"

typedef struct {
    const uint8_t *src;
    size_t len;
    size_t pos;
    uint16_t *dst;
    int dst_w;
    int dst_h;
} rom_jpg_ctx_t;

static UINT rom_jpg_in(JDEC *jd, BYTE *buff, UINT nbyte)
{
    rom_jpg_ctx_t *c = (rom_jpg_ctx_t *)jd->device;
    size_t rem = (c->pos < c->len) ? (c->len - c->pos) : 0u;
    UINT take = (nbyte < rem) ? nbyte : (UINT)rem;
    if (buff && take > 0u) {
        memcpy(buff, c->src + c->pos, take);
    }
    c->pos += take;
    return take;
}

static UINT rom_jpg_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    rom_jpg_ctx_t *c = (rom_jpg_ctx_t *)jd->device;
    const uint8_t *rgb = (const uint8_t *)bitmap;
    int rw = (int)(rect->right - rect->left + 1);
    for (int y = rect->top; y <= rect->bottom; ++y) {
        if (y >= c->dst_h) break;
        uint16_t *row = c->dst + (size_t)y * (size_t)c->dst_w + rect->left;
        const uint8_t *s = rgb + (size_t)(y - rect->top) * (size_t)rw * 3u;
        int w_copy = rw;
        if (rect->left + w_copy > c->dst_w) w_copy = c->dst_w - rect->left;
        for (int x = 0; x < w_copy; ++x) {
            row[x] = pack_rgb565(s[x * 3 + 0], s[x * 3 + 1], s[x * 3 + 2]);
        }
    }
    return 1u;
}

bool mosaico_jpeg_decode_rgb565(const uint8_t *jpg_data, size_t jpg_len,
                                uint16_t *dst_rgb565, size_t dst_cap_pixels,
                                int *out_w, int *out_h)
{
    if (!jpg_data || jpg_len < 4u || !dst_rgb565 || dst_cap_pixels == 0u) return false;
    /* Allocate 4 KiB ROM tjpgd work pool in PSRAM (0 B internal SRAM). */
    void *work = heap_caps_malloc(4096u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!work) work = heap_caps_malloc(4096u, MALLOC_CAP_8BIT);
    if (!work) return false;

    JDEC jdec;
    rom_jpg_ctx_t ctx = {
        .src = jpg_data, .len = jpg_len, .pos = 0u,
        .dst = dst_rgb565, .dst_w = 0, .dst_h = 0,
    };
    JRESULT jr = jd_prepare(&jdec, rom_jpg_in, work, 4096u, &ctx);
    if (jr != JDR_OK || jdec.width == 0u || jdec.height == 0u ||
        (uint64_t)jdec.width * (uint64_t)jdec.height > (uint64_t)dst_cap_pixels) {
        heap_caps_free(work);
        return false;
    }
    ctx.dst_w = (int)jdec.width;
    ctx.dst_h = (int)jdec.height;
    jr = jd_decomp(&jdec, rom_jpg_out, 0u);
    heap_caps_free(work);
    if (jr != JDR_OK) return false;
    if (out_w) *out_w = ctx.dst_w;
    if (out_h) *out_h = ctx.dst_h;
    return true;
}

#else /* Pure-C11 zero-dependency Baseline SOF0 JPEG decoder for host platforms */

static const uint8_t s_zz[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

/* Orthonormal 1D IDCT basis: a(u) * cos((2*x + 1) * u * pi / 16). */
static const float s_idct_cos[8][8] = {
    { 0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f},
    { 0.49039264f,  0.41573481f,  0.27778512f,  0.09754516f, -0.09754516f, -0.27778512f, -0.41573481f, -0.49039264f},
    { 0.46193977f,  0.19134172f, -0.19134172f, -0.46193977f, -0.46193977f, -0.19134172f,  0.19134172f,  0.46193977f},
    { 0.41573481f, -0.09754516f, -0.49039264f, -0.27778512f,  0.27778512f,  0.49039264f,  0.09754516f, -0.41573481f},
    { 0.35355339f, -0.35355339f, -0.35355339f,  0.35355339f,  0.35355339f, -0.35355339f, -0.35355339f,  0.35355339f},
    { 0.27778512f, -0.49039264f,  0.09754516f,  0.41573481f, -0.41573481f, -0.09754516f,  0.49039264f, -0.27778512f},
    { 0.19134172f, -0.46193977f,  0.46193977f, -0.19134172f, -0.19134172f,  0.46193977f, -0.46193977f,  0.19134172f},
    { 0.09754516f, -0.27778512f,  0.41573481f, -0.49039264f,  0.49039264f, -0.41573481f,  0.27778512f, -0.09754516f},
};

typedef struct {
    bool valid;
    uint8_t fast_len[256];
    uint8_t fast_sym[256];
    int32_t maxcode[17];
    int32_t valoffset[17];
    uint8_t syms[256];
} jdec_huff_t;

typedef struct {
    uint8_t id;
    uint8_t h_samp;
    uint8_t v_samp;
    uint8_t qt_id;
    uint8_t dc_id;
    uint8_t ac_id;
    int dc_pred;
} jdec_comp_t;

typedef struct {
    const uint8_t *p;
    const uint8_t *end;
    uint32_t buf; /* MSB-aligned bit buffer */
    int cnt;      /* Valid real bits in top of buf (0..32) */
    bool hit_marker;
    uint8_t marker;
} jdec_bits_t;

typedef struct {
    int width;
    int height;
    int ncomp;
    int h_max;
    int v_max;
    int restart_interval;
    bool qt_valid[4];
    uint16_t qt[4][64];
    jdec_huff_t huff_dc[4];
    jdec_huff_t huff_ac[4];
    jdec_comp_t comp[3];
    int scan_order[3];
    int scan_ncomp;
    uint8_t mcu_plane[3][32 * 32];
} jdec_state_t;

static inline uint8_t clamp_u8(float v)
{
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint8_t)(v + 0.5f);
}

static bool jdec_build_huff(jdec_huff_t *h, const uint8_t counts[16], const uint8_t *syms, int total)
{
    if (total < 0 || total > 256) return false;
    memset(h, 0, sizeof(*h));
    if (total > 0) memcpy(h->syms, syms, (size_t)total);

    uint32_t code = 0u;
    int sym_idx = 0;
    for (int bits = 1; bits <= 16; ++bits) {
        int n = counts[bits - 1];
        if (n == 0) {
            h->maxcode[bits] = -1;
        } else {
            if (code + (uint32_t)n > (1u << bits)) return false;
            h->valoffset[bits] = sym_idx - (int)code;
            h->maxcode[bits] = (int32_t)(code + (uint32_t)n - 1u);
            if (bits <= 8) {
                int shift = 8 - bits;
                for (int k = 0; k < n; ++k) {
                    uint32_t prefix = (code + (uint32_t)k) << shift;
                    uint32_t span = 1u << shift;
                    uint8_t s = syms[sym_idx + k];
                    for (uint32_t j = 0; j < span; ++j) {
                        h->fast_len[prefix + j] = (uint8_t)bits;
                        h->fast_sym[prefix + j] = s;
                    }
                }
            }
            sym_idx += n;
            code += (uint32_t)n;
        }
        code <<= 1;
    }
    h->valid = true;
    return true;
}

static void jdec_bits_fill(jdec_bits_t *b)
{
    while (b->cnt <= 24 && !b->hit_marker && b->p < b->end) {
        uint8_t byte = *b->p++;
        if (byte == 0xFFu) {
            while (b->p < b->end && *b->p == 0xFFu) b->p++;
            if (b->p >= b->end) {
                b->hit_marker = true;
                b->marker = 0xD9u;
                break;
            }
            uint8_t next = *b->p++;
            if (next != 0x00u) {
                b->hit_marker = true;
                b->marker = next;
                break;
            }
        }
        b->buf |= (uint32_t)byte << (24 - b->cnt);
        b->cnt += 8;
    }
}

static inline bool jdec_read_bits(jdec_bits_t *b, int n, uint32_t *out)
{
    if (n == 0) {
        *out = 0u;
        return true;
    }
    if (b->cnt < n) jdec_bits_fill(b);
    if (b->cnt < n) return false;
    *out = b->buf >> (32 - n);
    b->buf <<= n;
    b->cnt -= n;
    return true;
}

static int jdec_decode_huff(jdec_bits_t *b, const jdec_huff_t *h)
{
    if (b->cnt < 16) jdec_bits_fill(b);
    if (b->cnt == 0) return -1;

    uint8_t idx = (uint8_t)(b->buf >> 24);
    uint8_t flen = h->fast_len[idx];
    if (flen > 0u && (int)flen <= b->cnt) {
        b->buf <<= flen;
        b->cnt -= (int)flen;
        return (int)h->fast_sym[idx];
    }

    int32_t code = 0;
    for (int bits = 1; bits <= 16; ++bits) {
        uint32_t bit = 0u;
        if (!jdec_read_bits(b, 1, &bit)) return -1;
        code = (code << 1) | (int32_t)bit;
        if (h->maxcode[bits] >= 0 && code <= h->maxcode[bits]) {
            int pos = code + h->valoffset[bits];
            if (pos < 0 || pos >= 256) return -1;
            return (int)h->syms[pos];
        }
    }
    return -1;
}

static inline int jdec_extend(uint32_t v, int bits)
{
    if (bits <= 0) return 0;
    uint32_t vt = 1u << (bits - 1);
    return (v < vt) ? ((int)v - (int)((1u << bits) - 1u)) : (int)v;
}

static bool jdec_decode_block(jdec_bits_t *b, const jdec_huff_t *dc_h,
                              const jdec_huff_t *ac_h, const uint16_t qt[64],
                              int *dc_pred, uint8_t out_block[64])
{
    float coeff[64];
    memset(coeff, 0, sizeof(coeff));

    int dc_cat = jdec_decode_huff(b, dc_h);
    if (dc_cat < 0 || dc_cat > 11) return false;
    uint32_t dc_bits = 0u;
    if (!jdec_read_bits(b, dc_cat, &dc_bits)) return false;
    *dc_pred += jdec_extend(dc_bits, dc_cat);
    coeff[0] = (float)(*dc_pred * (int)qt[0]);

    for (int k = 1; k < 64; ) {
        int sym = jdec_decode_huff(b, ac_h);
        if (sym < 0) return false;
        if (sym == 0x00) break; /* EOB */
        if (sym == 0xF0) {      /* ZRL: 16 zeros */
            k += 16;
            if (k > 64) return false;
            continue;
        }
        int run = (sym >> 4) & 0x0F;
        int cat = sym & 0x0F;
        if (cat == 0 || cat > 10) return false;
        k += run;
        if (k >= 64) return false;
        uint32_t ac_bits = 0u;
        if (!jdec_read_bits(b, cat, &ac_bits)) return false;
        int val = jdec_extend(ac_bits, cat);
        coeff[s_zz[k]] = (float)(val * (int)qt[k]);
        k++;
    }

    /* Separable 2D 8x8 IDCT */
    float tmp[64];
    for (int r = 0; r < 8; ++r) {
        const float *row = coeff + r * 8;
        float *trow = tmp + r * 8;
        for (int x = 0; x < 8; ++x) {
            float sum = 0.0f;
            for (int u = 0; u < 8; ++u) sum += row[u] * s_idct_cos[u][x];
            trow[x] = sum;
        }
    }
    for (int x = 0; x < 8; ++x) {
        for (int y = 0; y < 8; ++y) {
            float sum = 128.0f;
            for (int v = 0; v < 8; ++v) sum += tmp[v * 8 + x] * s_idct_cos[v][y];
            out_block[y * 8 + x] = clamp_u8(sum);
        }
    }
    return true;
}

static bool jdec_consume_restart(jdec_bits_t *b, int rst_idx)
{
    b->buf = 0u;
    b->cnt = 0;
    uint8_t expect = (uint8_t)(0xD0u + (unsigned)(rst_idx & 7));
    if (b->hit_marker) {
        if (b->marker != expect) return false;
        b->hit_marker = false;
        b->marker = 0u;
        return true;
    }
    while (b->p < b->end && *b->p != 0xFFu) b->p++;
    while (b->p < b->end && *b->p == 0xFFu) b->p++;
    if (b->p >= b->end) return false;
    return (*b->p++ == expect);
}

bool mosaico_jpeg_decode_rgb565(const uint8_t *jpg_data, size_t jpg_len,
                                uint16_t *dst_rgb565, size_t dst_cap_pixels,
                                int *out_w, int *out_h)
{
    if (!jpg_data || jpg_len < 4u || !dst_rgb565 || dst_cap_pixels == 0u) return false;
    if (jpg_data[0] != 0xFFu || jpg_data[1] != 0xD8u) return false;

    jdec_state_t *st = (jdec_state_t *)calloc(1u, sizeof(*st));
    if (!st) return false;

    bool ok = false;
    bool have_sof = false;
    bool have_sos = false;
    size_t pos = 2u;

    while (pos < jpg_len && !have_sos) {
        if (jpg_data[pos] != 0xFFu) goto done;
        while (pos < jpg_len && jpg_data[pos] == 0xFFu) pos++;
        if (pos >= jpg_len) goto done;
        uint8_t marker = jpg_data[pos++];
        if (marker == 0x00u || marker == 0xD9u) goto done;
        if (marker == 0x01u || (marker >= 0xD0u && marker <= 0xD8u)) continue;

        if (pos + 2u > jpg_len) goto done;
        uint16_t seg_len = rd_be16(jpg_data + pos);
        if (seg_len < 2u || pos + seg_len > jpg_len) goto done;
        const uint8_t *seg = jpg_data + pos + 2u;
        size_t payload = (size_t)seg_len - 2u;
        pos += seg_len;

        if (marker == 0xDBu) { /* DQT */
            size_t off = 0u;
            while (off < payload) {
                uint8_t pq_tq = seg[off++];
                uint8_t prec = pq_tq >> 4;
                uint8_t tq = pq_tq & 0x0Fu;
                if (tq >= 4u || (prec != 0u && prec != 1u)) goto done;
                size_t need = (prec == 0u) ? 64u : 128u;
                if (off + need > payload) goto done;
                for (int i = 0; i < 64; ++i) {
                    st->qt[tq][i] = (prec == 0u) ? (uint16_t)seg[off + (size_t)i]
                                                 : rd_be16(seg + off + (size_t)i * 2u);
                }
                st->qt_valid[tq] = true;
                off += need;
            }
        } else if (marker == 0xC4u) { /* DHT */
            size_t off = 0u;
            while (off < payload) {
                if (off + 17u > payload) goto done;
                uint8_t tc_th = seg[off++];
                uint8_t tc = tc_th >> 4;
                uint8_t th = tc_th & 0x0Fu;
                if (tc > 1u || th >= 4u) goto done;
                const uint8_t *counts = seg + off;
                off += 16u;
                int total = 0;
                for (int i = 0; i < 16; ++i) total += counts[i];
                if (total > 256 || off + (size_t)total > payload) goto done;
                jdec_huff_t *dst_h = (tc == 0u) ? &st->huff_dc[th] : &st->huff_ac[th];
                if (!jdec_build_huff(dst_h, counts, seg + off, total)) goto done;
                off += (size_t)total;
            }
        } else if (marker == 0xDDu) { /* DRI */
            if (payload != 2u) goto done;
            st->restart_interval = (int)rd_be16(seg);
        } else if (marker == 0xC0u) { /* SOF0 Baseline DCT */
            if (have_sof || payload < 6u) goto done;
            uint8_t prec = seg[0];
            uint16_t h = rd_be16(seg + 1u);
            uint16_t w = rd_be16(seg + 3u);
            uint8_t ncomp = seg[5];
            if (prec != 8u || w == 0u || h == 0u || (ncomp != 1u && ncomp != 3u)) goto done;
            if ((uint64_t)w * (uint64_t)h > (uint64_t)dst_cap_pixels) goto done;
            if (payload != 6u + (size_t)ncomp * 3u) goto done;
            st->width = (int)w;
            st->height = (int)h;
            st->ncomp = (int)ncomp;
            st->h_max = 1;
            st->v_max = 1;
            int total_blocks = 0;
            for (int c = 0; c < st->ncomp; ++c) {
                uint8_t cid = seg[6 + c * 3 + 0];
                uint8_t hv = seg[6 + c * 3 + 1];
                uint8_t qt_id = seg[6 + c * 3 + 2];
                uint8_t hs = hv >> 4;
                uint8_t vs = hv & 0x0Fu;
                if ((hs != 1u && hs != 2u && hs != 4u) ||
                    (vs != 1u && vs != 2u && vs != 4u) || qt_id >= 4u) {
                    goto done;
                }
                st->comp[c].id = cid;
                st->comp[c].h_samp = hs;
                st->comp[c].v_samp = vs;
                st->comp[c].qt_id = qt_id;
                if ((int)hs > st->h_max) st->h_max = (int)hs;
                if ((int)vs > st->v_max) st->v_max = (int)vs;
                total_blocks += (int)hs * (int)vs;
            }
            if (total_blocks > 10) goto done;
            for (int c = 0; c < st->ncomp; ++c) {
                if ((st->h_max % st->comp[c].h_samp) != 0 ||
                    (st->v_max % st->comp[c].v_samp) != 0) {
                    goto done;
                }
            }
            have_sof = true;
        } else if ((marker >= 0xC1u && marker <= 0xCFu) && marker != 0xC8u && marker != 0xCCu) {
            /* Reject progressive / lossless / arithmetic SOF markers */
            goto done;
        } else if (marker == 0xDAu) { /* SOS */
            if (!have_sof || payload < 4u) goto done;
            int ns = (int)seg[0];
            if (ns != st->ncomp || payload != 4u + (size_t)ns * 2u) goto done;
            for (int s = 0; s < ns; ++s) {
                uint8_t cid = seg[1 + s * 2 + 0];
                uint8_t td_ta = seg[1 + s * 2 + 1];
                uint8_t td = td_ta >> 4;
                uint8_t ta = td_ta & 0x0Fu;
                if (td >= 4u || ta >= 4u || !st->huff_dc[td].valid || !st->huff_ac[ta].valid) {
                    goto done;
                }
                int match = -1;
                for (int c = 0; c < st->ncomp; ++c) {
                    if (st->comp[c].id == cid) {
                        match = c;
                        break;
                    }
                }
                if (match < 0 || !st->qt_valid[st->comp[match].qt_id]) goto done;
                st->comp[match].dc_id = td;
                st->comp[match].ac_id = ta;
                st->scan_order[s] = match;
            }
            /* Baseline scan spectral selection must be Ss=0, Se=63, Ah/Al=0 */
            if (seg[1 + ns * 2 + 0] != 0u || seg[1 + ns * 2 + 1] != 63u ||
                seg[1 + ns * 2 + 2] != 0u) {
                goto done;
            }
            st->scan_ncomp = ns;
            have_sos = true;
        }
    }

    if (!have_sof || !have_sos) goto done;

    jdec_bits_t bits = {
        .p = jpg_data + pos,
        .end = jpg_data + jpg_len,
        .buf = 0u,
        .cnt = 0,
        .hit_marker = false,
        .marker = 0u,
    };

    const int mcu_w = st->h_max * 8;
    const int mcu_h = st->v_max * 8;
    const int mcus_x = (st->width + mcu_w - 1) / mcu_w;
    const int mcus_y = (st->height + mcu_h - 1) / mcu_h;
    int mcu_count = 0;
    int rst_idx = 0;

    for (int my = 0; my < mcus_y; ++my) {
        for (int mx = 0; mx < mcus_x; ++mx) {
            if (st->restart_interval > 0 && mcu_count > 0 &&
                (mcu_count % st->restart_interval) == 0) {
                if (!jdec_consume_restart(&bits, rst_idx++)) goto done;
                for (int c = 0; c < st->ncomp; ++c) st->comp[c].dc_pred = 0;
            }

            for (int si = 0; si < st->scan_ncomp; ++si) {
                int c = st->scan_order[si];
                jdec_comp_t *cp = &st->comp[c];
                const int plane_w = (int)cp->h_samp * 8;
                for (int bv = 0; bv < (int)cp->v_samp; ++bv) {
                    for (int bh = 0; bh < (int)cp->h_samp; ++bh) {
                        uint8_t block[64];
                        if (!jdec_decode_block(&bits, &st->huff_dc[cp->dc_id],
                                               &st->huff_ac[cp->ac_id],
                                               st->qt[cp->qt_id],
                                               &cp->dc_pred, block)) {
                            goto done;
                        }
                        for (int py = 0; py < 8; ++py) {
                            memcpy(&st->mcu_plane[c][(bv * 8 + py) * plane_w + bh * 8],
                                   block + py * 8, 8u);
                        }
                    }
                }
            }

            const int base_x = mx * mcu_w;
            const int base_y = my * mcu_h;
            const int lim_x = (base_x + mcu_w <= st->width) ? mcu_w : (st->width - base_x);
            const int lim_y = (base_y + mcu_h <= st->height) ? mcu_h : (st->height - base_y);

            if (st->ncomp == 1) {
                const int pw0 = (int)st->comp[0].h_samp * 8;
                for (int py = 0; py < lim_y; ++py) {
                    uint16_t *drow = dst_rgb565 + (size_t)(base_y + py) * (size_t)st->width + base_x;
                    for (int px = 0; px < lim_x; ++px) {
                        uint8_t yv = st->mcu_plane[0][py * pw0 + px];
                        drow[px] = pack_rgb565(yv, yv, yv);
                    }
                }
            } else {
                const int pw0 = (int)st->comp[0].h_samp * 8;
                const int pw1 = (int)st->comp[1].h_samp * 8;
                const int pw2 = (int)st->comp[2].h_samp * 8;
                const int sx0 = st->h_max / st->comp[0].h_samp;
                const int sy0 = st->v_max / st->comp[0].v_samp;
                const int sx1 = st->h_max / st->comp[1].h_samp;
                const int sy1 = st->v_max / st->comp[1].v_samp;
                const int sx2 = st->h_max / st->comp[2].h_samp;
                const int sy2 = st->v_max / st->comp[2].v_samp;
                for (int py = 0; py < lim_y; ++py) {
                    uint16_t *drow = dst_rgb565 + (size_t)(base_y + py) * (size_t)st->width + base_x;
                    const int y0 = (py / sy0) * pw0;
                    const int y1 = (py / sy1) * pw1;
                    const int y2 = (py / sy2) * pw2;
                    for (int px = 0; px < lim_x; ++px) {
                        float yv = (float)st->mcu_plane[0][y0 + (px / sx0)];
                        float cb = (float)st->mcu_plane[1][y1 + (px / sx1)] - 128.0f;
                        float cr = (float)st->mcu_plane[2][y2 + (px / sx2)] - 128.0f;
                        uint8_t r = clamp_u8(yv + 1.402f * cr);
                        uint8_t g = clamp_u8(yv - 0.344136f * cb - 0.714136f * cr);
                        uint8_t b = clamp_u8(yv + 1.772f * cb);
                        drow[px] = pack_rgb565(r, g, b);
                    }
                }
            }
            mcu_count++;
        }
    }

    if (out_w) *out_w = st->width;
    if (out_h) *out_h = st->height;
    ok = true;

done:
    free(st);
    return ok;
}
#endif
