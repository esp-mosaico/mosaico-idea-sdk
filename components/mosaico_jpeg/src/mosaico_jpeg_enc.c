/* SPDX-License-Identifier: Apache-2.0 */
/**
 * Compact zero-allocation baseline JPEG (JFIF 1.01, YCbCr 4:2:0) encoder
 * using standard ITU-T T.81 Annex K quantization & Huffman tables and
 * single-precision AAN 8x8 FDCT (zero double, zero heap).
 */
#include "mosaico_jpeg.h"

#include <string.h>

static const uint8_t k_zigzag[64] = {
     0,  1,  5,  6, 14, 15, 27, 28,
     2,  4,  7, 13, 16, 26, 29, 42,
     3,  8, 12, 17, 25, 30, 41, 43,
     9, 11, 18, 24, 31, 40, 44, 53,
    10, 19, 23, 32, 39, 45, 52, 54,
    20, 22, 33, 38, 46, 51, 55, 60,
    21, 34, 37, 47, 50, 56, 59, 61,
    35, 36, 48, 49, 57, 58, 62, 63
};

static const uint8_t k_std_lum_q[64] = {
    16, 11, 10, 16, 24,  40,  51,  61,
    12, 12, 14, 19, 26,  58,  60,  55,
    14, 13, 16, 24, 40,  57,  69,  56,
    14, 17, 22, 29, 51,  87,  80,  62,
    18, 22, 37, 56, 68, 109, 103,  77,
    24, 35, 55, 64, 81, 104, 113,  92,
    49, 64, 78, 87,103, 121, 120, 101,
    72, 92, 95, 98,112, 100, 103,  99
};

static const uint8_t k_std_chr_q[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99
};

static const uint8_t k_dc_lum_bits[16] = {0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0};
static const uint8_t k_dc_lum_vals[12] = {0,1,2,3,4,5,6,7,8,9,10,11};

static const uint8_t k_dc_chr_bits[16] = {0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0};
static const uint8_t k_dc_chr_vals[12] = {0,1,2,3,4,5,6,7,8,9,10,11};

static const uint8_t k_ac_lum_bits[16] = {0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d};
static const uint8_t k_ac_lum_vals[162] = {
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
    0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
    0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
    0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};

static const uint8_t k_ac_chr_bits[16] = {0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77};
static const uint8_t k_ac_chr_vals[162] = {
    0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
    0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,
    0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
    0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,
    0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,
    0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
    0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,
    0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,
    0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
    0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};

static const float k_aan_scale[8] = {
    1.0f, 1.387039845f, 1.306562965f, 1.175875602f,
    1.0f, 0.785694958f, 0.541196100f, 0.275899379f
};

typedef struct {
    uint16_t code;
    uint8_t len;
} huff_sym_t;

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    uint32_t bitbuf;
    int bitcnt;
    bool overflow;
} jpeg_writer_t;

static inline void jw_put_byte(jpeg_writer_t *w, uint8_t b)
{
    if (w->pos < w->cap) {
        w->buf[w->pos++] = b;
    } else {
        w->overflow = true;
    }
}

static inline void jw_put_bytes(jpeg_writer_t *w, const uint8_t *src, size_t n)
{
    if (n <= w->cap - w->pos) {
        memcpy(w->buf + w->pos, src, n);
        w->pos += n;
    } else {
        w->overflow = true;
    }
}

static inline void jw_put_be16(jpeg_writer_t *w, uint16_t v)
{
    jw_put_byte(w, (uint8_t)(v >> 8));
    jw_put_byte(w, (uint8_t)(v & 0xFFu));
}

static inline void jw_put_bits(jpeg_writer_t *w, uint32_t bits, int nbits)
{
    w->bitbuf = (w->bitbuf << nbits) | (bits & ((1u << nbits) - 1u));
    w->bitcnt += nbits;
    while (w->bitcnt >= 8) {
        w->bitcnt -= 8;
        uint8_t out = (uint8_t)((w->bitbuf >> w->bitcnt) & 0xFFu);
        jw_put_byte(w, out);
        if (out == 0xFFu) {
            jw_put_byte(w, 0x00u);
        }
    }
}

static void jw_flush_bits(jpeg_writer_t *w)
{
    if (w->bitcnt > 0) {
        int pad = 8 - w->bitcnt;
        jw_put_bits(w, (1u << pad) - 1u, pad);
    }
}

