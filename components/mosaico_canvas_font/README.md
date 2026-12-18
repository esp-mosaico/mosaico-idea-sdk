# mosaico_canvas_font

Reentrant UTF-8 text rendering and layout engine for RGB565 `mosaico_canvas_t`
framebuffers.

## Highlights

- **Multi-tier glyph resolution**:
  1. Optional unified FreeType OTF (`mosaico_otf_cache`) for CJK & fullwidth
     punctuation (`U+2E80+`) so every character in a string shares identical
     weight and 8-bit anti-aliasing.
  2. Pre-baked raw A4 / row-RLE A4 glyph faces (`mosaico_cfont_face_t`) with
     O(1) printable-ASCII fast lookup and binary search for extended codepoints.
  3. Zero-copy GFB1/GSPB fallback bundle (`mosaico_gfb_reader`) and optional
     sorted supplementary A8 CJK tables (`mosaico_cfont_attach_extra_a8()`).
  4. Automatic lazy binding to the SDK's `font` partition symbols on ESP32-S31.
- **Rich 2D typography**: single-line measurement, clipped left/center/right
  alignment, `...` ellipsization, O(N) ASCII word-wrap with CJK kinsoku
  line-start rules, exact wrapped-height measurement, vertical CJK columns, and
  bilinear arbitrary-scale A4 glyph blitting / offline A8 mask rasterization.
- **Zero global state**: every product or test creates its own `mosaico_cfont_t`
  instance and can inject optional audit callbacks via `mosaico_cfont_set_hooks()`.
