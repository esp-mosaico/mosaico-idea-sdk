/* A reader of the glyph store for the host tests; see glyph_store_font.h and
 * components/mosaico_fonts/tools/glyph_store.py (the format). */
#include "glyph_store_font.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fail(const char *path, const char *what) {
  fprintf(stderr, "glyph store: %s: %s\n", path, what);
  abort();
}

static uint32_t u32(const uint8_t *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static uint8_t *read_file(const char *path, size_t *size) {
  FILE *f = fopen(path, "rb");
  if (!f) fail(path, "cannot open");
  if (fseek(f, 0, SEEK_END) != 0) fail(path, "cannot seek");
  const long length = ftell(f);
  if (length < 0 || fseek(f, 0, SEEK_SET) != 0) fail(path, "cannot size");
  uint8_t *data = malloc((size_t)length + 1);
  if (!data || fread(data, 1, (size_t)length, f) != (size_t)length) fail(path, "cannot read");
  fclose(f);
  *size = (size_t)length;
  return data;
}

glyph_store_font_t *glyph_store_font_load(const char *path) {
  size_t size = 0;
  uint8_t *data = read_file(path, &size);
  if (size < 4 || memcmp(data, "MGF1", 4) != 0) fail(path, "not a glyph store font (MGF1)");
  glyph_store_font_t *font = calloc(1, sizeof *font);
  if (!font) abort();
  font->data = data;
  const uint8_t *chunk[7] = {0};
  uint32_t length[7] = {0};
  static const char *const order[7] = {"HEAD", "META", "GLYF", "CMAP", "KCLS", "KPRS", "COVR"};
  int last = -1;
  for (size_t at = 4; at < size;) {
    if (at + 8 > size) fail(path, "truncated chunk header");
    const uint32_t n = u32(data + at + 4);
    if (at + 8 + n > size) fail(path, "chunk runs past the file");
    int index = -1;
    for (int i = 0; i < 7; i++) {
      if (memcmp(data + at, order[i], 4) == 0) index = i;
    }
    if (index <= last) fail(path, "unexpected chunk");
    last = index;
    chunk[index] = data + at + 8;
    length[index] = n;
    at += 8 + n + ((4 - n % 4) % 4);
  }
  if (!chunk[0] || !chunk[1] || !chunk[2] || !chunk[3] || !chunk[6]) fail(path, "missing chunks");
  if (length[0] != 20) fail(path, "HEAD is not 20 bytes");
  const uint8_t *head = chunk[0];
  font->size_px = u16(head);
  font->bpp = head[2];
  font->line_height = u16(head + 4);
  font->base_line = (int16_t)u16(head + 6);
  font->kern_scale = u16(head + 10);
  font->glyph_count = u32(head + 12);
  font->codepoint_count = u32(head + 16);
  if (font->bpp != 1 && font->bpp != 2 && font->bpp != 4 && font->bpp != 8) fail(path, "bpp");
  if (length[2] != 16u * font->glyph_count) fail(path, "GLYF size");
  if (length[3] != 8u * font->codepoint_count) fail(path, "CMAP size");
  glyph_store_glyph_t *glyphs = calloc(font->glyph_count, sizeof *glyphs);
  uint32_t *codepoints = calloc(font->codepoint_count + 1, sizeof *codepoints);
  uint32_t *cmap_glyphs = calloc(font->codepoint_count + 1, sizeof *cmap_glyphs);
  if (!glyphs || !codepoints || !cmap_glyphs) abort();
  for (uint32_t g = 0; g < font->glyph_count; g++) {
    const uint8_t *r = chunk[2] + 16u * g;
    glyphs[g] = (glyph_store_glyph_t){u32(r), u32(r + 4), u16(r + 8), u16(r + 10),
                                      (int16_t)u16(r + 12), (int16_t)u16(r + 14)};
  }
  for (uint32_t i = 0; i < font->codepoint_count; i++) {
    codepoints[i] = u32(chunk[3] + 8u * i);
    cmap_glyphs[i] = u32(chunk[3] + 8u * i + 4);
    if ((i && codepoints[i] <= codepoints[i - 1]) || cmap_glyphs[i] == 0 ||
        cmap_glyphs[i] >= font->glyph_count) {
      fail(path, "CMAP is not ascending or maps past the glyphs");
    }
  }
  font->glyphs = glyphs;
  font->codepoints = codepoints;
  font->cmap_glyphs = cmap_glyphs;
  if (chunk[4]) {
    font->left_count = u16(chunk[4]);
    font->right_count = u16(chunk[4] + 2);
    if (length[4] != 4 + 2 * font->glyph_count + (uint32_t)font->left_count * font->right_count) {
      fail(path, "KCLS size");
    }
    font->left_classes = chunk[4] + 4;
    font->right_classes = chunk[4] + 4 + font->glyph_count;
    font->class_values = (const int8_t *)(chunk[4] + 4 + 2 * font->glyph_count);
  }
  if (chunk[5]) {
    font->pair_count = u32(chunk[5]);
    if (length[5] != 4 + 5 * font->pair_count) fail(path, "KPRS size");
    uint16_t *pairs = calloc(2 * (size_t)font->pair_count + 1, sizeof *pairs);
    if (!pairs) abort();
    for (uint32_t i = 0; i < 2 * font->pair_count; i++) pairs[i] = u16(chunk[5] + 4 + 2 * i);
    font->pairs = pairs;
    font->pair_values = (const int8_t *)(chunk[5] + 4 + 4 * font->pair_count);
  }
  font->coverage = chunk[6];
  font->coverage_size = length[6];
  for (uint32_t g = 0; g < font->glyph_count; g++) {
    const size_t bits = (size_t)glyphs[g].box_w * glyphs[g].box_h * font->bpp;
    if (glyphs[g].offset + (bits + 7) / 8 > font->coverage_size) fail(path, "a glyph runs past COVR");
  }
  return font;
}

void glyph_store_font_free(glyph_store_font_t *font) {
  if (!font) return;
  free((void *)font->glyphs);
  free((void *)font->codepoints);
  free((void *)font->cmap_glyphs);
  free((void *)font->pairs);
  free(font->data);
  free(font);
}

uint32_t glyph_store_font_glyph_id(const glyph_store_font_t *font, uint32_t letter) {
  if (letter == 0) return 0;
  uint32_t lo = 0, hi = font->codepoint_count;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    if (font->codepoints[mid] < letter) lo = mid + 1;
    else hi = mid;
  }
  return lo < font->codepoint_count && font->codepoints[lo] == letter ? font->cmap_glyphs[lo] : 0;
}

