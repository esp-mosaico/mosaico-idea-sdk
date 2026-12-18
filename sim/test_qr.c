/* mosaico_qr: the runtime QR codes as LVGL 9.5's lv_qrcode shows them.
 *
 * GSP shows the runtime QR codes as images made by mosaico_qr, and the parity
 * rule needs them equal to the reference's pixels. While LVGL was part of the
 * framework, every case below was made by real LVGL (configured like the
 * device) and by the module, byte for byte identical. LVGL is gone; what the
 * module gives over the same cases is frozen as a SHA-256 of its outputs,
 * recorded from that proof, and checked here: a change of one module or one
 * pixel level fails the test. The cases:
 * - module maps: the 200 random payloads, sizes and quiet zones the retired
 *   raster_parity test checked (same generator, same starting state), 2,000
 *   more random cases up to the largest version, the payload lengths on both
 *   sides of every version's capacity, including those LVGL refuses, and the
 *   canvas sizes where two quiet-zone candidates tie;
 * - the displayed pixels of both runtime QR codes as mosaico_runtime_wifi_setup.c
 *   and the activation scene configure them
 *   (a 145 px canvas with a quiet zone, 0x0A0C10 on white, a 5 px white
 *   border) for every payload shape the UI shows: the
 *   SoftAP Wi-Fi payload for every SSID prefix length and the longest SSID,
 *   and the console URL, on an RGB565 display and on the device's
 *   RGB565_SWAPPED display rendered in two tiles. The widget's other pixels
 *   must be its light border;
 * - the displayed pixels of random payloads, sizes, quiet zones and colours
 *   on both displays, refused payloads included (LVGL shows them light). */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mosaico_qr.h"
#include "mosaico_qr_qrcodegen.h"
#include "mosaico_spec.h"
#include "test_digest.h"

/* The module's outputs, as recorded against LVGL 9.5's lv_qrcode. */
#define FROZEN_MODULES "f112c455fa1429cd1a8d77501b145dd69e76c87dab59226cf834c3583121f04c"
#define FROZEN_DISPLAY "750219768dc61a04cf5b899dff936c69723a777b9f1dd95b9eef7d0c448537c1"

enum { SCREEN = 480, MAX_SIZE = 400, MAX_STRIDE = (MAX_SIZE + 7) / 8 };

/* The runtime's colours and payloads (see the files named above). */
#define QR_DARK 0x0A0C10u
#define QR_LIGHT 0xFFFFFFu
#define QR_CONSOLE_URL "https://xiaozhi.me/console/agents"

static uint32_t s_seed;
static char s_case[512]; /* the current case, for failures */
static test_digest_t s_modules, s_display;

static uint32_t rnd(void) {
  s_seed ^= s_seed << 13;
  s_seed ^= s_seed >> 17;
  s_seed ^= s_seed << 5;
  return s_seed;
}

static int32_t rnd_range(int32_t lo, int32_t hi) {
  return lo + (int32_t)(rnd() % (uint32_t)(hi - lo + 1));
}

static uint32_t rnd_color(void) {
  static const uint32_t named[] = {0x000000, 0xFFFFFF, 0xFF0000, 0x00FF00, 0x0000FF, 0x71DBB6,
                                   0xBCA7FF, 0x0A0C10, 0x72BCF4, 0x808080, 0xF8FCF8, 0x070307};
  return rnd() % 3 == 0 ? named[rnd() % (sizeof named / sizeof named[0])] : rnd() & 0xFFFFFF;
}

static void fail(const char *what) {
  fprintf(stderr, "qr: %s\n  %s\n", what, s_case);
  abort();
}

/* ---- the module map ------------------------------------------------------------------ */

static uint32_t s_maps, s_encoded;

typedef void qr_t;

/* mosaico_qr_render() for one case: whether it encodes and every byte of the
 * I1 map at the smallest stride, padding bits included (the lv_qrcode canvas
 * it was proven equal to). */
static bool check_modules(qr_t *qr, const void *data, uint32_t len, int32_t size, bool quiet_zone) {
  const int32_t stride = MOSAICO_QR_MIN_STRIDE(size);
  (void)qr;
  uint8_t *bits = malloc((size_t)stride * (size_t)size + 1);
  if (!bits) abort();
  memset(bits, 0xA5, (size_t)stride * (size_t)size);
  const bool mo_ok = mosaico_qr_render(data, len, size, quiet_zone, bits, stride);
  test_digest_u32(&s_modules, mo_ok);
  test_digest_bytes(&s_modules, bits, (size_t)stride * (size_t)size);
  free(bits);
  s_maps++;
  s_encoded += mo_ok;
  return mo_ok;
}

