// SPDX-License-Identifier: Apache-2.0
#include "mosaico_alpha4.h"
#include "mosaico_gfx.h"
#include "mosaico_theme.h"
#include "mosaico_touch.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void test_trig_and_color(void)
{
    assert(fabsf(mosaico_sinf(0.0f)) < 1e-4f);
    assert(fabsf(mosaico_cosf(0.0f) - 1.0f) < 1e-4f);
    assert(fabsf(mosaico_sinf(1.57079633f) - 1.0f) < 1e-3f);
    assert(fabsf(mosaico_cosf(3.14159265f) + 1.0f) < 1e-3f);
    assert(fabsf(mosaico_atan2f(1.0f, 1.0f) - 0.78539816f) < 0.01f);
    assert(fabsf(mosaico_atan2f(-1.0f, 0.0f) + 1.57079633f) < 0.01f);
    assert(mosaico_atan2f(0.0f, 0.0f) == 0.0f);

    assert(mosaico_ifloorf(2.9f) == 2);
    assert(mosaico_ifloorf(-0.1f) == -1);
    assert(mosaico_iceilf(2.1f) == 3);
    assert(mosaico_iceilf(-2.9f) == -2);
    assert(fabsf(mosaico_sqrtf(9.0f) - 3.0f) < 1e-5f);
    assert(mosaico_sqrtf(-1.0f) == 0.0f);

    uint16_t red = mosaico_rgb565(0xFF0000u);
    uint16_t green = mosaico_rgb565_rgb(0, 255, 0);
    uint16_t blue = MOSAICO_COLOR565(0x0000FFu);
    assert(red == 0xF800u);
    assert(green == 0x07E0u);
    assert(blue == 0x001Fu);
    assert(mosaico_rgb888_from_565(0xFFFFu) == 0xFFFFFFu);
    assert(mosaico_rgb888_from_565(0x0000u) == 0x000000u);

    assert(mosaico_blend565(0x0000u, 0xFFFFu, 0u) == 0x0000u);
    assert(mosaico_blend565(0x0000u, 0xFFFFu, 255u) == 0xFFFFu);
    uint16_t mid = mosaico_blend565(0x0000u, 0xFFFFu, 128u);
    assert(mid != 0x0000u && mid != 0xFFFFu);

    assert(mosaico_lerp_rgb(0x000000u, 0xFFFFFFu, 0u) == 0x0000u);
    assert(mosaico_lerp_rgb(0x000000u, 0xFFFFFFu, 255u) == 0xFFFFu);

    assert(mosaico_hsv_to_rgb888(0.0f, 1.0f, 1.0f) == 0xFF0000u);
    assert(mosaico_hsv_to_rgb888(120.0f, 1.0f, 1.0f) == 0x00FF00u);
    assert(mosaico_hsv_to_rgb888(240.0f, 1.0f, 1.0f) == 0x0000FFu);
}

