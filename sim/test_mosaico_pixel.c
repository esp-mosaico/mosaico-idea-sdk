/* Property tests for the RGB565 primitives in components/mosaico_pixel.
 *
 * These call the real inline functions. That distinction is the whole point:
 * the gate these replace located code by searching the C source for strings
 * like "(t >> 1)" and "- 8", and a review proved it vacuous by reintroducing
 * the exact bug that shipped — a zero-centred Bayer offset — spelled as
 * `(int)t - 010` so the hand-written "- 8" never appeared. All eight of its
 * assertions still passed. A gate that holds one spelling of an invariant
 * instead of the invariant is worse than no gate, because it reads as
 * coverage.
 *
 * Build and run:
 *   cc -std=c11 -Wall -Wextra -Werror \
 *      -Icomponents/mosaico_pixel/include sim/test_mosaico_pixel.c \
 *      -o /tmp/test_mosaico_pixel && /tmp/test_mosaico_pixel
 */
#include "mosaico_pixel.h"

#include <stdio.h>
#include <stdlib.h>

static int g_failures;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            if (g_failures < 12) {                                            \
                printf("  FAIL %s:%d: ", __func__, __LINE__);                 \
                printf(__VA_ARGS__);                                          \
                printf("\n");                                                 \
            }                                                                 \
            g_failures++;                                                     \
        }                                                                     \
    } while (0)

/* Invariant 1: the 4x4 block mean of the dithered output equals the input.
 *
 * This is what "the dither is not inert" means numerically, and it fails for
 * every wrong offset: a zero-centred one collapses all sixteen cells to one
 * level (mean off by up to half a step), and an offset spanning two steps
 * overshoots. Checked for every 8-bit input on every channel. */
static void test_dither_is_unbiased(void)
{
    for (unsigned v = 0; v < 256u; ++v) {
        unsigned sum_r = 0, sum_g = 0, sum_b = 0;
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                const mosaico_rgb_t c = { (uint8_t)v, (uint8_t)v, (uint8_t)v };
                const uint16_t p = mosaico_rgb565_pack_dither(c, x, y);
                sum_r += ((p >> 11) & 0x1Fu) << 3;
                sum_g += ((p >> 5) & 0x3Fu) << 2;
                sum_b += (p & 0x1Fu) << 3;
            }
        }
        /* Near the top of the range the clamp legitimately truncates the
         * spread, so only assert unbiasedness where a full step fits. */
        if (v < 248u) {
            CHECK(sum_r == v * 16u, "R biased at %u: mean %.3f", v,
                  sum_r / 16.0);
            CHECK(sum_b == v * 16u, "B biased at %u: mean %.3f", v,
                  sum_b / 16.0);
        }
        if (v < 252u) {
            CHECK(sum_g == v * 16u, "G biased at %u: mean %.3f", v,
                  sum_g / 16.0);
        }
    }
}

/* Invariant 2: a pack/unpack round trip is a fixed point, for every one of
 * the 65536 codes at every one of the 16 Bayer cells. This is what keeps a
 * multi-pass compositor from ratcheting. Bit-replication fails it. */
static void test_round_trip_is_a_fixed_point(void)
{
    for (unsigned code = 0; code < 65536u; ++code) {
        const uint16_t c = (uint16_t)code;
        const mosaico_rgb_t back = mosaico_rgb565_unpack(c);
        CHECK(mosaico_rgb565_pack(back) == c,
              "round pack drifts: %04x -> %04x", c, mosaico_rgb565_pack(back));
        for (int y = 0; y < 4 && g_failures < 12; ++y) {
            for (int x = 0; x < 4; ++x) {
                CHECK(mosaico_rgb565_pack_dither(back, x, y) == c,
                      "dither pack drifts at (%d,%d): %04x -> %04x", x, y, c,
                      mosaico_rgb565_pack_dither(back, x, y));
            }
        }
    }
}

/* The clamp. 255+4 is 259; 259 & 0xF8 is 256, which shifts out of the
 * 5-bit field and turns white into black. */
static void test_white_stays_white(void)
{
    const mosaico_rgb_t white = { 255, 255, 255 };
    CHECK(mosaico_rgb565_pack(white) == 0xFFFFu, "pack(white) = %04x",
          mosaico_rgb565_pack(white));
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            CHECK(mosaico_rgb565_pack_dither(white, x, y) == 0xFFFFu,
                  "dither pack(white) at (%d,%d) = %04x", x, y,
                  mosaico_rgb565_pack_dither(white, x, y));
        }
    }
    const mosaico_rgb_t black = { 0, 0, 0 };
    CHECK(mosaico_rgb565_pack(black) == 0x0000u, "pack(black) = %04x",
          mosaico_rgb565_pack(black));
}

/* Rounding, not truncation: a flat colour must land within HALF a step of
 * its input. Asserting "nearest" directly would also pin down the
 * tie-breaking policy — 4 sits exactly between the 0 and 8 levels — and that
 * is a free choice, not an invariant. Truncation is what must not come back:
 * it is a one-sided error of up to a full step that darkens every fill. */
