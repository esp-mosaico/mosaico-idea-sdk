/* SPDX-License-Identifier: Apache-2.0 */
/**
 * End-to-end host integration demo exercising the reusable mosaico-idea-sdk
 * C11 components together via cmake/mosaico_host_components.cmake:
 *   mosaico_tz + mosaico_calendar + mosaico_json + mosaico_zlib +
 *   mosaico_audio + mosaico_dsp + mosaico_gfx + mosaico_theme +
 *   mosaico_pixel + mosaico_qr + mosaico_canvas_font + mosaico_jpeg.
 *
 * Usage:
 *   ./mosaico_canvas_app_demo [--out-jpg preview.jpg]
 */
#include "mosaico_audio.h"
#include "mosaico_canvas_font.h"
#include "mosaico_dsp.h"
#include "mosaico_gfx.h"
#include "mosaico_jpeg.h"
#include "mosaico_json.h"
#include "mosaico_lunar.h"
#include "mosaico_pixel.h"
#include "mosaico_qr.h"
#include "mosaico_theme.h"
#include "mosaico_tz.h"
#include "mosaico_zlib.h"

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Pre-compressed zlib-9 stream for "mosaico-idea-sdk" (16 bytes, Adler-32 0x3537061B). */
static const uint8_t k_sdk_name_z[] = {
    0x78u, 0xDAu, 0xCBu, 0xCDu, 0x2Fu, 0x4Eu, 0xCCu, 0x4Cu,
    0xCEu, 0xD7u, 0xCDu, 0x4Cu, 0x49u, 0x4Du, 0xD4u, 0x2Du,
    0x4Eu, 0xC9u, 0x06u, 0x00u, 0x35u, 0x37u, 0x06u, 0x1Bu,
};

/* Minimal baked 4x6 A4 block glyphs used only when host FreeType is unavailable. */
static const uint8_t k_fallback_a4[] = {
    /* Solid 4x6 glyph (12 bytes: 2 bytes/row) */
    0xFFu, 0xFFu, 0xF0u, 0x0Fu, 0xF0u, 0x0Fu,
    0xF0u, 0x0Fu, 0xF0u, 0x0Fu, 0xFFu, 0xFFu,
};

static const mosaico_cfont_glyph_t k_fallback_glyphs[] = {
    { .codepoint = ' ', .offset = 0u, .w = 0u, .h = 0u, .xoff = 0, .yoff = 0, .adv = 8u,  .rle_size = 0u },
    { .codepoint = 'M', .offset = 0u, .w = 4u, .h = 6u, .xoff = 1, .yoff = 4, .adv = 10u, .rle_size = 0u },
    { .codepoint = 'S', .offset = 0u, .w = 4u, .h = 6u, .xoff = 1, .yoff = 4, .adv = 10u, .rle_size = 0u },
};

#if defined(MOSAICO_OTF_CACHE_HAS_FREETYPE) && defined(MOSAICO_DEMO_OTF_PATH)
static uint8_t *load_file_psram(const char *path, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)mosaico_psram_malloc((size_t)sz);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
        mosaico_psram_free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_len = (size_t)sz;
    return buf;
}
#endif

static bool write_file_bytes(const char *path, const uint8_t *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = (fwrite(data, 1u, len, fp) == len);
    return (fclose(fp) == 0) && ok;
}