static void test_primitives_and_dirty(void)
{
    uint16_t fb[128 * 128];
    mosaico_canvas_t c;
    mosaico_canvas_init(&c, fb, 128, 128);
    mosaico_canvas_clear(&c, 0x0000u);
    assert(c.dirty_valid);
    assert(c.dirty.x0 == 0 && c.dirty.y0 == 0 && c.dirty.x1 == 128 && c.dirty.y1 == 128);

    mosaico_canvas_clear_dirty(&c);
    assert(!c.dirty_valid);

    uint16_t orange = mosaico_rgb565(0xFF4C01u);
    mosaico_gfx_fill_rect(&c, 5, 7, 10, 10, orange);
    assert(c.dirty_valid);
    /* 4-px CO5300 alignment: [5..15) -> [4..16), [7..17) -> [4..20) */
    assert(c.dirty.x0 == 4 && c.dirty.y0 == 4 && c.dirty.x1 == 16 && c.dirty.y1 == 20);
    assert(fb[10 * 128 + 10] == orange);
    assert(fb[0] == 0x0000u);

    /* Clipping isolates writes */
    mosaico_canvas_set_clip(&c, 20, 20, 20, 20);
    mosaico_gfx_fill_rect(&c, 0, 0, 128, 128, 0xFFFFu);
    assert(fb[19 * 128 + 25] == 0x0000u);
    assert(fb[25 * 128 + 25] == 0xFFFFu);
    assert(fb[40 * 128 + 25] == 0x0000u);
    mosaico_canvas_reset_clip(&c);

    /* Exercise every AA primitive and confirm center pixels are painted */
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_gfx_fill_round_rect(&c, 10, 10, 40, 30, 8, orange);
    assert(fb[25 * 128 + 30] == orange);
    assert(fb[10 * 128 + 10] == 0x0000u); /* rounded corner stays background */

    mosaico_gfx_stroke_round_rect(&c, 60, 10, 50, 40, 10, 3, 0xFFFFu, 255u);
    assert(fb[11 * 128 + 85] == 0xFFFFu);
    assert(fb[30 * 128 + 85] == 0x0000u); /* hollow interior */

    mosaico_gfx_fill_circle(&c, 32.0f, 80.0f, 16.0f, 0x07E0u, 255u);
    assert(fb[80 * 128 + 32] == 0x07E0u);

    mosaico_gfx_stroke_circle(&c, 90.0f, 80.0f, 18.0f, 4.0f, 0x001Fu, 255u);
    assert(fb[80 * 128 + 90] == 0x0000u);
    assert(fb[80 * 128 + 108] == 0x001Fu);

    mosaico_gfx_arc(&c, 64.0f, 64.0f, 40.0f, 6.0f, 0.0f, 120.0f, 0xF800u, 255u);
    assert(fb[24 * 128 + 64] == 0xF800u); /* 12 o'clock cap */

    mosaico_gfx_line(&c, 4.0f, 118.0f, 120.0f, 118.0f, 3.0f, 0xFFFFu, 255u);
    mosaico_gfx_line(&c, 118.0f, 4.0f, 118.0f, 120.0f, 3.0f, 0xFFFFu, 255u);
    mosaico_gfx_line(&c, 10.0f, 110.0f, 50.0f, 124.0f, 2.5f, 0x07E0u, 255u);
    assert(fb[118 * 128 + 64] == 0xFFFFu);

    mosaico_gfx_fill_tri(&c, 64.0f, 96.0f, 52.0f, 114.0f, 76.0f, 114.0f, orange, 255u);
    assert(fb[108 * 128 + 64] == orange);

    mosaico_gfx_fill_vgrad_round_rect(&c, 4, 4, 24, 24, 4, 0xFF0000u, 0x0000FFu);
    assert(fb[5 * 128 + 16] != fb[26 * 128 + 16]);
    mosaico_gfx_dim_rect(&c, 0, 0, 128, 128, 128u);
}

