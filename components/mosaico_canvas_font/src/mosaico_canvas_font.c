// SPDX-License-Identifier: Apache-2.0
#include "mosaico_canvas_font.h"
#include "mosaico_alpha4.h"
#include "mosaico_zlib.h"

#include <limits.h>
#include <stddef.h>
#include <string.h>

#ifdef ESP_PLATFORM
extern const void *mosaico_gsp_dynamic_font_fallback(size_t *out_size) __attribute__((weak));
extern const void *mosaico_gsp_conversation_font_ttf(size_t *out_size) __attribute__((weak));
extern const void *mosaico_gsp_font_partition_mmap(size_t *out_size) __attribute__((weak));
#endif

static void *otf_psram_alloc(size_t bytes, void *ctx)
{
    (void)ctx;
    return mosaico_psram_malloc(bytes);
}

static void *otf_psram_realloc(void *ptr, size_t bytes, void *ctx)
{
    (void)ctx;
    return mosaico_psram_realloc(ptr, bytes);
}

static void otf_psram_free(void *ptr, void *ctx)
{
    (void)ctx;
    mosaico_psram_free(ptr);
}

static inline int clamp_face_id(const mosaico_cfont_t *t, int face_id)
{
    if (!t || !t->faces || t->face_count == 0u) return -1;
    if (face_id < 0 || (size_t)face_id >= t->face_count) {
        if (t->default_face >= 0 && (size_t)t->default_face < t->face_count) {
            return t->default_face;
        }
        return 0;
    }
    return face_id;
}

static inline int face_target_px(const mosaico_cfont_face_t *face)
{
    if (!face) return 24;
    if (face->target_px > 0u) return (int)face->target_px;
    return face->line_height > 0u ? (int)face->line_height : 24;
}

static inline int scale_round(int v, int num, int den)
{
    if (den <= 0 || num == den) return v;
    if (v >= 0) return (v * num + den / 2) / den;
    return -((-v * num + den / 2) / den);
}

void mosaico_cfont_init(mosaico_cfont_t *t, const mosaico_cfont_face_t *faces,
                        size_t face_count, int default_face)
{
    if (!t) return;
    memset(t, 0, sizeof(*t));
    t->faces = faces;
    t->face_count = face_count;
    t->default_face = (default_face >= 0 && (size_t)default_face < face_count) ? default_face : 0;
    t->auto_system_font = true;
}

void mosaico_cfont_set_auto_system_font(mosaico_cfont_t *t, bool enabled)
{
    if (!t) return;
    t->auto_system_font = enabled;
}

void mosaico_cfont_set_hooks(mosaico_cfont_t *t, const mosaico_cfont_hooks_t *hooks)
{
    if (!t) return;
    if (hooks) t->hooks = *hooks;
    else memset(&t->hooks, 0, sizeof(t->hooks));
}

bool mosaico_cfont_attach_ttf(mosaico_cfont_t *t, const void *data, size_t len)
{
    if (!t) return false;
    if (!data) {
        mosaico_otf_cache_destroy(t->otf);
        t->otf = NULL;
        return true;
    }
    bool created = false;
    if (!t->otf) {
        mosaico_otf_cache_config_t cfg = {
            .sets = MOSAICO_OTF_CACHE_DEFAULT_SETS,
            .ways = MOSAICO_OTF_CACHE_DEFAULT_WAYS,
            .max_glyph_px = MOSAICO_OTF_CACHE_DEFAULT_MAX_PX,
            .miss_slots = MOSAICO_OTF_CACHE_DEFAULT_MISS_SLOTS,
            .allocator = {
                .alloc = otf_psram_alloc,
                .realloc = otf_psram_realloc,
                .free = otf_psram_free,
                .user_ctx = NULL,
            },
        };
        t->otf = mosaico_otf_cache_create(&cfg);
        if (!t->otf) return false;
        created = true;
    }
    if (!mosaico_otf_cache_attach(t->otf, data, len)) {
        if (created || !mosaico_otf_cache_is_attached(t->otf)) {
            mosaico_otf_cache_destroy(t->otf);
            t->otf = NULL;
        }
        return false;
    }
    t->auto_tried = true;
    return true;
}

