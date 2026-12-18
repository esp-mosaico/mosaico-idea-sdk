/* mosaico_opa: LVGL 9.5's opacity rules and blend models, and the GSP choices.
 *
 * The rules and blend models were proven equal to real LVGL 9.5 (configured
 * like the device) over the domains below while LVGL was part of the
 * framework: translucent fills at every opacity, A8 masks (the path glyphs
 * and the icons take) at every coverage and opacity, and the opacity walk of
 * random nested trees against the opacities LVGL put into its draw tasks.
 * LVGL is gone; what the module gives over those same domains is frozen as a
 * SHA-256 of its outputs, recorded from that proof, and checked here. A change
 * of one level anywhere in them fails the test.
 * - The GSP fill table, searched again, and the text colour against an
 *   independent search, with the bounds the decisions document states. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mosaico_opa.h"
#include "test_digest.h"

/* The module's outputs over each domain, as recorded against LVGL 9.5. */
#define FROZEN_FILL "f3b4f242fb8ca9d2a7417b0b3619c49dbb893bf402b4ff62a36ab9a343630979"
#define FROZEN_MASK "ab84e27c0be2c0f625d72f840bf63ae87185f7ac35689c57e8afe8f7773443fb"
#define FROZEN_WALK "5518e9ee3dba8142aa6a5468a536f6a847280e77974e8d88b8ee3915f3e94649"

enum { W = 256, H = 40 };

static uint32_t s_seed = 0x12345678u;

static uint32_t rnd(void) {
  s_seed ^= s_seed << 13;
  s_seed ^= s_seed >> 17;
  s_seed ^= s_seed << 5;
  return s_seed;
}

static int32_t channel(uint16_t v, int index) {
  return index == 0 ? v >> 11 : index == 1 ? (v >> 5) & 0x3F : v & 0x1F;
}


/* ---- blend models ------------------------------------------------------------- */

/* A translucent fill of every colour pair at every opacity. */
static int test_fill_model(void) {
  static const uint16_t colours[] = {0x0000, 0xFFFF, 0xF800, 0x07E0, 0x001F, 0x8410, 0x2945,
                                     0xFD20, 0x5AEB, 0x1082, 0xC618, 0x39E7};
  test_digest_t digest;
  test_digest_init(&digest);
  for (size_t f = 0; f < sizeof colours / sizeof colours[0]; f++) {
    for (size_t b = 0; b < sizeof colours / sizeof colours[0]; b++) {
      for (int opa = 0; opa <= 255; opa++) {
        const uint8_t drawn = mosaico_opa_rect((uint8_t)opa, MOSAICO_OPA_COVER, true);
        for (int c = 0; c < 3; c++) {
          const int32_t fg = channel(colours[f], c), bg = channel(colours[b], c);
          const int32_t want = drawn <= MOSAICO_OPA_MIN ? bg
                             : drawn >= MOSAICO_OPA_MAX ? fg : mosaico_opa_lvgl_mix(fg, bg, drawn);
          test_digest_i32(&digest, want);
        }
      }
    }
  }
  return test_digest_check(&digest, "fill model", FROZEN_FILL);
}

/* One row of every coverage value, as an A8 mask recoloured, for every colour
 * pair at every opacity. */
static int test_mask_model(void) {
  static const uint16_t colours[] = {0xFFFF, 0x0000, 0xFD20, 0x39E7, 0x07E0, 0xD8A7};
  test_digest_t digest;
  test_digest_init(&digest);
  size_t checked = 0;
  for (size_t t = 0; t < sizeof colours / sizeof colours[0]; t++) {
    for (size_t b = 0; b < sizeof colours / sizeof colours[0]; b++) {
      if (t == b) continue;
      for (int opa = 0; opa <= 255; opa++) {
        const uint8_t drawn = mosaico_opa_draw((uint8_t)opa, MOSAICO_OPA_COVER);
        for (int x = 0; x < 256; x++) {
          for (int c = 0; c < 3; c++) {
            const int32_t text = channel(colours[t], c), bg = channel(colours[b], c);
            const int32_t want = drawn == MOSAICO_OPA_TRANSP ? bg
                               : mosaico_opa_lvgl_glyph(text, bg, (uint8_t)x, drawn);
            test_digest_i32(&digest, want);
            checked++;
          }
        }
      }
    }
  }
  printf("opa: %zu mask pixel channels\n", checked);
  return test_digest_check(&digest, "mask model", FROZEN_MASK);
}

/* ---- the opacity walk ----------------------------------------------------------- */

enum { DEPTH = 4 };


static uint8_t random_opa(void) {
  static const uint8_t edges[] = {0, 1, 2, 3, 4, 127, 128, 250, 251, 252, 253, 254, 255};
  return rnd() % 3 == 0 ? edges[rnd() % sizeof edges] : (uint8_t)(rnd() & 0xFF);
}

/* Random nested trees: four containers and a label, each with a style opa and
 * a fill (or text) opa. The walk gives each object's drawn opacity and whether
 * its children are drawn at all. */
