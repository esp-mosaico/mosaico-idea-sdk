/* Owns: opacity without LVGL: LVGL 9.5's rules and blend models and the GSP
 * opacity rail (mosaico_opa.h).
 * Tested by: opa_parity, text_layout_parity and icon_fade_parity (frozen
 * vectors recorded against LVGL); the GSP gates. */
#include "mosaico_opa.h"

#include <stdlib.h>

/* ---- blend models ---------------------------------------------------------- */

int32_t mosaico_opa_lvgl_mix(int32_t fg, int32_t bg, uint8_t mix) {
  /* lv_color_16_16_mix() is exact per channel: the shortcuts, then the
   * 33-step mix with the packed arithmetic's floor. */
  if (mix == 255) return fg;
  if (mix == 0) return bg;
  const int32_t steps = (mix + 4) >> 3;
  const int32_t delta = (fg - bg) * steps;
  /* Floor division by 32, also for a negative delta. */
  return bg + (delta >= 0 ? delta / 32 : -((-delta + 31) / 32));
}

int32_t mosaico_opa_lvgl_glyph(int32_t text, int32_t bg, uint8_t coverage, uint8_t opa) {
  if (opa <= MOSAICO_OPA_MIN) return bg;
  const uint8_t mix = opa >= MOSAICO_OPA_MAX ? coverage : mosaico_opa_mix2(coverage, opa);
  return mosaico_opa_lvgl_mix(text, bg, mix);
}

static int32_t expand(int32_t v, int bits) {
  return bits == 5 ? (v << 3) | (v >> 2) : (v << 2) | (v >> 4);
}

int32_t mosaico_opa_gsp_mix(int32_t fg, int32_t bg, uint8_t alpha, int bits) {
  const int32_t max = bits == 5 ? 31 : 63;
  const int32_t f8 = expand(fg, bits), b8 = expand(bg, bits);
  const int32_t out8 = (f8 * alpha + b8 * (255 - alpha) + 127) / 255;
  return (out8 * max + 127) / 255;
}

/* ---- the GSP port's choices ----------------------------------------------- */

/* For each LVGL opa, the first rail value with the smallest worst-case channel
 * difference over every (fg, bg) pair; sim/test_opa.c searches it again. */
static const uint8_t k_fill_percent[256] = {
    0,   0,   0,   0,   2,   2,   2,   2,   2,   2,   2,   2,   6,   6,   6,   6,
    6,   6,   6,   6,   9,   9,   9,   9,   9,   9,   9,   9,  12,  12,  12,  12,
   12,  12,  12,  12,  16,  16,  16,  16,  16,  16,  16,  16,  18,  18,  18,  18,
   18,  18,  18,  18,  21,  21,  21,  21,  21,  21,  21,  21,  25,  25,  25,  25,
   25,  25,  25,  25,  28,  28,  28,  28,  28,  28,  28,  28,  31,  31,  31,  31,
   31,  31,  31,  31,  34,  34,  34,  34,  34,  34,  34,  34,  37,  37,  37,  37,
   37,  37,  37,  37,  40,  40,  40,  40,  40,  40,  40,  40,  43,  43,  43,  43,
   43,  43,  43,  43,  47,  47,  47,  47,  47,  47,  47,  47,  49,  49,  49,  49,
   49,  49,  49,  49,  52,  52,  52,  52,  52,  52,  52,  52,  56,  56,  56,  56,
   56,  56,  56,  56,  59,  59,  59,  59,  59,  59,  59,  59,  62,  62,  62,  62,
   62,  62,  62,  62,  65,  65,  65,  65,  65,  65,  65,  65,  69,  69,  69,  69,
   69,  69,  69,  69,  72,  72,  72,  72,  72,  72,  72,  72,  74,  74,  74,  74,
   74,  74,  74,  74,  78,  78,  78,  78,  78,  78,  78,  78,  81,  81,  81,  81,
   81,  81,  81,  81,  84,  84,  84,  84,  84,  84,  84,  84,  87,  87,  87,  87,
   87,  87,  87,  87,  90,  90,  90,  90,  90,  90,  90,  90,  93,  93,  93,  93,
   93,  93,  93,  93,  96,  96,  96,  96,  96,  96,  96,  96, 100, 100, 100, 100,
};

uint8_t mosaico_opa_gsp_fill_percent(uint8_t opa) {
  return k_fill_percent[opa];
}

/* The best level of one channel: the smallest worst-case difference over the
 * visible 4 bpp coverage levels (17, 34, ..., 255; LVGL's opa4_table), then
 * the smallest total difference, then the level closest to LVGL's own fill
 * mix, then the lowest level. */
static int32_t text_channel(int32_t text, int32_t bg, uint8_t opa, int bits) {
  const int32_t max = bits == 5 ? 31 : 63;
  const int32_t fill = mosaico_opa_lvgl_mix(text, bg, opa);
  int32_t best = text, best_worst = INT32_MAX, best_total = INT32_MAX, best_gap = INT32_MAX;
  for (int32_t level = 0; level <= max; level++) {
    int32_t worst = 0, total = 0;
    for (int k = 1; k <= 15; k++) {
      const uint8_t coverage = (uint8_t)(k * 17);
      const int32_t d = abs(mosaico_opa_gsp_mix(level, bg, coverage, bits) -
                            mosaico_opa_lvgl_glyph(text, bg, coverage, opa));
      if (d > worst) worst = d;
      total += d;
    }
    const int32_t gap = abs(level - fill);
    if (worst < best_worst || (worst == best_worst && (total < best_total ||
        (total == best_total && gap < best_gap)))) {
      best = level;
      best_worst = worst;
      best_total = total;
      best_gap = gap;
    }
  }
  return best;
}

uint16_t mosaico_opa_gsp_text_colour(uint16_t text, uint16_t bg, uint8_t opa) {
  if (opa >= MOSAICO_OPA_MAX || opa <= MOSAICO_OPA_MIN) return text;
  const int32_t r = text_channel(text >> 11, bg >> 11, opa, 5);
  const int32_t g = text_channel((text >> 5) & 0x3F, (bg >> 5) & 0x3F, opa, 6);
  const int32_t b = text_channel(text & 0x1F, bg & 0x1F, opa, 5);
  return (uint16_t)((r << 11) | (g << 5) | b);
}