static void build_huff_table(const uint8_t bits[16], const uint8_t *vals,
                             huff_sym_t *table, size_t table_cap)
{
    memset(table, 0, table_cap * sizeof(huff_sym_t));
    uint32_t code = 0u;
    size_t idx = 0u;
    for (int len = 1; len <= 16; ++len) {
        for (int k = 0; k < (int)bits[len - 1]; ++k) {
            uint8_t sym = vals[idx++];
            if (sym < table_cap) {
                table[sym].code = (uint16_t)code;
                table[sym].len = (uint8_t)len;
            }
            code++;
        }
        code <<= 1;
    }
}

static void write_dht(jpeg_writer_t *w, uint8_t tc_th,
                      const uint8_t bits[16], const uint8_t *vals, size_t val_len)
{
    jw_put_be16(w, 0xFFC4u);
    jw_put_be16(w, (uint16_t)(2u + 1u + 16u + val_len));
    jw_put_byte(w, tc_th);
    jw_put_bytes(w, bits, 16u);
    jw_put_bytes(w, vals, val_len);
}

static void aan_fdct_8x8(float d[64])
{
    for (int row = 0; row < 64; row += 8) {
        float t0 = d[row + 0] + d[row + 7];
        float t7 = d[row + 0] - d[row + 7];
        float t1 = d[row + 1] + d[row + 6];
        float t6 = d[row + 1] - d[row + 6];
        float t2 = d[row + 2] + d[row + 5];
        float t5 = d[row + 2] - d[row + 5];
        float t3 = d[row + 3] + d[row + 4];
        float t4 = d[row + 3] - d[row + 4];

        float t10 = t0 + t3;
        float t13 = t0 - t3;
        float t11 = t1 + t2;
        float t12 = t1 - t2;

        d[row + 0] = t10 + t11;
        d[row + 4] = t10 - t11;

        float z1 = (t12 + t13) * 0.707106781f;
        d[row + 2] = t13 + z1;
        d[row + 6] = t13 - z1;

        t10 = t4 + t5;
        t11 = t5 + t6;
        t12 = t6 + t7;

        float z5 = (t10 - t12) * 0.382683433f;
        float z2 = 0.541196100f * t10 + z5;
        float z4 = 1.306562965f * t12 + z5;
        float z3 = t11 * 0.707106781f;

        float z11 = t7 + z3;
        float z13 = t7 - z3;

        d[row + 5] = z13 + z2;
        d[row + 3] = z13 - z2;
        d[row + 1] = z11 + z4;
        d[row + 7] = z11 - z4;
    }

    for (int col = 0; col < 8; ++col) {
        float t0 = d[col +  0] + d[col + 56];
        float t7 = d[col +  0] - d[col + 56];
        float t1 = d[col +  8] + d[col + 48];
        float t6 = d[col +  8] - d[col + 48];
        float t2 = d[col + 16] + d[col + 40];
        float t5 = d[col + 16] - d[col + 40];
        float t3 = d[col + 24] + d[col + 32];
        float t4 = d[col + 24] - d[col + 32];

        float t10 = t0 + t3;
        float t13 = t0 - t3;
        float t11 = t1 + t2;
        float t12 = t1 - t2;

        d[col +  0] = t10 + t11;
        d[col + 32] = t10 - t11;

        float z1 = (t12 + t13) * 0.707106781f;
        d[col + 16] = t13 + z1;
        d[col + 48] = t13 - z1;

        t10 = t4 + t5;
        t11 = t5 + t6;
        t12 = t6 + t7;

        float z5 = (t10 - t12) * 0.382683433f;
        float z2 = 0.541196100f * t10 + z5;
        float z4 = 1.306562965f * t12 + z5;
        float z3 = t11 * 0.707106781f;

        float z11 = t7 + z3;
        float z13 = t7 - z3;

        d[col + 40] = z13 + z2;
        d[col + 24] = z13 - z2;
        d[col +  8] = z11 + z4;
        d[col + 56] = z11 - z4;
    }
}

static inline int bit_category(int v)
{
    int a = (v < 0) ? -v : v;
    int bits = 0;
    while (a > 0) {
        a >>= 1;
        bits++;
    }
    return bits;
}