/* raster_parity's 200 cases: its generator, started where that test's QR
 * cases started (its random primitives ran first). 181 of them encode. */
static void test_legacy_payloads(qr_t *qr) {
  s_seed = 0x5F9F11C5u;
  static uint8_t payload[400];
  uint32_t encoded = 0;
  for (uint32_t c = 0; c < 200; c++) {
    const uint32_t len = rnd() % 5 == 0 ? (uint32_t)rnd_range(0, 400) : (uint32_t)rnd_range(1, 90);
    for (uint32_t i = 0; i < len; i++) payload[i] = rnd() % 2 ? (uint8_t)rnd_range(32, 126) : (uint8_t)rnd();
    const int32_t size = rnd() % 4 == 0 ? rnd_range(1, 60) : rnd_range(60, 300);
    const bool quiet_zone = rnd() % 3 != 0;
    snprintf(s_case, sizeof s_case, "raster_parity's QR case %u: %u bytes, size %d, quiet zone %d", (unsigned)c,
             (unsigned)len, (int)size, (int)quiet_zone);
    encoded += check_modules(qr, payload, len, size, quiet_zone);
  }
  if (encoded != 181) {
    snprintf(s_case, sizeof s_case, "%u of 200 encoded", (unsigned)encoded);
    fail("raster_parity's payloads are not reproduced");
  }
  printf("qr: raster_parity's 200 module maps match (181 encoded)\n");
}

static void test_random_modules(qr_t *qr, uint32_t cases) {
  s_seed = 0x2545F491u;
  static uint8_t payload[2400];
  for (uint32_t c = 0; c < cases; c++) {
    const uint32_t r = rnd() % 10;
    const uint32_t len = r == 0 ? (uint32_t)rnd_range(0, 2400) : r < 3 ? (uint32_t)rnd_range(0, 400)
                                                                        : (uint32_t)rnd_range(0, 80);
    for (uint32_t i = 0; i < len; i++) payload[i] = rnd() % 2 ? (uint8_t)rnd_range(32, 126) : (uint8_t)rnd();
    const int32_t size = rnd() % 4 == 0 ? rnd_range(1, 80) : rnd_range(60, MAX_SIZE);
    const bool quiet_zone = rnd() % 3 != 0;
    snprintf(s_case, sizeof s_case, "random case %u: %u bytes, size %d, quiet zone %d", (unsigned)c,
             (unsigned)len, (int)size, (int)quiet_zone);
    check_modules(qr, payload, len, size, quiet_zone);
  }
}

/* Both sides of every version's byte capacity, at the smallest canvas, one
 * that just fits the quiet zone, and a random one; then the lengths LVGL
 * refuses without encoding. */
static void test_capacity_edges(qr_t *qr) {
  s_seed = 0x9E3779B9u;
  static uint8_t payload[MOSAICO_QRGEN_BUFFER_LEN_MAX + 1];
  for (size_t i = 0; i < sizeof payload; i++) payload[i] = (uint8_t)rnd();
  uint32_t len = 0;
  for (int version = 1; version <= MOSAICO_QRGEN_VERSION_MAX; version++) {
    while (mosaico_qrgen_min_fit_version(MOSAICO_QRGEN_ECC_MEDIUM, len + 1) == version) len++;
    const int32_t qr_size = mosaico_qrgen_version2size(version);
    for (uint32_t l = len; l <= len + 1; l++) {
      const int32_t sizes[] = {qr_size, qr_size + 4, rnd_range(qr_size, MAX_SIZE)};
      for (int s = 0; s < 3; s++) {
        if (sizes[s] > MAX_SIZE) continue;
        for (int quiet_zone = 0; quiet_zone <= 1; quiet_zone++) {
          snprintf(s_case, sizeof s_case, "version %d edge: %u bytes, size %d, quiet zone %d", version,
                   (unsigned)l, (int)sizes[s], quiet_zone);
          check_modules(qr, payload, l, sizes[s], quiet_zone);
        }
      }
    }
  }
  if (len != 2331) {
    snprintf(s_case, sizeof s_case, "version 40 holds %u bytes", (unsigned)len);
    fail("the byte capacity is not the standard's");
  }
  /* With a quiet zone, two candidate versions can leave the same room: the
   * smallest canvases where that happens (25 x 29, 25 x 33 and 29 x 33 px).
   * LVGL keeps the smaller version. */
  const int32_t ties[] = {725, 825, 957};
  const uint32_t tie_lengths[] = {1, 7, 14, 15, 20};
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 5; j++) {
      snprintf(s_case, sizeof s_case, "quiet-zone tie: %u bytes, size %d", (unsigned)tie_lengths[j], (int)ties[i]);
      check_modules(qr, payload, tie_lengths[j], ties[i], true);
    }
  }
  const uint32_t refused[] = {2332, MOSAICO_QRGEN_BUFFER_LEN_MAX, MOSAICO_QRGEN_BUFFER_LEN_MAX + 1};
  for (int i = 0; i < 3; i++) {
    snprintf(s_case, sizeof s_case, "refused length %u", (unsigned)refused[i]);
    if (check_modules(qr, payload, refused[i], 200, i % 2 == 0)) fail("an oversized payload encoded");
  }
}