int main(int argc, char **argv)
{
    const char *out_jpg = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--out-jpg") == 0 && i + 1 < argc) {
            out_jpg = argv[++i];
        }
    }

    /* 1. Timezone & Offline Lunar Calendar */
    uint8_t tz_idx = 0xFFu;
    int16_t custom_min = 0;
    assert(mosaico_tz_resolve("Asia/Shanghai", false, 0, &tz_idx, &custom_min));
    assert(tz_idx == 0u);
    char tz_posix[32] = {0};
    char tz_off[16] = {0};
    mosaico_tz_format_posix(tz_idx, custom_min, tz_posix, sizeof(tz_posix));
    mosaico_tz_format_offset(mosaico_tz_std_offset_min(tz_idx, custom_min),
                             tz_off, sizeof(tz_off));
    assert(strcmp(tz_posix, "CST-8") == 0);
    assert(strcmp(tz_off, "UTC+8") == 0);

    mosaico_lunar_t cny = {0};
    assert(mosaico_lunar_from_gregorian(2026, 2, 17, &cny));
    assert(cny.lunar_year == 2026 && cny.lunar_month == 1 && cny.lunar_day == 1);
    char lunar_short[32] = {0};
    char lunar_gz[32] = {0};
    mosaico_lunar_format_short(&cny, lunar_short, sizeof(lunar_short));
    mosaico_lunar_format_year_gz(cny.lunar_year, lunar_gz, sizeof(lunar_gz));
    assert(lunar_short[0] != '\0' && lunar_gz[0] != '\0');

    mosaico_lunar_t solstice = {0};
    assert(mosaico_lunar_from_gregorian(2026, 12, 22, &solstice));
    assert(solstice.lunar_year == 2026);

    /* 2. Zero-alloc JSON & PSRAM-first Zlib Inflate */
    uint8_t *sdk_name = mosaico_zlib_inflate_alloc(
        k_sdk_name_z, sizeof(k_sdk_name_z), 16u, 0x3537061Bu);
    assert(sdk_name != NULL);
    assert(memcmp(sdk_name, "mosaico-idea-sdk", 16u) == 0);

    char escaped[64] = {0};
    assert(mosaico_json_escape(escaped, sizeof(escaped), "Mosaico \"SDK\"") > 0u);
    char json_buf[256] = {0};
    int n_json = snprintf(json_buf, sizeof(json_buf),
                          "{\"title\":\"%s\",\"tz\":\"%s\",\"year\":2026,\"ready\":true}",
                          escaped, tz_off);
    assert(n_json > 0 && (size_t)n_json < sizeof(json_buf));

    char parsed_title[64] = {0};
    int32_t parsed_year = 0;
    bool parsed_ready = false;
    assert(mosaico_json_get_str(json_buf, "title", parsed_title, sizeof(parsed_title)));
    assert(strcmp(parsed_title, "Mosaico \"SDK\"") == 0);
    assert(mosaico_json_get_int(json_buf, "year", &parsed_year) && parsed_year == 2026);
    assert(mosaico_json_get_bool(json_buf, "ready", &parsed_ready) && parsed_ready);
    mosaico_psram_free(sdk_name);

    /* 3. 16 kHz Pure-Float Audio Synth -> 256-pt FFT + YIN Pitch DSP */
    mosaico_audio_t *audio = (mosaico_audio_t *)mosaico_psram_calloc(1u, sizeof(*audio));
    mosaico_dsp_t *dsp = (mosaico_dsp_t *)mosaico_psram_calloc(1u, sizeof(*dsp));
    assert(audio != NULL && dsp != NULL);

    mosaico_audio_init(audio);
    mosaico_dsp_init(dsp, 440u);
    mosaico_audio_note(audio, MOSAICO_WAVE_SINE, 440.0f, 440.0f, 200u, 0.8f);

    int16_t pcm[MOSAICO_AUDIO_FRAME_SAMPLES];
    int non_silent = 0;
    for (int f = 0; f < 4; ++f) {
        if (mosaico_audio_render_frame(audio, pcm, 1.0f)) ++non_silent;
        mosaico_dsp_feed(dsp, pcm, MOSAICO_AUDIO_FRAME_SAMPLES);
    }
    assert(non_silent == 4);
    mosaico_dsp_analyze_ex(dsp, true);
    assert(dsp->pitch_conf > 0.8f);
    assert(fabsf(dsp->pitch_hz - 440.0f) < 6.0f);
    assert(dsp->midi_note == 69);
    assert(dsp->db_fast > 40.0f);

    char note_name[8] = {0};
    mosaico_dsp_midi_name(dsp->midi_note, false, note_name, sizeof(note_name));
    assert(strcmp(note_name, "A4") == 0);

    mosaico_audio_sfx(audio, MOSAICO_SFX_SUCCESS);
    assert(mosaico_audio_render_frame(audio, pcm, 0.9f));

    /* 4. 480x480 RGB565 Canvas + Theme + Pixel Dither + QR + Canvas Font */
    const size_t fb_pixels_count = (size_t)MOSAICO_LCD_W * (size_t)MOSAICO_LCD_H;
    uint16_t *fb_pixels = (uint16_t *)mosaico_psram_aligned_alloc(
        64u, fb_pixels_count * sizeof(uint16_t));
    assert(fb_pixels != NULL);
    assert(((uintptr_t)fb_pixels & 63u) == 0u);

    mosaico_canvas_t fb;
    mosaico_canvas_init(&fb, fb_pixels, MOSAICO_LCD_W, MOSAICO_LCD_H);
    mosaico_canvas_clear(&fb, MOSAICO_C_BG);

    /* Outer OLED page frame + vertical gradient hero card */
    mosaico_gfx_fill_round_rect(&fb, 12, 12, 456, 456, MOSAICO_RADIUS_PAGE, MOSAICO_C_PAGE);
    mosaico_gfx_fill_vgrad_round_rect(&fb, 28, 32, 424, 124, MOSAICO_RADIUS_CARD_L,
                                      0x2B160Eu, 0x161618u);
    mosaico_gfx_stroke_round_rect(&fb, 28, 32, 424, 124, MOSAICO_RADIUS_CARD_L, 1,
                                  MOSAICO_C_GRAY5, MOSAICO_BORDER_CARD_A);

    /* Bayer-dithered RGB565 accent strip via mosaico_pixel.h */
    const mosaico_rgb_t c_left = { 0xFFu, 0x4Cu, 0x01u };
    const mosaico_rgb_t c_right = { 0x63u, 0xC2u, 0x70u };
    for (int y = 168; y < 176; ++y) {
        for (int x = 28; x < 452; ++x) {
            float t = (float)(x - 28) / 423.0f;
            mosaico_rgb_t mix = mosaico_rgb_mix(c_left, c_right, t);
            fb.pixels[y * MOSAICO_LCD_W + x] = mosaico_rgb565_pack_dither(mix, x, y);
        }
    }
    mosaico_canvas_mark_dirty(&fb, 28, 168, 424, 8);

    /* Left telemetry card: DSP spectrum sparkline, progress bar & toggle */
    mosaico_gfx_fill_round_rect(&fb, 28, 192, 288, 224, MOSAICO_RADIUS_CARD_S, MOSAICO_C_CARD);
    mosaico_gfx_stroke_round_rect(&fb, 28, 192, 288, 224, MOSAICO_RADIUS_CARD_S, 1,
                                  MOSAICO_C_GRAY5, MOSAICO_BORDER_CARD_A);

    int32_t trend_vals[16];
    for (int i = 0; i < 16; ++i) {
        trend_vals[i] = (int32_t)(dsp->bands32[i] * 100.0f) + (i * 3);
    }
    mosaico_box_t trend_box = { 44, 248, 256, 72 };
    mosaico_gfx_trend(&fb, trend_box, trend_vals, 16u, MOSAICO_C_ORANGE);

    mosaico_box_t prog_box = { 44, 340, 180, 12 };
    mosaico_gfx_progress(&fb, prog_box, 82u, MOSAICO_C_OK);
    mosaico_gfx_toggle(&fb, 244, 330, true);
    assert(mosaico_box_hit(prog_box, 100, 344));

    /* Right QR card */
    mosaico_gfx_fill_round_rect(&fb, 328, 192, 124, 224, MOSAICO_RADIUS_CARD_S, MOSAICO_C_CARD);
    const char *sdk_url = "https://github.com/esp-mosaico/mosaico-idea-sdk";
    enum { QR_SIZE = 104 };
    uint8_t qr_bits[QR_SIZE * MOSAICO_QR_MIN_STRIDE(QR_SIZE)];
    uint16_t qr_px[QR_SIZE * QR_SIZE];
    assert(mosaico_qr_render(sdk_url, (uint32_t)strlen(sdk_url), QR_SIZE, true,
                             qr_bits, MOSAICO_QR_MIN_STRIDE(QR_SIZE)));
    assert(mosaico_qr_to_rgb565(qr_bits, MOSAICO_QR_MIN_STRIDE(QR_SIZE), QR_SIZE,
                                MOSAICO_RGB_SCREEN, MOSAICO_RGB_WHITE,
                                MOSAICO_QR_RGB565, qr_px, QR_SIZE * 2));
    mosaico_gfx_blit_rgb565_ex(&fb, qr_px, QR_SIZE, QR_SIZE, 338, 206,
                               MOSAICO_BLEND_OPAQUE, 255u);

    /* Typography via mosaico_canvas_font (OTF CJK+ASCII when FreeType present) */
    const mosaico_cfont_face_t faces[2] = {
        {
            .line_height = 30u, .ascent = 24u,
            .glyph_count = 3u, .glyphs = k_fallback_glyphs, .bitmap = k_fallback_a4,
            .target_px = 26u, .fallback_face = MOSAICO_CFONT_NO_FALLBACK, .prefer_otf_cjk = true,
        },
        {
            .line_height = 22u, .ascent = 17u,
            .glyph_count = 3u, .glyphs = k_fallback_glyphs, .bitmap = k_fallback_a4,
            .target_px = 18u, .fallback_face = MOSAICO_CFONT_NO_FALLBACK, .prefer_otf_cjk = true,
        },
    };
    mosaico_cfont_t cfont;
    mosaico_cfont_init(&cfont, faces, 2u, 0);
    mosaico_cfont_set_auto_system_font(&cfont, false);

    uint8_t *otf_data = NULL;
    bool has_otf = false;
