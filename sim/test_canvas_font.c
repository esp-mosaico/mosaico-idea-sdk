// SPDX-License-Identifier: Apache-2.0
#include "mosaico_canvas_font.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Minimal baked 4x4 A4 test glyphs for ASCII (' ', '.', '?', 'A', 'B') */
static const uint8_t s_bitmap[] = {
    /* 'A': 4x4 solid block (8 bytes raw A4) */
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    /* '.': 2x2 dot (2 bytes raw A4) */
    0xFFu, 0xFFu,
    /* '?': 4x4 hollow (8 bytes raw A4) */
    0xFFu, 0xFFu, 0xF0u, 0x0Fu, 0xF0u, 0x0Fu, 0xFFu, 0xFFu,
    /* 'B': 4x4 RLE A4: 4 rows of 2x 0xFF (0x79) -> 4 bytes */
    0x79u, 0x79u, 0x79u, 0x79u,
};

static const mosaico_cfont_glyph_t s_glyphs[] = {
    { .codepoint = ' ', .offset = 0u,  .w = 0u, .h = 0u, .xoff = 0, .yoff = 0,  .adv = 6u,  .rle_size = 0u },
    { .codepoint = '.', .offset = 8u,  .w = 2u, .h = 2u, .xoff = 1, .yoff = 10, .adv = 4u,  .rle_size = 0u },
    { .codepoint = '?', .offset = 10u, .w = 4u, .h = 4u, .xoff = 1, .yoff = 6,  .adv = 8u,  .rle_size = 0u },
    { .codepoint = 'A', .offset = 0u,  .w = 4u, .h = 4u, .xoff = 1, .yoff = 6,  .adv = 10u, .rle_size = 0u },
    { .codepoint = 'B', .offset = 18u, .w = 4u, .h = 4u, .xoff = 1, .yoff = 6,  .adv = 10u, .rle_size = 4u },
};

static const mosaico_cfont_face_t s_faces[1] = {
    {
        .line_height = 18u,
        .ascent = 14u,
        .glyph_count = (uint16_t)(sizeof(s_glyphs) / sizeof(s_glyphs[0])),
        .glyphs = s_glyphs,
        .bitmap = s_bitmap,
        .target_px = 18u,
        .fallback_face = MOSAICO_CFONT_NO_FALLBACK,
        .prefer_otf_cjk = true,
    },
};

typedef struct {
    int missing_count;
    uint32_t last_missing;
    int aligned_count;
} hook_log_t;

static void on_missing(uint32_t cp, void *ctx)
{
    hook_log_t *log = (hook_log_t *)ctx;
    log->missing_count++;
    log->last_missing = cp;
}

static void on_aligned(int face_id, int max_w, const char *utf8, void *ctx)
{
    (void)face_id;
    (void)max_w;
    (void)utf8;
    hook_log_t *log = (hook_log_t *)ctx;
    log->aligned_count++;
}

static size_t count_lit_pixels(const uint16_t *fb, size_t n)
{
    size_t lit = 0u;
    for (size_t i = 0; i < n; ++i) {
        if (fb[i] != 0u) lit++;
    }
    return lit;
}

