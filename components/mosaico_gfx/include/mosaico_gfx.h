// SPDX-License-Identifier: Apache-2.0
/**
 * High-speed pure-float / integer RGB565 anti-aliased 2D canvas renderer.
 * Zero soft-float double symbols; 4-px aligned dirty tracking for CO5300.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Constant-expression RGB888 -> RGB565 converter for static initializers. */
#define MOSAICO_COLOR565(c) \
    ((uint16_t)((((c) >> 8) & 0xF800u) | (((c) >> 5) & 0x07E0u) | (((c) >> 3) & 31u)))

static inline uint16_t mosaico_rgb565(uint32_t rgb888)
{
    return (uint16_t)(((rgb888 >> 8) & 0xF800u) |
                      ((rgb888 >> 5) & 0x07E0u) |
                      ((rgb888 >> 3) & 0x001Fu));
}

static inline uint32_t mosaico_rgb888_from_565(uint16_t p)
{
    uint32_t r = ((uint32_t)p >> 11) & 0x1Fu;
    uint32_t g = ((uint32_t)p >> 5) & 0x3Fu;
    uint32_t b = (uint32_t)p & 0x1Fu;
    return (((r << 3) | (r >> 2)) << 16) |
           (((g << 2) | (g >> 4)) << 8) |
           ((b << 3) | (b >> 2));
}

static inline uint16_t mosaico_rgb565_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)((((uint16_t)r & 0xF8u) << 8) |
                      (((uint16_t)g & 0xFCu) << 3) |
                      ((uint16_t)b >> 3));
}

typedef struct mosaico_gfx_rect {
    int16_t x0;
    int16_t y0;
    int16_t x1;
    int16_t y1;
} mosaico_gfx_rect_t;

typedef struct mosaico_canvas {
    uint16_t *pixels;
    int16_t width;
    int16_t height;
    mosaico_gfx_rect_t clip;
    bool dirty_valid;
    bool preserved; /* True only when pixels still hold the exact previous clean frame. */
    bool no_change; /* Set when a frame intentionally skipped drawing because pixels are unchanged. */
    mosaico_gfx_rect_t dirty;
} mosaico_canvas_t;

/* Fast LUT trig & float helpers (zero double, zero libm sinf/floorf traps) */
float mosaico_sinf(float radians);
float mosaico_cosf(float radians);
float mosaico_atan2f(float y, float x);

