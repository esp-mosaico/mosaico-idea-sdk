/* Icon fades on GSP: the status bar's connecting pulse and the runtime's icon
 * colours, against the reference (LVGL 9.5 configured like the device).
 *
 * The GSP icon gate (tools/gsp_icon_grid.py) draws every icon at full
 * opacity. The runtime also fades icons through their text opacity (the
 * status bar's connecting pulse, 110..255), which GSP can only follow with a
 * pre-blended label colour (decision O3, mosaico_opa_gsp_text_colour()).
 *
 * While LVGL was part of the framework this test drew every icon mask (the
 * glyph store's PGM files, components/mosaico_core/assets/icons/masks/) with
 * LVGL as the runtime drew it and proved:
 * 1. An A8 image at opacity opa is drawn exactly like a glyph of the same
 *    coverage at opa, and equal to mosaico_opa_lvgl_glyph() at every pixel
 *    (lv_draw_sw_img.c img_draw_core, the untransformed A8 case;
 *    lv_draw_sw_letter.c).
 * 2. The pre-blended colour is chosen over the 15 visible levels of 4 bpp text;
 *    icons have 8-bit coverage. The GSP pixels it gives (mosaico_opa_gsp_mix())
 *    are compared with the reference ones:
 *    - the pulse (the status Wi-Fi and AI icons, white on black, text opacity
 *      110..255) against the rendered icons: must stay within 1/2/1 (D7);
 *    - the runtime's icon colours on their backgrounds at every opacity, from
 *      the model: reported;
 *    - with --thorough, every text and background level, opacity and coverage.
 * 3. A shell icon ignored its parents' opacity (mosaico_shell_icons.c filled
 *    its image descriptor without the layer opacity), while lv_image widgets
 *    faded with them; a parent at layer opacity 2 or less hid both.
 * LVGL is gone. The reference pixels of parts 1 and 2 are the model's
 * (mosaico_opa_lvgl_glyph(), which part 1 proved equal to the renders); they
 * and the GSP pixels over the same domains are frozen as SHA-256 digests
 * recorded from that proof, and part 3 (a fact of the LVGL shell, which GSP's
 * icons do not share) is recorded above. A change of one level anywhere in
 * the masks, the model or the GSP choice fails the test. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glyph_store_font.h"
#include "mosaico_opa.h"
#include "test_digest.h"

/* The pixels over each domain, as recorded against LVGL 9.5. */
#define FROZEN_RENDERS "f7a3f8376e3022fd9f029997e4a9fbececfc3d1627f3ae70f2dc5bdb56d2e348"
/* Same LVGL model and 256 opacity levels, restricted to the 33 icons left
 * after the demo masks were retired in 22aea4c. */
#define FROZEN_RENDERS_THOROUGH "b40e52f5e5b1c458d5f2b9c5816025777c0799a0ba3102b8233c1e40316cc5d2"
#define FROZEN_PULSE "798d876bd3300015b7054c3c2eec9f3e04965b34ef2fda77017be4195769eb71"
#define FROZEN_RUNTIME "bcc94aac44e3d8cf5f691d39c8d5f0f0a31db4f5cb8b4dfe7eb6b30d9dd55295"
#define FROZEN_EVERY "5b49d1c305385cd7a296afbbbe0c5c69cbbe6971b5cc1dc679be623beeff75bc"

enum { MAX_SIDE = 72 };

/* Every current icon mask, in the gate's manifest order. */
static const char *const k_icon_names[] = {
    "mosaico_icon_wifi_26", "mosaico_icon_wifi_off_26", "mosaico_icon_wifi_28",
    "mosaico_icon_wifi_off_28", "mosaico_icon_wifi_72", "mosaico_icon_wifi_off_72",
    "mosaico_icon_bot_26", "mosaico_icon_bot_off_26", "mosaico_icon_bot_28",
    "mosaico_icon_bot_off_28", "mosaico_icon_bot_72", "mosaico_icon_bot_off_72",
    "mosaico_icon_battery_28", "mosaico_icon_battery_32", "mosaico_icon_power_16",
    "mosaico_icon_link_34", "mosaico_icon_bell_34", "mosaico_icon_bell_off_34",
    "mosaico_icon_settings_34", "mosaico_icon_volume_28", "mosaico_icon_volume_off_28",
    "mosaico_icon_sun_28", "mosaico_icon_up_60", "mosaico_icon_moon_28",
    "mosaico_icon_panels_28", "mosaico_icon_language_28", "mosaico_icon_reset_28",
    "mosaico_icon_vibrate_28", "mosaico_icon_back_28", "mosaico_icon_forward_22",
    "mosaico_icon_check_22", "mosaico_icon_expand_28", "mosaico_icon_minimize_28",
};
enum { ICON_COUNT = sizeof k_icon_names / sizeof k_icon_names[0] };