bool mosaico_cfont_attach_gfb_bundle(mosaico_cfont_t *t, const void *data, size_t len)
{
    if (!t) return false;
    if (!data) {
        memset(&t->gfb, 0, sizeof(t->gfb));
        t->dyn_fb_pending = false;
        return true;
    }
    mosaico_gfb_font_t parsed;
    if (!mosaico_gfb_open(data, len, &parsed)) return false;
    t->gfb = parsed;
    t->auto_tried = true;
    return true;
}

void mosaico_cfont_attach_extra_a8(mosaico_cfont_t *t,
                                   const mosaico_cfont_extra_glyph_t *table, size_t count,
                                   const uint8_t *base, size_t base_len)
{
    if (!t) return;
    t->extra_tbl = table;
    t->extra_count = (table && base) ? count : 0u;
    t->extra_base = base;
    t->extra_base_len = base_len;
}

void mosaico_cfont_deinit(mosaico_cfont_t *t)
{
    if (!t) return;
    (void)mosaico_cfont_attach_ttf(t, NULL, 0u);
    memset(&t->gfb, 0, sizeof(t->gfb));
    t->auto_tried = false;
    t->dyn_fb_pending = false;
    t->extra_tbl = NULL;
    t->extra_count = 0u;
    t->extra_base = NULL;
    t->extra_base_len = 0u;
}

static void ensure_system_font(mosaico_cfont_t *t)
{
    if (!t || !t->auto_system_font) return;
#ifdef ESP_PLATFORM
    if (t->dyn_fb_pending) {
        size_t sz = 0u;
        const void *ptr = mosaico_gsp_dynamic_font_fallback
            ? mosaico_gsp_dynamic_font_fallback(&sz) : NULL;
        if (ptr) {
            t->dyn_fb_pending = false;
            if (!t->gfb.loaded && sz >= 0x20u) {
                (void)mosaico_cfont_attach_gfb_bundle(t, ptr, sz);
            }
        }
    }
    if (t->auto_tried) return;
    t->auto_tried = true;
    bool bound_dyn = false;
    if (mosaico_gsp_dynamic_font_fallback && !t->gfb.loaded) {
        size_t sz = 0u;
        const void *ptr = mosaico_gsp_dynamic_font_fallback(&sz);
        if (!ptr) {
            t->dyn_fb_pending = true;
        } else if (sz >= 0x20u && mosaico_cfont_attach_gfb_bundle(t, ptr, sz)) {
            bound_dyn = true;
        }
    }
    if (mosaico_gsp_conversation_font_ttf) {
        size_t sz = 0u;
        const void *ptr = mosaico_gsp_conversation_font_ttf(&sz);
        if (ptr && sz >= 12u && mosaico_cfont_attach_ttf(t, ptr, sz)) {
            bound_dyn = true;
        }
    }
    if (!bound_dyn && !t->gfb.loaded && mosaico_gsp_font_partition_mmap) {
        size_t sz = 0u;
        const void *ptr = mosaico_gsp_font_partition_mmap(&sz);
        if (ptr && sz >= 0x20u) {
            (void)mosaico_cfont_attach_gfb_bundle(t, ptr, sz);
        }
    }
#else
    t->auto_tried = true;
#endif
}