static void test_blitters(void)
{
    uint16_t fb[64 * 64];
    mosaico_canvas_t c;
    mosaico_canvas_init(&c, fb, 64, 64);
    mosaico_canvas_clear(&c, 0x0000u);

    /* RGB565 fit + mirror_x blit */
    uint16_t src[4] = {0xF800u, 0x07E0u, 0x001Fu, 0xFFFFu};
    mosaico_gfx_blit_rgb565_fit(&c, 0, 0, 4, 4, src, 2, 2);
    assert(fb[0 * 64 + 0] == 0xF800u && fb[0 * 64 + 3] == 0x07E0u);
    assert(fb[3 * 64 + 0] == 0x001Fu && fb[3 * 64 + 3] == 0xFFFFu);

    mosaico_gfx_blit_rgb565_fit_ex(&c, 8, 0, 4, 4, src, 2, 2, true);
    assert(fb[0 * 64 + 8] == 0x07E0u && fb[0 * 64 + 11] == 0xF800u);

    /* Packed A4 raw vs RLE-A4 equivalence (width=8, height=2) */
    uint8_t raw_a4[2 * 4] = {
        0x00u, 0x00u, 0xFFu, 0xF0u,
        0x70u, 0xFFu, 0xFFu, 0x00u,
    };
    /* Row 0: 2x 0x00 (0x71), literal 0xFF, literal 0xF0
     * Row 1: escape 0x70 + 0x70, 2x 0xFF (0x79), literal 0x00 */
    uint8_t rle_a4[] = {
        0x71u, 0xFFu, 0xF0u,
        0x70u, 0x70u, 0x79u, 0x00u,
    };
    uint16_t fb_a[16 * 8], fb_b[16 * 8];
    mosaico_canvas_t ca, cb;
    mosaico_canvas_init(&ca, fb_a, 16, 8);
    mosaico_canvas_init(&cb, fb_b, 16, 8);
    mosaico_canvas_clear(&ca, 0x1082u);
    mosaico_canvas_clear(&cb, 0x1082u);
    mosaico_gfx_blit_alpha4(&ca, 2, 1, raw_a4, 8, 2, 0xFFFFu, 220u);
    mosaico_gfx_blit_alpha4_ex(&cb, 2, 1, rle_a4, 8, 2, 0xFFFFu, 220u, sizeof(rle_a4));
    assert(memcmp(fb_a, fb_b, sizeof(fb_a)) == 0);

    /* Clipped RLE-A4 unpack path */
    mosaico_canvas_set_clip(&ca, 4, 2, 6, 4);
    mosaico_canvas_set_clip(&cb, 4, 2, 6, 4);
    mosaico_gfx_blit_alpha4(&ca, 2, 1, raw_a4, 8, 2, 0xF800u, 255u);
    mosaico_gfx_blit_alpha4_ex(&cb, 2, 1, rle_a4, 8, 2, 0xF800u, 255u, sizeof(rle_a4));
    assert(memcmp(fb_a, fb_b, sizeof(fb_a)) == 0);

    /* A8 exact 1:1 and 2x2 bilinear scaling */
    uint8_t a8[4 * 4] = {
        0,   0,   0,   0,
        0, 255, 255,   0,
        0, 255, 255,   0,
        0,   0,   0,   0,
    };
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_gfx_blit_alpha8_scaled(&c, 10, 10, 4, 4, a8, 4, 4, 4, 0xFFFFu, 255u);
    assert(fb[11 * 64 + 11] == 0xFFFFu && fb[10 * 64 + 10] == 0x0000u);
    mosaico_gfx_blit_alpha8_scaled(&c, 20, 10, 8, 8, a8, 4, 4, 4, 0x07E0u, 255u);
    assert(fb[14 * 64 + 24] == 0x07E0u);

    /* Blend modes (OPAQUE / LIGHTEN / MULTIPLY), scaled, affine rotate, strip, packed A4 */
    uint16_t tile[4] = {0xF800u, 0x07E0u, 0x001Fu, 0xFFFFu};
    mosaico_canvas_clear(&c, 0x001Fu); /* pure blue background */
    mosaico_canvas_clear_dirty(&c);
    /* 1x1 blit at (0,0) must still mark dirty [0..4, 0..4) (regression guard for x1-x0 vs x1-1) */
    uint16_t dot = 0xF800u;
    mosaico_gfx_blit_rgb565_ex(&c, &dot, 1, 1, 0, 0, MOSAICO_BLEND_OPAQUE, 255u);
    assert(c.dirty_valid && c.dirty.x0 == 0 && c.dirty.x1 == 4 && c.dirty.y0 == 0 && c.dirty.y1 == 4);
    assert(fb[0] == 0xF800u);

    /* LIGHTEN red over blue -> magenta (0xF81F) */
    mosaico_gfx_blit_rgb565_ex(&c, &dot, 1, 1, 2, 0, MOSAICO_BLEND_LIGHTEN, 255u);
    assert(fb[2] == 0xF81Fu);
    /* MULTIPLY white over blue -> blue; red over blue -> black */
    uint16_t white = 0xFFFFu;
    mosaico_gfx_blit_rgb565_ex(&c, &white, 1, 1, 3, 0, MOSAICO_BLEND_MULTIPLY, 255u);
    assert(fb[3] == 0x001Fu);
    mosaico_gfx_blit_rgb565_ex(&c, &dot, 1, 1, 4, 0, MOSAICO_BLEND_MULTIPLY, 255u);
    assert(fb[4] == 0x0000u);

    /* Scaled & 90-deg affine rotated blit */
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_gfx_blit_rgb565_scaled(&c, tile, 2, 2, 4, 4, 8, 8, MOSAICO_BLEND_OPAQUE, 255u);
    assert(fb[5 * 64 + 5] == 0xF800u && fb[10 * 64 + 10] == 0xFFFFu);
    mosaico_gfx_blit_rgb565_xform(&c, tile, 2, 2, 32.0f, 32.0f, 4.0f, 4.0f, 1.57079633f,
                                  MOSAICO_BLEND_OPAQUE, 255u);
    assert(fb[30 * 64 + 30] != 0x0000u || fb[34 * 64 + 34] != 0x0000u);

    /* Shaded flipped strip */
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_gfx_blit_rgb565_strip(&c, tile, 2, 2, 0, 2, 0, 2, 20.0f, 40.0f, -8.0f, 8.0f, 128u);
    assert(fb[41 * 64 + 13] != 0x0000u && fb[41 * 64 + 13] != 0x07E0u); /* shaded green on left after flip */

    /* Tightly packed bit-stream A4 (3x3 = 9 nibbles = 5 bytes, odd width with no row padding) */
    uint8_t packed3x3[5] = {0x0Fu, 0x0Fu, 0xFFu, 0x0Fu, 0x00u};
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_gfx_blit_alpha4_packed(&c, packed3x3, 3, 3, 50, 50, 0xFFFFu, 255u);
    assert(fb[50 * 64 + 50] == 0x0000u && fb[50 * 64 + 51] == 0xFFFFu && fb[51 * 64 + 51] == 0xFFFFu);
}