static void test_flat_pack_is_within_half_a_step(void)
{
    long sum_err_r = 0, sum_err_g = 0;
    int counted = 0;
    for (unsigned v = 0; v < 256u; ++v) {
        const mosaico_rgb_t c = { (uint8_t)v, (uint8_t)v, (uint8_t)v };
        const uint16_t p = mosaico_rgb565_pack(c);
        const int r = (int)(((p >> 11) & 0x1Fu) << 3);
        const int g = (int)(((p >> 5) & 0x3Fu) << 2);
        const int b = (int)((p & 0x1Fu) << 3);
        /* Above the top level the clamp cannot reach the input; that is the
         * clamp doing its job, not a rounding error. */
        if (v <= 248u) {
            CHECK(abs(r - (int)v) <= 4, "R %u packed to %d, off by %d", v, r,
                  abs(r - (int)v));
            CHECK(abs(b - (int)v) <= 4, "B %u packed to %d, off by %d", v, b,
                  abs(b - (int)v));
            sum_err_r += r - (int)v;
            counted++;
        }
        if (v <= 252u) {
            CHECK(abs(g - (int)v) <= 2, "G %u packed to %d, off by %d", v, g,
                  abs(g - (int)v));
            sum_err_g += g - (int)v;
        }
    }
    /* And the error must be two-sided. Truncation makes every one of these
     * negative — signed mean -3.5 on R/B, -1.5 on G — so the signed mean is
     * the statistic that catches a regression to it. The bound is 1.0
     * rather than 0 because ties round up: of the eight inputs mapping to an
     * R level the errors run +4..-3, an inherent +0.5. Half-to-even would
     * zero that out, and is not worth the ops in a per-pixel path for
     * 0.5/255. */
    CHECK(labs(sum_err_r) <= counted, "R error is one-sided: mean %+.3f",
          (double)sum_err_r / counted);
    CHECK(labs(sum_err_g) <= counted, "G error is one-sided: mean %+.3f",
          (double)sum_err_g / counted);
}

/* Both blends must be transparent no-ops at alpha 0 and exact at alpha 256,
 * and the edge blend must never dither — a fully opaque edge write has to
 * land on the same code regardless of where on the Bayer grid it falls, or
 * sub-pixel features crawl as they move. */
static void test_blend_endpoints_and_edge_stability(void)
{
    const mosaico_rgb_t color = { 130, 90, 200 };
    for (unsigned code = 0; code < 65536u; code += 97u) {
        const uint16_t bg = (uint16_t)code;
        CHECK(mosaico_rgb565_blend(bg, color, 0) == bg, "edge alpha 0 moved");
        CHECK(mosaico_rgb565_blend_dither(bg, color, 0, 1, 2) == bg,
              "ramp alpha 0 moved");
    }
    const uint16_t opaque = mosaico_rgb565_blend(0x0000u, color, 256u);
    CHECK(opaque == mosaico_rgb565_pack(color), "edge alpha 256 not exact");
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            CHECK(mosaico_rgb565_blend(0x1234u, color, 256u) == opaque,
                  "edge blend varies with position — it must not dither");
            (void)x; (void)y;
        }
    }
}

/* Documents the failure that shipped, so the reason the offsets look the way
 * they do cannot be refactored away by someone who thinks centring is
 * tidier. With truncation, a zero-centred offset collapses to one level. */
static void test_a_zero_centred_offset_would_be_inert(void)
{
    unsigned distinct = 0;
    unsigned seen[16];
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const int t = (int)MOSAICO_BAYER4[y][x];
            int v = 12 + ((t - 8) >> 1);
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            const unsigned level = (unsigned)v & 0xF8u;
            unsigned known = 0;
            for (unsigned i = 0; i < distinct; ++i) {
                if (seen[i] == level) { known = 1; break; }
            }
            if (!known) seen[distinct++] = level;
        }
    }
    CHECK(distinct == 1,
          "the centred-offset counter-example no longer collapses (%u levels)"
          " — if the packer now rounds, revisit invariant 1", distinct);
}

int main(void)
{
    struct { const char *name; void (*fn)(void); } tests[] = {
        { "dither is unbiased over every input", test_dither_is_unbiased },
        { "pack/unpack round trip is a fixed point",
          test_round_trip_is_a_fixed_point },
        { "white stays white, black stays black", test_white_stays_white },
        { "flat pack lands within half a step, two-sided",
          test_flat_pack_is_within_half_a_step },
        { "blend endpoints, and edges never dither",
          test_blend_endpoints_and_edge_stability },
        { "a zero-centred offset would be inert",
          test_a_zero_centred_offset_would_be_inert },
    };
    const int count = (int)(sizeof(tests) / sizeof(tests[0]));
    for (int i = 0; i < count; ++i) {
        const int before = g_failures;
        tests[i].fn();
        printf("%s %s\n", g_failures == before ? "ok  " : "FAIL",
               tests[i].name);
    }
    if (g_failures == 0) {
        printf("PIXEL PASS: %d property tests\n", count);
        return 0;
    }
    printf("PIXEL FAIL: %d checks\n", g_failures);
    return 1;
}