static int find_extra_a8_idx(const mosaico_cfont_t *t, uint32_t cp)
{
    if (!t || !t->extra_tbl || t->extra_count == 0u) return -1;
    int lo = 0;
    int hi = (int)t->extra_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint32_t mcp = t->extra_tbl[mid].codepoint;
        if (mcp == cp) return mid;
        if (mcp < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

uint32_t mosaico_utf8_next(const char **p)
{
    const uint8_t *s = p ? (const uint8_t *)*p : NULL;
    if (!s || *s == 0u) return 0u;
    uint8_t c0 = *s++;
    uint32_t cp = c0;
    if ((c0 & 0x80u) == 0u) {
        cp = c0;
    } else if ((c0 & 0xE0u) == 0xC0u && (s[0] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(c0 & 0x1Fu) << 6) | (uint32_t)(s[0] & 0x3Fu);
        s += 1;
    } else if ((c0 & 0xF0u) == 0xE0u &&
               (s[0] & 0xC0u) == 0x80u && (s[1] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(c0 & 0x0Fu) << 12) |
             ((uint32_t)(s[0] & 0x3Fu) << 6) |
             (uint32_t)(s[1] & 0x3Fu);
        s += 2;
    } else if ((c0 & 0xF8u) == 0xF0u &&
               (s[0] & 0xC0u) == 0x80u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(c0 & 0x07u) << 18) |
             ((uint32_t)(s[0] & 0x3Fu) << 12) |
             ((uint32_t)(s[1] & 0x3Fu) << 6) |
             (uint32_t)(s[2] & 0x3Fu);
        s += 3;
    } else {
        cp = '?';
    }
    *p = (const char *)s;
    return cp;
}

const mosaico_cfont_face_t *mosaico_cfont_get_face(const mosaico_cfont_t *t, int face_id)
{
    int id = clamp_face_id(t, face_id);
    if (id < 0) return NULL;
    return &t->faces[id];
}

const mosaico_cfont_glyph_t *mosaico_cfont_find_glyph(const mosaico_cfont_face_t *face, uint32_t cp)
{
    if (!face || !face->glyphs || face->glyph_count == 0u) return NULL;
    uint32_t slot = cp - 0x20u;
    if (slot < 95u && slot < face->glyph_count && face->glyphs[slot].codepoint == cp) {
        return &face->glyphs[slot];
    }
    int lo = 0, hi = (int)face->glyph_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const mosaico_cfont_glyph_t *g = &face->glyphs[mid];
        if (g->codepoint == cp) return g;
        if (g->codepoint < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

static inline unsigned sample4(const uint8_t *row, int x, int w)
{
    if (!row || (unsigned)x >= (unsigned)w) return 0u;
    return (x & 1) ? (row[x >> 1] & 15u) : (row[x >> 1] >> 4);
}

static bool scale_glyph(mosaico_canvas_t *c, const mosaico_cfont_face_t *face,
                        const mosaico_cfont_glyph_t *g, int x, int y, float scale,
                        uint16_t color, uint8_t alpha, uint8_t *mask, size_t capacity)
{
    int dw = (int)(g->w * scale + 0.5f), dh = (int)(g->h * scale + 0.5f);
    if (dw < 1 || dh < 1) return false;
    int x0 = 0, y0 = 0, x1 = dw, y1 = dh;
    if (c) {
        x0 = mosaico_clampi(x, c->clip.x0, c->clip.x1);
        y0 = mosaico_clampi(y, c->clip.y0, c->clip.y1);
        x1 = mosaico_clampi(x + dw, c->clip.x0, c->clip.x1);
        y1 = mosaico_clampi(y + dh, c->clip.y0, c->clip.y1);
        if (x0 >= x1 || y0 >= y1) return false;
    } else if ((size_t)dw > capacity / (size_t)dh) {
        return false;
    }
    const uint8_t *src = face->bitmap + g->offset;
    const uint8_t *end = src + g->rle_size;
    const uint8_t *pair[2] = {NULL, NULL};
    uint8_t rows[2][MOSAICO_A4_ROW_BYTES];
    int stride = (g->w + 1) / 2;
    int next = 0;
    int step = (int)(65536.0f / scale + 0.5f);
    int start = step / 2 + 32768;
    for (int py = y0; py < y1; ++py) {
        int sy = (py - y) * step + start;
        int iy = (sy >> 16) - 1;
        while (next <= iy + 1 && next < g->h) {
            int slot = next++ & 1;
            if (g->rle_size) {
                src = mosaico_a4_unpack_row(src, end, rows[slot], stride);
                if (!src) return false;
                pair[slot] = rows[slot];
            } else {
                pair[slot] = src;
                src += stride;
            }
        }
        const uint8_t *a = iy >= 0 ? pair[iy & 1] : NULL;
        const uint8_t *b = iy + 1 < g->h ? pair[(iy + 1) & 1] : NULL;
        unsigned fy = (unsigned)((sy >> 8) & 255);
        int sx = (x0 - x) * step + start;
        uint16_t *dst = c ? c->pixels + py * c->width : NULL;
        for (int px = x0; px < x1; ++px, sx += step) {
            int ix = (sx >> 16) - 1;
            unsigned fx = (unsigned)((sx >> 8) & 255);
            unsigned top = sample4(a, ix, g->w) * (256u - fx) + sample4(a, ix + 1, g->w) * fx;
            unsigned bot = sample4(b, ix, g->w) * (256u - fx) + sample4(b, ix + 1, g->w) * fx;
            unsigned sum = top * (256u - fy) + bot * fy;
            unsigned cov = (sum * 17u + 32768u) >> 16;
            if (mask) *mask++ = (uint8_t)cov;
            else if (cov) dst[px] = mosaico_blend565(dst[px], color, (uint8_t)((cov * alpha + 127u) / 255u));
        }
    }
    if (c) mosaico_canvas_mark_dirty(c, x0, y0, x1 - x0, y1 - y0);
    return true;
}

bool mosaico_cfont_scale_mask(const mosaico_cfont_face_t *face, const mosaico_cfont_glyph_t *g,
                              float scale, uint8_t *mask, size_t capacity)
{
    if (!face || !face->bitmap || !g || !mask || !(scale > 0.0f && scale <= INT16_MAX)) return false;
    return scale_glyph(NULL, face, g, 0, 0, scale, 0u, 0u, mask, capacity);
}

void mosaico_cfont_blit_glyph(mosaico_canvas_t *c, const mosaico_cfont_face_t *face,
                              const mosaico_cfont_glyph_t *g, int x, int y, float scale,
                              uint16_t color, uint8_t alpha)
{
    if (!c || !face || !face->bitmap || !g || !g->w || !g->h || alpha <= 3u) return;
    if (!(scale > 0.0f && scale <= INT16_MAX) || x >= c->clip.x1 || y >= c->clip.y1) return;
    if (scale == 1.0f) {
        mosaico_gfx_blit_alpha4_ex(c, x, y, face->bitmap + g->offset, g->w, g->h,
                                   color, alpha, g->rle_size);
    } else {
        scale_glyph(c, face, g, x, y, scale, color, alpha, NULL, 0u);
    }
}

typedef enum {
    CF_RG_BAKED = 0,
    CF_RG_GFB,
    CF_RG_OTF,
    CF_RG_EXTRA,
} cfont_resolved_kind_t;

typedef struct {
    cfont_resolved_kind_t kind;
    const mosaico_cfont_glyph_t *glyph;
    mosaico_gfb_glyph_t gfb;
    mosaico_otf_glyph_t otf;
    uint16_t extra_idx;
    uint8_t face_id;
    int8_t y_adj;
    uint8_t adv;
} cfont_resolved_t;

static cfont_resolved_t resolve_glyph(mosaico_cfont_t *t, int id, uint32_t cp)
{
    cfont_resolved_t out;
    memset(&out, 0, sizeof(out));
    const mosaico_cfont_face_t *face = &t->faces[id];
    int target_id = id;
    int8_t y_adj = 0;

    if (cp >= 0x2E80u && face->prefer_otf_cjk) {
        ensure_system_font(t);
        if (t->otf && mosaico_otf_cache_lookup(t->otf, (uint16_t)face_target_px(face), cp, &out.otf)) {
            out.kind = CF_RG_OTF;
            out.face_id = (uint8_t)target_id;
            out.adv = out.otf.advance;
            return out;
        }
    }

    const mosaico_cfont_glyph_t *g = mosaico_cfont_find_glyph(face, cp);
    if (g) {
        out.kind = CF_RG_BAKED;
        out.glyph = g;
        out.face_id = (uint8_t)id;
        out.adv = g->adv;
        return out;
    }

    if (face->fallback_face != MOSAICO_CFONT_NO_FALLBACK &&
        (size_t)face->fallback_face < t->face_count && (int)face->fallback_face != id) {
        target_id = (int)face->fallback_face;
        const mosaico_cfont_face_t *fb_face = &t->faces[target_id];
        y_adj = (int8_t)(((int)face->line_height - (int)fb_face->line_height) / 2);
        if (cp >= 0x2E80u && fb_face->prefer_otf_cjk) {
            ensure_system_font(t);
            if (t->otf && mosaico_otf_cache_lookup(t->otf, (uint16_t)face_target_px(fb_face), cp, &out.otf)) {
                out.kind = CF_RG_OTF;
                out.face_id = (uint8_t)target_id;
                out.y_adj = y_adj;
                out.adv = out.otf.advance;
                return out;
            }
        }
        g = mosaico_cfont_find_glyph(fb_face, cp);
        if (g) {
            out.kind = CF_RG_BAKED;
            out.glyph = g;
            out.face_id = (uint8_t)target_id;
            out.y_adj = y_adj;
            out.adv = g->adv;
            return out;
        }
    }

    const mosaico_cfont_face_t *tface = &t->faces[target_id];
    int tpx = face_target_px(tface);

    if (cp >= 0x80u) {
        ensure_system_font(t);
        if (t->gfb.loaded && mosaico_gfb_lookup(&t->gfb, cp, &out.gfb)) {
            int adv = scale_round((int)out.gfb.advance, tpx, (int)out.gfb.px_size);
            if (adv < 1) adv = 1;
            if (adv > 255) adv = 255;
            out.kind = CF_RG_GFB;
            out.face_id = (uint8_t)target_id;
            out.y_adj = y_adj;
            out.adv = (uint8_t)adv;
            return out;
        }
        if ((cp < 0x2E80u || !tface->prefer_otf_cjk) && t->otf &&
            mosaico_otf_cache_lookup(t->otf, (uint16_t)tpx, cp, &out.otf)) {
            out.kind = CF_RG_OTF;
            out.face_id = (uint8_t)target_id;
            out.y_adj = y_adj;
            out.adv = out.otf.advance;
            return out;
        }
        int ei = find_extra_a8_idx(t, cp);
        if (ei >= 0) {
            const mosaico_cfont_extra_glyph_t *eg = &t->extra_tbl[ei];
            int spx = eg->px_size > 0u ? (int)eg->px_size : 32;
            int adv = scale_round((int)eg->adv, tpx, spx);
            if (adv < 1) adv = 1;
            if (adv > 255) adv = 255;
            out.kind = CF_RG_EXTRA;
            out.extra_idx = (uint16_t)ei;
            out.face_id = (uint8_t)target_id;
            out.y_adj = y_adj;
            out.adv = (uint8_t)adv;
            return out;
        }
    } else if (!tface->glyphs) {
        /* Pure-OTF/GFB face with no baked ASCII table */
        ensure_system_font(t);
        if (t->otf && mosaico_otf_cache_lookup(t->otf, (uint16_t)tpx, cp, &out.otf)) {
            out.kind = CF_RG_OTF;
            out.face_id = (uint8_t)target_id;
            out.y_adj = y_adj;
            out.adv = out.otf.advance;
            return out;
        }
        if (t->gfb.loaded && mosaico_gfb_lookup(&t->gfb, cp, &out.gfb)) {
            int adv = scale_round((int)out.gfb.advance, tpx, (int)out.gfb.px_size);
            if (adv < 1) adv = 1;
            if (adv > 255) adv = 255;
            out.kind = CF_RG_GFB;
            out.face_id = (uint8_t)target_id;
            out.y_adj = y_adj;
            out.adv = (uint8_t)adv;
            return out;
        }
    }

    if (t->hooks.on_missing_glyph) {
        t->hooks.on_missing_glyph(cp, t->hooks.user_ctx);
    }
    g = mosaico_cfont_find_glyph(tface, '?');
    out.kind = CF_RG_BAKED;
    out.glyph = g;
    out.face_id = (uint8_t)target_id;
    out.y_adj = y_adj;
    out.adv = g ? g->adv : (uint8_t)(face->line_height / 2u);
    return out;
}

static inline void draw_resolved_glyph(const mosaico_cfont_t *t, mosaico_canvas_t *c,
                                       int cx, int y, const cfont_resolved_t *rg,
                                       uint16_t color, uint8_t alpha)
{
    const mosaico_cfont_face_t *rface = &t->faces[rg->face_id];
    if (rg->kind == CF_RG_BAKED) {
        const mosaico_cfont_glyph_t *g = rg->glyph;
        if (g && rface->bitmap && g->w > 0u && g->h > 0u) {
            mosaico_gfx_blit_alpha4_ex(c, cx + g->xoff, y + rg->y_adj + g->yoff,
                                       rface->bitmap + g->offset, g->w, g->h,
                                       color, alpha, g->rle_size);
        }
        return;
    }
    const uint8_t *origin = NULL;
    int sw = 0, sh = 0, bx = 0, top = 0, stride = 0, spx = 24;
    if (rg->kind == CF_RG_GFB) {
        if (!rg->gfb.pixels || !rg->gfb.w || !rg->gfb.h) return;
        origin = rg->gfb.pixels;
        sw = rg->gfb.w;
        sh = rg->gfb.h;
        bx = rg->gfb.bearing_x;
        top = rg->gfb.bearing_y;
        stride = rg->gfb.stride;
        spx = rg->gfb.px_size;
    } else if (rg->kind == CF_RG_OTF) {
        if (!rg->otf.pixels || !rg->otf.w || !rg->otf.h) return;
        origin = rg->otf.pixels;
        sw = rg->otf.w;
        sh = rg->otf.h;
        bx = rg->otf.bearing_x;
        top = rg->otf.bearing_y;
        stride = rg->otf.stride;
        spx = face_target_px(rface);
    } else if (rg->kind == CF_RG_EXTRA && rg->extra_idx < t->extra_count &&
               t->extra_tbl && t->extra_base) {
        const mosaico_cfont_extra_glyph_t *eg = &t->extra_tbl[rg->extra_idx];
        sw = stride = eg->w;
        sh = eg->h;
        if (!sw || !sh) return;
        bx = eg->bx;
        top = eg->top;
        if (eg->pix_off > t->extra_base_len ||
            (size_t)sw * (size_t)sh > t->extra_base_len - eg->pix_off) {
            return;
        }
        origin = t->extra_base + eg->pix_off;
        spx = eg->px_size ? eg->px_size : 32;
    } else {
        return;
    }
    int tpx = face_target_px(rface);
    int dw = scale_round(sw, tpx, spx);
    int dh = scale_round(sh, tpx, spx);
    int x0 = cx + scale_round(bx, tpx, spx);
    int y0 = y + rg->y_adj + rface->ascent - scale_round(top, tpx, spx);
    mosaico_gfx_blit_alpha8_scaled(c, x0, y0, dw > 0 ? dw : 1, dh > 0 ? dh : 1,
                                   origin, stride, sw, sh, color, alpha);
}

int mosaico_cfont_line_height(const mosaico_cfont_t *t, int face_id)
{
    const mosaico_cfont_face_t *f = mosaico_cfont_get_face(t, face_id);
    return f ? (int)f->line_height : 0;
}

static int line_run(mosaico_cfont_t *t, mosaico_canvas_t *c, int id, int x, int y,
                    const char *p, int limit, uint16_t color, uint8_t alpha)
{
    int w = 0;
    while (*p) {
        uint32_t cp = mosaico_utf8_next(&p);
        if (cp == '\n') break;
        cfont_resolved_t rg = resolve_glyph(t, id, cp);
        if (rg.adv > limit - w) break;
        if (c) draw_resolved_glyph(t, c, x + w, y, &rg, color, alpha);
        w += rg.adv;
    }
    return w;
}

int mosaico_cfont_measure(mosaico_cfont_t *t, int face_id, const char *utf8)
{
    int id = clamp_face_id(t, face_id);
    if (id < 0 || !utf8) return 0;
    return line_run(t, NULL, id, 0, 0, utf8, INT_MAX, 0u, 0u);
}

void mosaico_cfont_draw(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                        int x, int y, const char *utf8, uint16_t color, uint8_t alpha)
{
    int id = clamp_face_id(t, face_id);
    if (id < 0 || !c || !utf8 || alpha <= 3u) return;
    line_run(t, c, id, x, y, utf8, INT_MAX, color, alpha);
}

static void draw_aligned_impl(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                              int x, int y, int max_w, mosaico_align_t align,
                              const char *text, uint16_t color, uint8_t alpha,
                              bool ellipsize)
{
    int id = clamp_face_id(t, face_id);
    if (id < 0 || !c || !text || max_w <= 0 || alpha <= 3u) return;
    if (t->hooks.on_draw_aligned) {
        t->hooks.on_draw_aligned(id, max_w, text, t->hooks.user_ctx);
    }
    mosaico_gfx_rect_t saved = c->clip;
    int left = x > saved.x0 ? x : saved.x0;
    int right = x + max_w < saved.x1 ? x + max_w : saved.x1;
    if (left >= right) return;

    int width = (ellipsize || align != MOSAICO_ALIGN_LEFT)
        ? mosaico_cfont_measure(t, id, text) : 0;
    int limit = INT_MAX;
    if (ellipsize && width > max_w) {
        int dots = mosaico_cfont_measure(t, id, "...");
        if (dots > max_w) return;
        limit = line_run(t, NULL, id, 0, 0, text, max_w - dots, 0u, 0u);
        width = limit + dots;
    }
    if (align == MOSAICO_ALIGN_CENTER) x += (max_w - width) / 2;
    else if (align == MOSAICO_ALIGN_RIGHT) x += max_w - width;

    c->clip.x0 = (int16_t)left;
    c->clip.x1 = (int16_t)right;
    line_run(t, c, id, x, y, text, limit, color, alpha);
    if (limit != INT_MAX) line_run(t, c, id, x + limit, y, "...", INT_MAX, color, alpha);
    c->clip = saved;
}

void mosaico_cfont_draw_aligned(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                                int x, int y, int max_w, mosaico_align_t align,
                                const char *utf8, uint16_t color, uint8_t alpha)
{
    draw_aligned_impl(t, c, face_id, x, y, max_w, align, utf8, color, alpha, false);
}

void mosaico_cfont_draw_ellipsized(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                                   int x, int y, int max_w, mosaico_align_t align,
                                   const char *utf8, uint16_t color)
{
    draw_aligned_impl(t, c, face_id, x, y, max_w, align, utf8, color, 255u, true);
}

static inline bool is_ascii_word_char(uint32_t cp)
{
    return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z') || cp == '=' || cp == '.' || cp == '-' ||
           cp == '%' || cp == '_';
}

static inline bool is_kinsoku_no_start(uint32_t cp)
{
    return cp == 0x3002u || cp == 0xFF0Cu || cp == 0x3001u || cp == 0xFF01u ||
           cp == 0xFF1Fu || cp == 0xFF1Bu || cp == 0xFF1Au || cp == 0x201Du ||
           cp == 0x2019u || cp == 0xFF09u || cp == 0x300Bu || cp == 0x300Du ||
           cp == 0x300Fu || cp == 0x3011u || cp == '.' || cp == ',' ||
           cp == '!' || cp == '?' || cp == ';' || cp == ':';
}

static int layout_wrapped(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                          int x, int y, int max_w, int max_lines,
                          const char *utf8, uint16_t color, uint8_t alpha)
{
    int id = clamp_face_id(t, face_id);
    if (id < 0 || !utf8 || !*utf8 || max_w <= 0 || max_lines <= 0) return 0;
    const mosaico_cfont_face_t *face = &t->faces[id];
    int lh = (int)face->line_height + 4;
    int line = 0;
    int cx = x;
    int cy = y;
    bool prev_was_word = false;
    const char *p = utf8;

    while (*p && line < max_lines) {
        const char *tok_start = p;
        uint32_t cp = mosaico_utf8_next(&p);
        if (cp == '\n') {
            line++;
            cx = x;
            cy += lh;
            prev_was_word = false;
            continue;
        }
        bool is_word = is_ascii_word_char(cp);
        if (is_word && !prev_was_word && cx > x) {
            int tok_w = 0;
            const char *q = tok_start;
            while (*q) {
                const char *prev = q;
                uint32_t tc = mosaico_utf8_next(&q);
                if (!is_ascii_word_char(tc)) {
                    q = prev;
                    break;
                }
                cfont_resolved_t trg = resolve_glyph(t, id, tc);
                tok_w += (int)trg.adv;
            }
            if (tok_w <= max_w && (cx - x) + tok_w > max_w) {
                line++;
                if (line >= max_lines) break;
                cx = x;
                cy += lh;
            }
        }
        prev_was_word = is_word;

        cfont_resolved_t rg = resolve_glyph(t, id, cp);
        int adv = (int)rg.adv;
        int limit_w = is_kinsoku_no_start(cp) ? (max_w + adv + 2) : max_w;
        if (cx > x && (cx - x) + adv > limit_w) {
            line++;
            if (line >= max_lines) break;
            cx = x;
            cy += lh;
            if (cp == ' ') continue;
        }
        if (c) draw_resolved_glyph(t, c, cx, cy, &rg, color, alpha);
        cx += adv;
    }
    return (line < max_lines ? line + 1 : max_lines) * lh;
}

void mosaico_cfont_draw_wrapped(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                                int x, int y, int max_w, int max_lines,
                                const char *utf8, uint16_t color, uint8_t alpha)
{
    if (c && alpha > 3u) {
        layout_wrapped(t, c, face_id, x, y, max_w, max_lines, utf8, color, alpha);
    }
}

int mosaico_cfont_measure_wrapped_h(mosaico_cfont_t *t, int face_id, int max_w, const char *utf8)
{
    return layout_wrapped(t, NULL, face_id, 0, 0, max_w, INT_MAX, utf8, 0u, 0u);
}

void mosaico_cfont_draw_vertical(mosaico_cfont_t *t, mosaico_canvas_t *c, int face_id,
                                 int cx, int y, int step_y, const char *utf8,
                                 uint16_t color, uint8_t alpha)
{
    int id = clamp_face_id(t, face_id);
    if (id < 0 || !c || !utf8 || alpha <= 3u) return;
    if (step_y <= 0) step_y = (int)t->faces[id].line_height + 2;
    int cy = y;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = mosaico_utf8_next(&p);
        if (cp == '\n') continue;
        cfont_resolved_t rg = resolve_glyph(t, id, cp);
        draw_resolved_glyph(t, c, cx - (int)rg.adv / 2, cy, &rg, color, alpha);
        cy += step_y;
    }
}