static int test_walk(void) {
  test_digest_t digest;
  test_digest_init(&digest);
  size_t compared = 0;
  for (int run = 0; run < 4000; run++) {
    uint8_t opa[DEPTH + 1], bg[DEPTH + 1];
    for (int i = 0; i <= DEPTH; i++) {
      opa[i] = random_opa();
      bg[i] = random_opa();
    }

    /* The walk: each object's layer opacity, its children only above MIN. */
    uint8_t layer = MOSAICO_OPA_COVER;
    bool visible = true;
    for (int i = 0; i <= DEPTH; i++) {
      test_digest_u32(&digest, visible);
      if (!visible) {
        continue;
      }
      layer = mosaico_opa_enter(layer, opa[i]);
      const uint8_t part = mosaico_opa_part(layer, true, 0);
      const uint8_t drawn = i == DEPTH ? mosaico_opa_draw(bg[i], part)
                                       : mosaico_opa_rect(bg[i], part, true);
      test_digest_u32(&digest, layer);
      test_digest_u32(&digest, drawn);
      if (drawn <= MOSAICO_OPA_MIN) {
      } else {
        compared++;
      }
      visible = mosaico_opa_draws_children(layer);
    }
  }
  printf("opa: %zu drawn opacities in the walk\n", compared);
  return test_digest_check(&digest, "opacity walk", FROZEN_WALK);
}

/* ---- the GSP choices ---------------------------------------------------------- */

static void test_fill_table(void) {
  int worst_all = 0;
  for (int opa = 0; opa <= 255; opa++) {
    int best_percent = -1, best_worst = 1 << 30;
    if (opa <= (int)MOSAICO_OPA_MIN) best_percent = 0;
    else if (opa >= (int)MOSAICO_OPA_MAX) best_percent = 100;
    else {
      for (int percent = 0; percent <= 100; percent++) {
        const uint8_t alpha = mosaico_opa_gsp_percent_alpha((uint8_t)percent);
        int worst = 0;
        for (int bits = 5; bits <= 6; bits++) {
          const int32_t max = bits == 5 ? 31 : 63;
          for (int32_t f = 0; f <= max; f++) {
            for (int32_t b = 0; b <= max; b++) {
              const int d = abs(mosaico_opa_gsp_mix(f, b, alpha, bits) -
                                mosaico_opa_lvgl_mix(f, b, (uint8_t)opa));
              if (d > worst) worst = d;
            }
          }
        }
        if (worst < best_worst) {
          best_worst = worst;
          best_percent = percent;
        }
      }
      if (best_worst > worst_all) worst_all = best_worst;
    }
    assert(mosaico_opa_gsp_fill_percent((uint8_t)opa) == best_percent);
  }
  assert(worst_all == 1);
  assert(mosaico_opa_gsp_percent_alpha(0) == 0 && mosaico_opa_gsp_percent_alpha(100) == 255);
}

static void test_text_colour(void) {
  int worst[3] = {0, 0, 0};
  size_t cases = 0;
  for (int run = 0; run < 60000; run++) {
    const uint16_t text = (uint16_t)rnd(), bg = (uint16_t)rnd();
    const uint8_t opa = (uint8_t)(3 + rnd() % 250);
    const uint16_t chosen = mosaico_opa_gsp_text_colour(text, bg, opa);
    for (int c = 0; c < 3; c++) {
      const int bits = c == 1 ? 6 : 5;
      const int32_t max = bits == 5 ? 31 : 63;
      /* Independent search: the smallest worst case over coverage. */
      int best = 1 << 30;
      for (int32_t level = 0; level <= max; level++) {
        int w = 0;
        for (int k = 1; k <= 15; k++) {
          const int d = abs(mosaico_opa_gsp_mix(level, channel(bg, c), (uint8_t)(k * 17), bits) -
                            mosaico_opa_lvgl_glyph(channel(text, c), channel(bg, c), (uint8_t)(k * 17), opa));
          if (d > w) w = d;
        }
        if (w < best) best = w;
      }
      int got = 0;
      for (int k = 1; k <= 15; k++) {
        const int d = abs(mosaico_opa_gsp_mix(channel(chosen, c), channel(bg, c), (uint8_t)(k * 17), bits) -
                          mosaico_opa_lvgl_glyph(channel(text, c), channel(bg, c), (uint8_t)(k * 17), opa));
        if (d > got) got = d;
      }
      assert(got == best);
      if (got > worst[c]) worst[c] = got;
    }
    cases++;
  }
  /* D7: at most 1/2/1 levels, as without a fade. */
  assert(worst[0] <= 1 && worst[1] <= 2 && worst[2] <= 1);
  assert(mosaico_opa_gsp_text_colour(0x1234, 0x0000, 255) == 0x1234);
  printf("opa: %zu text fades within %d/%d/%d levels\n", cases, worst[0], worst[1], worst[2]);
}

int main(void) {
  int frozen = test_fill_model();
  frozen &= test_mask_model();
  frozen &= test_walk();
  test_fill_table();
  test_text_colour();
  if (!frozen) {
    fprintf(stderr, "opa: the module's outputs changed from the recorded vectors\n");
    return 1;
  }
  puts("opa: the opacity rules, the blend models and the GSP mapping hold");
  return 0;
}
