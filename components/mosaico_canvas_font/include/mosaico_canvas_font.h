// SPDX-License-Identifier: Apache-2.0
/**
 * Reentrant UTF-8 2D RGB565 canvas font renderer & typography layout engine.
 * Combines baked A4/RLE-A4 faces, bilinear glyph scaling, SDK GFB1/OTF
 * fallback (mosaico_fonts), supplementary A8 tables, ellipsization, O(N) ASCII
 * word-wrap with CJK kinsoku rules, and vertical CJK columns.
 */
#pragma once

#include "mosaico_gfb_reader.h"
#include "mosaico_gfx.h"
#include "mosaico_otf_cache.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_CFONT_NO_FALLBACK 0xFFu

typedef enum {
    MOSAICO_ALIGN_LEFT = 0,
    MOSAICO_ALIGN_CENTER,
    MOSAICO_ALIGN_RIGHT,
} mosaico_align_t;

typedef struct mosaico_cfont_glyph {
    uint32_t codepoint;
    uint32_t offset;
    uint8_t w;
    uint8_t h;
    int8_t xoff;
    int8_t yoff;
    uint8_t adv;
    uint16_t rle_size; /* 0 = raw A4, nonzero = row-RLE A4 encoded byte count */
} mosaico_cfont_glyph_t;

typedef struct mosaico_cfont_face {
    uint8_t line_height;
    uint8_t ascent;
    uint16_t glyph_count;
    const mosaico_cfont_glyph_t *glyphs;
    const uint8_t *bitmap;
    uint8_t target_px;     /* Target pixel size for OTF/GFB fallback (0 => line_height) */
    uint8_t fallback_face; /* Secondary face index for sparse display faces, or MOSAICO_CFONT_NO_FALLBACK */
    bool prefer_otf_cjk;   /* Prefer unified OTF over baked glyphs for U+2E80+ */
} mosaico_cfont_face_t;

typedef struct mosaico_cfont_extra_glyph {
    uint32_t codepoint;
    uint32_t pix_off;
    uint8_t w;
    uint8_t h;
    int8_t bx;
    int8_t top;
    uint8_t adv;
    uint8_t px_size;
    uint16_t pad;
} mosaico_cfont_extra_glyph_t;

typedef struct mosaico_cfont_hooks {
    void (*on_missing_glyph)(uint32_t codepoint, void *user_ctx);
    void (*on_draw_aligned)(int face_id, int max_w, const char *utf8, void *user_ctx);
    void *user_ctx;
} mosaico_cfont_hooks_t;

typedef struct mosaico_cfont {
    const mosaico_cfont_face_t *faces;
    size_t face_count;
    int default_face;
    mosaico_gfb_font_t gfb;
    mosaico_otf_cache_t *otf;
    bool auto_system_font;
    bool auto_tried;
    bool dyn_fb_pending;
    const mosaico_cfont_extra_glyph_t *extra_tbl;
    size_t extra_count;
    const uint8_t *extra_base;
    size_t extra_base_len;
    mosaico_cfont_hooks_t hooks;
} mosaico_cfont_t;

/* Decode next UTF-8 codepoint and advance *p (invalid sequences yield '?'). */
uint32_t mosaico_utf8_next(const char **p);

/* Lifecycle & configuration */
void mosaico_cfont_init(mosaico_cfont_t *t, const mosaico_cfont_face_t *faces,
                        size_t face_count, int default_face);
void mosaico_cfont_deinit(mosaico_cfont_t *t);
void mosaico_cfont_set_auto_system_font(mosaico_cfont_t *t, bool enabled);
void mosaico_cfont_set_hooks(mosaico_cfont_t *t, const mosaico_cfont_hooks_t *hooks);

/* Fallback font attachments (zero-copy over caller buffer; pass NULL to detach) */
bool mosaico_cfont_attach_gfb_bundle(mosaico_cfont_t *t, const void *data, size_t len);
bool mosaico_cfont_attach_ttf(mosaico_cfont_t *t, const void *data, size_t len);
void mosaico_cfont_attach_extra_a8(mosaico_cfont_t *t,
                                   const mosaico_cfont_extra_glyph_t *table, size_t count,
                                   const uint8_t *base, size_t base_len);

/* Baked face inspection & bilinear A4 glyph scaling */
const mosaico_cfont_face_t *mosaico_cfont_get_face(const mosaico_cfont_t *t, int face_id);
const mosaico_cfont_glyph_t *mosaico_cfont_find_glyph(const mosaico_cfont_face_t *face,
                                                      uint32_t cp);
bool mosaico_cfont_scale_mask(const mosaico_cfont_face_t *face,
                              const mosaico_cfont_glyph_t *glyph,
                              float scale, uint8_t *mask, size_t capacity);
void mosaico_cfont_blit_glyph(mosaico_canvas_t *c, const mosaico_cfont_face_t *face,
                              const mosaico_cfont_glyph_t *glyph, int x, int y,
                              float scale, uint16_t color, uint8_t alpha);

/* Typography measurement & drawing */
int mosaico_cfont_line_height(const mosaico_cfont_t *t, int face_id);
int mosaico_cfont_measure(mosaico_cfont_t *t, int face_id, const char *utf8);
void mosaico_cfont_draw(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                        int x, int y, const char *utf8, uint16_t color, uint8_t alpha);
void mosaico_cfont_draw_aligned(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                                int x, int y, int max_w, mosaico_align_t align,
                                const char *utf8, uint16_t color, uint8_t alpha);
void mosaico_cfont_draw_ellipsized(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                                   int x, int y, int max_w, mosaico_align_t align,
                                   const char *utf8, uint16_t color);
void mosaico_cfont_draw_wrapped(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                                int x, int y, int max_w, int max_lines,
                                const char *utf8, uint16_t color, uint8_t alpha);
int mosaico_cfont_measure_wrapped_h(mosaico_cfont_t *t, int face_id, int max_w, const char *utf8);
void mosaico_cfont_draw_vertical(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                                 int cx, int y, int step_y, const char *utf8,
                                 uint16_t color, uint8_t alpha);

#ifdef __cplusplus
}
#endif
