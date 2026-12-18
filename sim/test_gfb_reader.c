/* SPDX-License-Identifier: Apache-2.0 */
#include "mosaico_gfb_reader.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

/* Build a minimal valid GFB1 pack with ASCII 'A' (glyph 1) and CJK U+4E2D '中' (glyph 2). */
static size_t build_sample_gfb1(uint8_t *buf, size_t cap)
{
    memset(buf, 0, cap);
    const uint32_t sec_off = 0x20u;
    const uint32_t m_off = sec_off + 4u * 16u;           /* 0x60, len 20 */
    const uint32_t g_off = m_off + 20u;                  /* 0x74, 3 glyphs * 16 = 48 */
    const uint32_t c_off = g_off + 48u;                  /* 0xA4, 95*2 + 1*6 = 196 */
    const uint32_t a_off = c_off + 196u;                 /* 0x168, 64 hdr + 8*8 pix = 128 */
    const uint32_t total = a_off + 128u;
    assert(total <= cap);

    memcpy(buf, "GFB1", 4);
    wr_le32(buf + 8, total);
    wr_le32(buf + 16, 4u);

    /* Section table */
    wr_le16(buf + sec_off + 0, 0x0201u); wr_le32(buf + sec_off + 4, m_off); wr_le32(buf + sec_off + 8, 20u); wr_le32(buf + sec_off + 12, 1u);
    wr_le16(buf + sec_off + 16, 0x0202u); wr_le32(buf + sec_off + 20, g_off); wr_le32(buf + sec_off + 24, 48u); wr_le32(buf + sec_off + 28, 3u);
    wr_le16(buf + sec_off + 32, 0x0203u); wr_le32(buf + sec_off + 36, c_off); wr_le32(buf + sec_off + 40, 196u); wr_le32(buf + sec_off + 44, 1u);
    wr_le16(buf + sec_off + 48, 0x0204u); wr_le32(buf + sec_off + 52, a_off); wr_le32(buf + sec_off + 56, 128u); wr_le32(buf + sec_off + 60, 1u);

    /* Metrics: px_size=24, glyph_count=3, replacement=0 */
    wr_le16(buf + m_off + 0, 24u);
    wr_le16(buf + m_off + 14, 3u);
    wr_le16(buf + m_off + 16, 0u);

    /* Glyph 1 ('A'): page 0, (1, 1), 3x4, bx=1, by=16, adv=14 */
    uint8_t *g1 = buf + g_off + 16u;
    wr_le16(g1 + 0, 0u); wr_le16(g1 + 2, 1u); wr_le16(g1 + 4, 1u);
    g1[6] = 3u; g1[7] = 4u; g1[8] = 1u; g1[9] = 16u; wr_le16(g1 + 10, 14u);

    /* Glyph 2 ('中' U+4E2D): page 0, (4, 2), 4x4, bx=0, by=18, adv=24 */
    uint8_t *g2 = buf + g_off + 32u;
    wr_le16(g2 + 0, 0u); wr_le16(g2 + 2, 4u); wr_le16(g2 + 4, 2u);
    g2[6] = 4u; g2[7] = 4u; g2[8] = 0u; g2[9] = 18u; wr_le16(g2 + 10, 24u);

    /* ASCII cmap: 'A' (0x41 - 0x20 = 33) -> glyph 1 */
    wr_le16(buf + c_off + 33u * 2u, 1u);
    /* Extended cmap: U+4E2D -> glyph 2 */
    uint8_t *ext = buf + c_off + 95u * 2u;
    wr_le32(ext + 0, 0x4E2Du);
    wr_le16(ext + 4, 2u);

    /* Atlas page 0: data_off=64, 8x8 */
    wr_le32(buf + a_off + 0, 64u);
    wr_le16(buf + a_off + 4, 8u);
    wr_le16(buf + a_off + 6, 8u);
    buf[a_off + 64u + 1u * 8u + 1u] = 0xAAu; /* 'A' top-left pixel */
    buf[a_off + 64u + 2u * 8u + 4u] = 0xCCu; /* '中' top-left pixel */
    return total;
}

int main(void)
{
    uint8_t gfb[1024];
    const size_t gfb_len = build_sample_gfb1(gfb, sizeof(gfb));

    mosaico_gfb_font_t f;
    assert(!mosaico_gfb_open(NULL, 0, &f));
    assert(!mosaico_gfb_open(gfb, 16, &f));
    assert(mosaico_gfb_open(gfb, gfb_len, &f));
    assert(f.px_size == 24u && f.glyph_count == 3u && f.page_count == 1u);

    mosaico_gfb_glyph_t g;
    assert(mosaico_gfb_lookup(&f, 'A', &g));
    assert(g.w == 3u && g.h == 4u && g.advance == 14u && g.stride == 8u);
    assert(g.pixels != NULL && g.pixels[0] == 0xAAu);

    /* Extended CJK lookup + cache hit verification */
    assert(mosaico_gfb_lookup(&f, 0x4E2Du, &g));
    assert(g.w == 4u && g.h == 4u && g.advance == 24u && g.pixels[0] == 0xCCu);
    assert(mosaico_gfb_lookup(&f, 0x4E2Du, &g));
    assert(g.pixels[0] == 0xCCu);

    /* Missing & replacement glyphs return false */
    assert(!mosaico_gfb_lookup(&f, 'Z', &g));
    assert(!mosaico_gfb_lookup(&f, 0x9999u, &g));

    /* Wrap inside a GSPB container and verify bundle parsing */
    uint8_t gspb[1280];
    memset(gspb, 0, sizeof(gspb));
    const uint32_t member_off = 0x20u + 24u;
    const uint32_t bsize = member_off + (uint32_t)gfb_len;
    memcpy(gspb, "GSPB", 4);
    wr_le32(gspb + 8, bsize);
    wr_le32(gspb + 16, 1u);
    wr_le32(gspb + 0x20u + 0, 3u);
    wr_le32(gspb + 0x20u + 4, member_off);
    wr_le32(gspb + 0x20u + 8, (uint32_t)gfb_len);
    memcpy(gspb + member_off, gfb, gfb_len);

    assert(mosaico_gfb_open(gspb, bsize, &f));
    assert(mosaico_gfb_lookup(&f, 0x4E2Du, &g));
    assert(g.pixels[0] == 0xCCu);
    return 0;
}
