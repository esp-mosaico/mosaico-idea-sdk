/* mosaico_qr_encode_qoi() (components/mosaico_qr): what it writes decodes, by
 * an independent QOI decoder written from the specification (qoiformat.org,
 * version 1.0), to exactly the RGB565 pixels it was given. Covered: the
 * provisioning QR images the GSP boot overlay shows (the SoftAP payloads of
 * sim/test_qr.c, with the white border), every RGB565 value, random images,
 * long runs (over the 62-pixel run limit, and at the very end), a one-pixel
 * image, a black pixel before anything filled the index (whose initial
 * entries are transparent black), and the argument checks. The decoder also checks the header and the
 * end marker, and that each chunk stays inside the file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mosaico_qr.h"
#include "mosaico_spec.h"

static int s_failures;

static void fail(const char *what) {
  fprintf(stderr, "FAIL: %s\n", what);
  s_failures++;
}

static uint32_t s_seed = 0x9E3779B9u;
static uint32_t rnd(void) {
  s_seed ^= s_seed << 13;
  s_seed ^= s_seed >> 17;
  s_seed ^= s_seed << 5;
  return s_seed;
}

static uint32_t get32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* The reference decoder: RGBA as the specification states it, then the
 * RGB565 value a truncating display takes from each pixel. false on any
 * malformed input. */
