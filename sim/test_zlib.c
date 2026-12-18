// SPDX-License-Identifier: Apache-2.0
#include "mosaico_zlib.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <zlib.h>

int main(void)
{
    /* PSRAM-first allocator contract */
    assert(mosaico_psram_malloc(0u) == NULL);
    assert(mosaico_psram_calloc(0u, 16u) == NULL);
    assert(mosaico_psram_calloc(SIZE_MAX, 2u) == NULL);
    uint8_t *p = (uint8_t *)mosaico_psram_calloc(16u, 4u);
    assert(p != NULL);
    for (int i = 0; i < 64; ++i) assert(p[i] == 0u);
    p[0] = 0x5Au;
    p = (uint8_t *)mosaico_psram_realloc(p, 128u);
    assert(p != NULL && p[0] == 0x5Au);
    assert(mosaico_psram_realloc(p, 0u) == NULL);
    mosaico_psram_free(NULL);

    /* Cache-line aligned PSRAM allocator contract */
    assert(mosaico_psram_aligned_alloc(64u, 0u) == NULL);
    assert(mosaico_psram_aligned_alloc(3u, 64u) == NULL); /* non-power-of-two rejected */
    void *al = mosaico_psram_aligned_alloc(64u, 100u);
    assert(al != NULL && (((uintptr_t)al & 63u) == 0u));
    memset(al, 0xA5, 100u);
    mosaico_psram_free(al);

    /* Compress a non-trivial payload and verify inflate + Adler-32 gates */
    uint8_t raw[2048];
    for (size_t i = 0; i < sizeof(raw); ++i) {
        raw[i] = (uint8_t)((i * 37u + (i >> 4)) & 0xFFu);
    }
    uLong init = adler32(0L, Z_NULL, 0);
    uint32_t good_adler = (uint32_t)adler32(init, raw, (uInt)sizeof(raw));

    uint8_t comp[2560];
    uLongf comp_len = (uLongf)sizeof(comp);
    assert(compress2(comp, &comp_len, raw, (uLong)sizeof(raw), Z_BEST_COMPRESSION) == Z_OK);

    /* Round-trip with and without Adler-32 verification */
    uint8_t out[sizeof(raw)];
    memset(out, 0, sizeof(out));
    assert(mosaico_zlib_inflate(comp, (size_t)comp_len, out, sizeof(out), good_adler));
    assert(memcmp(out, raw, sizeof(raw)) == 0);

    memset(out, 0, sizeof(out));
    assert(mosaico_zlib_inflate(comp, (size_t)comp_len, out, sizeof(out), 0u));
    assert(memcmp(out, raw, sizeof(raw)) == 0);

    uint8_t *alloc_out = mosaico_zlib_inflate_alloc(comp, (size_t)comp_len, sizeof(raw), good_adler);
    assert(alloc_out != NULL && memcmp(alloc_out, raw, sizeof(raw)) == 0);
    mosaico_psram_free(alloc_out);

    /* Reject bad Adler-32, wrong output size, truncated input, and corrupted stream */
    assert(!mosaico_zlib_inflate(comp, (size_t)comp_len, out, sizeof(out), good_adler ^ 1u));
    assert(mosaico_zlib_inflate_alloc(comp, (size_t)comp_len, sizeof(raw), good_adler ^ 1u) == NULL);
    assert(!mosaico_zlib_inflate(comp, (size_t)comp_len, out, sizeof(out) - 1u, good_adler));
    assert(!mosaico_zlib_inflate(comp, (size_t)comp_len - 4u, out, sizeof(out), good_adler));
    comp[comp_len / 2u] ^= 0xFFu;
    assert(!mosaico_zlib_inflate(comp, (size_t)comp_len, out, sizeof(out), good_adler));

    /* Reject NULL / zero arguments */
    assert(!mosaico_zlib_inflate(NULL, 10u, out, sizeof(out), 0u));
    assert(!mosaico_zlib_inflate(comp, 0u, out, sizeof(out), 0u));
    assert(!mosaico_zlib_inflate(comp, (size_t)comp_len, NULL, sizeof(out), 0u));
    assert(!mosaico_zlib_inflate(comp, (size_t)comp_len, out, 0u, 0u));

    puts("mosaico_zlib_test: PASS");
    return 0;
}