static void test_utf8_and_baked_layout(void)
{
    /* UTF-8 decoder: 1, 2, 3, 4-byte sequences + invalid byte -> '?' */
    const char *s = "A\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80\xFF";
    assert(mosaico_utf8_next(&s) == 'A');
    assert(mosaico_utf8_next(&s) == 0x00E9u);
    assert(mosaico_utf8_next(&s) == 0x4E2Du);
    assert(mosaico_utf8_next(&s) == 0x1F600u);
    assert(mosaico_utf8_next(&s) == '?');
    assert(mosaico_utf8_next(&s) == 0u);

    mosaico_cfont_t t;
    mosaico_cfont_init(&t, s_faces, 1u, 0);
    mosaico_cfont_set_auto_system_font(&t, false);

    hook_log_t log = {0};
    mosaico_cfont_hooks_t hooks = {
        .on_missing_glyph = on_missing,
        .on_draw_aligned = on_aligned,
        .user_ctx = &log,
    };
    mosaico_cfont_set_hooks(&t, &hooks);

    assert(mosaico_cfont_line_height(&t, 0) == 18);
    assert(mosaico_cfont_measure(&t, 0, "AB") == 20);
    assert(mosaico_cfont_measure(&t, 0, "A B") == 26);

    /* Missing glyph triggers hook and falls back to '?' advance (8) */
    assert(mosaico_cfont_measure(&t, 0, "Z") == 8);
    assert(log.missing_count == 1 && log.last_missing == 'Z');

    uint16_t fb[128 * 96];
    mosaico_canvas_t c;
    mosaico_canvas_init(&c, fb, 128, 96);
    mosaico_canvas_clear(&c, 0x0000u);

    /* Raw A4 ('A') and RLE-A4 ('B') render identically */
    mosaico_cfont_draw(&t, &c, 0, 4, 4, "A", 0xFFFFu, 255u);
    size_t lit_a = count_lit_pixels(fb, 128u * 96u);
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_cfont_draw(&t, &c, 0, 4, 4, "B", 0xFFFFu, 255u);
    assert(count_lit_pixels(fb, 128u * 96u) == lit_a && lit_a == 16u);

    /* Bilinear 2x scale mask + blit */
    uint8_t mask[8 * 8];
    const mosaico_cfont_glyph_t *gb = mosaico_cfont_find_glyph(&s_faces[0], 'B');
    assert(gb != NULL);
    assert(mosaico_cfont_scale_mask(&s_faces[0], gb, 2.0f, mask, sizeof(mask)));
    assert(mask[3 * 8 + 3] > 200u);
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_cfont_blit_glyph(&c, &s_faces[0], gb, 10, 10, 2.0f, 0xF800u, 255u);
    assert(count_lit_pixels(fb, 128u * 96u) > 32u);

    /* Ellipsization when string exceeds max_w */
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_cfont_draw_ellipsized(&t, &c, 0, 4, 4, 34, MOSAICO_ALIGN_LEFT, "ABABAB", 0xFFFFu);
    assert(log.aligned_count == 1);
    assert(count_lit_pixels(fb, 128u * 96u) > 0u);

    /* Word-wrap keeps contiguous ASCII token intact on next line */
    int h_single = mosaico_cfont_measure_wrapped_h(&t, 0, 60, "AB AB");
    int h_wrapped = mosaico_cfont_measure_wrapped_h(&t, 0, 30, "AB AB");
    assert(h_single == 22 && h_wrapped == 44);

    /* Supplementary A8 glyph table lookup & blit */
    static const uint8_t extra_pix[4 * 4] = {
        255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255,
    };
    static const mosaico_cfont_extra_glyph_t extra_tbl[1] = {
        { .codepoint = 0x559Cu, .pix_off = 0u, .w = 4u, .h = 4u, .bx = 1, .top = 12, .adv = 18u, .px_size = 18u, .pad = 0u },
    };
    mosaico_cfont_attach_extra_a8(&t, extra_tbl, 1u, extra_pix, sizeof(extra_pix));
    assert(mosaico_cfont_measure(&t, 0, "\xE5\x96\x9C") == 18);
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_cfont_draw_vertical(&t, &c, 0, 32, 4, 20, "\xE5\x96\x9C" "A", 0x07E0u, 255u);
    assert(count_lit_pixels(fb, 128u * 96u) == 32u);

    mosaico_cfont_deinit(&t);
}

#if defined(MOSAICO_OTF_CACHE_HAS_FREETYPE) && defined(MOSAICO_TEST_OTF_PATH)
static void test_otf_cjk_rendering(void)
{
    FILE *f = fopen(MOSAICO_TEST_OTF_PATH, "rb");
    assert(f != NULL);
    assert(fseek(f, 0, SEEK_END) == 0);
    long sz = ftell(f);
    assert(sz > 0);
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1u, (size_t)sz, f) == (size_t)sz);
    fclose(f);

    mosaico_cfont_t t;
    mosaico_cfont_init(&t, s_faces, 1u, 0);
    mosaico_cfont_set_auto_system_font(&t, false);
    assert(mosaico_cfont_attach_ttf(&t, buf, (size_t)sz));

    const char *zh = "你好世界，这是测试。";
    int w = mosaico_cfont_measure(&t, 0, zh);
    assert(w > 120);

    uint16_t fb[160 * 96];
    mosaico_canvas_t c;
    mosaico_canvas_init(&c, fb, 160, 96);
    mosaico_canvas_clear(&c, 0x0000u);
    mosaico_cfont_draw_wrapped(&t, &c, 0, 4, 4, 90, 4, zh, 0xFFFFu, 255u);
    assert(count_lit_pixels(fb, 160u * 96u) > 200u);

    mosaico_cfont_deinit(&t);
    free(buf);
}
#endif

int main(void)
{
    test_utf8_and_baked_layout();
#if defined(MOSAICO_OTF_CACHE_HAS_FREETYPE) && defined(MOSAICO_TEST_OTF_PATH)
    test_otf_cjk_rendering();
#endif
    puts("mosaico_canvas_font_test: PASS");
    return 0;
}