static bool decode(const uint8_t *data, size_t size, int32_t *width, int32_t *height,
                   uint16_t **pixels) {
  if (size < 22 || memcmp(data, "qoif", 4)) return false;
  const uint32_t w = get32(data + 4), h = get32(data + 8);
  if (!w || !h || data[12] != 3 || data[13] > 1) return false;
  static const uint8_t end[8] = {0, 0, 0, 0, 0, 0, 0, 1};
  if (memcmp(data + size - 8, end, 8)) return false;
  uint16_t *out = malloc((size_t)w * h * 2);
  if (!out) return false;
  uint8_t index[64][4] = {{0}};
  uint8_t px[4] = {0, 0, 0, 255};
  size_t p = 14;
  const size_t chunks_end = size - 8;
  uint32_t run = 0;
  for (size_t i = 0; i < (size_t)w * h; i++) {
    if (run) {
      run--;
    } else {
      if (p >= chunks_end) goto bad;
      const uint8_t b1 = data[p++];
      if (b1 == 0xFE) {
        if (p + 3 > chunks_end) goto bad;
        px[0] = data[p++];
        px[1] = data[p++];
        px[2] = data[p++];
      } else if (b1 == 0xFF) {
        if (p + 4 > chunks_end) goto bad;
        px[0] = data[p++];
        px[1] = data[p++];
        px[2] = data[p++];
        px[3] = data[p++];
      } else if ((b1 & 0xC0) == 0x00) {
        memcpy(px, index[b1], 4);
      } else if ((b1 & 0xC0) == 0x40) {
        px[0] = (uint8_t)(px[0] + ((b1 >> 4) & 3) - 2);
        px[1] = (uint8_t)(px[1] + ((b1 >> 2) & 3) - 2);
        px[2] = (uint8_t)(px[2] + (b1 & 3) - 2);
      } else if ((b1 & 0xC0) == 0x80) {
        if (p >= chunks_end) goto bad;
        const uint8_t b2 = data[p++];
        const int vg = (b1 & 0x3F) - 32;
        px[0] = (uint8_t)(px[0] + vg - 8 + ((b2 >> 4) & 15));
        px[1] = (uint8_t)(px[1] + vg);
        px[2] = (uint8_t)(px[2] + vg - 8 + (b2 & 15));
      } else {
        run = b1 & 0x3F;
      }
      memcpy(index[(px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64], px, 4);
    }
    if (px[3] != 255) goto bad;
    out[i] = (uint16_t)(((px[0] & 0xF8u) << 8) | ((px[1] & 0xFCu) << 3) | (px[2] >> 3));
  }
  if (run || p != chunks_end) goto bad;
  *width = (int32_t)w;
  *height = (int32_t)h;
  *pixels = out;
  return true;
bad:
  free(out);
  return false;
}

/* Encode, decode, compare; returns the encoded size (0 on failure). */
static size_t round_trip(const uint16_t *pixels, int32_t w, int32_t h, const char *what) {
  const size_t capacity = MOSAICO_QR_QOI_MAX_SIZE(w, h);
  uint8_t *qoi = malloc(capacity);
  const size_t size = mosaico_qr_encode_qoi(pixels, w, h, 2 * w, qoi, capacity);
  int32_t dw = 0, dh = 0;
  uint16_t *decoded = NULL;
  if (!size) {
    fail(what);
  } else if (!decode(qoi, size, &dw, &dh, &decoded) || dw != w || dh != h) {
    fail(what);
  } else if (memcmp(decoded, pixels, (size_t)w * h * 2)) {
    fail(what);
  }
  free(decoded);
  free(qoi);
  return size;
}

/* The boot overlay's QR image: the 145 px lv_qrcode canvas inside its 5 px
 * white border (as the LVGL UI drew it), dark 0x0A0C10 on white. */
static void test_qr_images(void) {
  enum { CANVAS = MOSAICO_SPEC_PROV_QR_CANVAS_PX, BORDER = MOSAICO_SPEC_PROV_QR_BORDER_PX,
         SIDE = CANVAS + 2 * BORDER };
  static uint8_t bits[MOSAICO_QR_MIN_STRIDE(CANVAS) * CANVAS];
  static uint16_t canvas[CANVAS * CANVAS], image[SIDE * SIDE];
  const char *payloads[] = {"Mosaico setup starting", "WIFI:T:nopass;S:Mosaico-0000;;",
                            "WIFI:T:nopass;S:Mosaico-8F3A;;", "WIFI:T:nopass;S:A123456789-FFFF;;",
                            "WIFI:T:nopass;S:!\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJ;;"};
  size_t largest = 0;
  for (unsigned i = 0; i < sizeof payloads / sizeof payloads[0]; i++) {
    if (!mosaico_qr_render(payloads[i], (uint32_t)strlen(payloads[i]), CANVAS, true, bits,
                           MOSAICO_QR_MIN_STRIDE(CANVAS)) ||
        !mosaico_qr_to_rgb565(bits, MOSAICO_QR_MIN_STRIDE(CANVAS), CANVAS, 0x0A0C10, 0xFFFFFF,
                              MOSAICO_QR_RGB565, canvas, 2 * CANVAS)) {
      fail("a provisioning payload does not render");
      continue;
    }
    for (int y = 0; y < SIDE; y++)
      for (int x = 0; x < SIDE; x++) {
        const bool inside = x >= BORDER && x < BORDER + CANVAS && y >= BORDER && y < BORDER + CANVAS;
        image[y * SIDE + x] = inside ? canvas[(y - BORDER) * CANVAS + x - BORDER] : 0xFFFF;
      }
    const size_t size = round_trip(image, SIDE, SIDE, "a provisioning QR image");
    if (size > largest) largest = size;
  }
  printf("qr_qoi: provisioning QR images round-trip, the largest in %zu bytes\n", largest);
}

static void test_all_values(void) {
  static uint16_t pixels[256 * 256];
  for (unsigned i = 0; i < 65536; i++) pixels[i] = (uint16_t)i;
  round_trip(pixels, 256, 256, "every RGB565 value in order");
  for (unsigned i = 0; i < 65536; i++) {
    const unsigned j = rnd() % 65536;
    const uint16_t t = pixels[i];
    pixels[i] = pixels[j];
    pixels[j] = t;
  }
  round_trip(pixels, 256, 256, "every RGB565 value shuffled");
}

static void test_random_and_runs(void) {
  static uint16_t pixels[97 * 61];
  for (int rep = 0; rep < 200; rep++) {
    const int32_t w = 1 + (int32_t)(rnd() % 97), h = 1 + (int32_t)(rnd() % 61);
    /* A few colours, small steps and long runs, so every chunk kind occurs. */
    uint16_t colour = (uint16_t)rnd();
    for (int32_t i = 0; i < w * h; i++) {
      const uint32_t r = rnd() % 16;
      if (r < 3) colour = (uint16_t)rnd();
      else if (r < 6) colour = (uint16_t)(colour + (rnd() % 3) - 1);
      else if (r < 8) colour = (uint16_t)(colour + ((rnd() % 5) << 5));
      pixels[i] = colour;
    }
    round_trip(pixels, w, h, "a random image");
  }
  for (int32_t n = 1; n < 200; n++) {
    for (int32_t i = 0; i < n; i++) pixels[i] = (uint16_t)(i < n / 2 ? 0x0000 : 0xFFFF);
    round_trip(pixels, n, 1, "a run at the end of the image");
  }
  const uint16_t one = 0x1234;
  round_trip(&one, 1, 1, "a one-pixel image");
  /* Black after another colour: the index's initial (0, 0, 0, 0) must not be
   * taken for opaque black. */
  const uint16_t black_after[3] = {0x1234, 0x0000, 0x0000};
  round_trip(black_after, 3, 1, "black before the index holds it");
}

static void test_arguments(void) {
  uint16_t pixels[4] = {0};
  uint8_t out[64];
  if (mosaico_qr_encode_qoi(pixels, 2, 2, 4, out, MOSAICO_QR_QOI_MAX_SIZE(2, 2) - 1))
    fail("a short buffer is accepted");
  if (mosaico_qr_encode_qoi(pixels, 2, 2, 3, out, sizeof out)) fail("an odd stride is accepted");
  if (mosaico_qr_encode_qoi(pixels, 0, 2, 4, out, sizeof out)) fail("a zero width is accepted");
  if (mosaico_qr_encode_qoi(NULL, 2, 2, 4, out, sizeof out)) fail("no pixels are accepted");
}

int main(void) {
  test_qr_images();
  test_all_values();
  test_random_and_runs();
  test_arguments();
  if (s_failures) {
    fprintf(stderr, "qr_qoi: %d failures\n", s_failures);
    return 1;
  }
  printf("qr_qoi: OK\n");
  return 0;
}