int8_t glyph_store_font_kern(const glyph_store_font_t *font, uint32_t left, uint32_t right) {
  if (font->left_classes) {
    const uint8_t lc = font->left_classes[left], rc = font->right_classes[right];
    return lc > 0 && rc > 0 ? font->class_values[(lc - 1) * font->right_count + (rc - 1)] : 0;
  }
  uint32_t lo = 0, hi = font->pair_count;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    const uint16_t a = font->pairs[2 * mid], b = font->pairs[2 * mid + 1];
    if (a < left || (a == left && b < right)) lo = mid + 1;
    else hi = mid;
  }
  if (lo < font->pair_count && font->pairs[2 * lo] == left && font->pairs[2 * lo + 1] == right) {
    return font->pair_values[lo];
  }
  return 0;
}

bool glyph_store_font_dsc(const glyph_store_font_t *font, uint32_t letter, uint32_t letter_next,
                          glyph_store_dsc_t *out) {
  const bool is_tab = letter == '\t';
  if (is_tab) letter = ' ';
  const uint32_t gid = glyph_store_font_glyph_id(font, letter);
  if (!gid) return false;
  int8_t kvalue = 0;
  if (font->left_classes || font->pair_count) {
    const uint32_t gid_next = glyph_store_font_glyph_id(font, letter_next);
    if (gid_next) kvalue = glyph_store_font_kern(font, gid, gid_next);
  }
  const glyph_store_glyph_t *g = &font->glyphs[gid];
  const int32_t kv = ((int32_t)kvalue * font->kern_scale) >> 4;
  uint32_t adv_w = g->adv_w;
  if (is_tab) adv_w *= 2;
  adv_w += (uint32_t)kv;
  adv_w = (adv_w + (1u << 3)) >> 4;
  out->adv_w = (uint16_t)adv_w;
  out->box_w = (uint16_t)(g->box_w * (is_tab ? 2 : 1));
  out->box_h = g->box_h;
  out->ofs_x = g->ofs_x;
  out->ofs_y = g->ofs_y;
  out->glyph_id = gid;
  return true;
}

void glyph_store_font_coverage(const glyph_store_font_t *font, uint32_t glyph_id, uint8_t *out) {
  const glyph_store_glyph_t *g = &font->glyphs[glyph_id];
  const size_t count = (size_t)g->box_w * g->box_h;
  const uint8_t *data = font->coverage + g->offset;
  const unsigned bpp = font->bpp, per_byte = 8 / bpp, mask = (1u << bpp) - 1u;
  const unsigned scale = 255u / mask;
  for (size_t i = 0; i < count; i++) {
    if (bpp == 8) {
      out[i] = data[i];
    } else {
      const unsigned slot = (unsigned)(i % per_byte);
      const unsigned level = (data[i / per_byte] >> (8 - bpp * (slot + 1))) & mask;
      out[i] = (uint8_t)(level * scale);
    }
  }
}

uint8_t *glyph_store_mask_load(const char *path, int *width, int *height) {
  size_t size = 0;
  uint8_t *data = read_file(path, &size);
  data[size] = '\0';
  int w = 0, h = 0, max = 0, consumed = 0;
  if (sscanf((const char *)data, "P5 %d %d %d%n", &w, &h, &max, &consumed) != 3 || max != 255 ||
      w <= 0 || h <= 0 || (size_t)consumed + 1 + (size_t)w * (size_t)h != size) {
    fail(path, "not an 8-bit binary PGM of its size");
  }
  uint8_t *pixels = malloc((size_t)w * (size_t)h);
  if (!pixels) abort();
  memcpy(pixels, data + consumed + 1, (size_t)w * (size_t)h);
  free(data);
  *width = w;
  *height = h;
  return pixels;
}
