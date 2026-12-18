/* SPDX-License-Identifier: Apache-2.0 */
/**
 * Baseline JFIF RGB565 JPEG codec:
 * - Zero-allocation YCbCr 4:2:0 encoder (single-precision AAN 8x8 FDCT)
 * - Cross-platform Baseline SOF0 JPEG -> RGB565 decoder (ESP32-S31 Silicon
 *   Mask ROM tjpgd with 4 KiB PSRAM work pool on firmware; zero-dependency
 *   pure-C11 decoder on host)
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Encode an RGB565 pixel buffer into a standard baseline YCbCr 4:2:0 JFIF JPEG.
 * Performs zero heap allocation and uses single-precision AAN 8x8 FDCT.
 *
 * @param rgb565   Source RGB565 pixel buffer (`w * h` pixels).
 * @param w        Image width in pixels (1..1024).
 * @param h        Image height in pixels (1..1024).
 * @param mirror_x Horizontally mirror pixels during encoding (selfie mode).
 * @param quality  JPEG quality factor 1..100 (72 recommended for VLM upload).
 * @param out_buf  Caller-provided destination buffer (recommend PSRAM on ESP32).
 * @param out_cap  Capacity of `out_buf` in bytes (minimum 1024).
 * @return Encoded JPEG byte length on success, or 0 on invalid arg / overflow.
 */
size_t mosaico_jpeg_encode_rgb565(const uint16_t *rgb565, int w, int h,
                                  bool mirror_x, int quality,
                                  uint8_t *out_buf, size_t out_cap);

/**
 * Inspect a baseline JPEG header (SOF0) without allocating or decompressing.
 *
 * @param jpg_data Pointer to JPEG bytes starting with SOI (0xFF 0xD8).
 * @param jpg_len  Length in bytes.
 * @param out_w    Optional decoded width in pixels.
 * @param out_h    Optional decoded height in pixels.
 * @return true if a valid 8-bit Baseline DCT (SOF0) header with nonzero dims was found.
 */
bool mosaico_jpeg_get_info(const uint8_t *jpg_data, size_t jpg_len,
                           int *out_w, int *out_h);

/**
 * Decode a Baseline DCT (SOF0) JPEG (grayscale or YCbCr 4:4:4 / 4:2:2 / 4:2:0 /
 * 4:4:0) directly into a caller-provided RGB565 pixel buffer.
 *
 * On ESP32-S31 (`ESP_PLATFORM`), runs Silicon Mask ROM `tjpgd` with a 4 KiB
 * PSRAM work pool (0 B internal SRAM). On host platforms, uses a self-contained
 * pure-C11 decoder with zero external library dependencies.
 *
 * @param jpg_data       Input JPEG byte stream.
 * @param jpg_len        Input byte length.
 * @param dst_rgb565     Destination RGB565 buffer (at least `w * h` pixels).
 * @param dst_cap_pixels Capacity of `dst_rgb565` in pixels.
 * @param out_w          Optional decoded image width.
 * @param out_h          Optional decoded image height.
 * @return true on successful decode, false on invalid/unsupported/truncated input.
 */
bool mosaico_jpeg_decode_rgb565(const uint8_t *jpg_data, size_t jpg_len,
                                uint16_t *dst_rgb565, size_t dst_cap_pixels,
                                int *out_w, int *out_h);

#ifdef __cplusplus
}
#endif