typedef struct {
  int w, h;
  uint8_t *pixels; /* w * h, rows unpadded */
} mask_t;

static mask_t s_masks[ICON_COUNT];
static int s_failures;

static void load_masks(void) {
  for (size_t i = 0; i < ICON_COUNT; i++) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s.pgm", MOSAICO_ICON_MASK_DIR, k_icon_names[i]);
    s_masks[i].pixels = glyph_store_mask_load(path, &s_masks[i].w, &s_masks[i].h);
    if (s_masks[i].w > MAX_SIDE || s_masks[i].h > MAX_SIDE) {
      fprintf(stderr, "%s is larger than %d px\n", k_icon_names[i], MAX_SIDE);
      exit(1);
    }
  }
}

static uint8_t coverage(size_t index, int x, int y) { return s_masks[index].pixels[y * s_masks[index].w + x]; }

static uint16_t hex565(uint32_t rgb) {
  /* A colour drawn into RGB565: every channel truncated. */
  return (uint16_t)((((rgb >> 16) & 0xF8) << 8) | (((rgb >> 8) & 0xFC) << 3) | ((rgb & 0xFF) >> 3));
}

static int32_t channel(uint16_t v, int index) {
  return index == 0 ? v >> 11 : index == 1 ? (v >> 5) & 0x3F : v & 0x1F;
}

static uint16_t compose(const int32_t c[3]) { return (uint16_t)((c[0] << 11) | (c[1] << 5) | c[2]); }

typedef struct {
  uint32_t text, bg;
  const char *where;
} colour_pair_t;

/* The runtime's icon colours on the backgrounds they are drawn over. */
static const colour_pair_t k_runtime_pairs[] = {
    {0xFFFFFF, 0x000000, "text.primary on black: status bar, panel"},
    {0xFFFFFF, 0x111418, "text.primary on the panel's quick-action buttons"},
    {0xAEB5C0, 0x000000, "text.tertiary on black: arrows, expand"},
    {0x63DCA0, 0x000000, "the external power badge"},
    {0x6FADFF, 0x000000, "the Wi-Fi page icon"},
    {0xBCA7FF, 0x000000, "the AI page, the voice card, the moon"},
    {0x71DBB6, 0x000000, "the breath button icon"},
    {0xF39B62, 0x000000, "theme accent 0: HUD, setup icons"},
    {0xBDA3F2, 0x000000, "theme accent 1"},
};
enum { RUNTIME_PAIRS = sizeof k_runtime_pairs / sizeof k_runtime_pairs[0] };

/* The reference's blend of one mask pixel (mosaico_opa's model, which
 * test_opa freezes). */
static int32_t reference_channel(uint16_t text, uint16_t bg, uint8_t cov, uint8_t opa, int c) {
  return opa <= MOSAICO_OPA_MIN ? channel(bg, c) : mosaico_opa_lvgl_glyph(channel(text, c), channel(bg, c), cov, opa);
}

static uint16_t reference_pixel(uint16_t text, uint16_t bg, uint8_t cov, uint8_t opa) {
  const int32_t c[3] = {reference_channel(text, bg, cov, opa, 0), reference_channel(text, bg, cov, opa, 1),
                        reference_channel(text, bg, cov, opa, 2)};
  return compose(c);
}

/* GSP's pixel for the same mask pixel drawn in `colour`, the pre-blended label
 * colour; the label is hidden at opacity 2 or less. */
static int32_t gsp_channel(uint16_t colour, uint16_t bg, uint8_t cov, uint8_t opa, int c) {
  if (opa <= MOSAICO_OPA_MIN || cov == 0) return channel(bg, c);
  return mosaico_opa_gsp_mix(channel(colour, c), channel(bg, c), cov, c == 1 ? 6 : 5);
}