static int encode_block(jpeg_writer_t *w, float block[64], const float fdtbl[64],
                        int prev_dc, const huff_sym_t dc_ht[12], const huff_sym_t ac_ht[256])
{
    aan_fdct_8x8(block);

    int zz[64];
    for (int i = 0; i < 64; ++i) {
        float v = block[i] * fdtbl[i];
        zz[k_zigzag[i]] = (int)((v >= 0.0f) ? (v + 0.5f) : (v - 0.5f));
    }

    int dc = zz[0];
    int diff = dc - prev_dc;
    int cat = bit_category(diff);
    if (cat > 11) cat = 11;
    jw_put_bits(w, dc_ht[cat].code, dc_ht[cat].len);
    if (cat > 0) {
        uint32_t bits = (diff < 0) ? (uint32_t)(diff + (1 << cat) - 1) : (uint32_t)diff;
        jw_put_bits(w, bits, cat);
    }

    int end_pos = 63;
    while (end_pos > 0 && zz[end_pos] == 0) {
        end_pos--;
    }
    if (end_pos == 0) {
        jw_put_bits(w, ac_ht[0x00].code, ac_ht[0x00].len);
        return dc;
    }

    int i = 1;
    while (i <= end_pos) {
        int zeros = 0;
        while (i <= end_pos && zz[i] == 0) {
            zeros++;
            i++;
        }
        while (zeros >= 16) {
            jw_put_bits(w, ac_ht[0xF0].code, ac_ht[0xF0].len);
            zeros -= 16;
        }
        int val = zz[i++];
        int ac_cat = bit_category(val);
        if (ac_cat > 10) ac_cat = 10;
        uint8_t sym = (uint8_t)((zeros << 4) | ac_cat);
        jw_put_bits(w, ac_ht[sym].code, ac_ht[sym].len);
        uint32_t bits = (val < 0) ? (uint32_t)(val + (1 << ac_cat) - 1) : (uint32_t)val;
        jw_put_bits(w, bits, ac_cat);
    }

    if (end_pos != 63) {
        jw_put_bits(w, ac_ht[0x00].code, ac_ht[0x00].len);
    }
    return dc;
}

static inline void rgb565_to_ycbcr(uint16_t px, float *y, float *cb, float *cr)
{
    float r = (float)(((px >> 11) & 31u) * 255u / 31u);
    float g = (float)(((px >> 5) & 63u) * 255u / 63u);
    float b = (float)((px & 31u) * 255u / 31u);
    *y  =  0.29900f * r + 0.58700f * g + 0.11400f * b - 128.0f;
    *cb = -0.16874f * r - 0.33126f * g + 0.50000f * b;
    *cr =  0.50000f * r - 0.41869f * g - 0.08131f * b;
}