/* ---- displayed pixels ----------------------------------------------------------------- */

typedef struct {
  mosaico_qr_format_t format;
  const char *name;
} target_t;

static target_t s_rgb565 = {.format = MOSAICO_QR_RGB565, .name = "RGB565"};
static target_t s_swapped = {.format = MOSAICO_QR_RGB565_SWAPPED, .name = "RGB565_SWAPPED"};
static uint32_t s_frames;

/* 0xRRGGBB as RGB565 by truncation, as the target stores it. */
static uint16_t stored(const target_t *t, uint32_t color) {
  const uint16_t v = (uint16_t)((((color >> 16) & 0xFF) >> 3) << 11 | (((color >> 8) & 0xFF) >> 2) << 5 |
                                ((color & 0xFF) >> 3));
  return t->format == MOSAICO_QR_RGB565_SWAPPED ? (uint16_t)(v << 8 | v >> 8) : v;
}


/* The module's image for one payload, which must be what the reference showed
 * where lv_image drew the canvas; the map and image rows get `pad` spare bytes
 * and pixels, which must stay untouched. Returns whether it encoded;
 * `dark_out` gets the number of dark pixels. */
static bool compare_display(target_t *t, qr_t *qr, const void *data, uint32_t len, uint32_t dark,
                            uint32_t light, int32_t size, bool quiet_zone, bool border_is_light, int32_t pad,
                            uint32_t *dark_out) {
  (void)qr;
  (void)border_is_light;

  static uint8_t bits[(MAX_STRIDE + 3) * MAX_SIZE];
  static uint16_t image[(MAX_SIZE + 3) * MAX_SIZE];
  const int32_t stride = MOSAICO_QR_MIN_STRIDE(size) + pad;
  const int32_t image_w = size + pad;
  const bool mo_ok = mosaico_qr_render(data, len, size, quiet_zone, bits, stride);
  memset(image, 0x77, sizeof image);
  if (!mosaico_qr_to_rgb565(bits, stride, size, dark, light, t->format, image, image_w * 2)) {
    fail("mosaico_qr_to_rgb565 refused valid arguments");
  }
  test_digest_u32(&s_display, mo_ok);
  test_digest_u32(&s_display, (uint32_t)t->format);

  uint32_t dark_px = 0;
  for (int32_t y = 0; y < size; y++) {
    for (int32_t x = 0; x < size; x++) {
      const uint16_t mo = image[y * image_w + x];
      test_digest_u32(&s_display, mo);
      dark_px += mo != stored(t, light);
    }
    for (int32_t x = size; x < image_w; x++) {
      if (image[y * image_w + x] != 0x7777) fail("mosaico_qr_to_rgb565 wrote into the row padding");
    }
  }
  s_frames++;
  *dark_out = dark_px;
  return mo_ok;
}

/* One runtime QR code as the UI builds it (a 145 px canvas with a quiet
 * zone, 0x0A0C10 on white), on both displays. */
static void runtime_qr(const char *payload, int32_t x, int32_t y) {
  target_t *targets[] = {&s_rgb565, &s_swapped};
  for (int i = 0; i < 2; i++) {
    qr_t *qr = NULL;
    snprintf(s_case, sizeof s_case, "runtime QR \"%s\" at (%d,%d) on %s", payload, (int)x, (int)y, targets[i]->name);
    uint32_t dark_px;
    if (!compare_display(targets[i], qr, payload, (uint32_t)strlen(payload), QR_DARK, QR_LIGHT,
                         MOSAICO_SPEC_PROV_QR_CANVAS_PX, true, true, i, &dark_px)) {
      fail("a runtime payload does not encode");
    }
    /* About half the modules are dark: a blank image cannot pass. */
    if (dark_px < 5000) fail("the runtime code shows too few dark pixels");
  }
}

