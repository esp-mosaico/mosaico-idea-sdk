// SPDX-License-Identifier: Apache-2.0
#include "mosaico_gfx.h"
#include "mosaico_alpha4.h"
#include "mosaico_theme.h"

#include <math.h>
#include <string.h>

#define MOSAICO_PI_F     3.14159265f
#define MOSAICO_TWO_PI_F 6.28318531f
#define MOSAICO_HALF_PI  1.57079633f

/* 256-entry full-cycle sine LUT (zero soft-float double, zero ROM sinf). */
static const float s_sin256[256] = {
     0.000000f,  0.024541f,  0.049068f,  0.073565f,  0.098017f,  0.122411f,  0.146730f,  0.170962f,
     0.195090f,  0.219101f,  0.242980f,  0.266713f,  0.290285f,  0.313682f,  0.336890f,  0.359895f,
     0.382683f,  0.405241f,  0.427555f,  0.449611f,  0.471397f,  0.492898f,  0.514103f,  0.534998f,
     0.555570f,  0.575808f,  0.595699f,  0.615232f,  0.634393f,  0.653173f,  0.671559f,  0.689541f,
     0.707107f,  0.724247f,  0.740951f,  0.757209f,  0.773010f,  0.788346f,  0.803208f,  0.817585f,
     0.831470f,  0.844854f,  0.857729f,  0.870087f,  0.881921f,  0.893224f,  0.903989f,  0.914210f,
     0.923880f,  0.932993f,  0.941544f,  0.949528f,  0.956940f,  0.963776f,  0.970031f,  0.975702f,
     0.980785f,  0.985278f,  0.989177f,  0.992480f,  0.995185f,  0.997290f,  0.998795f,  0.999699f,
     1.000000f,  0.999699f,  0.998795f,  0.997290f,  0.995185f,  0.992480f,  0.989177f,  0.985278f,
     0.980785f,  0.975702f,  0.970031f,  0.963776f,  0.956940f,  0.949528f,  0.941544f,  0.932993f,
     0.923880f,  0.914210f,  0.903989f,  0.893224f,  0.881921f,  0.870087f,  0.857729f,  0.844854f,
     0.831470f,  0.817585f,  0.803208f,  0.788346f,  0.773010f,  0.757209f,  0.740951f,  0.724247f,
     0.707107f,  0.689541f,  0.671559f,  0.653173f,  0.634393f,  0.615232f,  0.595699f,  0.575808f,
     0.555570f,  0.534998f,  0.514103f,  0.492898f,  0.471397f,  0.449611f,  0.427555f,  0.405241f,
     0.382683f,  0.359895f,  0.336890f,  0.313682f,  0.290285f,  0.266713f,  0.242980f,  0.219101f,
     0.195090f,  0.170962f,  0.146730f,  0.122411f,  0.098017f,  0.073565f,  0.049068f,  0.024541f,
     0.000000f, -0.024541f, -0.049068f, -0.073565f, -0.098017f, -0.122411f, -0.146730f, -0.170962f,
    -0.195090f, -0.219101f, -0.242980f, -0.266713f, -0.290285f, -0.313682f, -0.336890f, -0.359895f,
    -0.382683f, -0.405241f, -0.427555f, -0.449611f, -0.471397f, -0.492898f, -0.514103f, -0.534998f,
    -0.555570f, -0.575808f, -0.595699f, -0.615232f, -0.634393f, -0.653173f, -0.671559f, -0.689541f,
    -0.707107f, -0.724247f, -0.740951f, -0.757209f, -0.773010f, -0.788346f, -0.803208f, -0.817585f,
    -0.831470f, -0.844854f, -0.857729f, -0.870087f, -0.881921f, -0.893224f, -0.903989f, -0.914210f,
    -0.923880f, -0.932993f, -0.941544f, -0.949528f, -0.956940f, -0.963776f, -0.970031f, -0.975702f,
    -0.980785f, -0.985278f, -0.989177f, -0.992480f, -0.995185f, -0.997290f, -0.998795f, -0.999699f,
    -1.000000f, -0.999699f, -0.998795f, -0.997290f, -0.995185f, -0.992480f, -0.989177f, -0.985278f,
    -0.980785f, -0.975702f, -0.970031f, -0.963776f, -0.956940f, -0.949528f, -0.941544f, -0.932993f,
    -0.923880f, -0.914210f, -0.903989f, -0.893224f, -0.881921f, -0.870087f, -0.857729f, -0.844854f,
    -0.831470f, -0.817585f, -0.803208f, -0.788346f, -0.773010f, -0.757209f, -0.740951f, -0.724247f,
    -0.707107f, -0.689541f, -0.671559f, -0.653173f, -0.634393f, -0.615232f, -0.595699f, -0.575808f,
    -0.555570f, -0.534998f, -0.514103f, -0.492898f, -0.471397f, -0.449611f, -0.427555f, -0.405241f,
    -0.382683f, -0.359895f, -0.336890f, -0.313682f, -0.290285f, -0.266713f, -0.242980f, -0.219101f,
    -0.195090f, -0.170962f, -0.146730f, -0.122411f, -0.098017f, -0.073565f, -0.049068f, -0.024541f,
};

float mosaico_sinf(float radians)
{
    float turns = radians * (256.0f / MOSAICO_TWO_PI_F);
    int idx = mosaico_ifloorf(turns);
    float frac = turns - (float)idx;
    unsigned i0 = (unsigned)idx & 255u;
    unsigned i1 = (i0 + 1u) & 255u;
    return s_sin256[i0] + (s_sin256[i1] - s_sin256[i0]) * frac;
}

float mosaico_cosf(float radians)
{
    return mosaico_sinf(radians + MOSAICO_HALF_PI);
}

float mosaico_atan2f(float y, float x)
{
    if (x == 0.0f && y == 0.0f) return 0.0f;
    float ax = x < 0.0f ? -x : x;
    float ay = y < 0.0f ? -y : y;
    float mn = ax < ay ? ax : ay;
    float mx = ax > ay ? ax : ay;
    float a = mn / mx;
    float s = a * a;
    float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = MOSAICO_HALF_PI - r;
    if (x < 0.0f) r = MOSAICO_PI_F - r;
    if (y < 0.0f) r = -r;
    return r;
}

uint16_t mosaico_lerp_rgb(uint32_t rgb_a, uint32_t rgb_b, uint8_t t)
{
    uint32_t inv = 255u - t;
    uint32_t ra = ((rgb_a >> 16) & 0xFFu) * inv + ((rgb_b >> 16) & 0xFFu) * t + 128u;
    uint32_t ga = ((rgb_a >> 8) & 0xFFu) * inv + ((rgb_b >> 8) & 0xFFu) * t + 128u;
    uint32_t ba = (rgb_a & 0xFFu) * inv + (rgb_b & 0xFFu) * t + 128u;
    uint32_t r = (ra + (ra >> 8)) >> 8;
    uint32_t g = (ga + (ga >> 8)) >> 8;
    uint32_t b = (ba + (ba >> 8)) >> 8;
    return mosaico_rgb565_rgb((uint8_t)r, (uint8_t)g, (uint8_t)b);
}

uint32_t mosaico_hsv_to_rgb888(float h_deg, float s, float v)
{
    h_deg = h_deg - 360.0f * (float)mosaico_ifloorf(h_deg / 360.0f);
    s = mosaico_clampf(s, 0.0f, 1.0f);
    v = mosaico_clampf(v, 0.0f, 1.0f);
    float c = v * s;
    float hp = h_deg / 60.0f;
    float x = c * (1.0f - fabsf(hp - 2.0f * (float)mosaico_ifloorf(hp * 0.5f) - 1.0f));
    float r = 0.0f, g = 0.0f, b = 0.0f;
    int sec = mosaico_ifloorf(hp) % 6;
    switch (sec) {
    case 0: r = c; g = x; break;
    case 1: r = x; g = c; break;
    case 2: g = c; b = x; break;
    case 3: g = x; b = c; break;
    case 4: r = x; b = c; break;
    default: r = c; b = x; break;
    }
    float m = v - c;
    uint32_t ri = (uint32_t)mosaico_clampi((int)((r + m) * 255.0f + 0.5f), 0, 255);
    uint32_t gi = (uint32_t)mosaico_clampi((int)((g + m) * 255.0f + 0.5f), 0, 255);
    uint32_t bi = (uint32_t)mosaico_clampi((int)((b + m) * 255.0f + 0.5f), 0, 255);
    return (ri << 16) | (gi << 8) | bi;
}

void mosaico_canvas_init(mosaico_canvas_t *c, uint16_t *pixels, int16_t w, int16_t h)
{
    c->pixels = pixels;
    c->width = w;
    c->height = h;
    c->clip = (mosaico_gfx_rect_t){0, 0, w, h};
    c->dirty_valid = false;
    c->preserved = false;
    c->no_change = false;
    c->dirty = (mosaico_gfx_rect_t){0, 0, 0, 0};
}

void mosaico_canvas_reset_clip(mosaico_canvas_t *c)
{
    c->clip = (mosaico_gfx_rect_t){0, 0, c->width, c->height};
}