/* The reference pixel of an icon's mask pixel. */
static uint16_t reference_mask_pixel(size_t index, int x, int y, uint16_t text, uint16_t bg, uint8_t opa) {
  return reference_pixel(text, bg, coverage(index, x, y), opa);
}

static void update_worst(int worst[3], uint16_t colour, uint16_t bg, uint8_t cov, uint8_t opa,
                         uint16_t reference) {
  for (int c = 0; c < 3; c++) {
    const int d = abs(gsp_channel(colour, bg, cov, opa, c) - channel(reference, c));
    if (d > worst[c]) worst[c] = d;
  }
}

static bool within_d7(const int worst[3]) { return worst[0] <= 1 && worst[1] <= 2 && worst[2] <= 1; }

/* Part 1: every icon's pixels in three colour pairs at 15 opacities (with
 * --thorough, the runtime's pairs at every opacity). */
static void test_renders(bool thorough) {
  static const uint8_t opas[] = {0, 1, 2, 3, 4, 17, 64, 110, 127, 128, 180, 252, 253, 254, 255};
  static const colour_pair_t stress[] = {
      {0xFFFFFF, 0x000000, ""}, {0x0000FF, 0xFFFF00, ""}, {0xAEB5C0, 0x000000, ""}};
  test_digest_t digest;
  test_digest_init(&digest);
  /* The masks themselves: a change of coverage that the reference's 33-step
   * mix rounds away still fails. */
  for (size_t i = 0; i < ICON_COUNT; i++) {
    test_digest_i32(&digest, s_masks[i].w);
    test_digest_i32(&digest, s_masks[i].h);
    test_digest_bytes(&digest, s_masks[i].pixels, (size_t)s_masks[i].w * (size_t)s_masks[i].h);
  }
  size_t pixels = 0, renders = 0;
  for (size_t i = 0; i < ICON_COUNT; i++) {
    const size_t pairs = thorough ? RUNTIME_PAIRS : sizeof stress / sizeof stress[0];
    for (size_t p = 0; p < pairs; p++) {
      const colour_pair_t *pair = thorough ? &k_runtime_pairs[p] : &stress[p];
      const int count = thorough ? 256 : (int)sizeof opas;
      for (int k = 0; k < count; k++) {
        const uint8_t opa = thorough ? (uint8_t)k : opas[k];
        const uint16_t text = hex565(pair->text), bg = hex565(pair->bg);
        for (int y = 0; y < s_masks[i].h; y++) {
          for (int x = 0; x < s_masks[i].w; x++) test_digest_u32(&digest, reference_mask_pixel(i, x, y, text, bg, opa));
        }
        pixels += (size_t)s_masks[i].w * (size_t)s_masks[i].h;
        renders++;
      }
    }
  }
  printf("icon fade: %zu icon renders (%zu pixels)\n", renders, pixels);
  if (!test_digest_check(&digest, thorough ? "icon renders (thorough)" : "icon renders",
                         thorough ? FROZEN_RENDERS_THOROUGH : FROZEN_RENDERS)) {
    s_failures++;
  }
}

static size_t icon_index(const char *name) {
  for (size_t i = 0; i < ICON_COUNT; i++) {
    if (strcmp(k_icon_names[i], name) == 0) return i;
  }
  fprintf(stderr, "no icon %s\n", name);
  exit(1);
}

