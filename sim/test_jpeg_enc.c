/* SPDX-License-Identifier: Apache-2.0 */
#include "mosaico_jpeg.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t pack565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r >> 3) << 11) |
                      ((uint16_t)(g >> 2) << 5) |
                      (uint16_t)(b >> 3));
}

static void unpack565(uint16_t px, int *r, int *g, int *b)
{
    *r = (int)(((px >> 11) & 31u) << 3);
    *g = (int)(((px >> 5) & 63u) << 2);
    *b = (int)((px & 31u) << 3);
}

static void assert_valid_jfif(const uint8_t *buf, size_t len, int want_w, int want_h)
{
    assert(len > 100u);
    assert(buf[0] == 0xFFu && buf[1] == 0xD8u);
    assert(buf[len - 2u] == 0xFFu && buf[len - 1u] == 0xD9u);

    int info_w = 0, info_h = 0;
    assert(mosaico_jpeg_get_info(buf, len, &info_w, &info_h));
    assert(info_w == want_w && info_h == want_h);
}

static double mean_abs_channel_err(const uint16_t *a, const uint16_t *b, size_t n)
{
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        int r0, g0, b0, r1, g1, b1;
        unpack565(a[i], &r0, &g0, &b0);
        unpack565(b[i], &r1, &g1, &b1);
        sum += (double)(abs(r0 - r1) + abs(g0 - g1) + abs(b0 - b1));
    }
    return sum / (double)(n * 3u);
}

int main(void)
{
    /* Invalid argument & overflow checks. */
    uint16_t px1[4] = {0};
    uint8_t small[512];
    uint8_t out[65536];
    assert(mosaico_jpeg_encode_rgb565(NULL, 16, 16, false, 72, out, sizeof(out)) == 0u);
    assert(mosaico_jpeg_encode_rgb565(px1, 0, 16, false, 72, out, sizeof(out)) == 0u);
    assert(mosaico_jpeg_encode_rgb565(px1, 16, 0, false, 72, out, sizeof(out)) == 0u);
    assert(mosaico_jpeg_encode_rgb565(px1, 1025, 16, false, 72, out, sizeof(out)) == 0u);
    assert(mosaico_jpeg_encode_rgb565(px1, 2, 2, false, 72, small, sizeof(small)) == 0u);

    /* Non-16-aligned dimensions (17x13), mirror_x, and decode round-trip. */
    uint16_t odd[17 * 13];
    uint16_t odd_dec[17 * 13];
    for (int y = 0; y < 13; ++y) {
        for (int x = 0; x < 17; ++x) {
            odd[y * 17 + x] = pack565((uint8_t)(x * 15), (uint8_t)(y * 19), 0x80u);
        }
    }
    size_t len_odd = mosaico_jpeg_encode_rgb565(odd, 17, 13, false, 90, out, sizeof(out));
    assert_valid_jfif(out, len_odd, 17, 13);
    int dw = 0, dh = 0;
    assert(mosaico_jpeg_decode_rgb565(out, len_odd, odd_dec, 17u * 13u, &dw, &dh));
    assert(dw == 17 && dh == 13);
    assert(mean_abs_channel_err(odd, odd_dec, 17u * 13u) < 6.0);

    /* Destination too small must fail cleanly */
    assert(!mosaico_jpeg_decode_rgb565(out, len_odd, odd_dec, 17u * 13u - 1u, &dw, &dh));

    /* Mirror round-trip verifies flipped x order */
    size_t len_mir = mosaico_jpeg_encode_rgb565(odd, 17, 13, true, 90, out, sizeof(out));
    assert_valid_jfif(out, len_mir, 17, 13);
    assert(mosaico_jpeg_decode_rgb565(out, len_mir, odd_dec, 17u * 13u, &dw, &dh));
    uint16_t odd_flipped[17 * 13];
    for (int y = 0; y < 13; ++y) {
        for (int x = 0; x < 17; ++x) {
            odd_flipped[y * 17 + x] = odd[y * 17 + (16 - x)];
        }
    }
    assert(mean_abs_channel_err(odd_flipped, odd_dec, 17u * 13u) < 6.0);

    /* Standard camera frame (160x120): high quality must exceed low quality size
     * and yield strictly lower round-trip reconstruction error. */
    uint16_t *img = (uint16_t *)malloc(160u * 120u * sizeof(uint16_t));
    uint16_t *dec20 = (uint16_t *)malloc(160u * 120u * sizeof(uint16_t));
    uint16_t *dec90 = (uint16_t *)malloc(160u * 120u * sizeof(uint16_t));
    assert(img != NULL && dec20 != NULL && dec90 != NULL);
    for (int y = 0; y < 120; ++y) {
        for (int x = 0; x < 160; ++x) {
            uint8_t r = (uint8_t)((x * 255) / 159);
            uint8_t g = (uint8_t)((y * 255) / 119);
            uint8_t b = (uint8_t)(((x + y) * 255) / 278);
            img[y * 160 + x] = pack565(r, g, b);
        }
    }
    size_t q20 = mosaico_jpeg_encode_rgb565(img, 160, 120, false, 20, out, sizeof(out));
    assert_valid_jfif(out, q20, 160, 120);
    assert(mosaico_jpeg_decode_rgb565(out, q20, dec20, 160u * 120u, &dw, &dh));
    assert(dw == 160 && dh == 120);
    double err20 = mean_abs_channel_err(img, dec20, 160u * 120u);

    size_t q90 = mosaico_jpeg_encode_rgb565(img, 160, 120, false, 90, out, sizeof(out));
    assert_valid_jfif(out, q90, 160, 120);
    assert(q90 > q20);
    assert(mosaico_jpeg_decode_rgb565(out, q90, dec90, 160u * 120u, &dw, &dh));
    assert(dw == 160 && dh == 120);
    double err90 = mean_abs_channel_err(img, dec90, 160u * 120u);
    assert(err90 < 4.0 && err90 < err20);

    /* Reject malformed / truncated / non-JPEG buffers safely */
    assert(!mosaico_jpeg_get_info(NULL, 0u, &dw, &dh));
    assert(!mosaico_jpeg_decode_rgb565(NULL, 10u, dec90, 160u * 120u, &dw, &dh));
    assert(!mosaico_jpeg_decode_rgb565(out, 16u, dec90, 160u * 120u, &dw, &dh));
    out[0] = 0x00u;
    assert(!mosaico_jpeg_get_info(out, q90, &dw, &dh));
    assert(!mosaico_jpeg_decode_rgb565(out, q90, dec90, 160u * 120u, &dw, &dh));

    /* Tight buffer overflow returns 0 cleanly without overwriting past cap. */
    assert(mosaico_jpeg_encode_rgb565(img, 160, 120, false, 90, out, 1024u) == 0u);
    free(dec90);
    free(dec20);
    free(img);

    puts("[PASS] mosaico_jpeg (encode + get_info + decode round-trip, odd dims, mirror_x, quality, malformed)");
    return 0;
}