static void test_scroll_and_widgets(void)
{
    mosaico_box_t box = {10, 20, 100, 40};
    assert(mosaico_box_hit(box, 10, 20));
    assert(mosaico_box_hit(box, 109, 59));
    assert(!mosaico_box_hit(box, 110, 20));
    assert(mosaico_hit_rect(50, 30, 10, 20, 100, 40));

    /* Inertial scroll physics */
    mosaico_scroll_t sc = {0};
    mosaico_scroll_drag(&sc, 16, 100u);
    mosaico_scroll_drag(&sc, 16, 116u);
    assert(sc.speed == 1000);
    int16_t pos = 0;
    assert(mosaico_scroll_coast(&sc, &pos, 500, 132u));
    assert(pos > 0 && sc.speed < 1000);

    /* Preserved row-reuse scroll & fontless 2D widgets */
    uint16_t fb[160 * 160];
    mosaico_canvas_t c;
    mosaico_canvas_init(&c, fb, 160, 160);
    mosaico_canvas_clear(&c, MOSAICO_C_BG);
    mosaico_gfx_fill_rect(&c, 0, 20, 160, 10, MOSAICO_C_ORANGE);
    c.preserved = true;
    assert(mosaico_canvas_scroll_row(&c, 30, 10, 10, 0));
    assert(fb[35 * 160 + 80] == MOSAICO_C_ORANGE);

    mosaico_canvas_clear(&c, MOSAICO_C_BG);
    mosaico_gfx_toggle(&c, 10, 10, true);
    assert(fb[34 * 160 + 80] == MOSAICO_C_WHITE); /* right thumb when ON */
    assert(fb[34 * 160 + 20] == MOSAICO_C_ORANGE_ACT);
    mosaico_gfx_progress(&c, (mosaico_box_t){10, 70, 140, 12}, 50u, MOSAICO_C_OK);
    assert(fb[76 * 160 + 25] == MOSAICO_C_OK && fb[76 * 160 + 135] == MOSAICO_C_GRAY5);
    const int32_t pts[] = {10, 40, 20, 80};
    mosaico_gfx_trend(&c, (mosaico_box_t){10, 90, 120, 30}, pts, 4u, MOSAICO_C_ORANGE);
    mosaico_gfx_page_dots(&c, 1, 3);
    mosaico_gfx_home_indicator(&c, 200u);
    assert(fb[(160 - 12) * 160 + 80] != MOSAICO_C_BG);
}

int main(void)
{
    test_trig_and_color();
    test_primitives_and_dirty();
    test_blitters();
    test_scroll_and_widgets();
    puts("mosaico_gfx_test: PASS");
    return 0;
}