/* Part 2: the pulse, the reference's pixels and GSP's. */
static void test_pulse(void) {
  static const char *pulsing[] = {"mosaico_icon_wifi_26", "mosaico_icon_wifi_off_26",
                                  "mosaico_icon_bot_26", "mosaico_icon_bot_off_26"};
  const uint16_t text = hex565(0xFFFFFF), bg = hex565(0x000000);
  test_digest_t digest;
  test_digest_init(&digest);
  int worst[3] = {0, 0, 0};
  size_t pixels = 0;
  for (size_t n = 0; n < sizeof pulsing / sizeof pulsing[0]; n++) {
    const size_t index = icon_index(pulsing[n]);
    for (int opa = 110; opa <= 255; opa++) {
      const uint16_t colour = mosaico_opa_gsp_text_colour(text, bg, (uint8_t)opa);
      test_digest_u32(&digest, colour);
      for (int y = 0; y < s_masks[index].h; y++) {
        for (int x = 0; x < s_masks[index].w; x++) {
          const uint8_t cov = coverage(index, x, y);
          const uint16_t reference = reference_mask_pixel(index, x, y, text, bg, (uint8_t)opa);
          const int32_t gsp[3] = {gsp_channel(colour, bg, cov, (uint8_t)opa, 0),
                                  gsp_channel(colour, bg, cov, (uint8_t)opa, 1),
                                  gsp_channel(colour, bg, cov, (uint8_t)opa, 2)};
          test_digest_u32(&digest, reference);
          test_digest_u32(&digest, compose(gsp));
          update_worst(worst, colour, bg, cov, (uint8_t)opa, reference);
          pixels++;
        }
      }
    }
  }
  printf("icon fade: the status pulse (4 icons, white on black, opa 110..255, %zu pixels) with "
         "mosaico_opa's pre-blended colour is within %d/%d/%d levels of the reference\n",
         pixels, worst[0], worst[1], worst[2]);
  if (!within_d7(worst)) {
    fprintf(stderr, "the status pulse exceeds 1/2/1\n");
    s_failures++;
  }
  if (!test_digest_check(&digest, "status pulse", FROZEN_PULSE)) s_failures++;
}

/* Part 2, the runtime's colours from the model, at every opacity and coverage. */
static void test_runtime_colours(void) {
  bool used[256] = {false};
  for (size_t i = 0; i < ICON_COUNT; i++) {
    for (int p = 0; p < s_masks[i].w * s_masks[i].h; p++) used[s_masks[i].pixels[p]] = true;
  }
  test_digest_t digest;
  test_digest_init(&digest);
  for (int cov = 0; cov < 256; cov++) test_digest_u32(&digest, used[cov]);
  for (size_t p = 0; p < RUNTIME_PAIRS; p++) {
    const uint16_t text = hex565(k_runtime_pairs[p].text), bg = hex565(k_runtime_pairs[p].bg);
    int worst[3] = {0, 0, 0}, best[3] = {0, 0, 0}, beyond = 0, first_beyond = -1, pulse[3] = {0, 0, 0};
    for (int opa = MOSAICO_OPA_MIN + 1; opa < (int)MOSAICO_OPA_MAX; opa++) {
      const uint16_t colour = mosaico_opa_gsp_text_colour(text, bg, (uint8_t)opa);
      test_digest_u32(&digest, colour);
      int at[3] = {0, 0, 0};
      for (int cov = 1; cov <= 255; cov++) {
        if (used[cov]) update_worst(at, colour, bg, (uint8_t)cov, (uint8_t)opa, reference_pixel(text, bg, (uint8_t)cov, (uint8_t)opa));
      }
      if (!within_d7(at)) {
        beyond++;
        if (first_beyond < 0) first_beyond = opa;
      }
      for (int c = 0; c < 3; c++) {
        if (at[c] > worst[c]) worst[c] = at[c];
        if (opa >= 110 && at[c] > pulse[c]) pulse[c] = at[c];
        /* The best level of this channel over the icons' coverage values. */
        const int max = c == 1 ? 63 : 31;
        int least = 1 << 30;
        for (int level = 0; level <= max; level++) {
          int w = 0;
          for (int cov = 1; cov <= 255 && w < least; cov++) {
            if (!used[cov]) continue;
            const int d = abs(mosaico_opa_gsp_mix(level, channel(bg, c), (uint8_t)cov, c == 1 ? 6 : 5) -
                              reference_channel(text, bg, (uint8_t)cov, (uint8_t)opa, c));
            if (d > w) w = d;
          }
          if (w < least) least = w;
        }
        if (least > best[c]) best[c] = least;
      }
    }
    for (int c = 0; c < 3; c++) {
      test_digest_i32(&digest, worst[c]);
      test_digest_i32(&digest, pulse[c]);
      test_digest_i32(&digest, best[c]);
    }
    test_digest_i32(&digest, beyond);
    test_digest_i32(&digest, first_beyond);
    printf("icon fade: #%06X on #%06X (%s): mosaico_opa's colour within %d/%d/%d at opacity "
           "3..252 (%d/%d/%d at 110..252)", (unsigned)k_runtime_pairs[p].text,
           (unsigned)k_runtime_pairs[p].bg, k_runtime_pairs[p].where, worst[0], worst[1], worst[2],
           pulse[0], pulse[1], pulse[2]);
    if (beyond) printf(", beyond 1/2/1 at %d opacities from %d", beyond, first_beyond);
    printf("; the best colour per opacity within %d/%d/%d\n", best[0], best[1], best[2]);
  }
  if (!test_digest_check(&digest, "runtime colours", FROZEN_RUNTIME)) s_failures++;
}

