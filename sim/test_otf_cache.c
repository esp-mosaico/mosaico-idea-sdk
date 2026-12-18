/* SPDX-License-Identifier: Apache-2.0 */
#include "mosaico_otf_cache.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int live_allocs;
    size_t total_allocs;
} alloc_stats_t;

static void *tracked_alloc(size_t bytes, void *ctx)
{
    alloc_stats_t *st = (alloc_stats_t *)ctx;
    void *p = malloc(bytes ? bytes : 1u);
    if (p) {
        st->live_allocs++;
        st->total_allocs++;
    }
    return p;
}

static void *tracked_realloc(void *ptr, size_t bytes, void *ctx)
{
    alloc_stats_t *st = (alloc_stats_t *)ctx;
    if (!ptr) return tracked_alloc(bytes, ctx);
    if (bytes == 0u) {
        free(ptr);
        st->live_allocs--;
        return NULL;
    }
    return realloc(ptr, bytes);
}

static void tracked_free(void *ptr, void *ctx)
{
    alloc_stats_t *st = (alloc_stats_t *)ctx;
    if (ptr) {
        free(ptr);
        st->live_allocs--;
    }
}

#if defined(MOSAICO_OTF_CACHE_HAS_FREETYPE) && MOSAICO_OTF_CACHE_HAS_FREETYPE
static uint8_t *load_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    assert(fseek(f, 0, SEEK_END) == 0);
    long sz = ftell(f);
    assert(sz > 1000);
    assert(fseek(f, 0, SEEK_SET) == 0);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

int main(void)
{
    alloc_stats_t stats = {0};
    mosaico_otf_cache_config_t bad = {.sets = 3u}; /* not power of 2 */
    assert(mosaico_otf_cache_create(&bad) == NULL);

    mosaico_otf_cache_config_t cfg = {
        .sets = 16u,
        .ways = 2u,
        .max_glyph_px = 36u,
        .miss_slots = 32u,
        .allocator = {
            .alloc = tracked_alloc,
            .realloc = tracked_realloc,
            .free = tracked_free,
            .user_ctx = &stats,
        },
    };
    mosaico_otf_cache_t *cache = mosaico_otf_cache_create(&cfg);
    assert(cache != NULL);
    assert(!mosaico_otf_cache_is_attached(cache));

    /* Reject invalid magic. */
    const uint8_t junk[16] = {'N', 'O', 'P', 'E'};
    assert(!mosaico_otf_cache_attach(cache, junk, sizeof(junk)));
    assert(!mosaico_otf_cache_is_attached(cache));

    /* Attach SDK bundled 6,653-codepoint conversation subset OTF. */
    size_t font_len = 0u;
    uint8_t *font_buf = load_file(MOSAICO_TEST_OTF_PATH, &font_len);
    assert(mosaico_otf_cache_attach(cache, font_buf, font_len));
    assert(mosaico_otf_cache_is_attached(cache));
    /* Idempotent re-attach with identical pointer+length. */
    assert(mosaico_otf_cache_attach(cache, font_buf, font_len));

    /* Render CJK glyphs across multiple pixel heights (18, 24, 30 px). */
    const uint32_t cjk[] = {0x4E2Du, 0x6587u, 0x5C0Fu, 0x667Au, 0x5929u, 0x6C14u};
    const uint16_t heights[] = {18u, 24u, 30u};
    for (size_t hi = 0u; hi < sizeof(heights) / sizeof(heights[0]); ++hi) {
        for (size_t ci = 0u; ci < sizeof(cjk) / sizeof(cjk[0]); ++ci) {
            mosaico_otf_glyph_t g1 = {0}, g2 = {0};
            assert(mosaico_otf_cache_lookup(cache, heights[hi], cjk[ci], &g1));
            assert(g1.w > 0u && g1.h > 0u && g1.pixels != NULL && g1.stride == 36u && g1.advance > 0u);
            /* Verify non-zero coverage pixels exist. */
            unsigned ink = 0u;
            for (unsigned y = 0u; y < g1.h; ++y) {
                for (unsigned x = 0u; x < g1.w; ++x) {
                    if (g1.pixels[y * g1.stride + x] != 0u) ++ink;
                }
            }
            assert(ink > 10u);

            /* Second lookup must hit cache with identical metrics. */
            assert(mosaico_otf_cache_lookup(cache, heights[hi], cjk[ci], &g2));
            assert(g2.w == g1.w && g2.h == g1.h && g2.advance == g1.advance);
            assert(g2.bearing_x == g1.bearing_x && g2.bearing_y == g1.bearing_y);
        }
    }

    /* Missing codepoint returns false and populates miss cache. */
    mosaico_otf_glyph_t missing = {0};
    assert(!mosaico_otf_cache_lookup(cache, 24u, 0x1F680u, &missing));
    assert(!mosaico_otf_cache_lookup(cache, 24u, 0x1F680u, &missing));

    /* Exercise FT_Size slot eviction (>8 distinct sizes). */
    for (uint16_t px = 14u; px <= 34u; px = (uint16_t)(px + 2u)) {
        mosaico_otf_glyph_t g = {0};
        assert(mosaico_otf_cache_lookup(cache, px, 0x4E2Du, &g));
        assert(g.w > 0u && g.advance > 0u);
    }

    /* Flush keeps font attached; detach clears attachment. */
    mosaico_otf_cache_flush(cache);
    assert(mosaico_otf_cache_is_attached(cache));
    mosaico_otf_glyph_t after_flush = {0};
    assert(mosaico_otf_cache_lookup(cache, 24u, 0x4E2Du, &after_flush));
    assert(after_flush.w > 0u);

    assert(mosaico_otf_cache_attach(cache, NULL, 0u));
    assert(!mosaico_otf_cache_is_attached(cache));
    assert(!mosaico_otf_cache_lookup(cache, 24u, 0x4E2Du, &after_flush));

    mosaico_otf_cache_destroy(cache);
    free(font_buf);
    assert(stats.total_allocs > 0u);
    assert(stats.live_allocs == 0);
    puts("[PASS] mosaico_otf_cache (multi-size CJK OTF, LRU + FT_Size eviction, miss cache, zero leaks)");
    return 0;
}
#else
int main(void)
{
    mosaico_otf_cache_t *cache = mosaico_otf_cache_create(NULL);
    assert(cache == NULL);
    assert(!mosaico_otf_cache_is_attached(NULL));
    mosaico_otf_glyph_t g = {0};
    assert(!mosaico_otf_cache_lookup(NULL, 24u, 'A', &g));
    mosaico_otf_cache_flush(NULL);
    mosaico_otf_cache_destroy(NULL);
    puts("[PASS] mosaico_otf_cache (stub contract without FreeType)");
    return 0;
}
#endif