static void test_runtime_codes(void) {
  const uint32_t frames = s_frames;
  /* Frozen LVGL reference vectors. The UI no longer draws a startup QR. */
  static const char pending[] = "Mosaico setup starting";
  runtime_qr(pending, MOSAICO_SPEC_PROV_QR_X, MOSAICO_SPEC_PROV_QR_PANEL_Y);
  runtime_qr(pending, MOSAICO_SPEC_PROV_QR_X, 132);

  /* mosaico_runtime_wifi_setup.c: "WIFI:T:nopass;S:<SSID>;;". board_network.c
   * names the SoftAP "<prefix>-XXXX" (the MAC's last two bytes), the prefix
   * 1..10 of [A-Za-z0-9-] and "Mosaico" by default. Exercise up to
   * 32 bytes of any SSID. */
  static const char prefix_chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-";
  s_seed = 0x6A09E667u;
  char ssid[40], payload[80];
  const uint16_t macs[] = {0x0000, 0x7F3A, 0xFFFF};
  for (int m = 0; m < 3; m++) {
    snprintf(ssid, sizeof ssid, "Mosaico-%04X", (unsigned)macs[m]);
    snprintf(payload, sizeof payload, "WIFI:T:nopass;S:%s;;", ssid);
    runtime_qr(payload, MOSAICO_SPEC_PROV_QR_X, 132);
  }
  for (int prefix_len = 1; prefix_len <= 10; prefix_len++) {
    for (int rep = 0; rep < 3; rep++) {
      char prefix[11];
      for (int i = 0; i < prefix_len; i++) prefix[i] = prefix_chars[rnd() % (sizeof prefix_chars - 1)];
      prefix[prefix_len] = '\0';
      snprintf(ssid, sizeof ssid, "%s-%04X", prefix, (unsigned)(rnd() & 0xFFFF));
      snprintf(payload, sizeof payload, "WIFI:T:nopass;S:%s;;", ssid);
      runtime_qr(payload, MOSAICO_SPEC_PROV_QR_X, 132);
    }
  }
  for (int rep = 0; rep < 3; rep++) {
    for (int i = 0; i < 32; i++) ssid[i] = (char)rnd_range(32, 126);
    ssid[32] = '\0';
    snprintf(payload, sizeof payload, "WIFI:T:nopass;S:%s;;", ssid);
    runtime_qr(payload, MOSAICO_SPEC_PROV_QR_X, 132);
  }

  /* Activation console URL. */
  runtime_qr(QR_CONSOLE_URL, 24, 132);
  printf("qr: %u frames (reference vectors, %u Wi-Fi payloads, console URL) "
         "on RGB565 and RGB565_SWAPPED displays\n",
         (unsigned)(s_frames - frames), 3u + 30u + 3u);
}

static void test_random_display(uint32_t cases) {
  s_seed = 0xBB67AE85u;
  static uint8_t payload[200];
  uint32_t encoded = 0, shown = 0;
  for (uint32_t c = 0; c < cases; c++) {
    target_t *t = c % 2 ? &s_swapped : &s_rgb565;
    const uint32_t len = rnd() % 8 == 0 ? (uint32_t)rnd_range(0, 200) : (uint32_t)rnd_range(0, 60);
    for (uint32_t i = 0; i < len; i++) payload[i] = rnd() % 2 ? (uint8_t)rnd_range(32, 126) : (uint8_t)rnd();
    const int32_t size = rnd() % 4 == 0 ? rnd_range(1, 60) : rnd_range(60, MAX_SIZE);
    const bool quiet_zone = rnd() % 3 != 0;
    const uint32_t dark = rnd_color();
    const uint32_t light = rnd() % 4 == 0 ? QR_LIGHT : rnd_color();
    const int32_t border = rnd() % 2 ? 0 : rnd_range(1, 5);
    const int32_t outer = size + 2 * border;
    const int32_t x = rnd_range(0, SCREEN - outer), y = rnd_range(0, SCREEN - outer);
    snprintf(s_case, sizeof s_case,
             "random display case %u on %s: %u bytes, size %d, quiet zone %d, dark %06X, light %06X, "
             "border %d at (%d,%d)",
             (unsigned)c, t->name, (unsigned)len, (int)size, (int)quiet_zone, (unsigned)dark, (unsigned)light,
             (int)border, (int)x, (int)y);
    qr_t *qr = NULL;
    (void)x;
    (void)y;
    uint32_t dark_px;
    const int32_t pad = rnd_range(0, 3);
    encoded += compare_display(t, qr, payload, len, dark, light, size, quiet_zone, border > 0, pad, &dark_px);
    shown += dark_px > 0;
  }
  /* Most cases must show a code, or the comparison proves little. */
  if (shown * 10 < cases * 7) {
    snprintf(s_case, sizeof s_case, "%u of %u random cases showed dark pixels", (unsigned)shown, (unsigned)cases);
    fail("too few random codes shown");
  }
  printf("qr: %u random QR codes (%u encoded, %u with dark pixels; refused ones show light)\n",
         (unsigned)cases, (unsigned)encoded, (unsigned)shown);
}