/* --thorough: every text and background level, opacity and coverage. */
static void test_every_colour(void) {
  int worst[2] = {0, 0}, best_worst[2] = {0, 0};
  size_t cases[2] = {0, 0}, beyond[2] = {0, 0};
  int limit[2] = {1, 2};
  test_digest_t digest;
  test_digest_init(&digest);
  for (int opa = MOSAICO_OPA_MIN + 1; opa < (int)MOSAICO_OPA_MAX; opa++) {
    for (int t = 0; t < 64; t++) {
      for (int b = 0; b < 64; b++) {
        /* R and B carry t & 31 and b & 31, G carries t and b. */
        const uint16_t text = (uint16_t)(((t & 31) << 11) | (t << 5) | (t & 31));
        const uint16_t bg = (uint16_t)(((b & 31) << 11) | (b << 5) | (b & 31));
        const uint16_t chosen = mosaico_opa_gsp_text_colour(text, bg, (uint8_t)opa);
        test_digest_u32(&digest, chosen);
        for (int c = 0; c < 2; c++) {
          if (c == 0 && (t > 31 || b > 31)) continue; /* each 5-bit pair once */
          const int bits = c == 0 ? 5 : 6, max = c == 0 ? 31 : 63;
          int32_t reference[256];
          for (int cov = 1; cov <= 255; cov++)
            reference[cov] = reference_channel(text, bg, (uint8_t)cov, (uint8_t)opa, c);
          int got = 0;
          for (int cov = 1; cov <= 255; cov++) {
            const int d = abs(mosaico_opa_gsp_mix(channel(chosen, c), channel(bg, c), (uint8_t)cov, bits) -
                              reference[cov]);
            if (d > got) got = d;
          }
          cases[c]++;
          if (got > worst[c]) worst[c] = got;
          int best = got;
          if (got > limit[c]) {
            beyond[c]++;
            for (int level = 0; level <= max && best > limit[c]; level++) {
              int w = 0;
              for (int cov = 1; cov <= 255 && w < best; cov++) {
                const int d = abs(mosaico_opa_gsp_mix(level, channel(bg, c), (uint8_t)cov, bits) - reference[cov]);
                if (d > w) w = d;
              }
              if (w < best) best = w;
            }
          }
          test_digest_i32(&digest, got);
          test_digest_i32(&digest, best);
          if (best > best_worst[c]) best_worst[c] = best;
        }
      }
    }
  }
  printf("icon fade (every colour, opa 3..252, coverage 1..255): mosaico_opa's colour reaches "
         "%d/%d/%d levels; beyond 1/2/1 in %zu of %zu 5-bit and %zu of %zu 6-bit cases; "
         "the best colour per case reaches %d/%d/%d\n",
         worst[0], worst[1], worst[0], beyond[0], cases[0], beyond[1], cases[1],
         best_worst[0], best_worst[1], best_worst[0]);
  if (!test_digest_check(&digest, "every colour", FROZEN_EVERY)) s_failures++;
}

int main(int argc, char **argv) {
  const bool thorough = argc > 1 && strcmp(argv[1], "--thorough") == 0;
  load_masks();
  test_renders(thorough);
  test_pulse();
  test_runtime_colours();
  if (thorough) test_every_colour();
  if (s_failures) {
    fprintf(stderr, "icon fade: %d failures\n", s_failures);
    return 1;
  }
  puts("icon fade: the icons' reference pixels and the status pulse's GSP pixels are the frozen "
       "ones; the pulse stays within 1/2/1");
  return 0;
}
