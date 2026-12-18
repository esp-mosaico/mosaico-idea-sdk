/* The runtime QR codes as LVGL 9.5's lv_qrcode shows them, in plain C
 * without LVGL.
 *
 * The GSP port draws the two runtime QR codes (the SoftAP Wi-Fi code and
 * the voice activation code) as runtime GSP images, and the parity rule
 * pins their pixels with the image digests in sim/test_qr.c.
 * mosaico_qr_render() is lv_qrcode_update(): the version it chooses, the
 * quiet zone, the scaling and the I1 module map it writes, with the
 * encoder LVGL bundles. mosaico_qr_to_rgb565() is what LVGL displays for
 * that map. sim/test_qr.c holds both to digests recorded when they were
 * proven identical to real LVGL.
 *
 * Derived from LVGL 9.5 (src/libs/qrcode/lv_qrcode.c, and the colour
 * conversion of src/misc/lv_color.c and
 * src/draw/sw/blend/lv_draw_sw_blend_to_rgb565*.c):
 *
 * MIT licence
 * Copyright (c) 2025 LVGL Kft
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 *
 * The QR encoder (src/mosaico_qr_qrcodegen.c) is Project Nayuki's QR Code
 * generator library as bundled in LVGL 9.5, under its own MIT notice. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The smallest row stride, in bytes, of a size x size module map. */
#define MOSAICO_QR_MIN_STRIDE(size) (((size) + 7) / 8)

/* The byte order of the displayed image's 16-bit pixels, as LVGL's colour
 * formats: RGB565 is a native uint16_t, RGB565_SWAPPED the same value with
 * its bytes swapped (high byte first; the panel's order). */
typedef enum {
  MOSAICO_QR_RGB565 = 0,
  MOSAICO_QR_RGB565_SWAPPED,
} mosaico_qr_format_t;

/* lv_qrcode_update() on a size x size lv_qrcode: the module map it writes
 * into its I1 canvas, one bit per pixel, most significant bit first, 1 for
 * a dark module, rows `stride` bytes apart (at least
 * MOSAICO_QR_MIN_STRIDE(size)). The code is byte mode with LVGL's error
 * correction (medium, boosted), centred, each module `scale` pixels wide;
 * with `quiet_zone`, LVGL picks among the three smallest versions that fit
 * the one leaving the least room around a two-module quiet zone. False
 * where LVGL returns LV_RESULT_INVALID (the payload does not fit, or the
 * size is too small); `bits` is then all light, as LVGL leaves its canvas.
 * Bits beyond `size` in a row's last byte are not part of the image. */
bool mosaico_qr_render(const void *data, uint32_t data_len, int32_t size, bool quiet_zone,
                       uint8_t *bits, int32_t stride);

/* The size x size image LVGL displays for a module map: lv_qrcode's palette
 * turns each pixel into the dark or the light colour, opaque, and LVGL
 * converts it to RGB565 by truncation. Colours are 0xRRGGBB, as
 * lv_color_hex(). `pixels` (2-byte aligned) holds the top-left pixel, rows
 * `pixel_stride` bytes apart (at least 2 * size, and even). False, writing
 * nothing, on invalid arguments. */
bool mosaico_qr_to_rgb565(const uint8_t *bits, int32_t stride, int32_t size, uint32_t dark_color,
                          uint32_t light_color, mosaico_qr_format_t format, void *pixels,
                          int32_t pixel_stride);

/* The largest QOI file mosaico_qr_encode_qoi() writes for a width x height
 * image: the header, four bytes per pixel at worst, the end marker. */
#define MOSAICO_QR_QOI_MAX_SIZE(width, height) \
  (14u + 4u * (size_t)(width) * (size_t)(height) + 8u)

/* Encode a width x height native RGB565 image (rows `pixel_stride` bytes
 * apart, as mosaico_qr_to_rgb565() writes with MOSAICO_QR_RGB565) losslessly
 * as an opaque 3-channel QOI file, the format GSP decodes at run time
 * (esp_gsp_set_image()). Each pixel is stored as the RGB888 value whose
 * truncation to RGB565 is the pixel itself (every channel bit-replicated), so
 * a decoder that truncates gives back exactly the pixels encoded. Returns the
 * file's size, or 0 on invalid arguments or a `capacity` below
 * MOSAICO_QR_QOI_MAX_SIZE(). */
size_t mosaico_qr_encode_qoi(const void *pixels, int32_t width, int32_t height, int32_t pixel_stride,
                             uint8_t *out, size_t capacity);

#ifdef __cplusplus
}
#endif