static inline int mosaico_clampi(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline float mosaico_clampf(float v, float lo, float hi)
{
    if (!(v >= lo)) return lo;
    if (v > hi) return hi;
    return v;
}

static inline int mosaico_ifloorf(float x)
{
    int i = (int)x;
    return (x < (float)i) ? (i - 1) : i;
}

static inline int mosaico_iceilf(float x)
{
    int i = (int)x;
    return (x > (float)i) ? (i + 1) : i;
}

static inline float mosaico_sqrtf(float x)
{
    return (!(x > 0.0f)) ? 0.0f : __builtin_sqrtf(x);
}

static inline uint16_t mosaico_blend565(uint16_t dst, uint16_t src, uint8_t alpha)
{
    if (alpha >= 252u) return src;
    if (alpha <= 3u) return dst;
    uint32_t a = ((uint32_t)alpha + 4u) >> 3; /* 1..31 */
    uint32_t ia = 32u - a;
    uint32_t s = ((uint32_t)src | ((uint32_t)src << 16)) & 0x07E0F81Fu;
    uint32_t d = ((uint32_t)dst | ((uint32_t)dst << 16)) & 0x07E0F81Fu;
    uint32_t res = ((s * a + d * ia) >> 5) & 0x07E0F81Fu;
    return (uint16_t)(res | (res >> 16));
}

uint16_t mosaico_lerp_rgb(uint32_t rgb_a, uint32_t rgb_b, uint8_t t);
uint32_t mosaico_hsv_to_rgb888(float h_deg, float s, float v);

/* Canvas setup & clipping */
void mosaico_canvas_init(mosaico_canvas_t *c, uint16_t *pixels, int16_t w, int16_t h);
void mosaico_canvas_reset_clip(mosaico_canvas_t *c);
void mosaico_canvas_set_clip(mosaico_canvas_t *c, int x, int y, int w, int h);
void mosaico_canvas_mark_dirty(mosaico_canvas_t *c, int x, int y, int w, int h);
void mosaico_canvas_clear_dirty(mosaico_canvas_t *c);
void mosaico_canvas_clear(mosaico_canvas_t *c, uint16_t color);

/* Pixel & primitive drawing */
void mosaico_gfx_pixel(mosaico_canvas_t *c, int x, int y, uint16_t color, uint8_t alpha);
void mosaico_gfx_fill_rect(mosaico_canvas_t *c, int x, int y, int w, int h, uint16_t color);
void mosaico_gfx_fill_rect_a(mosaico_canvas_t *c, int x, int y, int w, int h,
                             uint16_t color, uint8_t alpha);
void mosaico_gfx_hline(mosaico_canvas_t *c, int x, int y, int w, uint16_t color, uint8_t alpha);
void mosaico_gfx_vline(mosaico_canvas_t *c, int x, int y, int h, uint16_t color, uint8_t alpha);
void mosaico_gfx_dim_rect(mosaico_canvas_t *c, int x, int y, int w, int h, uint8_t dim_alpha);

void mosaico_gfx_fill_round_rect(mosaico_canvas_t *c, int x, int y, int w, int h, int r,
                                 uint16_t color);
void mosaico_gfx_fill_round_rect_a(mosaico_canvas_t *c, int x, int y, int w, int h, int r,
                                   uint16_t color, uint8_t alpha);
void mosaico_gfx_stroke_round_rect(mosaico_canvas_t *c, int x, int y, int w, int h, int r,
                                   int thickness, uint16_t color, uint8_t alpha);

void mosaico_gfx_fill_circle(mosaico_canvas_t *c, float cx, float cy, float r,
                             uint16_t color, uint8_t alpha);
void mosaico_gfx_stroke_circle(mosaico_canvas_t *c, float cx, float cy, float r, float thickness,
                               uint16_t color, uint8_t alpha);
void mosaico_gfx_arc(mosaico_canvas_t *c, float cx, float cy, float r, float thickness,
                     float start_deg, float sweep_deg, uint16_t color, uint8_t alpha);

void mosaico_gfx_line(mosaico_canvas_t *c, float x0, float y0, float x1, float y1,
                      float thickness, uint16_t color, uint8_t alpha);
void mosaico_gfx_fill_tri(mosaico_canvas_t *c, float x0, float y0, float x1, float y1,
                          float x2, float y2, uint16_t color, uint8_t alpha);
void mosaico_gfx_fill_vgrad_round_rect(mosaico_canvas_t *c, int x, int y, int w, int h, int r,
                                       uint32_t top_rgb, uint32_t bot_rgb);

/* Blit RGB565 image (for live camera frames / thumbnails) */
void mosaico_gfx_blit_rgb565_fit(mosaico_canvas_t *c, int dst_x, int dst_y, int dst_w, int dst_h,
                                 const uint16_t *src, int src_w, int src_h);
void mosaico_gfx_blit_rgb565_fit_ex(mosaico_canvas_t *c, int dst_x, int dst_y, int dst_w, int dst_h,
                                    const uint16_t *src, int src_w, int src_h, bool mirror_x);

typedef enum {
    MOSAICO_BLEND_OPAQUE = 0,
    MOSAICO_BLEND_LIGHTEN,
    MOSAICO_BLEND_MULTIPLY,
} mosaico_blend_mode_t;

/* RGB565 compositing & 16.16 fixed-point geometric blitters (clip-aware) */
void mosaico_gfx_blit_rgb565_ex(mosaico_canvas_t *c, const uint16_t *src, int sw, int sh,
                                int dx, int dy, mosaico_blend_mode_t blend, uint8_t alpha);
void mosaico_gfx_blit_rgb565_scaled(mosaico_canvas_t *c, const uint16_t *src, int sw, int sh,
                                    int dx, int dy, int dw, int dh,
                                    mosaico_blend_mode_t blend, uint8_t alpha);
void mosaico_gfx_blit_rgb565_xform(mosaico_canvas_t *c, const uint16_t *src, int sw, int sh,
                                   float dst_cx, float dst_cy,
                                   float scale_x, float scale_y, float angle_rad,
                                   mosaico_blend_mode_t blend, uint8_t alpha);
void mosaico_gfx_blit_rgb565_strip(mosaico_canvas_t *c, const uint16_t *src, int sw, int sh,
                                   int sx0, int sx1, int sy0, int sy1,
                                   float dst_x0, float dst_y0, float dst_w, float dst_h,
                                   uint16_t shade_256);

/* Tightly packed bit-stream 4-bit alpha mask blit (no row padding) */
void mosaico_gfx_blit_alpha4_packed(mosaico_canvas_t *c, const uint8_t *mask4, int gw, int gh,
                                    int dx, int dy, uint16_t color, uint8_t alpha);

/* 4-bit alpha glyph blit */
void mosaico_gfx_blit_alpha4(mosaico_canvas_t *c, int dst_x, int dst_y,
                             const uint8_t *alpha4, int gw, int gh, uint16_t color, uint8_t alpha);

/* A nonzero rle_size selects row-encoded A4 masks with an 8-bit width. */
void mosaico_gfx_blit_alpha4_ex(mosaico_canvas_t *c, int dst_x, int dst_y, const uint8_t *alpha4,
                                int gw, int gh, uint16_t color, uint8_t alpha, size_t rle_size);

/* 8-bit A8 atlas glyph blit with exact 1:1 fast path and 2x2 bilinear scaling */
void mosaico_gfx_blit_alpha8_scaled(mosaico_canvas_t *c, int dst_x, int dst_y, int dst_w, int dst_h,
                                    const uint8_t *alpha8_origin, int src_stride,
                                    int src_w, int src_h, uint16_t color, uint8_t alpha);

/* Box hit-testing, inertial scrolling & fontless Mosaico 2D UI primitives */
typedef struct mosaico_box {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
} mosaico_box_t;

static inline bool mosaico_box_hit(mosaico_box_t b, int x, int y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

static inline bool mosaico_hit_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

typedef struct mosaico_scroll {
    int16_t speed;       /* px/s */
    uint32_t sampled_ms;
    int16_t fraction;
} mosaico_scroll_t;

void mosaico_scroll_drag(mosaico_scroll_t *motion, int delta, uint32_t now_ms);
bool mosaico_scroll_coast(mosaico_scroll_t *motion, int16_t *position, int limit, uint32_t now_ms);

/* Reuse a full-width row in a preserved framebuffer via memmove (zero redraw). */
bool mosaico_canvas_scroll_row(mosaico_canvas_t *c, int y, int height, int dy, int fade);

/* Fontless Mosaico 2D UI widgets (official 480x480 tokens) */
void mosaico_gfx_toggle(mosaico_canvas_t *c, int x, int y, bool on);
void mosaico_gfx_progress(mosaico_canvas_t *c, mosaico_box_t b, unsigned percent, uint16_t accent);
void mosaico_gfx_trend(mosaico_canvas_t *c, mosaico_box_t b,
                       const int32_t *values, size_t count, uint16_t ink);
void mosaico_gfx_page_dots(mosaico_canvas_t *c, int page_idx, int page_count);
void mosaico_gfx_home_indicator(mosaico_canvas_t *c, uint8_t alpha);

#ifdef __cplusplus
}
#endif
