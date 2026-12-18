/* Text layout without LVGL: how LVGL 9.5's label places text, in plain C.
 *
 * Host tests use this for legacy label layout, including glyph spacing and
 * truncation. No firmware calls it today. The
 * system scene's runtime text is GSP's own (docs/GSP-UI-ARCHITECTURE.md), and
 * only the host tests build src/port/mosaico_text_layout.c. This module
 * reproduces what lv_label does, statement by statement:
 * - line breaking (lv_text_get_next_line): the device's break characters,
 *   CJK letters as words, newlines, the width limit with letter spacing, and
 *   long words, which LV_TXT_LINE_BREAK_LONG_LEN = 0 breaks only when they
 *   start a line (at the first letter that overflows);
 * - line and text widths, the label's text size and its self size;
 * - LV_LABEL_LONG_WRAP, LV_LABEL_LONG_DOT and LV_LABEL_LONG_CLIP, with the
 *   dots written over the text as LVGL writes them, and not at all into
 *   static text (lv_label_set_text_static), which LVGL cannot modify;
 * - left, centre and right alignment, letter and line spacing, the line
 *   positions and each glyph's pen and bitmap box as the draw path computes
 *   them, kerning included, and the area LVGL clips the text to;
 * - lv_label_get_letter_pos() and lv_label_get_letter_on(), whose arithmetic
 *   differs from the draw path's (see mosaico_text_letter_pos());
 * - which lines hold kerned pairs: GSP applies no kerning to runtime text, so
 *   a runtime string whose line has one breaks owner decision O2 unless its
 *   letters are placed one by one.
 * sim/test_text_layout.c holds it to digests recorded when it was proven
 * equal to real LVGL configured like the device: letter positions, self
 * sizes, the draw path's glyph boxes and the rendered pixels.
 *
 * The configuration is the device's (sdkconfig and LVGL's Kconfig defaults):
 * UTF-8, the break characters below, LV_TXT_LINE_BREAK_LONG_LEN 0, font
 * placeholders on, no BiDi and no Arabic shaping. Not ported, because the
 * runtime does not use them: recolour commands, the scroll long modes, text
 * selection, underline and strikethrough, the long-text hint (an optimisation
 * for labels at least 1024 px tall) and a scrolled label's offset.
 *
 * Derived from LVGL 9.5 (src/misc/lv_text.c, src/misc/lv_text_private.h,
 * src/widgets/label/lv_label.c, src/draw/lv_draw_label.c,
 * src/font/lv_font.c):
 *
 * MIT licence
 * Copyright (c) 2025 LVGL Kft
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CONFIG_LV_TXT_BREAK_CHARS on the device: LVGL's Kconfig default, without
 * the ']' of lv_conf_internal.h's built-in default. */
#define MOSAICO_TEXT_BREAK_CHARS  " ,.;:-_)}"
#define MOSAICO_TEXT_COORD_MAX    536870911 /* LV_COORD_MAX */
#define MOSAICO_TEXT_LEN_MAX      UINT32_MAX /* LV_TEXT_LEN_MAX */
#define MOSAICO_TEXT_DOT_NUM      3u        /* LV_LABEL_DOT_NUM */
#define MOSAICO_TEXT_NO_DOTS      UINT32_MAX /* LV_LABEL_DOT_BEGIN_INV */

/* lv_text_flag_t (the recolour flag is not ported). */
enum {
  MOSAICO_TEXT_FLAG_NONE = 0x00,
  MOSAICO_TEXT_FLAG_EXPAND = 0x01,    /* ignore the width: lines end at newlines */
  MOSAICO_TEXT_FLAG_FIT = 0x02,       /* the width is the longest line's */
  MOSAICO_TEXT_FLAG_BREAK_ALL = 0x04, /* break anywhere, not only between words */
};

/* lv_text_align_t: AUTO is LEFT without BiDi. */
typedef enum {
  MOSAICO_TEXT_ALIGN_AUTO,
  MOSAICO_TEXT_ALIGN_LEFT,
  MOSAICO_TEXT_ALIGN_CENTER,
  MOSAICO_TEXT_ALIGN_RIGHT,
} mosaico_text_align_t;

/* The label long modes the runtime uses (lv_label_long_mode_t). */
typedef enum {
  MOSAICO_TEXT_LONG_WRAP,
  MOSAICO_TEXT_LONG_DOT,
  MOSAICO_TEXT_LONG_CLIP,
} mosaico_text_long_mode_t;

/* ---- fonts ------------------------------------------------------------------ */

typedef struct mosaico_text_font mosaico_text_font_t;

/* A glyph's metrics, as lv_font_glyph_dsc_t carries them. */
typedef struct {
  const mosaico_text_font_t *resolved_font; /* NULL: missing everywhere */
  uint16_t adv_w;   /* px, with the kerning to the next letter */
  uint16_t box_w;
  uint16_t box_h;
  int16_t ofs_x;
  int16_t ofs_y;
  bool is_placeholder;
} mosaico_text_glyph_dsc_t;

