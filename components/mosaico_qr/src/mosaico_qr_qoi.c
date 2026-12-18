/* A lossless QOI encoder for the runtime QR images (mosaico_qr.h). It follows
 * the QOI specification (qoiformat.org, version 1.0): a 14-byte header, the
 * chunks QOI_OP_RGB, QOI_OP_INDEX, QOI_OP_DIFF, QOI_OP_LUMA and QOI_OP_RUN,
 * and the 8-byte end marker. The image is opaque, so QOI_OP_RGBA is never
 * needed; every pixel's alpha is 255, as the specification's decoder assumes
 * for a 3-channel image. Written for this project; sim/test_qr_qoi.c decodes
 * what it writes with an independent decoder. */
#include "mosaico_qr.h"

#include <string.h>

enum {
  QOI_OP_INDEX = 0x00, QOI_OP_DIFF = 0x40, QOI_OP_LUMA = 0x80, QOI_OP_RUN = 0xC0,
  QOI_OP_RGB = 0xFE, QOI_HEADER = 14, QOI_RUN_MAX = 62,
};

typedef struct {
  uint8_t r, g, b;
} rgb_t;

/* An RGB565 value as the RGB888 value whose truncation gives it back: each
 * channel bit-replicated. */
static rgb_t expand(uint16_t v) {
  const uint8_t r = (uint8_t)(v >> 11), g = (uint8_t)((v >> 5) & 63u), b = (uint8_t)(v & 31u);
  return (rgb_t){(uint8_t)((r << 3) | (r >> 2)), (uint8_t)((g << 2) | (g >> 4)),
                 (uint8_t)((b << 3) | (b >> 2))};
}

static void put32(uint8_t *out, uint32_t v) {
  out[0] = (uint8_t)(v >> 24);
  out[1] = (uint8_t)(v >> 16);
  out[2] = (uint8_t)(v >> 8);
  out[3] = (uint8_t)v;
}

size_t mosaico_qr_encode_qoi(const void *pixels, int32_t width, int32_t height, int32_t pixel_stride,
                             uint8_t *out, size_t capacity) {
  if (!pixels || !out || width <= 0 || height <= 0 || pixel_stride < 2 * width ||
      (pixel_stride & 1) || ((uintptr_t)pixels & 1u) ||
      capacity < MOSAICO_QR_QOI_MAX_SIZE(width, height))
    return 0;
  memcpy(out, "qoif", 4);
  put32(out + 4, (uint32_t)width);
  put32(out + 8, (uint32_t)height);
  out[12] = 3;   /* RGB */
  out[13] = 0;   /* sRGB with linear alpha */
  size_t n = QOI_HEADER;
  /* The index starts as 64 pixels (0, 0, 0, 0): transparent, so no pixel of
   * this opaque image is in it until the image puts it there. */
  rgb_t index[64];
  bool indexed[64] = {false};
  /* The specification's starting pixel: r = g = b = 0, a = 255. */
  rgb_t prev = {0, 0, 0};
  unsigned run = 0;
  for (int32_t y = 0; y < height; y++) {
    const uint16_t *row = (const uint16_t *)((const uint8_t *)pixels + (size_t)pixel_stride * (size_t)y);
    for (int32_t x = 0; x < width; x++) {
      const rgb_t px = expand(row[x]);
      const bool last = y == height - 1 && x == width - 1;
      if (px.r == prev.r && px.g == prev.g && px.b == prev.b) {
        run++;
        if (run == QOI_RUN_MAX || last) {
          out[n++] = (uint8_t)(QOI_OP_RUN | (run - 1));
          run = 0;
        }
        continue;
      }
      if (run) {
        out[n++] = (uint8_t)(QOI_OP_RUN | (run - 1));
        run = 0;
      }
      const unsigned slot = (px.r * 3u + px.g * 5u + px.b * 7u + 255u * 11u) % 64u;
      if (indexed[slot] && index[slot].r == px.r && index[slot].g == px.g && index[slot].b == px.b) {
        out[n++] = (uint8_t)(QOI_OP_INDEX | slot);
      } else {
        index[slot] = px;
        indexed[slot] = true;
        const int dr = (int8_t)(uint8_t)(px.r - prev.r);
        const int dg = (int8_t)(uint8_t)(px.g - prev.g);
        const int db = (int8_t)(uint8_t)(px.b - prev.b);
        const int dr_dg = dr - dg, db_dg = db - dg;
        if (dr >= -2 && dr <= 1 && dg >= -2 && dg <= 1 && db >= -2 && db <= 1) {
          out[n++] = (uint8_t)(QOI_OP_DIFF | ((dr + 2) << 4) | ((dg + 2) << 2) | (db + 2));
        } else if (dg >= -32 && dg <= 31 && dr_dg >= -8 && dr_dg <= 7 && db_dg >= -8 && db_dg <= 7) {
          out[n++] = (uint8_t)(QOI_OP_LUMA | (dg + 32));
          out[n++] = (uint8_t)(((dr_dg + 8) << 4) | (db_dg + 8));
        } else {
          out[n++] = QOI_OP_RGB;
          out[n++] = px.r;
          out[n++] = px.g;
          out[n++] = px.b;
        }
      }
      prev = px;
    }
  }
  static const uint8_t end[8] = {0, 0, 0, 0, 0, 0, 0, 1};
  memcpy(out + n, end, sizeof end);
  return n + sizeof end;
}