void mosaico_canvas_set_clip(mosaico_canvas_t *c, int x, int y, int w, int h)
{
    int x0 = mosaico_clampi(x, 0, c->width);
    int y0 = mosaico_clampi(y, 0, c->height);
    int x1 = mosaico_clampi(x + w, 0, c->width);
    int y1 = mosaico_clampi(y + h, 0, c->height);
    c->clip = (mosaico_gfx_rect_t){(int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1};
}

void mosaico_canvas_mark_dirty(mosaico_canvas_t *c, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    int x0 = mosaico_clampi(x, 0, c->width) & ~3;
    int y0 = mosaico_clampi(y, 0, c->height) & ~3;
    int x1 = mosaico_clampi((x + w + 3) & ~3, 0, c->width);
    int y1 = mosaico_clampi((y + h + 3) & ~3, 0, c->height);
    if (x0 >= x1 || y0 >= y1) return;
    c->no_change = false;
    if (!c->dirty_valid) {
        c->dirty = (mosaico_gfx_rect_t){(int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1};
        c->dirty_valid = true;
    } else {
        if (x0 < c->dirty.x0) c->dirty.x0 = (int16_t)x0;
        if (y0 < c->dirty.y0) c->dirty.y0 = (int16_t)y0;
        if (x1 > c->dirty.x1) c->dirty.x1 = (int16_t)x1;
        if (y1 > c->dirty.y1) c->dirty.y1 = (int16_t)y1;
    }
}

void mosaico_canvas_clear_dirty(mosaico_canvas_t *c)
{
    c->dirty_valid = false;
    c->no_change = false;
}

typedef uint32_t __attribute__((may_alias)) mosaico_u32_alias_t;

static inline uint32_t pack565_32(uint16_t c)
{
    return ((uint32_t)c | ((uint32_t)c << 16)) & 0x07E0F81Fu;
}

static inline uint16_t blend565_hoisted(uint16_t dst, uint32_t sa, uint32_t ia)
{
    uint32_t d = ((uint32_t)dst | ((uint32_t)dst << 16)) & 0x07E0F81Fu;
    uint32_t res = ((sa + d * ia) >> 5) & 0x07E0F81Fu;
    return (uint16_t)(res | (res >> 16));
}

/* Keep a single copy of the scanline loops in the instruction cache. */
static __attribute__((noinline)) void fill_span_solid(uint16_t *row, int x0, int x1, uint16_t color)
{
    if (x0 >= x1) return;
    uint16_t *p = row + x0;
    int n = x1 - x0;
    if ((color & 0xFFu) == (color >> 8)) {
        memset(p, (int)(color & 0xFFu), (size_t)n * 2u);
        return;
    }
    uint32_t pair = ((uint32_t)color << 16) | (uint32_t)color;
    if (((uintptr_t)p & 2u) != 0u && n > 0) {
        *p++ = color;
        n--;
    }
    mosaico_u32_alias_t *p32 = (mosaico_u32_alias_t *)p;
    while (n >= 8) {
        p32[0] = pair;
        p32[1] = pair;
        p32[2] = pair;
        p32[3] = pair;
        p32 += 4;
        n -= 8;
    }
    while (n >= 4) {
        p32[0] = pair;
        p32[1] = pair;
        p32 += 2;
        n -= 4;
    }
    p = (uint16_t *)p32;
    while (n-- > 0) {
        *p++ = color;
    }
}

static __attribute__((noinline)) void fill_span_alpha_pre(uint16_t *row, int x0, int x1, uint32_t sa, uint32_t ia)
{
    if (x0 >= x1) return;
    uint16_t *p = row + x0;
    int n = x1 - x0;
    if (((uintptr_t)p & 2u) != 0u && n > 0) {
        *p = blend565_hoisted(*p, sa, ia);
        p++;
        n--;
    }
    mosaico_u32_alias_t *p32 = (mosaico_u32_alias_t *)p;
    while (n >= 4) {
        uint32_t pair0 = p32[0];
        uint32_t pair1 = p32[1];
        uint16_t c0 = blend565_hoisted((uint16_t)(pair0 & 0xFFFFu), sa, ia);
        uint16_t c1 = blend565_hoisted((uint16_t)(pair0 >> 16), sa, ia);
        uint16_t c2 = blend565_hoisted((uint16_t)(pair1 & 0xFFFFu), sa, ia);
        uint16_t c3 = blend565_hoisted((uint16_t)(pair1 >> 16), sa, ia);
        p32[0] = (uint32_t)c0 | ((uint32_t)c1 << 16);
        p32[1] = (uint32_t)c2 | ((uint32_t)c3 << 16);
        p32 += 2;
        n -= 4;
    }
    while (n >= 2) {
        uint32_t pair = *p32;
        uint16_t c0 = blend565_hoisted((uint16_t)(pair & 0xFFFFu), sa, ia);
        uint16_t c1 = blend565_hoisted((uint16_t)(pair >> 16), sa, ia);
        *p32++ = (uint32_t)c0 | ((uint32_t)c1 << 16);
        n -= 2;
    }
    if (n > 0) {
        p = (uint16_t *)p32;
        *p = blend565_hoisted(*p, sa, ia);
    }
}

static inline void fill_span_alpha(uint16_t *row, int x0, int x1, uint16_t color, uint8_t alpha)
{
    if (x0 >= x1 || alpha <= 3u) return;
    if (alpha >= 252u) {
        fill_span_solid(row, x0, x1, color);
        return;
    }
    uint32_t a = ((uint32_t)alpha + 4u) >> 3;
    fill_span_alpha_pre(row, x0, x1, pack565_32(color) * a, 32u - a);
}

void mosaico_canvas_clear(mosaico_canvas_t *c, uint16_t color)
{
    if (!c || !c->pixels) return;
    if (color == 0u) {
        memset(c->pixels, 0, (size_t)c->width * (size_t)c->height * 2u);
    } else {
        fill_span_solid(c->pixels, 0, (int)c->width * (int)c->height, color);
    }
    mosaico_canvas_mark_dirty(c, 0, 0, c->width, c->height);
}

void mosaico_gfx_pixel(mosaico_canvas_t *c, int x, int y, uint16_t color, uint8_t alpha)
{
    if (x < c->clip.x0 || x >= c->clip.x1 || y < c->clip.y0 || y >= c->clip.y1) return;
    uint16_t *p = &c->pixels[y * c->width + x];
    *p = (alpha >= 252u) ? color : mosaico_blend565(*p, color, alpha);
}

void mosaico_gfx_fill_rect(mosaico_canvas_t *c, int x, int y, int w, int h, uint16_t color)
{
    int x0 = mosaico_clampi(x, c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(y, c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(x + w, c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(y + h, c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;
    if (x0 == 0 && x1 == c->width) {
        fill_span_solid(c->pixels, y0 * c->width, y1 * c->width, color);
    } else {
        for (int py = y0; py < y1; ++py)
            fill_span_solid(&c->pixels[py * c->width], x0, x1, color);
    }
    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

void mosaico_gfx_fill_rect_a(mosaico_canvas_t *c, int x, int y, int w, int h, uint16_t color, uint8_t alpha)
{
    if (alpha <= 3u) return;
    if (alpha >= 252u) { mosaico_gfx_fill_rect(c, x, y, w, h, color); return; }
    int x0 = mosaico_clampi(x, c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(y, c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(x + w, c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(y + h, c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;
    uint32_t a = ((uint32_t)alpha + 4u) >> 3;
    uint32_t ia = 32u - a;
    uint32_t sa = pack565_32(color) * a;
    for (int py = y0; py < y1; ++py) {
        fill_span_alpha_pre(&c->pixels[py * c->width], x0, x1, sa, ia);
    }
    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

void mosaico_gfx_hline(mosaico_canvas_t *c, int x, int y, int w, uint16_t color, uint8_t alpha)
{
    mosaico_gfx_fill_rect_a(c, x, y, w, 1, color, alpha);
}

void mosaico_gfx_vline(mosaico_canvas_t *c, int x, int y, int h, uint16_t color, uint8_t alpha)
{
    mosaico_gfx_fill_rect_a(c, x, y, 1, h, color, alpha);
}

void mosaico_gfx_dim_rect(mosaico_canvas_t *c, int x, int y, int w, int h, uint8_t dim_alpha)
{
    mosaico_gfx_fill_rect_a(c, x, y, w, h, 0x0000u, dim_alpha);
}

void mosaico_gfx_fill_round_rect_a(mosaico_canvas_t *c, int x, int y, int w, int h, int r, uint16_t color, uint8_t alpha)
{
    if (w <= 0 || h <= 0 || alpha <= 3u) return;
    if (r <= 0) { mosaico_gfx_fill_rect_a(c, x, y, w, h, color, alpha); return; }
    int max_r = (w < h ? w : h) / 2;
    if (r > max_r) r = max_r;

    int x0 = mosaico_clampi(x, c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(y, c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(x + w, c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(y + h, c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    float cx = (float)x + (float)w * 0.5f;
    float cy = (float)y + (float)h * 0.5f;
    float ihx = (float)w * 0.5f - (float)r;
    float ihy = (float)h * 0.5f - (float)r;
    float rf = (float)r;
    float r_in = rf - 0.5f;
    float r_in2 = (r_in > 0.0f) ? (r_in * r_in) : -1.0f;
    float r_out = rf + 0.5f;
    float r_out2 = r_out * r_out;

    bool opaque = (alpha >= 252u);
    uint32_t a5 = ((uint32_t)alpha + 4u) >> 3;
    uint32_t ia = 32u - a5;
    uint32_t sa = pack565_32(color) * a5;
    float alpha_f = (float)alpha;

    int top_end = y + r;
    int bot_start = y + h - r;
    int mid_l = mosaico_clampi(x + r, x0, x1);
    int mid_r = mosaico_clampi(x + w - r, mid_l, x1);

    for (int py = y0; py < y1; ++py) {
        uint16_t *row = &c->pixels[py * c->width];
        if (py >= top_end && py < bot_start) {
            if (opaque) fill_span_solid(row, x0, x1, color);
            else fill_span_alpha_pre(row, x0, x1, sa, ia);
            continue;
        }
        float qy = fabsf((float)py + 0.5f - cy) - ihy;
        float qy2 = qy * qy;
        float lc = cx - ihx;
        float rc = cx + ihx;
        float dx_out = (r_out2 > qy2) ? mosaico_sqrtf(r_out2 - qy2) : -1.0f;
        float dx_in = (r_in2 > qy2) ? mosaico_sqrtf(r_in2 - qy2) : -1.0f;
        int lx_out = (dx_out >= 0.0f) ? mosaico_clampi(mosaico_ifloorf(lc - dx_out) - 1, x0, mid_l) : mid_l;
        int lx_in = (dx_in >= 0.0f) ? mosaico_clampi(mosaico_iceilf(lc - dx_in) + 1, lx_out, mid_l) : mid_l;
        int rx_out = (dx_out >= 0.0f) ? mosaico_clampi(mosaico_iceilf(rc + dx_out) + 1, mid_r, x1) : mid_r;
        int rx_in = (dx_in >= 0.0f) ? mosaico_clampi(mosaico_ifloorf(rc + dx_in) - 1, mid_r, rx_out) : mid_r;
        /* Left corner AA (only the 1-3 boundary pixels around the arc) */
        for (int px = lx_out; px < lx_in; ++px) {
            float qx = fabsf((float)px + 0.5f - cx) - ihx;
            float d2 = qx * qx + qy2;
            if (d2 <= r_in2) {
                row[px] = opaque ? color : blend565_hoisted(row[px], sa, ia);
            } else if (d2 < r_out2) {
                float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
            }
        }
        /* Solid interior span (includes solid region inside both corner arcs) */
        if (lx_in < rx_in) {
            if (opaque) fill_span_solid(row, lx_in, rx_in, color);
            else fill_span_alpha_pre(row, lx_in, rx_in, sa, ia);
        }
        /* Right corner AA */
        for (int px = rx_in; px < rx_out; ++px) {
            float qx = fabsf((float)px + 0.5f - cx) - ihx;
            float d2 = qx * qx + qy2;
            if (d2 <= r_in2) {
                row[px] = opaque ? color : blend565_hoisted(row[px], sa, ia);
            } else if (d2 < r_out2) {
                float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
            }
        }
    }
    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

void mosaico_gfx_fill_round_rect(mosaico_canvas_t *c, int x, int y, int w, int h, int r, uint16_t color)
{
    mosaico_gfx_fill_round_rect_a(c, x, y, w, h, r, color, 255u);
}

static void stroke_rrect_corner(mosaico_canvas_t *c, int bx0, int by0, int bx1, int by1,
                                float cx, float cy, float ihx, float ihy, float rf,
                                float tf, uint16_t color, uint8_t alpha, bool mirror)
{
    int x0 = mosaico_clampi(bx0, c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(by0, c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(bx1, c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(by1, c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    float r_out = rf + 0.5f;
    float r_out2 = r_out * r_out;
    float r_in = rf - tf - 0.5f;
    float r_in2 = (r_in > 0.0f) ? (r_in * r_in) : -1.0f;
    float s_out = rf - 0.5f;
    float s_out2 = (s_out > 0.0f) ? (s_out * s_out) : -1.0f;
    float s_in = rf - tf + 0.5f;
    float s_in2 = (s_in > 0.0f) ? (s_in * s_in) : -1.0f;

    uint32_t a5 = ((uint32_t)alpha + 4u) >> 3;
    uint32_t ia = 32u - a5;
    uint32_t sa = pack565_32(color) * a5;
    float alpha_f = (float)alpha;
    int flip_x = (int)(cx * 2.f) - 1, flip_y = (int)(cy * 2.f) - 1;

    for (int py = y0; py < y1; ++py) {
        uint16_t *row = &c->pixels[py * c->width];
        uint16_t *other = mirror ? &c->pixels[(flip_y - py) * c->width] : NULL;
        float qy = fabsf((float)py + 0.5f - cy) - ihy;
        float qy2 = qy * qy;
        /* A thin stroke touches a short arc at each side of this row.
         * Pad the projected annulus by a pixel and keep the original exact
         * coverage test, including partially clipped and odd-sized corners. */
        int begin = x0, end = x1;
        if (rf >= 16.f && tf <= rf && qy > 0.f) {
            float outer = mosaico_sqrtf(r_out2 - qy2);
            float inner = mosaico_sqrtf(r_in2 - qy2);
            bool left = bx0 < cx;
            float edge = left ? cx - ihx : cx + ihx;
            int lo = (int)(left ? edge - outer : edge + inner) - 1;
            int hi = (int)(left ? edge - inner : edge + outer) + 2;
            if (begin < lo) begin = lo;
            if (end > hi) end = hi;
        }
        for (int px = begin; px < end; ++px) {
            float qx = fabsf((float)px + 0.5f - cx) - ihx;
            uint32_t src = sa, inv = ia;
            uint8_t a = alpha;
            float d;
            if (qx > 0.0f && qy > 0.0f) {
                float d2 = qx * qx + qy2;
                if (d2 >= r_out2 || d2 <= r_in2) continue;
                if (tf >= 1.0f && d2 <= s_out2 && d2 >= s_in2) goto paint;
                d = mosaico_sqrtf(d2) - rf;
            } else {
                d = (qx > qy ? qx : qy) - rf;
            }
            float cov_out = mosaico_clampf(0.5f - d, 0.0f, 1.0f);
            float cov_in = mosaico_clampf(0.5f + d + tf, 0.0f, 1.0f);
            float cov = cov_out < cov_in ? cov_out : cov_in;
            if (cov <= 0.01f) continue;
            a = (uint8_t)(cov * alpha_f);
            if (a <= 3u) continue;
            uint32_t weight = ((uint32_t)a + 4u) >> 3;
            src = pack565_32(color) * weight;
            inv = 32u - weight;
paint:
            row[px] = a >= 252u ? color : blend565_hoisted(row[px], src, inv);
            if (mirror) {
                int right = flip_x - px;
                row[right] = a >= 252u ? color : blend565_hoisted(row[right], src, inv);
                other[px] = a >= 252u ? color : blend565_hoisted(other[px], src, inv);
                other[right] = a >= 252u ? color : blend565_hoisted(other[right], src, inv);
            }
        }
    }
}

void mosaico_gfx_stroke_round_rect(mosaico_canvas_t *c, int x, int y, int w, int h, int r,
                              int thickness, uint16_t color, uint8_t alpha)
{
    if (w <= 0 || h <= 0 || thickness <= 0 || alpha <= 3u) return;
    int max_r = (w < h ? w : h) / 2;
    if (r > max_r) r = max_r;
    if (r < 0) r = 0;

    if (thickness * 2 > w || thickness * 2 > h) {
        mosaico_gfx_fill_round_rect_a(c, x, y, w, h, r, color, alpha);
        return;
    }

    if (r == 0) {
        mosaico_gfx_fill_rect_a(c, x, y, w, thickness, color, alpha);
        mosaico_gfx_fill_rect_a(c, x, y + h - thickness, w, thickness, color, alpha);
        int mid_h = h - 2 * thickness;
        if (mid_h > 0) {
            mosaico_gfx_fill_rect_a(c, x, y + thickness, thickness, mid_h, color, alpha);
            mosaico_gfx_fill_rect_a(c, x + w - thickness, y + thickness, thickness, mid_h, color, alpha);
        }
        return;
    }

    int x0 = mosaico_clampi(x, c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(y, c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(x + w, c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(y + h, c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    int corner = r > thickness ? r : thickness;
    if (corner > max_r) corner = max_r;

    /* 4 non-overlapping straight border segments (zero SDF / zero sqrtf) */
    int mid_w = w - 2 * corner;
    if (mid_w > 0) {
        mosaico_gfx_fill_rect_a(c, x + corner, y, mid_w, thickness, color, alpha);
        mosaico_gfx_fill_rect_a(c, x + corner, y + h - thickness, mid_w, thickness, color, alpha);
    }
    int mid_h = h - 2 * corner;
    if (mid_h > 0) {
        mosaico_gfx_fill_rect_a(c, x, y + corner, thickness, mid_h, color, alpha);
        mosaico_gfx_fill_rect_a(c, x + w - thickness, y + corner, thickness, mid_h, color, alpha);
    }

    /* 4 rounded corner boxes only (fast squared-distance reject inside) */
    float cx = (float)x + (float)w * 0.5f;
    float cy = (float)y + (float)h * 0.5f;
    float ihx = (float)w * 0.5f - (float)r;
    float ihy = (float)h * 0.5f - (float)r;
    float rf = (float)r;
    float tf = (float)thickness;

    /* Pixel centers are half-integers even on odd-sized boxes. For an
     * unclipped stroke, compute coverage once and blend four distinct pixels. */
    bool mirror = x0 == x && y0 == y && x1 == x + w && y1 == y + h;
    stroke_rrect_corner(c, x, y, x + corner, y + corner, cx, cy, ihx, ihy, rf, tf, color, alpha, mirror);
    if (!mirror) {
        stroke_rrect_corner(c, x + w - corner, y, x + w, y + corner, cx, cy, ihx, ihy, rf, tf, color, alpha, false);
        stroke_rrect_corner(c, x, y + h - corner, x + corner, y + h, cx, cy, ihx, ihy, rf, tf, color, alpha, false);
        stroke_rrect_corner(c, x + w - corner, y + h - corner, x + w, y + h, cx, cy, ihx, ihy, rf, tf, color, alpha, false);
    }

    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

void mosaico_gfx_fill_circle(mosaico_canvas_t *c, float cx, float cy, float r, uint16_t color, uint8_t alpha)
{
    if (r <= 0.0f || alpha <= 3u) return;
    int x0 = mosaico_clampi(mosaico_ifloorf(cx - r - 1.0f), c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(mosaico_ifloorf(cy - r - 1.0f), c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(mosaico_iceilf(cx + r + 1.0f), c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(mosaico_iceilf(cy + r + 1.0f), c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    float r_in = r - 0.505f;
    float r_out = r + 0.495f;
    float r_half = r + 0.5f;
    float r_in2 = r_in > 0.0f ? r_in * r_in : -1.0f;
    float r_out2 = r_out * r_out;

    bool opaque = (alpha >= 252u);
    uint32_t a5 = ((uint32_t)alpha + 4u) >> 3;
    uint32_t ia = 32u - a5;
    uint32_t sa = pack565_32(color) * a5;
    float alpha_f = (float)alpha;

    for (int py = y0; py < y1; ++py) {
        float dy = (float)py + 0.5f - cy;
        float dy2 = dy * dy;
        if (dy2 >= r_out2) continue;
        float span_out = mosaico_sqrtf(r_out2 - dy2);
        int sx0 = mosaico_clampi(mosaico_iceilf(cx - span_out - 0.5f), x0, x1);
        int sx1 = mosaico_clampi(mosaico_ifloorf(cx + span_out - 0.5f) + 1, sx0, x1);
        if (sx0 >= sx1) continue;
        uint16_t *row = &c->pixels[py * c->width];
        int ix0 = sx1, ix1 = sx1;
        if (dy2 < r_in2) {
            float span_in = mosaico_sqrtf(r_in2 - dy2);
            ix0 = mosaico_clampi(mosaico_iceilf(cx - span_in - 0.5f), sx0, sx1);
            ix1 = mosaico_clampi(mosaico_ifloorf(cx + span_in - 0.5f) + 1, ix0, sx1);
        }
        for (int px = sx0; px < ix0; ++px) {
            float dx = (float)px + 0.5f - cx;
            float d2 = dx * dx + dy2;
            if (d2 >= r_out2) continue;
            float cov = mosaico_clampf(r_half - mosaico_sqrtf(d2), 0.0f, 1.0f);
            if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
        }
        if (ix0 < ix1) {
            if (opaque) fill_span_solid(row, ix0, ix1, color);
            else fill_span_alpha_pre(row, ix0, ix1, sa, ia);
        }
        for (int px = ix1; px < sx1; ++px) {
            float dx = (float)px + 0.5f - cx;
            float d2 = dx * dx + dy2;
            if (d2 >= r_out2) continue;
            float cov = mosaico_clampf(r_half - mosaico_sqrtf(d2), 0.0f, 1.0f);
            if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
        }
    }
    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

void mosaico_gfx_stroke_circle(mosaico_canvas_t *c, float cx, float cy, float r, float thickness,
                          uint16_t color, uint8_t alpha)
{
    if (r <= 0.0f || thickness <= 0.0f || alpha <= 3u) return;
    float half_t = thickness * 0.5f;
    float ro = r + half_t;
    float ri = r - half_t;
    int x0 = mosaico_clampi(mosaico_ifloorf(cx - ro - 1.0f), c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(mosaico_ifloorf(cy - ro - 1.0f), c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(mosaico_iceilf(cx + ro + 1.0f), c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(mosaico_iceilf(cy + ro + 1.0f), c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    float ro_pad = ro + 0.6f;
    float ro2 = ro_pad * ro_pad;
    float ri_skip = (ri > 0.6f) ? (ri - 0.6f) : 0.0f;
    float ri_skip2 = ri_skip * ri_skip;

    bool has_solid = (half_t > 0.5f);
    float s_in = r - (half_t - 0.5f);
    float s_in2 = (s_in > 0.0f) ? (s_in * s_in) : -1.0f;
    float s_out = r + (half_t - 0.5f);
    float s_out2 = s_out * s_out;

    bool opaque = (alpha >= 252u);
    uint32_t a5 = ((uint32_t)alpha + 4u) >> 3;
    uint32_t ia = 32u - a5;
    uint32_t sa = pack565_32(color) * a5;
    float alpha_f = (float)alpha;

    for (int py = y0; py < y1; ++py) {
        float dy = (float)py + 0.5f - cy;
        float dy2 = dy * dy;
        if (dy2 > ro2) continue;
        uint16_t *row = &c->pixels[py * c->width];
        float span_o = mosaico_sqrtf(ro2 - dy2);
        int sx0 = mosaico_clampi(mosaico_ifloorf(cx - span_o), x0, x1);
        int sx1 = mosaico_clampi(mosaico_iceilf(cx + span_o), x0, x1);
        int hole0 = sx1, hole1 = sx0;
        if (ri_skip > 0.0f && dy2 < ri_skip2) {
            float span_i = mosaico_sqrtf(ri_skip2 - dy2);
            hole0 = mosaico_clampi(mosaico_iceilf(cx - span_i), sx0, sx1);
            hole1 = mosaico_clampi(mosaico_ifloorf(cx + span_i), hole0, sx1);
        }
        for (int px = sx0; px < sx1; ++px) {
            if (px == hole0 && hole0 < hole1) { px = hole1 - 1; continue; }
            float dx = (float)px + 0.5f - cx;
            float d2 = dx * dx + dy2;
            if (d2 > ro2 || d2 < ri_skip2) continue;
            if (has_solid && d2 >= s_in2 && d2 <= s_out2) {
                row[px] = opaque ? color : blend565_hoisted(row[px], sa, ia);
                continue;
            }
            float dist = mosaico_sqrtf(d2);
            float cov = mosaico_clampf(half_t + 0.5f - fabsf(dist - r), 0.0f, 1.0f);
            if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
        }
    }
    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

/* Arc with rounded end caps; 0 deg = 12 o'clock, clockwise positive.
 * Zero atan2f per pixel: O(1) 2D cross-product sector test + squared-radius fast reject. */
void mosaico_gfx_arc(mosaico_canvas_t *c, float cx, float cy, float r, float thickness,
                float start_deg, float sweep_deg, uint16_t color, uint8_t alpha)
{
    if (r <= 0.0f || thickness <= 0.0f || alpha <= 3u || sweep_deg == 0.0f) return;
    if (fabsf(sweep_deg) >= 359.5f) {
        mosaico_gfx_stroke_circle(c, cx, cy, r, thickness, color, alpha);
        return;
    }
    if (sweep_deg < 0.0f) {
        start_deg += sweep_deg;
        sweep_deg = -sweep_deg;
    }
    float half_t = thickness * 0.5f;
    float ro = r + half_t;
    float cap_pad = half_t + 1.5f;

    float a0_rad = (start_deg - 90.0f) * (MOSAICO_PI_F / 180.0f);
    float a1_rad = (start_deg + sweep_deg - 90.0f) * (MOSAICO_PI_F / 180.0f);
    float sx = mosaico_cosf(a0_rad), sy = mosaico_sinf(a0_rad);
    float ex = mosaico_cosf(a1_rad), ey = mosaico_sinf(a1_rad);
    float cap0x = cx + r * sx, cap0y = cy + r * sy;
    float cap1x = cx + r * ex, cap1y = cy + r * ey;
    bool reflex = (sweep_deg > 180.0f);

    /* Exact tight AABB from endpoints plus any cardinal angles spanned by the arc. */
    float minx = cap0x < cap1x ? cap0x : cap1x;
    float maxx = cap0x > cap1x ? cap0x : cap1x;
    float miny = cap0y < cap1y ? cap0y : cap1y;
    float maxy = cap0y > cap1y ? cap0y : cap1y;
    float a0_deg = start_deg - 360.0f * (float)mosaico_ifloorf(start_deg * (1.0f / 360.0f));
    float a1_deg = a0_deg + sweep_deg;
    if (a0_deg <= 0.02f || (a0_deg <= 360.02f && a1_deg >= 359.98f)) {
        if (cy - r < miny) miny = cy - r;
    }
    if ((a0_deg <= 90.02f && a1_deg >= 89.98f) || (a0_deg <= 450.02f && a1_deg >= 449.98f)) {
        if (cx + r > maxx) maxx = cx + r;
    }
    if ((a0_deg <= 180.02f && a1_deg >= 179.98f) || (a0_deg <= 540.02f && a1_deg >= 539.98f)) {
        if (cy + r > maxy) maxy = cy + r;
    }
    if ((a0_deg <= 270.02f && a1_deg >= 269.98f) || (a0_deg <= 630.02f && a1_deg >= 629.98f)) {
        if (cx - r < minx) minx = cx - r;
    }
    int x0 = mosaico_clampi(mosaico_ifloorf(minx - cap_pad), c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(mosaico_ifloorf(miny - cap_pad), c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(mosaico_iceilf(maxx + cap_pad), c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(mosaico_iceilf(maxy + cap_pad), c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    float r_out_pad = ro + 0.6f;
    float r_out_pad2 = r_out_pad * r_out_pad;
    float r_in_pad = (r - half_t > 0.6f) ? (r - half_t - 0.6f) : 0.0f;
    float r_in_pad2 = r_in_pad * r_in_pad;

    bool has_solid = (half_t > 0.5f);
    float s_in = r - (half_t - 0.5f);
    float s_in2 = (s_in > 0.0f) ? (s_in * s_in) : -1.0f;
    float s_out = r + (half_t - 0.5f);
    float s_out2 = s_out * s_out;

    float cap_r = half_t + 0.5f;
    float cap_r2 = cap_r * cap_r;
    float cap_in = half_t - 0.5f;
    float cap_in2 = (cap_in > 0.0f) ? (cap_in * cap_in) : -1.0f;
    bool check_hole = (r_in_pad > 0.0f) && (cx - r_in_pad < (float)x1) && (cx + r_in_pad > (float)x0);

    bool opaque = (alpha >= 252u);
    uint32_t a5 = ((uint32_t)alpha + 4u) >> 3;
    uint32_t ia = 32u - a5;
    uint32_t sa = pack565_32(color) * a5;
    float alpha_f = (float)alpha;

    for (int py = y0; py < y1; ++py) {
        float fy = (float)py + 0.5f;
        float dy = fy - cy;
        float dy2 = dy * dy;
        if (dy2 > r_out_pad2) continue;
        uint16_t *row = &c->pixels[py * c->width];
        float span_o = mosaico_sqrtf(r_out_pad2 - dy2);
        int sx0 = mosaico_clampi(mosaico_ifloorf(cx - span_o), x0, x1);
        int sx1 = mosaico_clampi(mosaico_iceilf(cx + span_o), x0, x1);
        int hole0 = sx1, hole1 = sx0;
        if (check_hole && dy2 < r_in_pad2) {
            float span_i = mosaico_sqrtf(r_in_pad2 - dy2);
            hole0 = mosaico_clampi(mosaico_iceilf(cx - span_i), sx0, sx1);
            hole1 = mosaico_clampi(mosaico_ifloorf(cx + span_i), hole0, sx1);
        }
        float c0_dy = fy - cap0y;
        float c1_dy = fy - cap1y;
        bool near_cap0_y = (fabsf(c0_dy) <= cap_pad);
        bool near_cap1_y = (fabsf(c1_dy) <= cap_pad);
        float c0_dy2 = c0_dy * c0_dy;
        float c1_dy2 = c1_dy * c1_dy;

        for (int px = sx0; px < sx1; ++px) {
            if (px == hole0 && hole0 < hole1) { px = hole1 - 1; continue; }
            float fx = (float)px + 0.5f;
            float dx = fx - cx;
            float d2 = dx * dx + dy2;
            if (d2 < r_in_pad2 || d2 > r_out_pad2) continue;

            float c0 = sx * dy - sy * dx;
            float c1 = dx * ey - dy * ex;
            bool in_sector = reflex ? (c0 >= 0.0f || c1 >= 0.0f) : (c0 >= 0.0f && c1 >= 0.0f);
            if (in_sector) {
                if (has_solid && d2 >= s_in2 && d2 <= s_out2) {
                    row[px] = opaque ? color : blend565_hoisted(row[px], sa, ia);
                    continue;
                }
                float dist = mosaico_sqrtf(d2);
                float cov = mosaico_clampf(cap_r - fabsf(dist - r), 0.0f, 1.0f);
                if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
            } else if (near_cap0_y || near_cap1_y) {
                float dm2 = cap_r2;
                if (near_cap0_y) {
                    float cdx = fx - cap0x;
                    if (fabsf(cdx) <= cap_pad) {
                        float cd2 = cdx * cdx + c0_dy2;
                        if (cd2 < dm2) dm2 = cd2;
                    }
                }
                if (near_cap1_y) {
                    float cdx = fx - cap1x;
                    if (fabsf(cdx) <= cap_pad) {
                        float cd2 = cdx * cdx + c1_dy2;
                        if (cd2 < dm2) dm2 = cd2;
                    }
                }
                if (dm2 < cap_r2) {
                    if (dm2 <= cap_in2) {
                        row[px] = opaque ? color : blend565_hoisted(row[px], sa, ia);
                    } else {
                        float cov = mosaico_clampf(cap_r - mosaico_sqrtf(dm2), 0.0f, 1.0f);
                        if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
                    }
                }
            }
        }
    }
    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

void mosaico_gfx_line(mosaico_canvas_t *c, float x0, float y0, float x1, float y1,
                 float thickness, uint16_t color, uint8_t alpha)
{
    if (thickness <= 0.0f || alpha <= 3u) return;
    float half_t = thickness * 0.5f;
    float vx = x1 - x0, vy = y1 - y0;
    float len2 = vx * vx + vy * vy;
    if (len2 <= 1e-6f) {
        mosaico_gfx_fill_circle(c, x0, y0, half_t, color, alpha);
        return;
    }

    float r_out = half_t + 0.5f;
    float minx = (x0 < x1 ? x0 : x1) - r_out - 0.5f;
    float maxx = (x0 > x1 ? x0 : x1) + r_out + 0.5f;
    float miny = (y0 < y1 ? y0 : y1) - r_out - 0.5f;
    float maxy = (y0 > y1 ? y0 : y1) + r_out + 0.5f;
    int ix0 = mosaico_clampi(mosaico_ifloorf(minx), c->clip.x0, c->clip.x1);
    int iy0 = mosaico_clampi(mosaico_ifloorf(miny), c->clip.y0, c->clip.y1);
    int ix1 = mosaico_clampi(mosaico_iceilf(maxx), c->clip.x0, c->clip.x1);
    int iy1 = mosaico_clampi(mosaico_iceilf(maxy), c->clip.y0, c->clip.y1);
    if (ix0 >= ix1 || iy0 >= iy1) return;

    float r_out2 = r_out * r_out;
    float r_in = half_t - 0.5f;
    float r_in2 = (r_in > 0.0f) ? (r_in * r_in) : -1.0f;

    bool opaque = (alpha >= 252u);
    uint32_t a5_full = ((uint32_t)alpha + 4u) >> 3;
    uint32_t ia_full = 32u - a5_full;
    uint32_t sa_full = pack565_32(color) * a5_full;
    float alpha_f = (float)alpha;

    /* Fast path: near-horizontal line (solid/AA span fill + tiny end-caps) */
    if (fabsf(vy) < 0.01f) {
        float xa = x0 < x1 ? x0 : x1;
        float xb = x0 < x1 ? x1 : x0;
        float ym = 0.5f * (y0 + y1);
        int body_x0 = mosaico_clampi(mosaico_iceilf(xa - 0.5f), ix0, ix1);
        int body_x1 = mosaico_clampi(mosaico_ifloorf(xb - 0.5f) + 1, body_x0, ix1);
        if (body_x0 < body_x1) {
            int solid_y0 = iy1, solid_y1 = iy0;
            if (half_t >= 0.5f) {
                solid_y0 = mosaico_clampi(mosaico_iceilf(ym - half_t), iy0, iy1);
                solid_y1 = mosaico_clampi(mosaico_ifloorf(ym + half_t - 1.0f) + 1, solid_y0, iy1);
            }
            if (solid_y0 < solid_y1) {
                mosaico_gfx_fill_rect_a(c, body_x0, solid_y0, body_x1 - body_x0, solid_y1 - solid_y0, color, alpha);
            }
            for (int py = iy0; py < iy1; ++py) {
                if (py >= solid_y0 && py < solid_y1) { py = solid_y1 - 1; continue; }
                float d = fabsf((float)py + 0.5f - ym);
                float cov = mosaico_clampf(r_out - d, 0.0f, 1.0f);
                if (cov > 0.01f) {
                    fill_span_alpha(&c->pixels[py * c->width], body_x0, body_x1,
                                    color, (uint8_t)(cov * alpha_f));
                }
            }
        }
        for (int py = iy0; py < iy1; ++py) {
            float dy = (float)py + 0.5f - ym;
            float dy2 = dy * dy;
            if (dy2 >= r_out2) continue;
            uint16_t *row = &c->pixels[py * c->width];
            for (int px = ix0; px < body_x0; ++px) {
                float dx = (float)px + 0.5f - xa;
                float d2 = dx * dx + dy2;
                if (d2 >= r_out2) continue;
                if (d2 <= r_in2) {
                    row[px] = opaque ? color : blend565_hoisted(row[px], sa_full, ia_full);
                } else {
                    float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                    if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
                }
            }
            for (int px = body_x1; px < ix1; ++px) {
                float dx = (float)px + 0.5f - xb;
                float d2 = dx * dx + dy2;
                if (d2 >= r_out2) continue;
                if (d2 <= r_in2) {
                    row[px] = opaque ? color : blend565_hoisted(row[px], sa_full, ia_full);
                } else {
                    float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                    if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
                }
            }
        }
        mosaico_canvas_mark_dirty(c, ix0, iy0, ix1 - ix0, iy1 - iy0);
        return;
    }

    /* Fast path: near-vertical line (solid/AA column fill + tiny end-caps) */
    if (fabsf(vx) < 0.01f) {
        float ya = y0 < y1 ? y0 : y1;
        float yb = y0 < y1 ? y1 : y0;
        float xm = 0.5f * (x0 + x1);
        int body_y0 = mosaico_clampi(mosaico_iceilf(ya - 0.5f), iy0, iy1);
        int body_y1 = mosaico_clampi(mosaico_ifloorf(yb - 0.5f) + 1, body_y0, iy1);
        if (body_y0 < body_y1) {
            int solid_x0 = ix1, solid_x1 = ix0;
            if (half_t >= 0.5f) {
                solid_x0 = mosaico_clampi(mosaico_iceilf(xm - half_t), ix0, ix1);
                solid_x1 = mosaico_clampi(mosaico_ifloorf(xm + half_t - 1.0f) + 1, solid_x0, ix1);
            }
            if (solid_x0 < solid_x1) {
                mosaico_gfx_fill_rect_a(c, solid_x0, body_y0, solid_x1 - solid_x0, body_y1 - body_y0, color, alpha);
            }
            int stride = c->width;
            for (int px = ix0; px < ix1; ++px) {
                if (px >= solid_x0 && px < solid_x1) { px = solid_x1 - 1; continue; }
                float d = fabsf((float)px + 0.5f - xm);
                float cov = mosaico_clampf(r_out - d, 0.0f, 1.0f);
                if (cov <= 0.01f) continue;
                uint8_t ca = (uint8_t)(cov * alpha_f);
                if (ca <= 3u) continue;
                uint16_t *p = &c->pixels[body_y0 * stride + px];
                int n = body_y1 - body_y0;
                if (ca >= 252u) {
                    while (n-- > 0) { *p = color; p += stride; }
                } else {
                    uint32_t ca5 = ((uint32_t)ca + 4u) >> 3;
                    uint32_t cia = 32u - ca5;
                    uint32_t csa = pack565_32(color) * ca5;
                    while (n-- > 0) { *p = blend565_hoisted(*p, csa, cia); p += stride; }
                }
            }
        }
        for (int py = iy0; py < body_y0; ++py) {
            float dy = (float)py + 0.5f - ya;
            float dy2 = dy * dy;
            if (dy2 >= r_out2) continue;
            uint16_t *row = &c->pixels[py * c->width];
            for (int px = ix0; px < ix1; ++px) {
                float dx = (float)px + 0.5f - xm;
                float d2 = dx * dx + dy2;
                if (d2 >= r_out2) continue;
                if (d2 <= r_in2) {
                    row[px] = opaque ? color : blend565_hoisted(row[px], sa_full, ia_full);
                } else {
                    float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                    if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
                }
            }
        }
        for (int py = body_y1; py < iy1; ++py) {
            float dy = (float)py + 0.5f - yb;
            float dy2 = dy * dy;
            if (dy2 >= r_out2) continue;
            uint16_t *row = &c->pixels[py * c->width];
            for (int px = ix0; px < ix1; ++px) {
                float dx = (float)px + 0.5f - xm;
                float d2 = dx * dx + dy2;
                if (d2 >= r_out2) continue;
                if (d2 <= r_in2) {
                    row[px] = opaque ? color : blend565_hoisted(row[px], sa_full, ia_full);
                } else {
                    float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                    if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
                }
            }
        }
        mosaico_canvas_mark_dirty(c, ix0, iy0, ix1 - ix0, iy1 - iy0);
        return;
    }

    /* Diagonal line: major-axis banded scan; linear signed distance skips sqrtf in body. */
    float len = mosaico_sqrtf(len2);
    float inv_len = 1.0f / len;
    float inv_len2 = inv_len * inv_len;
    float vx_inv = vx * inv_len2;
    float vy_inv = vy * inv_len2;
    float nx = vx * inv_len;
    float ny = vy * inv_len;

    if (fabsf(vx) >= fabsf(vy)) {
        float slope = vy / vx;
        float band = (r_out + 0.05f) * (len / fabsf(vx));
        int stride = c->width;
        for (int px = ix0; px < ix1; ++px) {
            float fx = (float)px + 0.5f;
            float dx0 = fx - x0;
            float y_mid = y0 + dx0 * slope;
            int py0 = mosaico_clampi(mosaico_iceilf(y_mid - band - 0.5f), iy0, iy1);
            int py1 = mosaico_clampi(mosaico_ifloorf(y_mid + band - 0.5f) + 1, py0, iy1);
            if (py0 >= py1) continue;
            float dy0 = (float)py0 + 0.5f - y0;
            float t_raw = dx0 * vx_inv + dy0 * vy_inv;
            float p_dist = dx0 * ny - dy0 * nx;
            uint16_t *p = &c->pixels[py0 * stride + px];
            for (int py = py0; py < py1; ++py, t_raw += vy_inv, p_dist -= nx, p += stride) {
                if (t_raw > 0.0f && t_raw < 1.0f) {
                    float ad = fabsf(p_dist);
                    if (ad < r_out) {
                        if (ad <= r_in) {
                            *p = opaque ? color : blend565_hoisted(*p, sa_full, ia_full);
                        } else {
                            float cov = mosaico_clampf(r_out - ad, 0.0f, 1.0f);
                            if (cov > 0.01f) *p = mosaico_blend565(*p, color, (uint8_t)(cov * alpha_f));
                        }
                    }
                } else {
                    float dx = (t_raw <= 0.0f) ? dx0 : (fx - x1);
                    float dy = (float)py + 0.5f - ((t_raw <= 0.0f) ? y0 : y1);
                    float d2 = dx * dx + dy * dy;
                    if (d2 < r_out2) {
                        if (d2 <= r_in2) {
                            *p = opaque ? color : blend565_hoisted(*p, sa_full, ia_full);
                        } else {
                            float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                            if (cov > 0.01f) *p = mosaico_blend565(*p, color, (uint8_t)(cov * alpha_f));
                        }
                    }
                }
            }
        }
    } else {
        float inv_slope = vx / vy;
        float band = (r_out + 0.05f) * (len / fabsf(vy));
        for (int py = iy0; py < iy1; ++py) {
            float fy = (float)py + 0.5f;
            float dy0 = fy - y0;
            float x_mid = x0 + dy0 * inv_slope;
            int px0 = mosaico_clampi(mosaico_iceilf(x_mid - band - 0.5f), ix0, ix1);
            int px1 = mosaico_clampi(mosaico_ifloorf(x_mid + band - 0.5f) + 1, px0, ix1);
            if (px0 >= px1) continue;
            float dx0 = (float)px0 + 0.5f - x0;
            float t_raw = dx0 * vx_inv + dy0 * vy_inv;
            float p_dist = dx0 * ny - dy0 * nx;
            uint16_t *row = &c->pixels[py * c->width];
            for (int px = px0; px < px1; ++px, t_raw += vx_inv, p_dist += ny) {
                if (t_raw > 0.0f && t_raw < 1.0f) {
                    float ad = fabsf(p_dist);
                    if (ad < r_out) {
                        if (ad <= r_in) {
                            row[px] = opaque ? color : blend565_hoisted(row[px], sa_full, ia_full);
                        } else {
                            float cov = mosaico_clampf(r_out - ad, 0.0f, 1.0f);
                            if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
                        }
                    }
                } else {
                    float dx = (float)px + 0.5f - ((t_raw <= 0.0f) ? x0 : x1);
                    float dy = (t_raw <= 0.0f) ? dy0 : (fy - y1);
                    float d2 = dx * dx + dy * dy;
                    if (d2 < r_out2) {
                        if (d2 <= r_in2) {
                            row[px] = opaque ? color : blend565_hoisted(row[px], sa_full, ia_full);
                        } else {
                            float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                            if (cov > 0.01f) row[px] = mosaico_blend565(row[px], color, (uint8_t)(cov * alpha_f));
                        }
                    }
                }
            }
        }
    }
    mosaico_canvas_mark_dirty(c, ix0, iy0, ix1 - ix0, iy1 - iy0);
}

void mosaico_gfx_fill_tri(mosaico_canvas_t *c, float x0, float y0, float x1, float y1,
                     float x2, float y2, uint16_t color, uint8_t alpha)
{
    if (alpha <= 3u) return;
    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (fabsf(area) < 1e-4f) return;

    /* Sort vertices by Y: y0 <= y1 <= y2 */
    if (y0 > y1) { float tx = x0, ty = y0; x0 = x1; y0 = y1; x1 = tx; y1 = ty; }
    if (y1 > y2) { float tx = x1, ty = y1; x1 = x2; y1 = y2; x2 = tx; y2 = ty; }
    if (y0 > y1) { float tx = x0, ty = y0; x0 = x1; y0 = y1; x1 = tx; y1 = ty; }

    float dy02 = y2 - y0;
    if (dy02 < 1e-4f) return;

    int iy0 = mosaico_clampi(mosaico_iceilf(y0 - 0.5f), c->clip.y0, c->clip.y1);
    int iy1 = mosaico_clampi(mosaico_ifloorf(y2 - 0.5f) + 1, iy0, c->clip.y1);
    if (iy0 >= iy1) return;

    float minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    float maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int ix0 = mosaico_clampi(mosaico_ifloorf(minx), c->clip.x0, c->clip.x1);
    int ix1 = mosaico_clampi(mosaico_iceilf(maxx), c->clip.x0, c->clip.x1);
    if (ix0 >= ix1) return;

    float dy01 = y1 - y0;
    float dy12 = y2 - y1;
    float dx02 = (x2 - x0) / dy02;
    float dx01 = (dy01 > 1e-5f) ? ((x1 - x0) / dy01) : 0.0f;
    float dx12 = (dy12 > 1e-5f) ? ((x2 - x1) / dy12) : 0.0f;

    bool opaque = (alpha >= 252u);
    uint32_t a5 = ((uint32_t)alpha + 4u) >> 3;
    uint32_t ia = 32u - a5;
    uint32_t sa = pack565_32(color) * a5;

    int iy_mid = mosaico_clampi(mosaico_iceilf(y1 - 0.5f), iy0, iy1);
    int cx0 = c->clip.x0, cx1 = c->clip.x1, cw = c->width;
    if (opaque) {
        if (dy01 > 1e-5f) {
            for (int py = iy0; py < iy_mid; ++py) {
                float d = (float)py + 0.5f - y0;
                float xa = x0 + d * dx02, xb = x0 + d * dx01;
                float xl = xa < xb ? xa : xb, xr = xa < xb ? xb : xa;
                int sx0 = mosaico_clampi(mosaico_iceilf(xl - 0.5f), cx0, cx1);
                int sx1 = mosaico_clampi(mosaico_ifloorf(xr - 0.5f) + 1, sx0, cx1);
                if (sx0 < sx1) fill_span_solid(&c->pixels[py * cw], sx0, sx1, color);
            }
        }
        int bstart = (dy01 > 1e-5f) ? iy_mid : iy0;
        for (int py = bstart; py < iy1; ++py) {
            float fy = (float)py + 0.5f;
            float xa = x0 + (fy - y0) * dx02;
            float xb = (dy12 > 1e-5f) ? (x1 + (fy - y1) * dx12) : x1;
            float xl = xa < xb ? xa : xb, xr = xa < xb ? xb : xa;
            int sx0 = mosaico_clampi(mosaico_iceilf(xl - 0.5f), cx0, cx1);
            int sx1 = mosaico_clampi(mosaico_ifloorf(xr - 0.5f) + 1, sx0, cx1);
            if (sx0 < sx1) fill_span_solid(&c->pixels[py * cw], sx0, sx1, color);
        }
    } else {
        if (dy01 > 1e-5f) {
            for (int py = iy0; py < iy_mid; ++py) {
                float d = (float)py + 0.5f - y0;
                float xa = x0 + d * dx02, xb = x0 + d * dx01;
                float xl = xa < xb ? xa : xb, xr = xa < xb ? xb : xa;
                int sx0 = mosaico_clampi(mosaico_iceilf(xl - 0.5f), cx0, cx1);
                int sx1 = mosaico_clampi(mosaico_ifloorf(xr - 0.5f) + 1, sx0, cx1);
                if (sx0 < sx1) fill_span_alpha_pre(&c->pixels[py * cw], sx0, sx1, sa, ia);
            }
        }
        int bstart = (dy01 > 1e-5f) ? iy_mid : iy0;
        for (int py = bstart; py < iy1; ++py) {
            float fy = (float)py + 0.5f;
            float xa = x0 + (fy - y0) * dx02;
            float xb = (dy12 > 1e-5f) ? (x1 + (fy - y1) * dx12) : x1;
            float xl = xa < xb ? xa : xb, xr = xa < xb ? xb : xa;
            int sx0 = mosaico_clampi(mosaico_iceilf(xl - 0.5f), cx0, cx1);
            int sx1 = mosaico_clampi(mosaico_ifloorf(xr - 0.5f) + 1, sx0, cx1);
            if (sx0 < sx1) fill_span_alpha_pre(&c->pixels[py * cw], sx0, sx1, sa, ia);
        }
    }
    mosaico_canvas_mark_dirty(c, ix0, iy0, ix1 - ix0, iy1 - iy0);
}

void mosaico_gfx_fill_vgrad_round_rect(mosaico_canvas_t *c, int x, int y, int w, int h, int r,
                                  uint32_t top_rgb, uint32_t bot_rgb)
{
    if (w <= 0 || h <= 0) return;
    int max_r = (w < h ? w : h) / 2;
    if (r > max_r) r = max_r;
    if (r < 0) r = 0;
    int x0 = mosaico_clampi(x, c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(y, c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(x + w, c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(y + h, c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    float cx = (float)x + (float)w * 0.5f;
    float cy = (float)y + (float)h * 0.5f;
    float ihx = (float)w * 0.5f - (float)r;
    float ihy = (float)h * 0.5f - (float)r;
    float rf = (float)r;
    float r_in = rf - 0.5f;
    float r_in2 = (r_in > 0.0f) ? (r_in * r_in) : -1.0f;
    float r_out = rf + 0.5f;
    float r_out2 = r_out * r_out;

    int top_end = y + r;
    int bot_start = y + h - r;
    int mid_l = mosaico_clampi(x + r, x0, x1);
    int mid_r = mosaico_clampi(x + w - r, mid_l, x1);
    int denom = h > 1 ? h - 1 : 1;

    for (int py = y0; py < y1; ++py) {
        uint8_t t = (uint8_t)mosaico_clampi(((py - y) * 255) / denom, 0, 255);
        uint16_t col = mosaico_lerp_rgb(top_rgb, bot_rgb, t);
        uint16_t *row = &c->pixels[py * c->width];
        if (r == 0 || (py >= top_end && py < bot_start)) {
            fill_span_solid(row, x0, x1, col);
            continue;
        }
        float qy = fabsf((float)py + 0.5f - cy) - ihy;
        float qy2 = qy * qy;
        float lc = cx - ihx;
        float rc = cx + ihx;
        float dx_out = (r_out2 > qy2) ? mosaico_sqrtf(r_out2 - qy2) : -1.0f;
        float dx_in = (r_in2 > qy2) ? mosaico_sqrtf(r_in2 - qy2) : -1.0f;
        int lx_out = (dx_out >= 0.0f) ? mosaico_clampi(mosaico_ifloorf(lc - dx_out) - 1, x0, mid_l) : mid_l;
        int lx_in = (dx_in >= 0.0f) ? mosaico_clampi(mosaico_iceilf(lc - dx_in) + 1, lx_out, mid_l) : mid_l;
        int rx_out = (dx_out >= 0.0f) ? mosaico_clampi(mosaico_iceilf(rc + dx_out) + 1, mid_r, x1) : mid_r;
        int rx_in = (dx_in >= 0.0f) ? mosaico_clampi(mosaico_ifloorf(rc + dx_in) - 1, mid_r, rx_out) : mid_r;
        /* Left corner AA */
        for (int px = lx_out; px < lx_in; ++px) {
            float qx = fabsf((float)px + 0.5f - cx) - ihx;
            float d2 = qx * qx + qy2;
            if (d2 <= r_in2) row[px] = col;
            else if (d2 < r_out2) {
                float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                row[px] = mosaico_blend565(row[px], col, (uint8_t)(cov * 255.0f));
            }
        }
        /* Solid interior span (includes solid region inside both corner arcs) */
        if (lx_in < rx_in) {
            fill_span_solid(row, lx_in, rx_in, col);
        }
        /* Right corner AA */
        for (int px = rx_in; px < rx_out; ++px) {
            float qx = fabsf((float)px + 0.5f - cx) - ihx;
            float d2 = qx * qx + qy2;
            if (d2 <= r_in2) row[px] = col;
            else if (d2 < r_out2) {
                float cov = mosaico_clampf(r_out - mosaico_sqrtf(d2), 0.0f, 1.0f);
                row[px] = mosaico_blend565(row[px], col, (uint8_t)(cov * 255.0f));
            }
        }
    }
    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

void mosaico_gfx_blit_rgb565_fit_ex(mosaico_canvas_t *c, int dst_x, int dst_y, int dst_w, int dst_h,
                               const uint16_t *src, int src_w, int src_h, bool mirror_x)
{
    if (!src || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;
    int x0 = mosaico_clampi(dst_x, c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(dst_y, c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(dst_x + dst_w, c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(dst_y + dst_h, c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    int span_w = x1 - x0;
    if (!mirror_x && dst_w == src_w) {
        int sx_off = x0 - dst_x;
        size_t copy_bytes = (size_t)span_w * 2u;
        for (int py = y0; py < y1; ++py) {
            int sy = ((py - dst_y) * src_h) / dst_h;
            memcpy(c->pixels + py * c->width + x0, src + sy * src_w + sx_off, copy_bytes);
        }
        mosaico_canvas_mark_dirty(c, x0, y0, span_w, y1 - y0);
        return;
    }

    if (span_w <= 480) {
        uint16_t xmap[480];
        for (int i = 0; i < span_w; ++i) {
            int sx = ((x0 + i - dst_x) * src_w) / dst_w;
            if (mirror_x) sx = (src_w - 1) - sx;
            xmap[i] = (uint16_t)sx;
        }
        int prev_sy = -1;
        const uint16_t *prev_dp = NULL;
        size_t copy_bytes = (size_t)span_w * 2u;
        for (int py = y0; py < y1; ++py) {
            int sy = ((py - dst_y) * src_h) / dst_h;
            uint16_t *dp = c->pixels + py * c->width + x0;
            if (sy == prev_sy) {
                memcpy(dp, prev_dp, copy_bytes);
                continue;
            }
            const uint16_t *srow = src + sy * src_w;
            int i = 0;
            for (; i + 3 < span_w; i += 4) {
                dp[i]     = srow[xmap[i]];
                dp[i + 1] = srow[xmap[i + 1]];
                dp[i + 2] = srow[xmap[i + 2]];
                dp[i + 3] = srow[xmap[i + 3]];
            }
            for (; i < span_w; ++i) {
                dp[i] = srow[xmap[i]];
            }
            prev_sy = sy;
            prev_dp = dp;
        }
    } else {
        for (int py = y0; py < y1; ++py) {
            int sy = ((py - dst_y) * src_h) / dst_h;
            const uint16_t *srow = src + sy * src_w;
            uint16_t *drow = c->pixels + py * c->width;
            for (int px = x0; px < x1; ++px) {
                int sx = ((px - dst_x) * src_w) / dst_w;
                if (mirror_x) sx = (src_w - 1) - sx;
                drow[px] = srow[sx];
            }
        }
    }
    mosaico_canvas_mark_dirty(c, x0, y0, span_w, y1 - y0);
}

void mosaico_gfx_blit_rgb565_fit(mosaico_canvas_t *c, int dst_x, int dst_y, int dst_w, int dst_h,
                            const uint16_t *src, int src_w, int src_h)
{
    mosaico_gfx_blit_rgb565_fit_ex(c, dst_x, dst_y, dst_w, dst_h, src, src_w, src_h, false);
}

void mosaico_gfx_blit_alpha4(mosaico_canvas_t *c, int dst_x, int dst_y,
                        const uint8_t *alpha4, int gw, int gh, uint16_t color, uint8_t alpha)
{
    mosaico_gfx_blit_alpha4_ex(c, dst_x, dst_y, alpha4, gw, gh, color, alpha, 0);
}

void mosaico_gfx_blit_alpha4_ex(mosaico_canvas_t *c, int dst_x, int dst_y, const uint8_t *alpha4,
                           int gw, int gh, uint16_t color, uint8_t alpha, size_t rle_size)
{
    if (!c || !alpha4 || gw <= 0 || gh <= 0 || alpha <= 3u) return;
    if (rle_size && gw > UINT8_MAX) return;
    int x0 = mosaico_clampi(dst_x, c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(dst_y, c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(dst_x + gw, c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(dst_y + gh, c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    /* Precompute 4-bit nibble -> 5-bit alpha (0..32) and hoisted src*a (zero div per pixel) */
    uint8_t a5[16];
    uint32_t sa[16];
    uint32_t s_packed = pack565_32(color);
    /* A4 * alpha / 15 rounded to A8, then to A5. Combining both
     * floors gives (i * alpha + 67) / 120, exact for all 4096 pairs.
     * The reciprocal is exact through 3892, the largest numerator. */
    for (unsigned i = 0; i < 16; ++i) {
        unsigned a = ((i * alpha + 67u) * 34953u) >> 22;
        a5[i] = (uint8_t)a;
        sa[i] = s_packed * a;
    }

    int stride_bytes = (gw + 1) >> 1;
    int gx0 = x0 - dst_x;
    int gx1 = x1 - dst_x;

    const uint8_t *src = alpha4;
    const uint8_t *end = src + rle_size;
    uint8_t row[MOSAICO_A4_ROW_BYTES];
    for (int py = rle_size ? dst_y : y0; py < y1; ++py) {
        const uint8_t *srow;
        if (!rle_size) {
            srow = alpha4 + (py - dst_y) * stride_bytes;
        } else if (py < y0 || gx0 || gx1 != gw) {
            /* Only clipped glyphs need a scratch row. */
            src = mosaico_a4_unpack_row(src, end, py < y0 ? NULL : row, stride_bytes);
            if (!src) return;
            if (py < y0) continue;
            srow = row;
        } else {
            /* Stream complete rows, skipping transparent spans in one step. */
            uint16_t *dst = c->pixels + py * c->width + x0;
            for (int i = 0; i < gw;) {
                uint8_t b;
                int n = mosaico_a4_read_run(&src, end, &b);
                int stop = i + 2 * n;
                if (!n || stop > gw + 1) return;
                if (b == 255) {
                    if (stop > gw) stop = gw;
                    if (a5[15] == 32) {
                        for (int j = i; j < stop; ++j) dst[j] = color;
                    } else {
                        for (int j = i; j < stop; ++j)
                            dst[j] = blend565_hoisted(dst[j], sa[15], 32u - a5[15]);
                    }
                } else if (b) {
                    unsigned hi = b >> 4, lo = b & 15;
                    dst[i] = blend565_hoisted(dst[i], sa[hi], 32u - a5[hi]);
                    if (i + 1 < gw)
                        dst[i + 1] = blend565_hoisted(dst[i + 1], sa[lo], 32u - a5[lo]);
                }
                i = stop;
            }
            continue;
        }
        uint16_t *dp = c->pixels + py * c->width + x0;
        int gx = gx0;

        /* Leading odd nibble */
        if ((gx & 1) != 0 && gx < gx1) {
            uint8_t n = srow[gx >> 1] & 0x0Fu;
            uint8_t a = a5[n];
            if (a >= 32u) *dp = color;
            else if (a != 0u) *dp = blend565_hoisted(*dp, sa[n], 32u - a);
            gx++;
            dp++;
        }

        /* Fast byte-pair loop: skip zero bytes (2 pixels at once) */
        const uint8_t *sp = srow + (gx >> 1);
        int pairs = (gx1 - gx) >> 1;
        while (pairs-- > 0) {
            uint8_t byte = *sp++;
            if (byte != 0u) {
                uint8_t hi = byte >> 4;
                uint8_t ah = a5[hi];
                if (ah >= 32u) dp[0] = color;
                else if (ah != 0u) dp[0] = blend565_hoisted(dp[0], sa[hi], 32u - ah);

                uint8_t lo = byte & 0x0Fu;
                uint8_t al = a5[lo];
                if (al >= 32u) dp[1] = color;
                else if (al != 0u) dp[1] = blend565_hoisted(dp[1], sa[lo], 32u - al);
            }
            dp += 2;
        }

        /* Trailing odd nibble */
        if (((gx1 - gx) & 1) != 0) {
            uint8_t n = (*sp) >> 4;
            uint8_t a = a5[n];
            if (a >= 32u) *dp = color;
            else if (a != 0u) *dp = blend565_hoisted(*dp, sa[n], 32u - a);
        }
    }
    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

void mosaico_gfx_blit_alpha8_scaled(mosaico_canvas_t *c, int dst_x, int dst_y, int dst_w, int dst_h,
                               const uint8_t *alpha8_origin, int src_stride,
                               int src_w, int src_h, uint16_t color, uint8_t alpha)
{
    if (!c || !alpha8_origin || dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0 ||
        src_stride < src_w || alpha <= 3u) {
        return;
    }
    int x0 = mosaico_clampi(dst_x, c->clip.x0, c->clip.x1);
    int y0 = mosaico_clampi(dst_y, c->clip.y0, c->clip.y1);
    int x1 = mosaico_clampi(dst_x + dst_w, c->clip.x0, c->clip.x1);
    int y1 = mosaico_clampi(dst_y + dst_h, c->clip.y0, c->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    uint32_t s_packed = pack565_32(color);
    bool full_alpha = (alpha >= 252u);

    if (dst_w == src_w && dst_h == src_h) {
        for (int py = y0; py < y1; ++py) {
            const uint8_t *srow = alpha8_origin + (py - dst_y) * src_stride;
            uint16_t *dp = c->pixels + py * c->width + x0;
            for (int px = x0; px < x1; ++px) {
                uint32_t cov = srow[px - dst_x];
                if (cov <= 3u) { dp++; continue; }
                uint32_t a8 = full_alpha ? cov : (((cov * (uint32_t)alpha + 127u) * 32897u) >> 23);
                uint32_t a5 = (a8 + 4u) >> 3;
                if (a5 >= 32u) *dp = color;
                else if (a5 != 0u) *dp = blend565_hoisted(*dp, s_packed * a5, 32u - a5);
                dp++;
            }
        }
    } else {
        /* Pure-integer 8.8 fixed-point 2x2 bilinear sample strictly clamped to [0..src-1].
         * Hoist per-column division out of the row loop for typical glyphs (span_w <= 128). */
        int span_w = x1 - x0;
        uint16_t sx0_tab[128], sx1_tab[128];
        uint8_t wx_tab[128];
        bool use_tab = (span_w <= 128 && src_w <= 65535);
        if (use_tab) {
            for (int i = 0; i < span_w; ++i) {
                int fx_fp = ((x0 + i - dst_x) * 2 + 1) * src_w * 128 / dst_w - 128;
                if (fx_fp < 0) fx_fp = 0;
                int sx0 = fx_fp >> 8;
                int wx = fx_fp & 255;
                if (sx0 >= src_w - 1) { sx0 = src_w - 1; wx = 0; }
                sx0_tab[i] = (uint16_t)sx0;
                sx1_tab[i] = (uint16_t)((sx0 + 1 < src_w) ? (sx0 + 1) : sx0);
                wx_tab[i] = (uint8_t)wx;
            }
        }
        for (int py = y0; py < y1; ++py) {
            int fy_fp = ((py - dst_y) * 2 + 1) * src_h * 128 / dst_h - 128;
            if (fy_fp < 0) fy_fp = 0;
            int sy0 = fy_fp >> 8;
            int wy = fy_fp & 255;
            if (sy0 >= src_h - 1) { sy0 = src_h - 1; wy = 0; }
            int sy1 = (sy0 + 1 < src_h) ? (sy0 + 1) : sy0;
            const uint8_t *r0 = alpha8_origin + sy0 * src_stride;
            const uint8_t *r1 = alpha8_origin + sy1 * src_stride;
            uint16_t *dp = c->pixels + py * c->width + x0;
            uint32_t uwy = (uint32_t)wy;
            uint32_t iwy = 256u - uwy;

            if (use_tab) {
                for (int i = 0; i < span_w; ++i) {
                    uint32_t sx0 = sx0_tab[i];
                    uint32_t sx1 = sx1_tab[i];
                    uint32_t wx = wx_tab[i];
                    uint32_t iwx = 256u - wx;
                    uint32_t top_v = (uint32_t)r0[sx0] * iwx + (uint32_t)r0[sx1] * wx;
                    uint32_t bot_v = (uint32_t)r1[sx0] * iwx + (uint32_t)r1[sx1] * wx;
                    uint32_t cov = (top_v * iwy + bot_v * uwy + 32768u) >> 16;
                    if (cov <= 3u) { dp++; continue; }
                    uint32_t a8 = full_alpha ? cov : (((cov * (uint32_t)alpha + 127u) * 32897u) >> 23);
                    uint32_t a5 = (a8 + 4u) >> 3;
                    if (a5 >= 32u) *dp = color;
                    else if (a5 != 0u) *dp = blend565_hoisted(*dp, s_packed * a5, 32u - a5);
                    dp++;
                }
            } else {
                for (int px = x0; px < x1; ++px) {
                    int fx_fp = ((px - dst_x) * 2 + 1) * src_w * 128 / dst_w - 128;
                    if (fx_fp < 0) fx_fp = 0;
                    int sx0 = fx_fp >> 8;
                    int wx = fx_fp & 255;
                    if (sx0 >= src_w - 1) { sx0 = src_w - 1; wx = 0; }
                    int sx1 = (sx0 + 1 < src_w) ? (sx0 + 1) : sx0;
                    int iwx = 256 - wx;

                    uint32_t top_v = (uint32_t)r0[sx0] * (uint32_t)iwx + (uint32_t)r0[sx1] * (uint32_t)wx;
                    uint32_t bot_v = (uint32_t)r1[sx0] * (uint32_t)iwx + (uint32_t)r1[sx1] * (uint32_t)wx;
                    uint32_t cov = (top_v * iwy + bot_v * uwy + 32768u) >> 16;
                    if (cov <= 3u) { dp++; continue; }
                    uint32_t a8 = full_alpha ? cov : (((cov * (uint32_t)alpha + 127u) * 32897u) >> 23);
                    uint32_t a5 = (a8 + 4u) >> 3;
                    if (a5 >= 32u) *dp = color;
                    else if (a5 != 0u) *dp = blend565_hoisted(*dp, s_packed * a5, 32u - a5);
                    dp++;
                }
            }
        }
    }
    mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
}

static inline uint16_t px_blend_mode(uint16_t dst, uint16_t src,
                                     mosaico_blend_mode_t mode, uint8_t alpha)
{
    uint16_t out = src;
    if (mode == MOSAICO_BLEND_LIGHTEN) {
        uint32_t dr = (dst >> 11) & 31u, dg = (dst >> 5) & 63u, db = dst & 31u;
        uint32_t sr = (src >> 11) & 31u, sg = (src >> 5) & 63u, sb = src & 31u;
        uint32_t r = (sr > dr) ? sr : dr;
        uint32_t g = (sg > dg) ? sg : dg;
        uint32_t b = (sb > db) ? sb : db;
        out = (uint16_t)((r << 11) | (g << 5) | b);
    } else if (mode == MOSAICO_BLEND_MULTIPLY) {
        uint32_t dr = (dst >> 11) & 31u, dg = (dst >> 5) & 63u, db = dst & 31u;
        uint32_t sr = (src >> 11) & 31u, sg = (src >> 5) & 63u, sb = src & 31u;
        uint32_t r = (dr * sr + 15u) / 31u;
        uint32_t g = (dg * sg + 31u) / 63u;
        uint32_t b = (db * sb + 15u) / 31u;
        out = (uint16_t)((r << 11) | (g << 5) | b);
    }
    if (alpha >= 254u) return out;
    if (alpha == 0u) return dst;
    return mosaico_blend565(dst, out, alpha);
}

static inline uint16_t px_shade(uint16_t c, uint16_t scale_256)
{
    if (scale_256 >= 256u) return c;
    uint32_t r = (((c >> 11) & 31u) * scale_256) >> 8;
    uint32_t g = (((c >> 5) & 63u) * scale_256) >> 8;
    uint32_t b = ((c & 31u) * scale_256) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void mosaico_gfx_blit_rgb565_ex(mosaico_canvas_t *fb, const uint16_t *src, int sw, int sh,
                                int dx, int dy, mosaico_blend_mode_t blend, uint8_t alpha)
{
    if (!fb || !fb->pixels || !src || sw <= 0 || sh <= 0 || alpha == 0u) return;
    int x0 = mosaico_clampi(dx, fb->clip.x0, fb->clip.x1);
    int y0 = mosaico_clampi(dy, fb->clip.y0, fb->clip.y1);
    int x1 = mosaico_clampi(dx + sw, fb->clip.x0, fb->clip.x1);
    int y1 = mosaico_clampi(dy + sh, fb->clip.y0, fb->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    mosaico_canvas_mark_dirty(fb, x0, y0, x1 - x0, y1 - y0);
    int w = x1 - x0;
    int sx0 = x0 - dx;
    if (blend == MOSAICO_BLEND_OPAQUE && alpha >= 254u) {
        for (int y = y0; y < y1; ++y) {
            memcpy(&fb->pixels[(size_t)y * (size_t)fb->width + (size_t)x0],
                   &src[(size_t)(y - dy) * (size_t)sw + (size_t)sx0],
                   (size_t)w * sizeof(uint16_t));
        }
        return;
    }
    for (int y = y0; y < y1; ++y) {
        uint16_t *drow = &fb->pixels[(size_t)y * (size_t)fb->width + (size_t)x0];
        const uint16_t *srow = &src[(size_t)(y - dy) * (size_t)sw + (size_t)sx0];
        for (int x = 0; x < w; ++x) {
            drow[x] = px_blend_mode(drow[x], srow[x], blend, alpha);
        }
    }
}

void mosaico_gfx_blit_rgb565_scaled(mosaico_canvas_t *fb, const uint16_t *src, int sw, int sh,
                                    int dx, int dy, int dw, int dh,
                                    mosaico_blend_mode_t blend, uint8_t alpha)
{
    if (!fb || !fb->pixels || !src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || alpha == 0u) return;
    if (dw == sw && dh == sh) {
        mosaico_gfx_blit_rgb565_ex(fb, src, sw, sh, dx, dy, blend, alpha);
        return;
    }
    int x0 = mosaico_clampi(dx, fb->clip.x0, fb->clip.x1);
    int y0 = mosaico_clampi(dy, fb->clip.y0, fb->clip.y1);
    int x1 = mosaico_clampi(dx + dw, fb->clip.x0, fb->clip.x1);
    int y1 = mosaico_clampi(dy + dh, fb->clip.y0, fb->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    mosaico_canvas_mark_dirty(fb, x0, y0, x1 - x0, y1 - y0);
    uint32_t step_x = ((uint32_t)sw << 16) / (uint32_t)dw;
    uint32_t step_y = ((uint32_t)sh << 16) / (uint32_t)dh;
    uint32_t sy_fp = (uint32_t)(y0 - dy) * step_y;
    uint32_t sx_start = (uint32_t)(x0 - dx) * step_x;
    for (int y = y0; y < y1; ++y, sy_fp += step_y) {
        int sy = (int)(sy_fp >> 16);
        if (sy >= sh) sy = sh - 1;
        const uint16_t *srow = src + (size_t)sy * (size_t)sw;
        uint16_t *drow = fb->pixels + (size_t)y * (size_t)fb->width;
        uint32_t sx_fp = sx_start;
        if (blend == MOSAICO_BLEND_OPAQUE && alpha >= 254u) {
            for (int x = x0; x < x1; ++x, sx_fp += step_x) {
                int sx = (int)(sx_fp >> 16);
                if (sx >= sw) sx = sw - 1;
                drow[x] = srow[sx];
            }
        } else {
            for (int x = x0; x < x1; ++x, sx_fp += step_x) {
                int sx = (int)(sx_fp >> 16);
                if (sx >= sw) sx = sw - 1;
                drow[x] = px_blend_mode(drow[x], srow[sx], blend, alpha);
            }
        }
    }
}

void mosaico_gfx_blit_rgb565_xform(mosaico_canvas_t *fb, const uint16_t *src, int sw, int sh,
                                   float dst_cx, float dst_cy,
                                   float scale_x, float scale_y, float angle_rad,
                                   mosaico_blend_mode_t blend, uint8_t alpha)
{
    if (!fb || !fb->pixels || !src || sw <= 0 || sh <= 0 || alpha == 0u) return;
    float asx = scale_x < 0.0f ? -scale_x : scale_x;
    float asy = scale_y < 0.0f ? -scale_y : scale_y;
    if (asx < 0.015f || asy < 0.015f) return;

    /* Axis-aligned fast path when angle is ~0 */
    if (angle_rad > -0.002f && angle_rad < 0.002f && scale_x > 0.0f && scale_y > 0.0f) {
        int dw = (int)((float)sw * scale_x + 0.5f);
        int dh = (int)((float)sh * scale_y + 0.5f);
        int dx = (int)(dst_cx - (float)dw * 0.5f + 0.5f);
        int dy = (int)(dst_cy - (float)dh * 0.5f + 0.5f);
        mosaico_gfx_blit_rgb565_scaled(fb, src, sw, sh, dx, dy, dw, dh, blend, alpha);
        return;
    }

    float c = mosaico_cosf(angle_rad);
    float s = mosaico_sinf(angle_rad);
    float hw = (float)sw * 0.5f * asx;
    float hh = (float)sh * 0.5f * asy;
    float ac = c < 0.0f ? -c : c;
    float as = s < 0.0f ? -s : s;
    float bx = hw * ac + hh * as + 2.0f;
    float by = hw * as + hh * ac + 2.0f;

    int x0 = mosaico_clampi((int)(dst_cx - bx), fb->clip.x0, fb->clip.x1);
    int y0 = mosaico_clampi((int)(dst_cy - by), fb->clip.y0, fb->clip.y1);
    int x1 = mosaico_clampi((int)(dst_cx + bx) + 1, fb->clip.x0, fb->clip.x1);
    int y1 = mosaico_clampi((int)(dst_cy + by) + 1, fb->clip.y0, fb->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    mosaico_canvas_mark_dirty(fb, x0, y0, x1 - x0, y1 - y0);

    /* Inverse affine step in 16.16 fixed point for inner-loop speed */
    float inv_sx = 1.0f / scale_x;
    float inv_sy = 1.0f / scale_y;
    int32_t dudx = (int32_t)(c * inv_sx * 65536.0f);
    int32_t dvdx = (int32_t)(-s * inv_sy * 65536.0f);
    int32_t dudy = (int32_t)(s * inv_sx * 65536.0f);
    int32_t dvdy = (int32_t)(c * inv_sy * 65536.0f);
    float scx = (float)sw * 0.5f;
    float scy = (float)sh * 0.5f;

    float dx0 = (float)x0 + 0.5f - dst_cx;
    float dy0 = (float)y0 + 0.5f - dst_cy;
    int32_t u_row = (int32_t)(((dx0 * c + dy0 * s) * inv_sx + scx) * 65536.0f);
    int32_t v_row = (int32_t)(((-dx0 * s + dy0 * c) * inv_sy + scy) * 65536.0f);

    for (int y = y0; y < y1; ++y, u_row += dudy, v_row += dvdy) {
        int32_t u = u_row;
        int32_t v = v_row;
        uint16_t *drow = fb->pixels + (size_t)y * (size_t)fb->width;
        for (int x = x0; x < x1; ++x, u += dudx, v += dvdx) {
            int su = u >> 16;
            int sv = v >> 16;
            if ((unsigned)su < (unsigned)sw && (unsigned)sv < (unsigned)sh) {
                uint16_t sp = src[(size_t)sv * (size_t)sw + (size_t)su];
                if (blend == MOSAICO_BLEND_OPAQUE && alpha >= 254u) {
                    drow[x] = sp;
                } else {
                    drow[x] = px_blend_mode(drow[x], sp, blend, alpha);
                }
            }
        }
    }
}

void mosaico_gfx_blit_rgb565_strip(mosaico_canvas_t *fb, const uint16_t *src, int sw, int sh,
                                   int sx0, int sx1, int sy0, int sy1,
                                   float dst_x0, float dst_y0, float dst_w, float dst_h,
                                   uint16_t shade_256)
{
    if (!fb || !fb->pixels || !src || sw <= 0 || sh <= 0) return;
    if (sx0 < 0) sx0 = 0;
    if (sx1 > sw) sx1 = sw;
    if (sy0 < 0) sy0 = 0;
    if (sy1 > sh) sy1 = sh;
    int sspan_x = sx1 - sx0;
    int sspan_y = sy1 - sy0;
    if (sspan_x <= 0 || sspan_y <= 0 || dst_h < 1.0f) return;

    bool flip_x = (dst_w < 0.0f);
    float left = flip_x ? (dst_x0 + dst_w) : dst_x0;
    float width = flip_x ? -dst_w : dst_w;
    if (width < 0.8f) return;

    int x0 = mosaico_clampi((int)(left), fb->clip.x0, fb->clip.x1);
    int x1 = mosaico_clampi((int)(left + width + 0.99f), fb->clip.x0, fb->clip.x1);
    int y0 = mosaico_clampi((int)(dst_y0), fb->clip.y0, fb->clip.y1);
    int y1 = mosaico_clampi((int)(dst_y0 + dst_h + 0.5f), fb->clip.y0, fb->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    mosaico_canvas_mark_dirty(fb, x0, y0, x1 - x0, y1 - y0);
    float inv_w = (float)sspan_x / width;
    float inv_h = (float)sspan_y / dst_h;
    for (int y = y0; y < y1; ++y) {
        int sy = sy0 + (int)(((float)y - dst_y0) * inv_h);
        if (sy < sy0) sy = sy0;
        if (sy >= sy1) sy = sy1 - 1;
        const uint16_t *srow = src + (size_t)sy * (size_t)sw;
        uint16_t *drow = fb->pixels + (size_t)y * (size_t)fb->width;
        for (int x = x0; x < x1; ++x) {
            float u = ((float)x - left) * inv_w;
            int sx = flip_x ? (sx1 - 1 - (int)u) : (sx0 + (int)u);
            if (sx < sx0) sx = sx0;
            if (sx >= sx1) sx = sx1 - 1;
            drow[x] = px_shade(srow[sx], shade_256);
        }
    }
}

void mosaico_gfx_blit_alpha4_packed(mosaico_canvas_t *fb, const uint8_t *mask4, int gw, int gh,
                                    int dx, int dy, uint16_t color, uint8_t alpha)
{
    if (!fb || !fb->pixels || !mask4 || gw <= 0 || gh <= 0 || alpha == 0u) return;
    int x0 = mosaico_clampi(dx, fb->clip.x0, fb->clip.x1);
    int y0 = mosaico_clampi(dy, fb->clip.y0, fb->clip.y1);
    int x1 = mosaico_clampi(dx + gw, fb->clip.x0, fb->clip.x1);
    int y1 = mosaico_clampi(dy + gh, fb->clip.y0, fb->clip.y1);
    if (x0 >= x1 || y0 >= y1) return;

    mosaico_canvas_mark_dirty(fb, x0, y0, x1 - x0, y1 - y0);
    for (int y = y0; y < y1; ++y) {
        int sy = y - dy;
        uint16_t *drow = fb->pixels + (size_t)y * (size_t)fb->width;
        int row_idx = sy * gw;
        for (int x = x0; x < x1; ++x) {
            int idx = row_idx + (x - dx);
            uint8_t byte = mask4[idx >> 1];
            uint8_t nib = (idx & 1) ? (byte & 0x0Fu) : (byte >> 4);
            if (nib == 0u) continue;
            uint8_t a = (uint8_t)((nib * 17u * (uint32_t)alpha + 127u) / 255u);
            if (a >= 254u) drow[x] = color;
            else if (a > 0u) drow[x] = mosaico_blend565(drow[x], color, a);
        }
    }
}

void mosaico_scroll_drag(mosaico_scroll_t *motion, int delta, uint32_t now_ms)
{
    if (!motion) return;
    uint32_t dt = now_ms - motion->sampled_ms;
    if (!dt) dt = 16u;
    motion->speed = dt > 160u ? 0 : (int16_t)mosaico_clampi(delta * 1000 / (int)dt, -1650, 1650);
    motion->sampled_ms = now_ms;
    motion->fraction = 0;
}

bool mosaico_scroll_coast(mosaico_scroll_t *motion, int16_t *position, int limit, uint32_t now_ms)
{
    if (!motion || !position) return false;
    uint32_t dt = now_ms - motion->sampled_ms;
    if (!motion->speed || !dt) return false;
    if (dt > 160u || limit <= 0) {
        motion->speed = 0;
        return false;
    }
    motion->sampled_ms = now_ms;
    int travel = motion->fraction + (int)motion->speed * (int)dt;
    int next = mosaico_clampi((int)*position + travel / 1000, 0, limit);
    motion->fraction = (int16_t)(travel % 1000);
    int speed = (int)motion->speed * 115 / (115 + (int)dt);
    if ((speed < 30 && speed > -30) || !next || next == limit) speed = 0;
    motion->speed = (int16_t)speed;
    bool changed = next != (int)*position;
    *position = (int16_t)next;
    return changed;
}

bool mosaico_canvas_scroll_row(mosaico_canvas_t *c, int y, int height, int dy, int fade)
{
    if (!c || !c->pixels || !c->preserved || c->clip.x0 != 0 || c->clip.x1 != c->width) {
        return false;
    }
    int top = y > c->clip.y0 ? y : c->clip.y0;
    int end = y + height < c->clip.y1 ? y + height : c->clip.y1;
    int src = top - dy;
    if (end <= top || src < c->clip.y0 || end - dy > c->clip.y1 - fade) return false;
    if (dy) {
        memmove(c->pixels + (size_t)top * (size_t)c->width,
                c->pixels + (size_t)src * (size_t)c->width,
                (size_t)(end - top) * (size_t)c->width * sizeof(*c->pixels));
        mosaico_canvas_mark_dirty(c, 0, top, c->width, end - top);
    }
    return true;
}

void mosaico_gfx_toggle(mosaico_canvas_t *c, int x, int y, bool on)
{
    if (!c) return;
    mosaico_gfx_fill_round_rect(c, x, y, 110, 48, 24, on ? MOSAICO_C_ORANGE_ACT : MOSAICO_C_GRAY5);
    int kx = on ? (x + 39) : (x + 4);
    mosaico_gfx_fill_round_rect(c, kx, y + 4, 67, 40, 20, MOSAICO_C_WHITE);
}

void mosaico_gfx_progress(mosaico_canvas_t *c, mosaico_box_t b, unsigned percent, uint16_t accent)
{
    if (!c || b.w <= 0 || b.h <= 0) return;
    mosaico_gfx_fill_round_rect(c, b.x, b.y, b.w, b.h, b.h / 2, MOSAICO_C_GRAY5);
    int w = (int)(((uint32_t)b.w * (percent < 100u ? percent : 100u)) / 100u);
    if (w > 0) {
        mosaico_gfx_fill_round_rect(c, b.x, b.y, w, b.h, (w < b.h ? w : b.h) / 2, accent);
    }
}

void mosaico_gfx_trend(mosaico_canvas_t *c, mosaico_box_t b,
                       const int32_t *values, size_t n, uint16_t ink)
{
    if (!c || !values || !n || b.w < 6 || b.h < 6) return;
    int32_t lo = values[0], hi = lo;
    for (size_t i = 1; i < n; ++i) {
        if (values[i] < lo) lo = values[i];
        if (values[i] > hi) hi = values[i];
    }
    int px = 0, py = 0;
    for (size_t i = 0; i < n; ++i) {
        int x = b.x + (n == 1u ? b.w / 2 : 3 + (int)((i * (size_t)(b.w - 6)) / (n - 1u)));
        int y = b.y + (hi == lo ? b.h / 2
                                : 3 + (int)(((int64_t)hi - values[i]) * (b.h - 6) /
                                            ((int64_t)hi - lo)));
        if (i) mosaico_gfx_line(c, (float)px, (float)py, (float)x, (float)y, 3.0f, ink, 255u);
        if (i + 1u == n) mosaico_gfx_fill_circle(c, (float)x, (float)y, 3.0f, ink, 255u);
        px = x;
        py = y;
    }
}

void mosaico_gfx_page_dots(mosaico_canvas_t *c, int page_idx, int page_count)
{
    if (!c || page_count <= 1) return;
    int dot_w = 6, act_w = 18, gap = 10;
    int total_w = (page_count - 1) * (dot_w + gap) + act_w;
    int x = (c->width - total_w) / 2;
    int y = c->height - 22;
    for (int i = 0; i < page_count; ++i) {
        bool active = (i == page_idx);
        int w = active ? act_w : dot_w;
        mosaico_gfx_fill_round_rect(c, x, y, w, 6, 3,
                                    active ? MOSAICO_C_ORANGE : mosaico_rgb565_rgb(0x3A, 0x3E, 0x42));
        x += w + gap;
    }
}

void mosaico_gfx_home_indicator(mosaico_canvas_t *c, uint8_t alpha)
{
    if (!c || alpha == 0u) return;
    int w = 140;
    mosaico_gfx_fill_round_rect_a(c, (c->width - w) / 2, c->height - 14, w, 5, 3,
                                  MOSAICO_C_WHITE, alpha);
}
