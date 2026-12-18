/* SPDX-License-Identifier: Apache-2.0 */
#include "mosaico_gfb_reader.h"

#include <limits.h>
#include <string.h>

#define GFB_MEMBER_KIND   3u
#define GFB_SEC_METRICS   0x0201u
#define GFB_SEC_GLYPHS    0x0202u
#define GFB_SEC_CMAP      0x0203u
#define GFB_SEC_ATLAS     0x0204u
#define GFB_ASCII_FIRST   0x20u
#define GFB_ASCII_COUNT   95u
#define GFB_PAGE_HDR_LEN  64u

static inline uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool parse_gfb1(const uint8_t *base, size_t len, mosaico_gfb_font_t *out)
{
    if (base == NULL || len < 0x20u || memcmp(base, "GFB1", 4) != 0) {
        return false;
    }
    const uint32_t size = rd_le32(base + 8);
    const uint32_t sec_count = rd_le32(base + 16);
    if (size < 0x20u || size > len || sec_count == 0u || sec_count > 16u) {
        return false;
    }
    if (0x20u + (size_t)sec_count * 16u > size) {
        return false;
    }

    uint32_t m_off = 0u, m_len = 0u;
    uint32_t g_off = 0u, g_len = 0u, g_items = 0u;
    uint32_t c_off = 0u, c_len = 0u;
    uint32_t a_off = 0u, a_len = 0u, a_items = 0u;
    bool has_m = false, has_g = false, has_c = false, has_a = false;

    for (uint32_t i = 0u; i < sec_count; ++i) {
        const uint8_t *s = base + 0x20u + (size_t)i * 16u;
        const uint16_t kind = rd_le16(s + 0);
        const uint32_t off = rd_le32(s + 4);
        const uint32_t slen = rd_le32(s + 8);
        const uint32_t items = rd_le32(s + 12);
        if ((size_t)off > size || (size_t)slen > size - (size_t)off) {
            return false;
        }
        if (kind == GFB_SEC_METRICS) {
            m_off = off; m_len = slen; has_m = true;
        } else if (kind == GFB_SEC_GLYPHS) {
            g_off = off; g_len = slen; g_items = items; has_g = true;
        } else if (kind == GFB_SEC_CMAP) {
            c_off = off; c_len = slen; has_c = true;
        } else if (kind == GFB_SEC_ATLAS) {
            a_off = off; a_len = slen; a_items = items; has_a = true;
        }
    }
    if (!has_m || !has_g || !has_c || !has_a || m_len < 18u) {
        return false;
    }

    const uint8_t *m = base + m_off;
    const uint16_t px_size = rd_le16(m + 0);
    const uint16_t glyph_count = rd_le16(m + 14);
    const uint16_t replacement = rd_le16(m + 16);
    if (px_size == 0u || glyph_count == 0u || glyph_count != g_items) {
        return false;
    }
    if ((size_t)glyph_count * 16u > g_len || c_len < GFB_ASCII_COUNT * 2u) {
        return false;
    }
    if (a_items == 0u || a_items > MOSAICO_GFB_MAX_PAGES) {
        return false;
    }

    mosaico_gfb_font_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.px_size = px_size;
    tmp.glyph_count = glyph_count;
    tmp.replacement = replacement;
    tmp.records = base + g_off;
    tmp.cmap_ascii = base + c_off;
    tmp.cmap_ext = base + c_off + GFB_ASCII_COUNT * 2u;
    tmp.cmap_ext_count = (c_len - GFB_ASCII_COUNT * 2u) / 6u;

    size_t cursor = a_off;
    const size_t atlas_end = (size_t)a_off + (size_t)a_len;
    for (uint32_t p = 0u; p < a_items; ++p) {
        if (atlas_end - cursor < GFB_PAGE_HDR_LEN) {
            return false;
        }
        const uint32_t data_off = rd_le32(base + cursor + 0);
        const uint16_t pw = rd_le16(base + cursor + 4);
        const uint16_t ph = rd_le16(base + cursor + 6);
        if (data_off < 8u || data_off > atlas_end - cursor || pw == 0u || ph == 0u) {
            return false;
        }
        const size_t pix_start = cursor + (size_t)data_off;
        const size_t pix_bytes = (size_t)pw * (size_t)ph;
        if (pix_bytes > atlas_end - pix_start) {
            return false;
        }
        tmp.page_pix[p] = base + pix_start;
        tmp.page_w[p] = pw;
        tmp.page_h[p] = ph;
        cursor = pix_start + pix_bytes;
        if (pw <= atlas_end - cursor) {
            cursor += pw;
        }
    }
    tmp.page_count = (uint8_t)a_items;
    tmp.loaded = true;
    *out = tmp;
    return true;
}

