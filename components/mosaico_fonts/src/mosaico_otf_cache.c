/* SPDX-License-Identifier: Apache-2.0 */
#include "mosaico_otf_cache.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif

#if defined(MOSAICO_OTF_CACHE_HAS_FREETYPE) && MOSAICO_OTF_CACHE_HAS_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include FT_SIZES_H

typedef struct {
    uint32_t key;   /* ((sz_slot + 1) << 24) | (cp & 0x1FFFFFu); 0 = empty */
    uint32_t stamp;
    uint8_t w;
    uint8_t h;
    int8_t bx;
    int8_t top;
    uint8_t adv;
    uint8_t pad[3];
} otf_slot_t;

struct mosaico_otf_cache {
    mosaico_otf_alloc_t allocator;
    uint16_t sets;
    uint8_t ways;
    uint8_t max_px;
    uint16_t miss_slots;
    uint32_t total_slots;
    size_t cell_bytes;

    bool attached;
    const void *data;
    size_t len;

    struct FT_MemoryRec_ ft_mem;
    FT_Library lib;
    FT_Face face;
    FT_Size sizes[MOSAICO_OTF_CACHE_MAX_SIZES];
    uint16_t size_px[MOSAICO_OTF_CACHE_MAX_SIZES];
    uint32_t size_stamp[MOSAICO_OTF_CACHE_MAX_SIZES];
    int active_sz;

    otf_slot_t *entries;
    uint8_t *pixels;
    uint32_t *miss;
    uint32_t clock;
};

