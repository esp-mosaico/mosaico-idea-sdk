/**
 * RGB565 pixel primitives for hand-written scene renderers.
 *
 * Any product that draws its own artwork into the panel's RGB565 buffer —
 * rather than letting the UI draw it — needs the same seven operations, and
 * needs them to obey the same three invariants. Those invariants are subtle,
 * invisible in review, and this codebase has shipped two of them broken. So
 * they live here once, with the reasoning attached, instead of being
 * re-derived per renderer.
 *
 * This header owns the primitives and nothing else. It deliberately does NOT
 * decide, for any given call site, whether to dither or to round — that is an
 * artwork judgement the renderer must make. See the note on the two blend
 * helpers.
 *
 * ── The three invariants ───────────────────────────────────────────────
 *
 * 1. The dither offset is NON-NEGATIVE and spans exactly one quantization
 *    step, because the packer TRUNCATES. The intuitive zero-centred offset
 *    is inert against truncation: with R=12 all sixteen Bayer cells land in
 *    8..15 and truncate to 8 — no dither at all, plus a systematic half-step
 *    darkening. With 0..7 the same value splits eight cells to 8 and eight
 *    to 16, and the 16-cell mean is exactly 12. Shipped broken once; the
 *    symptom was a 230 px flat band in a sky gradient.
 *
 * 2. unpack ZERO-FILLS, even though it reads white back as (248,252,248).
 *    These renderers are compositors: the same pixel is read and rewritten
 *    by several passes, so what matters is that a round trip is a fixed
 *    point. Zero-fill gives pack(unpack(c)) == c for every code and every
 *    Bayer cell. Bit-replication looks more faithful for a single read but
 *    hands the packer a value up to 7/255 too large and ratchets the pixel
 *    one level brighter per pass — measured +24/255 on a bright sky after
 *    three glow passes, with a hard step at each pass boundary.
 *
 * 3. Ramps dither; antialiased EDGES round. The Bayer threshold is fixed in
 *    screen space while a sub-pixel feature moves through it, so dithering a
 *    1 px edge makes it modulate by a full quantization step at a 4 px
 *    period — discs and boats visibly crawl. Edges also carry no ramp for a
 *    dither to dissolve. The two blend helpers below exist so a renderer
 *    states which it is; neither is the default.
 *
 * All functions are static inline and depend only on <stdint.h>, so the
 * header compiles on the host for property tests as well as on the target.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t r, g, b;
} mosaico_rgb_t;

/** 4x4 ordered-dither matrix, values 0..15. */
static const uint8_t MOSAICO_BAYER4[4][4] = {
    {  0,  8,  2, 10 },
    { 12,  4, 14,  6 },
    {  3, 11,  1,  9 },
    { 15,  7, 13,  5 },
};

/** Clamped linear blend between two colours, amount 0..1. */
static inline mosaico_rgb_t mosaico_rgb_mix(mosaico_rgb_t a, mosaico_rgb_t b,
                                        float amount)
{
    if (amount < 0.0f) amount = 0.0f;
    if (amount > 1.0f) amount = 1.0f;
    mosaico_rgb_t out = {
        (uint8_t)(a.r + (b.r - a.r) * amount),
        (uint8_t)(a.g + (b.g - a.g) * amount),
        (uint8_t)(a.b + (b.b - a.b) * amount),
    };
    return out;
}

/**
 * Pack a flat colour, rounding to the nearest representable level.
 *
 * Plain masking is a one-sided error that pulls every flat colour down by up
 * to 7/255 (mean -3.5 on R/B, -1.5 on G). The clamp is load-bearing: 255+4
 * is 259, and 259 & 0xF8 is 256, which shifts straight out of the field and
 * turns white into black.
 */
static inline uint16_t mosaico_rgb565_pack(mosaico_rgb_t c)
{
    unsigned r = (unsigned)c.r + 4u, g = (unsigned)c.g + 2u,
             b = (unsigned)c.b + 4u;
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
}

/**
 * Pack a colour that is part of a RAMP, spreading the quantization error
 * with the ordered pattern so neighbouring pixels round opposite ways.
 *
 * Invariant 1 lives here: the offsets are non-negative and one step wide.
 */
static inline uint16_t mosaico_rgb565_pack_dither(mosaico_rgb_t c, int x, int y)
{
    const unsigned t = MOSAICO_BAYER4[y & 3][x & 3];   /* 0..15 */
    unsigned r = (unsigned)c.r + (t >> 1);           /* +0..7  == step 8 */
    unsigned g = (unsigned)c.g + (t >> 2);           /* +0..3  == step 4 */
    unsigned b = (unsigned)c.b + (t >> 1);
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
}

/** Unpack, zero-filling. Invariant 2 lives here — do not bit-replicate. */
static inline mosaico_rgb_t mosaico_rgb565_unpack(uint16_t c)
{
    mosaico_rgb_t out = {
        (uint8_t)((c >> 8) & 0xF8u),
        (uint8_t)((c >> 3) & 0xFCu),
        (uint8_t)((c << 3) & 0xF8u),
    };
    return out;
}

/**
 * Alpha blend for antialiased EDGES: discs, rims, hulls, crests, glyphs.
 * Rounds, does not dither. Invariant 3 — see the header note.
 * `alpha` is 0..256 inclusive.
 */
static inline uint16_t mosaico_rgb565_blend(uint16_t background, mosaico_rgb_t color,
                                          unsigned alpha)
{
    if (alpha >= 256u) return mosaico_rgb565_pack(color);
    if (alpha == 0) return background;
    const unsigned inverse = 256u - alpha;
    const mosaico_rgb_t base = mosaico_rgb565_unpack(background);
    const mosaico_rgb_t mixed = {
        (uint8_t)((base.r * inverse + color.r * alpha) >> 8),
        (uint8_t)((base.g * inverse + color.g * alpha) >> 8),
        (uint8_t)((base.b * inverse + color.b * alpha) >> 8),
    };
    return mosaico_rgb565_pack(mixed);
}

/**
 * Alpha blend for genuine RAMPS: gradient fills, radial glows.
 *
 * Stacking dithered passes compounds the stipple — one pass spreads 8/255
 * across the 4x4 block, three spread 25/255 — so only the passes that need
 * it should opt in.
 * `alpha` is 0..256 inclusive.
 */
static inline uint16_t mosaico_rgb565_blend_dither(uint16_t background,
                                                 mosaico_rgb_t color,
                                                 unsigned alpha, int x, int y)
{
    if (alpha == 0) return background;
    if (alpha >= 256u) return mosaico_rgb565_pack_dither(color, x, y);
    const unsigned inverse = 256u - alpha;
    const mosaico_rgb_t base = mosaico_rgb565_unpack(background);
    const mosaico_rgb_t mixed = {
        (uint8_t)((base.r * inverse + color.r * alpha) >> 8),
        (uint8_t)((base.g * inverse + color.g * alpha) >> 8),
        (uint8_t)((base.b * inverse + color.b * alpha) >> 8),
    };
    return mosaico_rgb565_pack_dither(mixed, x, y);
}

#ifdef __cplusplus
}
#endif