/* A font's glyph lookup (lv_font_t.get_glyph_dsc). letter_next is the next
 * letter for kerning, or 0; lv_font_conv fonts give (adv_w + kern + 8) >> 4
 * from their 1/16 px values. Return false when the font lacks the letter. */
typedef bool (*mosaico_text_glyph_cb_t)(const mosaico_text_font_t *font, uint32_t letter,
                                        uint32_t letter_next, mosaico_text_glyph_dsc_t *out);

/* What LVGL's text code reads from an lv_font_t. */
struct mosaico_text_font {
  mosaico_text_glyph_cb_t get_glyph;
  int32_t line_height;
  int32_t base_line;       /* from the bottom of the line */
  bool kerning_none;       /* LV_FONT_KERNING_NONE; only the first font's counts */
  const mosaico_text_font_t *fallback;
  const void *user_data;
};

/* lv_font_get_glyph_dsc(): the first font of the fallback chain that has the
 * letter; a missing letter gets a placeholder box and false. */
bool mosaico_text_font_glyph(const mosaico_text_font_t *font, uint32_t letter,
                             uint32_t letter_next, mosaico_text_glyph_dsc_t *out);
/* lv_font_get_glyph_width(): 0 for markers. */
uint16_t mosaico_text_glyph_width(const mosaico_text_font_t *font, uint32_t letter,
                                  uint32_t letter_next);

/* ---- characters (lv_text.c, lv_text_private.h) ------------------------------ */

/* The UTF-8 codec, including LVGL's handling of invalid sequences. */
uint8_t mosaico_text_utf8_size(const char *str);
uint32_t mosaico_text_utf8_next(const char *txt, uint32_t *i);
uint32_t mosaico_text_utf8_prev(const char *txt, uint32_t *i);
uint32_t mosaico_text_utf8_byte_id(const char *txt, uint32_t char_id);
uint32_t mosaico_text_utf8_char_id(const char *txt, uint32_t byte_id);
uint32_t mosaico_text_utf8_length(const char *txt);

bool mosaico_text_is_break_char(uint32_t letter);
/* A letter that is a word of its own (CJK, fullwidth forms, kana). */
bool mosaico_text_is_a_word(uint32_t letter);
/* Control and zero-width letters: no width, never drawn. */
bool mosaico_text_is_marker(uint32_t letter);

/* ---- text measurement (lv_text.c) ------------------------------------------- */

/* lv_text_attributes_t. */
typedef struct {
  int32_t letter_space;
  int32_t line_space;
  int32_t max_width;
  uint32_t flags;
} mosaico_text_attrs_t;

/* lv_text_get_next_line(): the byte length of the line that starts at txt,
 * including its newline and, after a wrap, the spaces that follow it. */
uint32_t mosaico_text_next_line(const char *txt, uint32_t len, const mosaico_text_font_t *font,
                                int32_t *used_width, mosaico_text_attrs_t *attrs);
/* lv_text_get_width(): the first length bytes, the last letter space trimmed. */
int32_t mosaico_text_width(const char *txt, uint32_t length, const mosaico_text_font_t *font,
                           const mosaico_text_attrs_t *attrs);
/* lv_text_get_size_attributes(); with EXPAND it sets attrs->max_width to
 * MOSAICO_TEXT_COORD_MAX, as LVGL does. */
void mosaico_text_size(int32_t *width, int32_t *height, const char *text,
                       const mosaico_text_font_t *font, mosaico_text_attrs_t *attrs);

/* ---- labels (lv_label.c, lv_draw_label.c) ----------------------------------- */

/* A label as LVGL sees it when it lays out and draws the text. */
typedef struct {
  const mosaico_text_font_t *font;
  const char *text;
  bool static_text;       /* set with lv_label_set_text_static(): never dotted */
  mosaico_text_long_mode_t long_mode;
  mosaico_text_align_t align;
  int32_t letter_space;
  int32_t line_space;
  /* The content box (lv_obj_get_content_width/height()), after layout. */
  int32_t content_w;
  int32_t content_h;
  /* The padding around it (labels have no border). The dot search
   * (lv_label_get_letter_on()) subtracts pad_left and pad_top from a point
   * that is already relative to the content, so they move the dots. */
  int32_t pad_left, pad_top, pad_right, pad_bottom;
  /* Style width LV_SIZE_CONTENT, not set by a flex or grid layout. */
  bool width_content;
  /* Style max width and height in px; MOSAICO_TEXT_COORD_MAX when unset. */
  int32_t max_width;
  int32_t max_height;
} mosaico_text_label_t;

/* A line as the draw path places it. Coordinates are relative to the top
 * left of the content box. */
