/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_OTF_CACHE_DEFAULT_SETS       128u
#define MOSAICO_OTF_CACHE_DEFAULT_WAYS       4u
#define MOSAICO_OTF_CACHE_DEFAULT_MAX_PX     36u
#define MOSAICO_OTF_CACHE_DEFAULT_MISS_SLOTS 128u
#define MOSAICO_OTF_CACHE_MAX_SIZES          8u

/**
 * Optional allocator override for `mosaico_otf_cache_t` and FreeType internal
 * memory. Leave callbacks NULL to use PSRAM (`MALLOC_CAP_SPIRAM`) on ESP-IDF
 * or standard `malloc`/`realloc`/`free` on host builds.
 */
typedef struct {
    void *(*alloc)(size_t bytes, void *user_ctx);
    void *(*realloc)(void *ptr, size_t bytes, void *user_ctx);
    void (*free)(void *ptr, void *user_ctx);
    void *user_ctx;
} mosaico_otf_alloc_t;

typedef struct {
    uint16_t sets;         /* Power of 2; 0 -> 128 (with ways=4 -> 512 slots). */
    uint8_t ways;          /* 1..8; 0 -> 4. */
    uint8_t max_glyph_px;  /* Max cached bitmap side in px; 0 -> 36. */
    uint16_t miss_slots;   /* Power of 2; 0 -> 128. */
    mosaico_otf_alloc_t allocator;
} mosaico_otf_cache_config_t;

typedef struct {
    const uint8_t *pixels; /* Borrowed A8 bitmap (row stride = `stride`), valid until next lookup/flush/detach. */
    uint16_t stride;
    uint8_t w;
    uint8_t h;
    int8_t bearing_x;      /* Horizontal offset from pen x to bitmap left. */
    int8_t bearing_y;      /* Distance from baseline to bitmap top (FreeType bitmap_top). */
    uint8_t advance;       /* Rounded horizontal advance in pixels (>= 1). */
} mosaico_otf_glyph_t;

typedef struct mosaico_otf_cache mosaico_otf_cache_t;

/**
 * Create a reusable FreeType OTF/TTF glyph rasterization cache.
 * All cache tables, pixel arenas, and FreeType scratch buffers are allocated
 * through `cfg->allocator` (PSRAM by default on ESP32 targets, zero internal SRAM).
 * Returns NULL if FreeType support was not compiled in or allocation fails.
 */
mosaico_otf_cache_t *mosaico_otf_cache_create(const mosaico_otf_cache_config_t *cfg);

/**
 * Destroy `cache` and release its FreeType library/face plus all buffers.
 */
void mosaico_otf_cache_destroy(mosaico_otf_cache_t *cache);

/**
 * Attach a borrowed SFNT/OTF/TTF (or host TTC) buffer, such as the zero-copy
 * flash pointer from `mosaico_gsp_conversation_font_ttf()`.
 * Passing `data == NULL` detaches the current font and clears cached glyphs.
 * The backing buffer must outlive the attachment.
 */
bool mosaico_otf_cache_attach(mosaico_otf_cache_t *cache, const void *data, size_t len);

/**
 * Return true when a valid font face is attached.
 */
bool mosaico_otf_cache_is_attached(const mosaico_otf_cache_t *cache);

/**
 * Rasterize or fetch a cached 8-bit grayscale glyph for `codepoint` at `px_size`.
 * Up to `MOSAICO_OTF_CACHE_MAX_SIZES` distinct pixel sizes are kept active via
 * FreeType `FT_Size` objects. Returns false if the codepoint is absent or invalid.
 */
bool mosaico_otf_cache_lookup(mosaico_otf_cache_t *cache, uint16_t px_size,
                              uint32_t codepoint, mosaico_otf_glyph_t *out);

/**
 * Clear all cached glyph slots and miss-cache entries while keeping the font attached.
 */
void mosaico_otf_cache_flush(mosaico_otf_cache_t *cache);

#ifdef __cplusplus
}
#endif