size_t mosaico_jpeg_encode_rgb565(const uint16_t *rgb565, int w, int h,
                                  bool mirror_x, int quality,
                                  uint8_t *out_buf, size_t out_cap)
{
    if (!rgb565 || !out_buf || w <= 0 || h <= 0 || w > 1024 || h > 1024 || out_cap < 1024u) {
        return 0u;
    }
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    int scale = (quality < 50) ? (5000 / quality) : (200 - quality * 2);

    uint8_t q_lum_zz[64], q_chr_zz[64];
    float fdtbl_y[64], fdtbl_uv[64];
    for (int i = 0; i < 64; ++i) {
        int ql = ((int)k_std_lum_q[i] * scale + 50) / 100;
        int qc = ((int)k_std_chr_q[i] * scale + 50) / 100;
        if (ql < 1) ql = 1;
        if (ql > 255) ql = 255;
        if (qc < 1) qc = 1;
        if (qc > 255) qc = 255;
        q_lum_zz[k_zigzag[i]] = (uint8_t)ql;
        q_chr_zz[k_zigzag[i]] = (uint8_t)qc;
        int row = i >> 3;
        int col = i & 7;
        float aan = k_aan_scale[row] * k_aan_scale[col] * 8.0f;
        fdtbl_y[i]  = 1.0f / ((float)ql * aan);
        fdtbl_uv[i] = 1.0f / ((float)qc * aan);
    }

    huff_sym_t dc_lum[12], dc_chr[12];
    huff_sym_t ac_lum[256], ac_chr[256];
    build_huff_table(k_dc_lum_bits, k_dc_lum_vals, dc_lum, 12u);
    build_huff_table(k_dc_chr_bits, k_dc_chr_vals, dc_chr, 12u);
    build_huff_table(k_ac_lum_bits, k_ac_lum_vals, ac_lum, 256u);
    build_huff_table(k_ac_chr_bits, k_ac_chr_vals, ac_chr, 256u);

    jpeg_writer_t jw = {
        .buf = out_buf,
        .cap = out_cap,
        .pos = 0u,
        .bitbuf = 0u,
        .bitcnt = 0,
        .overflow = false,
    };

    static const uint8_t k_jfif_hdr[] = {
        0xFF, 0xD8,
        0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00,
        0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00
    };
    jw_put_bytes(&jw, k_jfif_hdr, sizeof(k_jfif_hdr));

    jw_put_be16(&jw, 0xFFDBu);
    jw_put_be16(&jw, 67u);
    jw_put_byte(&jw, 0x00u);
    jw_put_bytes(&jw, q_lum_zz, 64u);

    jw_put_be16(&jw, 0xFFDBu);
    jw_put_be16(&jw, 67u);
    jw_put_byte(&jw, 0x01u);
    jw_put_bytes(&jw, q_chr_zz, 64u);

    jw_put_be16(&jw, 0xFFC0u);
    jw_put_be16(&jw, 17u);
    jw_put_byte(&jw, 8u);
    jw_put_be16(&jw, (uint16_t)h);
    jw_put_be16(&jw, (uint16_t)w);
    jw_put_byte(&jw, 3u);
    jw_put_byte(&jw, 1u); jw_put_byte(&jw, 0x22u); jw_put_byte(&jw, 0u);
    jw_put_byte(&jw, 2u); jw_put_byte(&jw, 0x11u); jw_put_byte(&jw, 1u);
    jw_put_byte(&jw, 3u); jw_put_byte(&jw, 0x11u); jw_put_byte(&jw, 1u);

    write_dht(&jw, 0x00u, k_dc_lum_bits, k_dc_lum_vals, sizeof(k_dc_lum_vals));
    write_dht(&jw, 0x10u, k_ac_lum_bits, k_ac_lum_vals, sizeof(k_ac_lum_vals));
    write_dht(&jw, 0x01u, k_dc_chr_bits, k_dc_chr_vals, sizeof(k_dc_chr_vals));
    write_dht(&jw, 0x11u, k_ac_chr_bits, k_ac_chr_vals, sizeof(k_ac_chr_vals));

    static const uint8_t k_sos[] = {
        0xFF, 0xDA, 0x00, 0x0C, 0x03,
        0x01, 0x00, 0x02, 0x11, 0x03, 0x11,
        0x00, 0x3F, 0x00
    };
    jw_put_bytes(&jw, k_sos, sizeof(k_sos));

    int dc_y = 0, dc_cb = 0, dc_cr = 0;
    float y_blk[4][64];
    float cb_blk[64];
    float cr_blk[64];

    for (int my = 0; my < h && !jw.overflow; my += 16) {
        for (int mx = 0; mx < w && !jw.overflow; mx += 16) {
            memset(cb_blk, 0, sizeof(cb_blk));
            memset(cr_blk, 0, sizeof(cr_blk));

            for (int dy = 0; dy < 16; ++dy) {
                int sy = my + dy;
                if (sy >= h) sy = h - 1;
                const uint16_t *row = rgb565 + sy * w;
                int by = dy >> 3;
                int iy = dy & 7;
                int cy = dy >> 1;
                for (int dx = 0; dx < 16; ++dx) {
                    int sx = mx + dx;
                    if (sx >= w) sx = w - 1;
                    if (mirror_x) sx = (w - 1) - sx;
                    float yy, cb, cr;
                    rgb565_to_ycbcr(row[sx], &yy, &cb, &cr);
                    int bx = dx >> 3;
                    int ix = dx & 7;
                    y_blk[(by << 1) | bx][(iy << 3) | ix] = yy;
                    int ci = (cy << 3) | (dx >> 1);
                    cb_blk[ci] += cb * 0.25f;
                    cr_blk[ci] += cr * 0.25f;
                }
            }

            dc_y  = encode_block(&jw, y_blk[0], fdtbl_y,  dc_y,  dc_lum, ac_lum);
            dc_y  = encode_block(&jw, y_blk[1], fdtbl_y,  dc_y,  dc_lum, ac_lum);
            dc_y  = encode_block(&jw, y_blk[2], fdtbl_y,  dc_y,  dc_lum, ac_lum);
            dc_y  = encode_block(&jw, y_blk[3], fdtbl_y,  dc_y,  dc_lum, ac_lum);
            dc_cb = encode_block(&jw, cb_blk,   fdtbl_uv, dc_cb, dc_chr, ac_chr);
            dc_cr = encode_block(&jw, cr_blk,   fdtbl_uv, dc_cr, dc_chr, ac_chr);
        }
    }

    jw_flush_bits(&jw);
    jw_put_be16(&jw, 0xFFD9u);
    return jw.overflow ? 0u : jw.pos;
}
