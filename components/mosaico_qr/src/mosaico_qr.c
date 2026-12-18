/* lv_qrcode's module map (src/libs/qrcode/lv_qrcode.c) and the pixels LVGL
 * displays for it. See mosaico_qr.h for the licence. */
#include "mosaico_qr.h"

#include <stdlib.h>
#include <string.h>

#include "mosaico_qr_qrcodegen.h"

/* get_satisfied_size(): among the three smallest versions that fit, the one
 * whose size plus a two-module quiet zone divides `size` best. */
static int32_t get_satisfied_size(int32_t min_version, int32_t size, int32_t *scale) {
  if (min_version <= 0) return -1;

  int32_t offset = size;
  int32_t satisfied_version = min_version;
  if (scale) *scale = 0;

  for (int32_t version = min_version; version <= min_version + 2 && version <= MOSAICO_QRGEN_VERSION_MAX - 3;
       version++) {
    int32_t version_size = mosaico_qrgen_version2size(version + 1);
    int32_t tmp_offset = size % version_size;
    int32_t tmp_scale = size / version_size;

    if (tmp_offset < offset) {
      offset = tmp_offset;
      satisfied_version = version;
      if (scale) *scale = tmp_scale;
    }
  }
  return satisfied_version;
}

bool mosaico_qr_render(const void *data, uint32_t data_len, int32_t size, bool quiet_zone,
                       uint8_t *bits, int32_t stride) {
  if (!bits || size <= 0 || stride < MOSAICO_QR_MIN_STRIDE(size)) return false;
  /* lv_draw_buf_clear(): every pixel light. */
  memset(bits, 0, (size_t)stride * (size_t)size);
  if (!data && data_len) return false;

  if (data_len > MOSAICO_QRGEN_BUFFER_LEN_MAX) return false;

  int32_t qr_version = mosaico_qrgen_min_fit_version(MOSAICO_QRGEN_ECC_MEDIUM, data_len);
  int32_t quiet_zone_scale = 0;
  if (quiet_zone) qr_version = get_satisfied_size(qr_version, size, &quiet_zone_scale);
  if (qr_version <= 0 || (quiet_zone && quiet_zone_scale <= 0)) return false;

  const int32_t qr_size = mosaico_qrgen_version2size(qr_version);
  if (qr_size <= 0) return false;
  const int32_t scale = quiet_zone ? quiet_zone_scale : size / qr_size;

  uint8_t *qr0 = malloc(MOSAICO_QRGEN_BUFFER_LEN_FOR_VERSION(qr_version));
  uint8_t *data_tmp = malloc(MOSAICO_QRGEN_BUFFER_LEN_FOR_VERSION(qr_version));
  if (!qr0 || !data_tmp) {
    free(qr0);
    free(data_tmp);
    return false;
  }
  if (data_len) memcpy(data_tmp, data, data_len);

  bool ok = mosaico_qrgen_encode_binary(data_tmp, data_len, qr0, MOSAICO_QRGEN_ECC_MEDIUM, qr_version,
                                        qr_version, MOSAICO_QRGEN_MASK_AUTO, true);
  if (!ok) {
    free(qr0);
    free(data_tmp);
    return false;
  }

  int32_t obj_w = size;
  int scaled = qr_size * scale;
  int margin = (obj_w - scaled) / 2;
  uint8_t *buf_u8 = bits;

  /* Up to the first byte boundary the dark modules are set one by one
   * (lv_canvas_set_px); from there eight at a time, as bytes. */
  uint32_t row_byte_cnt = (uint32_t)stride;
  int y;
  for (y = margin; y < scaled + margin; y += scale) {
    uint8_t b = 0;
    uint8_t p = 0;
    bool aligned = false;
    int x;
    for (x = margin; x < scaled + margin; x++) {
      bool a = mosaico_qrgen_get_module(qr0, (x - margin) / scale, (y - margin) / scale);

      if (aligned == false && (x & 0x7) == 0) aligned = true;

      if (aligned == false) {
        if (a) buf_u8[row_byte_cnt * (uint32_t)y + (uint32_t)(x >> 3)] |= (uint8_t)(1 << (7 - (x & 0x7)));
      } else {
        if (!a) b |= (uint8_t)(1 << (7 - p));
        p++;
        if (p == 8) {
          uint32_t px = row_byte_cnt * (uint32_t)y + (uint32_t)(x >> 3);
          buf_u8[px] = (uint8_t)~b;
          b = 0;
          p = 0;
        }
      }
    }

    /* The last byte of the row: the rest of its bits light. */
    if (p) {
      b |= (uint8_t)((1 << (8 - p)) - 1);
      uint32_t px = row_byte_cnt * (uint32_t)y + (uint32_t)(x >> 3);
      buf_u8[px] = (uint8_t)~b;
    }

    /* The scaled rows repeat. */
    const uint8_t *row_ori = buf_u8 + row_byte_cnt * (uint32_t)y;
    for (int s = 1; s < scale; s++) {
      memcpy(buf_u8 + row_byte_cnt * (uint32_t)(y + s), row_ori, row_byte_cnt);
    }
  }

  free(qr0);
  free(data_tmp);
  return true;
}

/* lv_color_hex() as the palette entry lv_color_to_32(c, LV_OPA_COVER), blended
 * at full opacity into RGB565 (lv_color_24_16_mix() with mix 255): each
 * channel truncated. */
static uint16_t rgb565_of(uint32_t color) {
  const uint32_t red = (color >> 16) & 0xFFu;
  const uint32_t green = (color >> 8) & 0xFFu;
  const uint32_t blue = color & 0xFFu;
  return (uint16_t)(((red & 0xF8u) << 8) + ((green & 0xFCu) << 3) + ((blue & 0xF8u) >> 3));
}

bool mosaico_qr_to_rgb565(const uint8_t *bits, int32_t stride, int32_t size, uint32_t dark_color,
                          uint32_t light_color, mosaico_qr_format_t format, void *pixels,
                          int32_t pixel_stride) {
  if (!bits || !pixels || size <= 0 || stride < MOSAICO_QR_MIN_STRIDE(size)) return false;
  if (pixel_stride < 2 * size || (pixel_stride & 1) || ((uintptr_t)pixels & 1u)) return false;
  if (format != MOSAICO_QR_RGB565 && format != MOSAICO_QR_RGB565_SWAPPED) return false;

  /* Palette index 1 is dark, 0 light (lv_qrcode_update()). */
  uint16_t dark = rgb565_of(dark_color);
  uint16_t light = rgb565_of(light_color);
  if (format == MOSAICO_QR_RGB565_SWAPPED) {
    /* lv_color_swap_16() */
    dark = (uint16_t)((dark >> 8) | (dark << 8));
    light = (uint16_t)((light >> 8) | (light << 8));
  }

  for (int32_t y = 0; y < size; y++) {
    const uint8_t *in = bits + (size_t)stride * (size_t)y;
    uint16_t *out = (uint16_t *)((uint8_t *)pixels + (size_t)pixel_stride * (size_t)y);
    for (int32_t x = 0; x < size; x++) {
      out[x] = ((in[x >> 3] >> (7 - (x & 7))) & 1) ? dark : light;
    }
  }
  return true;
}
