/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_GFB_MAX_PAGES 8u
#define MOSAICO_GFB_CACHE_SLOTS 64u

/**
 * Zero-copy borrowed handle to a GSPB/GFB1 8-bit alpha font pack (such as the
 * flash-mapped `font` partition returned by `mosaico_gsp_font_partition_mmap`).
 * No heap allocation is performed; the backing buffer must outlive this handle.
 */
typedef struct {
    bool loaded;
    uint16_t px_size;
    uint16_t glyph_count;
    uint16_t replacement;
    uint8_t page_count;
    const uint8_t *records;
    const uint8_t *cmap_ascii;
    const uint8_t *cmap_ext;
    uint32_t cmap_ext_count;
    const uint8_t *page_pix[MOSAICO_GFB_MAX_PAGES];
    uint16_t page_w[MOSAICO_GFB_MAX_PAGES];
    uint16_t page_h[MOSAICO_GFB_MAX_PAGES];
    uint16_t cmap_cache[MOSAICO_GFB_CACHE_SLOTS];
} mosaico_gfb_font_t;

typedef struct {
    const uint8_t *pixels;  /* Pointer into borrowed A8 atlas (row stride = `stride`). */
    uint16_t stride;
    uint16_t px_size;       /* Native rasterization pixel height of the pack. */
    uint8_t w;
    uint8_t h;
    int8_t bearing_x;
    int8_t bearing_y;
    uint16_t advance;
} mosaico_gfb_glyph_t;

/**
 * Parse a raw `GFB1` pack or a `GSPB` bundle (selecting the largest embedded
 * GFB1 font member). Validates all offsets and atlas bounds up front.
 */
bool mosaico_gfb_open(const void *data, size_t len, mosaico_gfb_font_t *out);

/**
 * Look up a Unicode codepoint in `font` (supports both ASCII 0x20..0x7E and
 * extended CJK codepoints). Returns false when missing or mapped to replacement.
 * `pixels` may be NULL for whitespace glyphs (`w == 0 || h == 0`).
 */
bool mosaico_gfb_lookup(mosaico_gfb_font_t *font, uint32_t codepoint,
                        mosaico_gfb_glyph_t *out);

#ifdef __cplusplus
}
#endif
