// SPDX-License-Identifier: Apache-2.0
#include "mosaico_zlib.h"

#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "miniz.h"

static const char *TAG = "mosaico_zlib";
#else
#include <zlib.h>
#endif

void *mosaico_psram_malloc(size_t bytes)
{
    if (bytes == 0u) return NULL;
#ifdef ESP_PLATFORM
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    return p;
#else
    return malloc(bytes);
#endif
}

void *mosaico_psram_aligned_alloc(size_t alignment, size_t bytes)
{
    if (bytes == 0u || alignment == 0u || (alignment & (alignment - 1u)) != 0u) return NULL;
    if (alignment < sizeof(void *)) alignment = sizeof(void *);
    if (bytes > SIZE_MAX - (alignment - 1u)) return NULL;
    size_t padded = (bytes + (alignment - 1u)) & ~(alignment - 1u);
#ifdef ESP_PLATFORM
    return heap_caps_aligned_alloc(alignment, padded, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return aligned_alloc(alignment, padded);
#endif
}

void *mosaico_psram_calloc(size_t nmemb, size_t size)
{
    if (nmemb == 0u || size == 0u) return NULL;
    if (nmemb > SIZE_MAX / size) return NULL;
    size_t total = nmemb * size;
    void *p = mosaico_psram_malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *mosaico_psram_realloc(void *ptr, size_t bytes)
{
    if (bytes == 0u) {
        mosaico_psram_free(ptr);
        return NULL;
    }
#ifdef ESP_PLATFORM
    void *p = heap_caps_realloc(ptr, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_realloc(ptr, bytes, MALLOC_CAP_8BIT);
    return p;
#else
    return realloc(ptr, bytes);
#endif
}

void mosaico_psram_free(void *ptr)
{
    if (!ptr) return;
#ifdef ESP_PLATFORM
    heap_caps_free(ptr);
#else
    free(ptr);
#endif
}

bool mosaico_zlib_inflate(const uint8_t *src, size_t src_len,
                          uint8_t *dst, size_t dst_len,
                          uint32_t expected_adler)
{
    if (!src || src_len == 0u || !dst || dst_len == 0u) return false;
#ifdef ESP_PLATFORM
    tinfl_decompressor *infl = (tinfl_decompressor *)mosaico_psram_malloc(sizeof(*infl));
    if (!infl) return false;
    memset(infl, 0, sizeof(*infl));
    tinfl_init(infl);
    size_t in_b = src_len;
    size_t out_b = dst_len;
    const tinfl_status st = tinfl_decompress(
        infl, src, &in_b, dst, dst, &out_b,
        TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF |
            TINFL_FLAG_COMPUTE_ADLER32);
    const uint32_t stream_adler = (uint32_t)tinfl_get_adler32(infl);
    mosaico_psram_free(infl);
    if (st != TINFL_STATUS_DONE || in_b != src_len || out_b != dst_len) {
        ESP_LOGW(TAG, "zlib inflate failed (st=%d in=%u/%u out=%u/%u)",
                 (int)st, (unsigned)in_b, (unsigned)src_len, (unsigned)out_b, (unsigned)dst_len);
        return false;
    }
    if (expected_adler != 0u) {
        const uint32_t calc = (uint32_t)mz_adler32(MZ_ADLER32_INIT, dst, dst_len);
        if (stream_adler != expected_adler || calc != expected_adler) {
            ESP_LOGW(TAG, "zlib adler mismatch (got=0x%08x/0x%08x exp=0x%08x)",
                     (unsigned)stream_adler, (unsigned)calc, (unsigned)expected_adler);
            return false;
        }
    }
    return true;
#else
    uLongf out_b = (uLongf)dst_len;
    if (uncompress(dst, &out_b, src, (uLong)src_len) != Z_OK || out_b != (uLongf)dst_len) {
        return false;
    }
    if (expected_adler != 0u) {
        uLong init = adler32(0L, Z_NULL, 0);
        if ((uint32_t)adler32(init, dst, (uInt)dst_len) != expected_adler) return false;
    }
    return true;
#endif
}

uint8_t *mosaico_zlib_inflate_alloc(const uint8_t *src, size_t src_len,
                                    size_t dst_len, uint32_t expected_adler)
{
    if (!src || src_len == 0u || dst_len == 0u) return NULL;
    uint8_t *dst = (uint8_t *)mosaico_psram_malloc(dst_len);
    if (!dst) return NULL;
    if (!mosaico_zlib_inflate(src, src_len, dst, dst_len, expected_adler)) {
        mosaico_psram_free(dst);
        return NULL;
    }
    return dst;
}
