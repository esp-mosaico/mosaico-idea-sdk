// SPDX-License-Identifier: Apache-2.0
/**
 * Cross-platform PSRAM-first allocation helpers and zero-internal-SRAM zlib
 * inflate (Silicon ROM miniz on ESP32-S31, standard zlib on host).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Allocate `bytes` preferring PSRAM on ESP32 (falls back to internal RAM). */
void *mosaico_psram_malloc(size_t bytes);

/**
 * Allocate `bytes` aligned to `alignment` (power of two) strictly in PSRAM on
 * ESP32 (returns NULL rather than spilling multi-MiB bundles into internal
 * SRAM), or aligned heap memory on host. Free with `mosaico_psram_free()`.
 */
void *mosaico_psram_aligned_alloc(size_t alignment, size_t bytes);

/** Allocate zero-initialized `nmemb * size` bytes preferring PSRAM on ESP32. */
void *mosaico_psram_calloc(size_t nmemb, size_t size);

/** Reallocate a buffer allocated by `mosaico_psram_*` (bytes==0 frees and returns NULL). */
void *mosaico_psram_realloc(void *ptr, size_t bytes);

/** Free a buffer allocated by `mosaico_psram_*` (NULL-safe). */
void mosaico_psram_free(void *ptr);

/**
 * Inflate a standard zlib-wrapped stream (`0x78 ...` header + Adler-32 trailer)
 * of exact expected output length `dst_len` into `dst`.
 *
 * When `expected_adler != 0`, verifies the inflated payload's Adler-32 checksum.
 * On ESP32, keeps the ~11 KiB `tinfl_decompressor` state strictly in PSRAM
 * (0 bytes of internal SRAM stack/heap).
 */
bool mosaico_zlib_inflate(const uint8_t *src, size_t src_len,
                          uint8_t *dst, size_t dst_len,
                          uint32_t expected_adler);

/**
 * Allocate `dst_len` bytes via `mosaico_psram_malloc()` and inflate `src` into
 * it. Returns NULL on allocation, decompression, or Adler-32 failure.
 */
uint8_t *mosaico_zlib_inflate_alloc(const uint8_t *src, size_t src_len,
                                    size_t dst_len, uint32_t expected_adler);

#ifdef __cplusplus
}
#endif