typedef struct {
  uint32_t start;        /* byte range in the drawn text; end includes the */
  uint32_t end;          /* newline or the spaces after a wrap */
  uint32_t first_glyph;  /* index of its first glyph in the glyph array */
  uint32_t glyph_count;  /* its letters, markers and spaces included */
  int32_t x;             /* the pen at the line start, after alignment */
  int32_t y;             /* the line's top */
  int32_t width;         /* lv_text_get_width(): what alignment used */
  /* Letter pairs in the line whose kerning moves the second letter. GSP
   * applies no kerning to runtime text, so a runtime string laid out one
   * label per line must have none (owner decision O2). */
  uint32_t kerned_pairs;
} mosaico_text_line_t;

/* One letter as the draw path places it (lv_draw_label_iterate_characters()
 * and lv_draw_unit_draw_letter()). */
typedef struct {
  uint32_t offset;       /* byte offset in the drawn text */
  uint32_t letter;       /* Unicode; 0 for an invalid UTF-8 sequence */
  int32_t pen_x;         /* the pen before the letter */
  int32_t pen_y;         /* the line's top */
  int32_t advance;       /* what the pen moves, letter space excluded */
  /* The bitmap box LVGL blends the glyph into: pen_x + ofs_x, and the base
   * line of the label's own font, also for a fallback font's glyph. */
  int32_t box_x1, box_y1, box_x2, box_y2;
  const mosaico_text_font_t *font; /* the font that has the glyph */
  /* LVGL draws the glyph: not a marker and a non-empty box. */
  bool drawn;
  /* No font has the letter. Instead of a bitmap LVGL then draws the
   * placeholder box below with lv_draw_sw_border(), 1 px wide in the text
   * colour. */
  bool placeholder;
  int32_t bg_x1, bg_y1, bg_x2, bg_y2;
} mosaico_text_glyph_t;

/* The layout's storage, provided by the caller, and its results. */
typedef struct {
  /* Receives the dotted copy of the text when LVGL adds dots;
   * strlen(label->text) + 1 bytes are always enough. */
  char *text_buf;
  size_t text_buf_size;
  mosaico_text_line_t *lines;
  size_t line_capacity;
  mosaico_text_glyph_t *glyphs;
  size_t glyph_capacity;

  /* The text as LVGL draws it (lv_label_get_text()): label->text or
   * text_buf. */
  const char *text;
  uint32_t dot_begin;  /* byte offset of the dots, or MOSAICO_TEXT_NO_DOTS */
  /* Every line and letter; only the first capacity ones are stored. */
  size_t line_count;
  size_t glyph_count;
  /* label->text_size (lv_label_refr_text()). */
  int32_t text_w, text_h;
  /* lv_obj_get_self_width() and lv_obj_get_self_height(). */
  int32_t self_w, self_h;
  /* LVGL draws nothing: empty text or an empty content box. */
  bool hidden;
  /* LVGL clips the text to this area, relative to the content box, and to
   * the clip area of the label's parents, and draws nothing when the content
   * box is outside the parents' clip area. CLIP clips to the content box;
   * WRAP and DOT clip only at the content's bottom, and elsewhere at the
   * label's area grown by a quarter of the line height (the label's extra
   * draw size, which LVGL refreshes when the size or all styles change, not
   * when only the font does). */
  int32_t clip_x1, clip_y1, clip_x2, clip_y2;
} mosaico_text_layout_t;

/* get_label_flags(): EXPAND for CLIP, FIT for a content width without a max
 * width. */
uint32_t mosaico_text_label_flags(const mosaico_text_label_t *label);

/* Lay a label out as LVGL draws it, after lv_label_refr_text(). Returns false
 * when text_buf, lines or glyphs are too small; the counts still say how many
 * were needed. */
bool mosaico_text_layout(const mosaico_text_label_t *label, mosaico_text_layout_t *layout);

/* The lines [*first, *end) LVGL draws when the text is clipped to the rows
 * clip_y1..clip_y2, relative to the content box (the layout's clip area,
 * narrowed by the parents'). The draw loop skips the leading lines whose
 * font line height ends above those rows, draws the next line in any case,
 * and stops at the first line after it that starts below them, even where a
 * glyph of a skipped line would reach into the rows. (LVGL also skips a
 * glyph whose box and placeholder box are both outside the clip area, which
 * changes no pixel.) */
void mosaico_text_clip_lines(const mosaico_text_label_t *label, const mosaico_text_layout_t *layout,
                             int32_t clip_y1, int32_t clip_y2, size_t *first, size_t *end);

/* lv_label_get_letter_pos() of the drawn text: relative to the content box,
 * which is not always where the draw path puts the letter. It aligns a line
 * by w / 2 - line_w / 2 instead of (w - line_w) / 2, breaks a dotted label's
 * last full line anywhere, and adds one letter space when char_id differs
 * from the line's first byte offset, which it wrongly compares it to. */
void mosaico_text_letter_pos(const mosaico_text_label_t *label, const char *text,
                             uint32_t char_id, int32_t *x, int32_t *y);

/* lv_label_get_letter_on(label, point, false): the letter at a point
 * relative to the label's top left (not the content's). */
uint32_t mosaico_text_letter_on(const mosaico_text_label_t *label, const char *text,
                                int32_t x, int32_t y);

#ifdef __cplusplus
}
#endif