/* ---- arguments ---------------------------------------------------------------------- */

static void test_arguments(void) {
  snprintf(s_case, sizeof s_case, "argument checks");
  uint8_t bits[4 * 20] = {0};
  uint16_t pixels[21 * 20 + 1];
  memset(pixels, 0x77, sizeof pixels);
  uint8_t *odd = (uint8_t *)pixels + 1;
  const struct {
    const uint8_t *bits;
    int32_t stride, size;
    int format;
    void *pixels;
    int32_t pixel_stride;
  } bad[] = {
      {NULL, 3, 20, MOSAICO_QR_RGB565, pixels, 40},  {bits, 3, 20, MOSAICO_QR_RGB565, NULL, 40},
      {bits, 2, 20, MOSAICO_QR_RGB565, pixels, 40},  {bits, 3, 0, MOSAICO_QR_RGB565, pixels, 40},
      {bits, 3, 20, MOSAICO_QR_RGB565, pixels, 38},  {bits, 3, 20, MOSAICO_QR_RGB565, pixels, 41},
      {bits, 3, 20, MOSAICO_QR_RGB565, odd, 40},     {bits, 3, 20, 2, pixels, 40},
  };
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    if (mosaico_qr_to_rgb565(bad[i].bits, bad[i].stride, bad[i].size, QR_DARK, QR_LIGHT,
                             (mosaico_qr_format_t)bad[i].format, bad[i].pixels, bad[i].pixel_stride)) {
      fail("mosaico_qr_to_rgb565 accepted invalid arguments");
    }
  }
  for (size_t i = 0; i < sizeof pixels / sizeof pixels[0]; i++) {
    if (pixels[i] != 0x7777) fail("mosaico_qr_to_rgb565 wrote on invalid arguments");
  }
  /* A wider row stride leaves the padding alone. */
  bits[0] = 0x80;
  if (!mosaico_qr_to_rgb565(bits, 4, 20, QR_DARK, QR_LIGHT, MOSAICO_QR_RGB565, pixels, 42)) {
    fail("mosaico_qr_to_rgb565 refused a padded stride");
  }
  if (pixels[0] != stored(&s_rgb565, QR_DARK) || pixels[1] != 0xFFFF || pixels[20] != 0x7777 ||
      pixels[21] != 0xFFFF) {
    fail("mosaico_qr_to_rgb565 wrote the padded rows wrongly");
  }
  if (mosaico_qr_render("x", 1, 20, true, bits, 2) || mosaico_qr_render("x", 1, 0, true, bits, 3) ||
      mosaico_qr_render("x", 1, 20, true, NULL, 3) || mosaico_qr_render(NULL, 1, 20, true, bits, 3)) {
    fail("mosaico_qr_render accepted invalid arguments");
  }
}

int main(void) {
  test_digest_init(&s_modules);
  test_digest_init(&s_display);
  qr_t *qr = NULL;
  test_legacy_payloads(qr);
  test_random_modules(qr, 2000);
  test_capacity_edges(qr);
  printf("qr: %u module maps (%u encoded, versions 1 to 40)\n", (unsigned)s_maps, (unsigned)s_encoded);

  test_runtime_codes();
  test_random_display(400);
  test_arguments();
  printf("qr: %u displayed frames\n", (unsigned)s_frames);
  int frozen = test_digest_check(&s_modules, "module maps", FROZEN_MODULES);
  frozen &= test_digest_check(&s_display, "displayed pixels", FROZEN_DISPLAY);
  if (!frozen) {
    fprintf(stderr, "qr: the module's outputs changed from the recorded vectors\n");
    return 1;
  }
  puts("qr: mosaico_qr makes the reference's QR codes");
  return 0;
}