#if defined(MOSAICO_OTF_CACHE_HAS_FREETYPE) && defined(MOSAICO_DEMO_OTF_PATH)
    size_t otf_len = 0u;
    otf_data = load_file_psram(MOSAICO_DEMO_OTF_PATH, &otf_len);
    if (otf_data != NULL) {
        has_otf = mosaico_cfont_attach_ttf(&cfont, otf_data, otf_len);
        assert(has_otf);
    }
#endif

    char subline[128] = {0};
    snprintf(subline, sizeof(subline), "%s | %s %s | %s %.1fHz",
             tz_off, lunar_gz, lunar_short, note_name, dsp->pitch_hz);

    if (has_otf) {
        mosaico_cfont_draw_aligned(&cfont, &fb, 0, 44, 48, 392, MOSAICO_ALIGN_LEFT,
                                   "Mosaico IDEA SDK", MOSAICO_C_TEXT, 255u);
        mosaico_cfont_draw_wrapped(&cfont, &fb, 1, 44, 88, 392, 2,
                                   subline, MOSAICO_C_TEXT_TER, 255u);
        mosaico_cfont_draw_ellipsized(&cfont, &fb, 1, 44, 208, 256, MOSAICO_ALIGN_LEFT,
                                      "FFT / YIN / Canvas / JPEG", MOSAICO_C_TEXT_SEC);
        assert(mosaico_cfont_measure(&cfont, 0, "Mosaico") > 50);
    } else {
        mosaico_cfont_draw(&cfont, &fb, 0, 44, 48, "M S", MOSAICO_C_TEXT, 255u);
        assert(mosaico_cfont_measure(&cfont, 0, "M S") > 0);
    }

    mosaico_gfx_page_dots(&fb, 0, 3);
    mosaico_gfx_home_indicator(&fb, 180u);

    /* Verify CO5300 4-pixel aligned dirty tracking */
    assert(fb.dirty_valid);
    assert((fb.dirty.x0 & 3) == 0 && (fb.dirty.x1 & 3) == 0);

    /* 5. Baseline JFIF RGB565 JPEG encode -> info -> decode round-trip */
    const size_t jpg_cap = 256u * 1024u;
    uint8_t *jpg_buf = (uint8_t *)mosaico_psram_malloc(jpg_cap);
    uint16_t *dec_pixels = (uint16_t *)mosaico_psram_malloc(fb_pixels_count * sizeof(uint16_t));
    assert(jpg_buf != NULL && dec_pixels != NULL);

    size_t jpg_len = mosaico_jpeg_encode_rgb565(
        fb_pixels, MOSAICO_LCD_W, MOSAICO_LCD_H, false, 85, jpg_buf, jpg_cap);
    assert(jpg_len > 2048u && jpg_len < jpg_cap);

    int jw = 0, jh = 0;
    assert(mosaico_jpeg_get_info(jpg_buf, jpg_len, &jw, &jh));
    assert(jw == MOSAICO_LCD_W && jh == MOSAICO_LCD_H);

    int dw = 0, dh = 0;
    assert(mosaico_jpeg_decode_rgb565(jpg_buf, jpg_len, dec_pixels, fb_pixels_count, &dw, &dh));
    assert(dw == MOSAICO_LCD_W && dh == MOSAICO_LCD_H);

    uint64_t err_sum = 0u;
    for (size_t i = 0; i < fb_pixels_count; ++i) {
        mosaico_rgb_t a = mosaico_rgb565_unpack(fb_pixels[i]);
        mosaico_rgb_t b = mosaico_rgb565_unpack(dec_pixels[i]);
        err_sum += (uint64_t)(abs((int)a.r - (int)b.r) +
                              abs((int)a.g - (int)b.g) +
                              abs((int)a.b - (int)b.b));
    }
    double mean_err = (double)err_sum / (double)(fb_pixels_count * 3u);
    assert(mean_err < 12.0);

    if (out_jpg != NULL) {
        assert(write_file_bytes(out_jpg, jpg_buf, jpg_len));
    }

    printf("canvas_app_demo PASS: otf=%d pitch=%.1fHz(%s) jpeg=%zuB mean_err=%.2f\n",
           has_otf ? 1 : 0, (double)dsp->pitch_hz, note_name, jpg_len, mean_err);

    mosaico_cfont_deinit(&cfont);
    mosaico_psram_free(otf_data);
    mosaico_psram_free(dec_pixels);
    mosaico_psram_free(jpg_buf);
    mosaico_psram_free(fb_pixels);
    mosaico_audio_deinit(audio);
    mosaico_psram_free(dsp);
    mosaico_psram_free(audio);
    return 0;
}
