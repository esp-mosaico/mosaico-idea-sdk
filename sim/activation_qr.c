/* The XiaoZhi activation page's QR code as the LVGL UI's page showed it
 * (its lv_qrcode, a 145 px canvas with a
 * quiet zone, 0x0A0C10 on white, inside a 5 px white border), made by
 * mosaico_qr, which qr_parity holds to the pixels of LVGL's lv_qrcode.
 *
 * Its payload, the console URL, never changes, so the GSP page shows it as a
 * precompiled image of the system scene (components/mosaico_core/ui/assets/
 * activation_qr.png). tools/gsp_activation_qr.py runs this tool to write that
 * image and, in the fast test gsp_activation_qr, to check it.
 *
 * Usage: mosaico_activation_qr <payload> <output.rgb565>
 * writes the 155 x 155 image as little-endian RGB565, row by row. */
#include <stdio.h>
#include <string.h>

#include "mosaico_qr.h"
#include "mosaico_spec.h"

enum {
  CANVAS = MOSAICO_SPEC_PROV_QR_CANVAS_PX,
  BORDER = MOSAICO_SPEC_PROV_QR_BORDER_PX,
  OUTER = MOSAICO_SPEC_PROV_QR_OUTER_PX,
};
_Static_assert(OUTER == CANVAS + 2 * BORDER, "the QR's border is on both sides");

#define QR_DARK 0x0A0C10u
#define QR_LIGHT 0xFFFFFFu

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s <payload> <output.rgb565>\n", argv[0]);
    return 2;
  }
  static uint8_t bits[CANVAS * MOSAICO_QR_MIN_STRIDE(CANVAS)];
  static uint16_t canvas[CANVAS * CANVAS];
  static uint16_t image[OUTER * OUTER];
  const size_t length = strlen(argv[1]);
  if (!mosaico_qr_render(argv[1], (uint32_t)length, CANVAS, true, bits,
                         MOSAICO_QR_MIN_STRIDE(CANVAS)) ||
      !mosaico_qr_to_rgb565(bits, MOSAICO_QR_MIN_STRIDE(CANVAS), CANVAS, QR_DARK, QR_LIGHT,
                            MOSAICO_QR_RGB565, canvas, 2 * CANVAS)) {
    fprintf(stderr, "activation_qr: the payload does not fit a %d px code\n", CANVAS);
    return 1;
  }
  /* The border is the light colour, as LVGL draws the object's white border. */
  const uint16_t light = (uint16_t)(((QR_LIGHT >> 8) & 0xF800u) | ((QR_LIGHT >> 5) & 0x07E0u) |
                                    ((QR_LIGHT >> 3) & 0x001Fu));
  for (int i = 0; i < OUTER * OUTER; i++) image[i] = light;
  for (int y = 0; y < CANVAS; y++)
    memcpy(&image[(y + BORDER) * OUTER + BORDER], &canvas[y * CANVAS], 2 * CANVAS);
  FILE *out = fopen(argv[2], "wb");
  if (!out) {
    perror(argv[2]);
    return 1;
  }
  for (int i = 0; i < OUTER * OUTER; i++) {
    const uint8_t pixel[2] = {(uint8_t)(image[i] & 0xFFu), (uint8_t)(image[i] >> 8)};
    fwrite(pixel, 1, 2, out);
  }
  return fclose(out) == 0 ? 0 : 1;
}
