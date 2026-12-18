/* The glyph store (the .mgf fonts in components/mosaico_fonts/glyphs/ and the icon masks
 * PGM files) for the host tests: a reader of the format that
 * components/mosaico_fonts/tools/glyph_store.py specifies, and the text
 * arithmetic of a store font (the advance with kerning, a tab as two spaces),
 * which is what gsp_fonts.py computes for the GSP bundles. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint32_t adv_w; /* 1/16 px */
  uint32_t offset; /* of the glyph's samples in the coverage data */
  uint16_t box_w, box_h;
  int16_t ofs_x, ofs_y;
} glyph_store_glyph_t;

typedef struct {
  uint16_t size_px;
  uint8_t bpp;
  uint16_t line_height;
  int16_t base_line;
  uint16_t kern_scale;
  uint32_t glyph_count;
  const glyph_store_glyph_t *glyphs;
  uint32_t codepoint_count;
  const uint32_t *codepoints; /* ascending, glyphs[i] for codepoints[i] in cmap_glyphs */
  const uint32_t *cmap_glyphs;
  /* Class kerning (left_classes != NULL) or pair kerning (pair_count > 0). */
  uint16_t left_count, right_count;
  const uint8_t *left_classes, *right_classes;
  const int8_t *class_values;
  uint32_t pair_count;
  const uint16_t *pairs; /* left, right, ascending */
  const int8_t *pair_values;
  const uint8_t *coverage;
  size_t coverage_size;
  void *data; /* the file, owned */
} glyph_store_font_t;

/* Load a `.mgf` file; aborts with a message when it does not follow the format. */
glyph_store_font_t *glyph_store_font_load(const char *path);
void glyph_store_font_free(glyph_store_font_t *font);

/* The glyph id of a codepoint, 0 when the font lacks it. */
uint32_t glyph_store_font_glyph_id(const glyph_store_font_t *font, uint32_t letter);
/* The raw kerning value of two glyphs. */
int8_t glyph_store_font_kern(const glyph_store_font_t *font, uint32_t left, uint32_t right);

typedef struct {
  uint16_t adv_w; /* whole px, kerned to the next letter */
  uint16_t box_w, box_h;
  int16_t ofs_x, ofs_y;
  uint32_t glyph_id;
} glyph_store_dsc_t;

/* A letter's metrics as the text arithmetic computes them: false, leaving
 * `out` untouched, when the font lacks it. A tab is two spaces. */
bool glyph_store_font_dsc(const glyph_store_font_t *font, uint32_t letter, uint32_t letter_next,
                          glyph_store_dsc_t *out);
/* A glyph's 8-bit coverage, box_w * box_h bytes row by row (4 bpp level k is
 * k * 17). */
void glyph_store_font_coverage(const glyph_store_font_t *font, uint32_t glyph_id, uint8_t *out);

/* An 8-bit binary PGM mask: its size and pixels (malloc'd, rows not padded). */
uint8_t *glyph_store_mask_load(const char *path, int *width, int *height);

#ifdef __cplusplus
}
#endif
