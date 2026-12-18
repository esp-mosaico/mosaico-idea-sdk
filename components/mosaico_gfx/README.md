# mosaico_gfx

High-speed pure-float / integer RGB565 anti-aliased 2D canvas rasterizer for
480×480 Mosaico IDEA products.

## Highlights

- **Zero soft-float `double` / zero libm `sinf`/`floorf` traps**: ships a
  256-entry interpolated sine LUT (`mosaico_sinf`, `mosaico_cosf`), polynomial
  `mosaico_atan2f`, and branch-minimal `mosaico_ifloorf` / `mosaico_iceilf` /
  `mosaico_sqrtf` helpers.
- **4-px aligned dirty-rect tracking** (`mosaico_canvas_t`) matching CO5300
  MIPI/QSPI partial refresh constraints.
- **Anti-aliased 2D primitives**: solid/alpha rectangles, rounded rectangles,
  vertical gradient rounded rectangles, mirrored-corner rounded-rect strokes,
  circles, circular rings, atan2-free sector arcs with rounded caps, banded
  diagonal lines, and scanline triangles.
- **High-throughput blitters**: RGB565 fit/mirror blitter with row-reuse
  `xmap`, RGB565 blend (`OPAQUE`/`LIGHTEN`/`MULTIPLY`) + 16.16 fixed-point
  scaling/affine rotate/shaded perspective strip blitters, packed 4-bit alpha,
  row-RLE A4 streaming glyph blitter (`mosaico_alpha4.h`), and exact 1:1 / 8.8
  fixed-point 2×2 bilinear A8 glyph blitter.
- Compiled at `-O3 -fno-math-errno` and verified on host with strict C11 unit
  tests (`sim/test_gfx.c`).