static bool is_pow2_u32(uint32_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

static void *default_alloc(size_t bytes, void *ctx)
{
    (void)ctx;
    if (bytes == 0u) bytes = 1u;
#if defined(ESP_PLATFORM)
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    return p;
#else
    return malloc(bytes);
#endif
}

static void *default_realloc(void *ptr, size_t bytes, void *ctx)
{
    (void)ctx;
    if (bytes == 0u) {
#if defined(ESP_PLATFORM)
        heap_caps_free(ptr);
#else
        free(ptr);
#endif
        return NULL;
    }
#if defined(ESP_PLATFORM)
    void *p = heap_caps_realloc(ptr, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_realloc(ptr, bytes, MALLOC_CAP_8BIT);
    return p;
#else
    return realloc(ptr, bytes);
#endif
}

static void default_free(void *ptr, void *ctx)
{
    (void)ctx;
#if defined(ESP_PLATFORM)
    heap_caps_free(ptr);
#else
    free(ptr);
#endif
}

static void *cache_alloc(const mosaico_otf_alloc_t *a, size_t bytes)
{
    return a->alloc(bytes, a->user_ctx);
}

static void *cache_realloc(const mosaico_otf_alloc_t *a, void *ptr, size_t bytes)
{
    return a->realloc(ptr, bytes, a->user_ctx);
}

static void cache_free(const mosaico_otf_alloc_t *a, void *ptr)
{
    if (ptr) a->free(ptr, a->user_ctx);
}

static void *ft_mem_alloc(FT_Memory mem, long size)
{
    const mosaico_otf_alloc_t *a = (const mosaico_otf_alloc_t *)mem->user;
    return cache_alloc(a, size > 0 ? (size_t)size : 1u);
}

static void ft_mem_free(FT_Memory mem, void *block)
{
    const mosaico_otf_alloc_t *a = (const mosaico_otf_alloc_t *)mem->user;
    cache_free(a, block);
}

static void *ft_mem_realloc(FT_Memory mem, long cur_size, long new_size, void *block)
{
    (void)cur_size;
    const mosaico_otf_alloc_t *a = (const mosaico_otf_alloc_t *)mem->user;
    if (new_size <= 0) {
        cache_free(a, block);
        return NULL;
    }
    return cache_realloc(a, block, (size_t)new_size);
}

static void release_face(mosaico_otf_cache_t *c)
{
    for (unsigned i = 0u; i < MOSAICO_OTF_CACHE_MAX_SIZES; ++i) {
        if (c->sizes[i]) {
            (void)FT_Done_Size(c->sizes[i]);
            c->sizes[i] = NULL;
        }
        c->size_px[i] = 0u;
        c->size_stamp[i] = 0u;
    }
    if (c->face) {
        (void)FT_Done_Face(c->face);
        c->face = NULL;
    }
    if (c->lib) {
        (void)FT_Done_Library(c->lib);
        c->lib = NULL;
    }
    c->attached = false;
    c->data = NULL;
    c->len = 0u;
    c->active_sz = -1;
}

static uint32_t next_clock(mosaico_otf_cache_t *c)
{
    if (++c->clock == 0u) {
        for (uint32_t i = 0u; i < c->total_slots; ++i) {
            if (c->entries && c->entries[i].key != 0u) {
                c->entries[i].stamp = 1u;
            }
        }
        for (unsigned i = 0u; i < MOSAICO_OTF_CACHE_MAX_SIZES; ++i) {
            if (c->size_px[i] != 0u) c->size_stamp[i] = 1u;
        }
        c->clock = 2u;
    }
    return c->clock;
}

static bool ensure_tables(mosaico_otf_cache_t *c)
{
    if (c->entries && c->pixels && c->miss) return true;
    const size_t ebytes = (size_t)c->total_slots * sizeof(otf_slot_t);
    const size_t pbytes = (size_t)c->total_slots * c->cell_bytes;
    const size_t mbytes = (size_t)c->miss_slots * sizeof(uint32_t);
    if (!c->entries) c->entries = (otf_slot_t *)cache_alloc(&c->allocator, ebytes);
    if (!c->pixels) c->pixels = (uint8_t *)cache_alloc(&c->allocator, pbytes);
    if (!c->miss) c->miss = (uint32_t *)cache_alloc(&c->allocator, mbytes);
    if (!c->entries || !c->pixels || !c->miss) return false;
    memset(c->entries, 0, ebytes);
    memset(c->miss, 0, mbytes);
    c->clock = 1u;
    return true;
}

static int select_size_slot(mosaico_otf_cache_t *c, uint16_t px_size)
{
    if (!c->face || px_size == 0u || px_size > 255u) return -1;
    int free_slot = -1;
    int lru_slot = 0;
    uint32_t best_stamp = UINT32_MAX;

    for (int i = 0; i < (int)MOSAICO_OTF_CACHE_MAX_SIZES; ++i) {
        if (c->size_px[i] == px_size && c->sizes[i] != NULL) {
            if (c->active_sz != i) {
                if (FT_Activate_Size(c->sizes[i]) != 0) return -1;
                c->active_sz = i;
            }
            c->size_stamp[i] = next_clock(c);
            return i;
        }
        if (c->size_px[i] == 0u && free_slot < 0) {
            free_slot = i;
        } else if (c->size_stamp[i] < best_stamp) {
            best_stamp = c->size_stamp[i];
            lru_slot = i;
        }
    }

    int slot = (free_slot >= 0) ? free_slot : lru_slot;
    if (free_slot < 0) {
        /* Evict an active FT_Size slot and invalidate cached glyphs bound to it. */
        if (c->sizes[slot]) {
            (void)FT_Done_Size(c->sizes[slot]);
            c->sizes[slot] = NULL;
        }
        c->size_px[slot] = 0u;
        if (c->active_sz == slot) c->active_sz = -1;
        if (c->entries) {
            const uint32_t tag = (uint32_t)(slot + 1) << 24;
            for (uint32_t i = 0u; i < c->total_slots; ++i) {
                if ((c->entries[i].key & 0xFF000000u) == tag) {
                    c->entries[i].key = 0u;
                }
            }
        }
    }

    if (FT_New_Size(c->face, &c->sizes[slot]) != 0) return -1;
    if (FT_Activate_Size(c->sizes[slot]) != 0 ||
        FT_Set_Pixel_Sizes(c->face, 0u, (FT_UInt)px_size) != 0) {
        (void)FT_Done_Size(c->sizes[slot]);
        c->sizes[slot] = NULL;
        c->active_sz = -1;
        return -1;
    }
    c->size_px[slot] = px_size;
    c->size_stamp[slot] = next_clock(c);
    c->active_sz = slot;
    return slot;
}

mosaico_otf_cache_t *mosaico_otf_cache_create(const mosaico_otf_cache_config_t *cfg)
{
    mosaico_otf_alloc_t a = {
        .alloc = default_alloc,
        .realloc = default_realloc,
        .free = default_free,
        .user_ctx = NULL,
    };
    uint16_t sets = MOSAICO_OTF_CACHE_DEFAULT_SETS;
    uint8_t ways = MOSAICO_OTF_CACHE_DEFAULT_WAYS;
    uint8_t max_px = MOSAICO_OTF_CACHE_DEFAULT_MAX_PX;
    uint16_t miss_slots = MOSAICO_OTF_CACHE_DEFAULT_MISS_SLOTS;

    if (cfg != NULL) {
        if (cfg->sets != 0u) sets = cfg->sets;
        if (cfg->ways != 0u) ways = cfg->ways;
        if (cfg->max_glyph_px != 0u) max_px = cfg->max_glyph_px;
        if (cfg->miss_slots != 0u) miss_slots = cfg->miss_slots;
        if (cfg->allocator.alloc || cfg->allocator.realloc || cfg->allocator.free) {
            if (!cfg->allocator.alloc || !cfg->allocator.realloc || !cfg->allocator.free) {
                return NULL;
            }
            a = cfg->allocator;
        }
    }
    if (!is_pow2_u32(sets) || sets > 2048u || ways == 0u || ways > 8u ||
        max_px < 8u || !is_pow2_u32(miss_slots) || miss_slots > 2048u) {
        return NULL;
    }

    mosaico_otf_cache_t *c = (mosaico_otf_cache_t *)cache_alloc(&a, sizeof(*c));
    if (!c) return NULL;
    memset(c, 0, sizeof(*c));
    c->allocator = a;
    c->sets = sets;
    c->ways = ways;
    c->max_px = max_px;
    c->miss_slots = miss_slots;
    c->total_slots = (uint32_t)sets * (uint32_t)ways;
    c->cell_bytes = (size_t)max_px * (size_t)max_px;
    c->active_sz = -1;
    c->clock = 1u;
    return c;
}

void mosaico_otf_cache_destroy(mosaico_otf_cache_t *cache)
{
    if (!cache) return;
    mosaico_otf_alloc_t a = cache->allocator;
    release_face(cache);
    cache_free(&a, cache->entries);
    cache_free(&a, cache->pixels);
    cache_free(&a, cache->miss);
    cache_free(&a, cache);
}

void mosaico_otf_cache_flush(mosaico_otf_cache_t *cache)
{
    if (!cache) return;
    if (cache->entries) {
        memset(cache->entries, 0, (size_t)cache->total_slots * sizeof(otf_slot_t));
    }
    if (cache->miss) {
        memset(cache->miss, 0, (size_t)cache->miss_slots * sizeof(uint32_t));
    }
    cache->clock = 1u;
}

bool mosaico_otf_cache_attach(mosaico_otf_cache_t *cache, const void *data, size_t len)
{
    if (!cache) return false;
    if (!data) {
        release_face(cache);
        mosaico_otf_cache_flush(cache);
        return true;
    }
    if (len < 12u || len > (size_t)LONG_MAX) return false;
    const uint8_t *b = (const uint8_t *)data;
    bool sfnt = (memcmp(b, "OTTO", 4) == 0) ||
                (b[0] == 0u && b[1] == 1u && b[2] == 0u && b[3] == 0u) ||
                (memcmp(b, "true", 4) == 0);
#ifndef ESP_PLATFORM
    if (!sfnt && memcmp(b, "ttcf", 4) == 0) sfnt = true;
#endif
    if (!sfnt) return false;
    if (cache->attached && cache->data == data && cache->len == len) return true;

    release_face(cache);
    mosaico_otf_cache_flush(cache);

    cache->ft_mem.user = &cache->allocator;
    cache->ft_mem.alloc = ft_mem_alloc;
    cache->ft_mem.free = ft_mem_free;
    cache->ft_mem.realloc = ft_mem_realloc;
    if (FT_New_Library(&cache->ft_mem, &cache->lib) != 0) {
        release_face(cache);
        return false;
    }
    FT_Add_Default_Modules(cache->lib);
    if (FT_New_Memory_Face(cache->lib, (const FT_Byte *)data, (FT_Long)len, 0, &cache->face) != 0) {
        release_face(cache);
        return false;
    }
    (void)FT_Select_Charmap(cache->face, FT_ENCODING_UNICODE);
    cache->data = data;
    cache->len = len;
    cache->active_sz = -1;
    cache->attached = true;
    return true;
}

bool mosaico_otf_cache_is_attached(const mosaico_otf_cache_t *cache)
{
    return cache != NULL && cache->attached && cache->face != NULL;
}

bool mosaico_otf_cache_lookup(mosaico_otf_cache_t *cache, uint16_t px_size,
                              uint32_t codepoint, mosaico_otf_glyph_t *out)
{
    if (!cache || !out || !cache->attached || !cache->face ||
        codepoint == 0u || codepoint > 0x10FFFFu || px_size == 0u || px_size > 255u) {
        return false;
    }
    if (!ensure_tables(cache)) return false;

    const uint32_t mslot = (codepoint ^ (codepoint >> 7) ^ (codepoint >> 14)) &
                           (uint32_t)(cache->miss_slots - 1u);
    if (cache->miss[mslot] == codepoint) return false;

    const int sz_slot = select_size_slot(cache, px_size);
    if (sz_slot < 0) return false;

    const uint32_t key = ((uint32_t)(sz_slot + 1) << 24) | codepoint;
    const uint32_t set = ((key * 2654435761u) >> 20) & (uint32_t)(cache->sets - 1u);
    const uint32_t base = set * (uint32_t)cache->ways;

    uint32_t victim = base;
    uint32_t best_stamp = UINT32_MAX;
    for (uint32_t w = 0u; w < (uint32_t)cache->ways; ++w) {
        otf_slot_t *e = &cache->entries[base + w];
        if (e->key == key) {
            e->stamp = next_clock(cache);
            out->pixels = (e->w > 0u && e->h > 0u)
                ? (cache->pixels + (size_t)(base + w) * cache->cell_bytes)
                : NULL;
            out->stride = cache->max_px;
            out->w = e->w;
            out->h = e->h;
            out->bearing_x = e->bx;
            out->bearing_y = e->top;
            out->advance = e->adv;
            return true;
        }
        if (e->key == 0u) {
            victim = base + w;
            best_stamp = 0u;
        } else if (best_stamp != 0u && e->stamp < best_stamp) {
            victim = base + w;
            best_stamp = e->stamp;
        }
    }

    const FT_UInt gid = FT_Get_Char_Index(cache->face, (FT_ULong)codepoint);
    if (gid == 0u) {
        cache->miss[mslot] = codepoint;
        return false;
    }
    if (FT_Load_Glyph(cache->face, gid,
                      FT_LOAD_RENDER | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) {
        return false;
    }
    const FT_GlyphSlot gs = cache->face->glyph;
    if (!gs || gs->bitmap.pixel_mode != FT_PIXEL_MODE_GRAY) return false;

    const uint32_t bw = gs->bitmap.width;
    const uint32_t bh = gs->bitmap.rows;
    const uint32_t cw = (bw > cache->max_px) ? (uint32_t)cache->max_px : bw;
    const uint32_t ch = (bh > cache->max_px) ? (uint32_t)cache->max_px : bh;
    const uint32_t sx0 = (bw - cw) >> 1;
    const uint32_t sy0 = (bh - ch) >> 1;

    uint8_t *dst = cache->pixels + (size_t)victim * cache->cell_bytes;
    if (cw > 0u && ch > 0u && gs->bitmap.buffer != NULL) {
        const int pitch = gs->bitmap.pitch;
        for (uint32_t r = 0u; r < ch; ++r) {
            const uint32_t sr = sy0 + r;
            const uint8_t *srow = (pitch >= 0)
                ? (gs->bitmap.buffer + (size_t)sr * (size_t)pitch + sx0)
                : (gs->bitmap.buffer + (size_t)(bh - 1u - sr) * (size_t)(-pitch) + sx0);
            memcpy(dst + (size_t)r * (size_t)cache->max_px, srow, cw);
        }
    }

    int adv = (int)((gs->advance.x + 32) >> 6);
    if (adv < 1) adv = 1;
    if (adv > 255) adv = 255;
    int bx = gs->bitmap_left + (int)sx0;
    int top = gs->bitmap_top - (int)sy0;
    if (bx < -128) bx = -128;
    if (bx > 127) bx = 127;
    if (top < -128) top = -128;
    if (top > 127) top = 127;

    otf_slot_t *ve = &cache->entries[victim];
    ve->key = key;
    ve->stamp = next_clock(cache);
    ve->w = (uint8_t)cw;
    ve->h = (uint8_t)ch;
    ve->bx = (int8_t)bx;
    ve->top = (int8_t)top;
    ve->adv = (uint8_t)adv;

    out->pixels = (cw > 0u && ch > 0u) ? dst : NULL;
    out->stride = cache->max_px;
    out->w = ve->w;
    out->h = ve->h;
    out->bearing_x = ve->bx;
    out->bearing_y = ve->top;
    out->advance = ve->adv;
    return true;
}

#else /* !MOSAICO_OTF_CACHE_HAS_FREETYPE */

mosaico_otf_cache_t *mosaico_otf_cache_create(const mosaico_otf_cache_config_t *cfg)
{
    (void)cfg;
    return NULL;
}

void mosaico_otf_cache_destroy(mosaico_otf_cache_t *cache)
{
    (void)cache;
}

bool mosaico_otf_cache_attach(mosaico_otf_cache_t *cache, const void *data, size_t len)
{
    (void)cache;
    (void)data;
    (void)len;
    return false;
}

bool mosaico_otf_cache_is_attached(const mosaico_otf_cache_t *cache)
{
    (void)cache;
    return false;
}

bool mosaico_otf_cache_lookup(mosaico_otf_cache_t *cache, uint16_t px_size,
                              uint32_t codepoint, mosaico_otf_glyph_t *out)
{
    (void)cache;
    (void)px_size;
    (void)codepoint;
    (void)out;
    return false;
}

void mosaico_otf_cache_flush(mosaico_otf_cache_t *cache)
{
    (void)cache;
}

#endif