bool mosaico_gfb_open(const void *data, size_t len, mosaico_gfb_font_t *out)
{
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (data == NULL || len < 0x20u) {
        return false;
    }
    const uint8_t *base = (const uint8_t *)data;
    if (memcmp(base, "GFB1", 4) == 0) {
        return parse_gfb1(base, len, out);
    }
    if (memcmp(base, "GSPB", 4) != 0) {
        return false;
    }
    const uint32_t bsize = rd_le32(base + 8);
    const uint32_t count = rd_le32(base + 16);
    if (bsize < 0x20u || bsize > len || count == 0u || count > 64u) {
        return false;
    }
    if (0x20u + (size_t)count * 24u > bsize) {
        return false;
    }

    mosaico_gfb_font_t best;
    memset(&best, 0, sizeof(best));
    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t *m = base + 0x20u + (size_t)i * 24u;
        const uint32_t kind = rd_le32(m + 0);
        const uint32_t off = rd_le32(m + 4);
        const uint32_t mlen = rd_le32(m + 8);
        if ((kind & 0xFFFFu) != GFB_MEMBER_KIND) {
            continue;
        }
        if ((size_t)off > bsize || (size_t)mlen > bsize - (size_t)off) {
            continue;
        }
        mosaico_gfb_font_t cand;
        if (parse_gfb1(base + off, mlen, &cand)) {
            if (!best.loaded || cand.cmap_ext_count > best.cmap_ext_count) {
                best = cand;
            }
        }
    }
    if (!best.loaded) {
        return false;
    }
    *out = best;
    return true;
}

static int find_glyph_index(mosaico_gfb_font_t *font, uint32_t cp)
{
    if (cp >= GFB_ASCII_FIRST && cp < GFB_ASCII_FIRST + GFB_ASCII_COUNT) {
        const uint16_t gi = rd_le16(font->cmap_ascii + (size_t)(cp - GFB_ASCII_FIRST) * 2u);
        if (gi >= font->glyph_count || gi == font->replacement) {
            return -1;
        }
        return (int)gi;
    }
    if (font->cmap_ext_count == 0u) {
        return -1;
    }
    const uint32_t slot = (cp ^ (cp >> 6) ^ (cp >> 12)) & (MOSAICO_GFB_CACHE_SLOTS - 1u);
    const uint16_t cached = font->cmap_cache[slot];
    if (cached != 0u) {
        const uint8_t *entry = font->cmap_ext + (size_t)(cached - 1u) * 6u;
        if (rd_le32(entry) == cp) {
            return (int)rd_le16(entry + 4);
        }
    }
    int lo = 0;
    int hi = (int)font->cmap_ext_count - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) >> 1;
        const uint8_t *e = font->cmap_ext + (size_t)mid * 6u;
        const uint32_t mcp = rd_le32(e);
        if (mcp == cp) {
            const uint16_t gi = rd_le16(e + 4);
            if (gi >= font->glyph_count || gi == font->replacement) {
                return -1;
            }
            if (mid < UINT16_MAX) {
                font->cmap_cache[slot] = (uint16_t)(mid + 1);
            }
            return (int)gi;
        }
        if (mcp < cp) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

bool mosaico_gfb_lookup(mosaico_gfb_font_t *font, uint32_t codepoint,
                        mosaico_gfb_glyph_t *out)
{
    if (font == NULL || !font->loaded || out == NULL) {
        return false;
    }
    const int gi = find_glyph_index(font, codepoint);
    if (gi < 0) {
        return false;
    }
    const uint8_t *rec = font->records + (size_t)gi * 16u;
    const uint16_t page = rd_le16(rec + 0);
    const uint16_t ax = rd_le16(rec + 2);
    const uint16_t ay = rd_le16(rec + 4);
    const uint8_t gw = rec[6];
    const uint8_t gh = rec[7];
    const int8_t bx = (int8_t)rec[8];
    const int8_t by = (int8_t)rec[9];
    const uint16_t adv = rd_le16(rec + 10);

    const uint8_t *pix = NULL;
    uint16_t stride = 0u;
    if (gw > 0u && gh > 0u) {
        if (page >= font->page_count) {
            return false;
        }
        stride = font->page_w[page];
        if ((uint32_t)ax + (uint32_t)gw > (uint32_t)stride ||
            (uint32_t)ay + (uint32_t)gh > (uint32_t)font->page_h[page]) {
            return false;
        }
        pix = font->page_pix[page] + (size_t)ay * (size_t)stride + (size_t)ax;
    }
    out->pixels = pix;
    out->stride = stride;
    out->px_size = font->px_size;
    out->w = gw;
    out->h = gh;
    out->bearing_x = bx;
    out->bearing_y = by;
    out->advance = adv;
    return true;
}
