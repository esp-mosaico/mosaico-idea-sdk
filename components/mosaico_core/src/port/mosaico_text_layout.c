/* Owns: LVGL 9.5's label text layout in plain C (mosaico_text_layout.h).
 * Tested by: text_layout_parity (frozen vectors recorded against LVGL); no
 * firmware builds it. */
/* LVGL 9.5's label text layout in plain C; see mosaico_text_layout.h, which
 * carries LVGL's MIT licence notice for the code ported here from
 * src/misc/lv_text.c, src/widgets/label/lv_label.c, src/draw/lv_draw_label.c
 * and src/font/lv_font.c. The statements follow LVGL's, including its integer
 * types, its evaluation order and its quirks, because every position must be
 * bit-exact. */
#include "mosaico_text_layout.h"

#include <string.h>

#define NO_BREAK_FOUND UINT32_MAX
#define TEXT_MIN(a, b) ((a) < (b) ? (a) : (b))
#define TEXT_MAX(a, b) ((a) > (b) ? (a) : (b))

/* lv_text.c: the macros see the byte's low 8 bits, whatever char's sign. */
#define IS_ASCII(v)        (((v) & 0x80U) == 0x00U)
#define IS_2BYTES_CODE(v)  (((v) & 0xE0U) == 0xC0U)
#define IS_3BYTES_CODE(v)  (((v) & 0xF0U) == 0xE0U)
#define IS_4BYTES_CODE(v)  (((v) & 0xF8U) == 0xF0U)
#define IS_INVALID_CODE(v) (((v) & 0xC0U) != 0x80U)

/* ---- UTF-8 (lv_text.c) --------------------------------------------------------- */

uint8_t mosaico_text_utf8_size(const char *str) {
  const uint8_t c = (uint8_t)str[0];
  if (IS_ASCII(c)) return 1;
  else if (IS_2BYTES_CODE(c)) return 2;
  else if (IS_3BYTES_CODE(c)) return 3;
  else if (IS_4BYTES_CODE(c)) return 4;
  return 0;
}

uint32_t mosaico_text_utf8_next(const char *txt, uint32_t *i) {
  uint32_t result = 0;

  uint32_t i_tmp = 0;
  if (i == NULL) i = &i_tmp;

  if (txt == NULL || txt[*i] == '\0') return result;
  const uint8_t *s = (const uint8_t *)txt;

  if (IS_ASCII(s[*i])) {
    result = s[*i];
    (*i)++;
  } else {
    /* An invalid continuation byte ends the letter as 0, with *i on it. */
    if (IS_2BYTES_CODE(s[*i])) {
      result = (uint32_t)(s[*i] & 0x1F) << 6;
      (*i)++;
      if (IS_INVALID_CODE(s[*i])) return 0;
      result += (s[*i] & 0x3F);
      (*i)++;
    } else if (IS_3BYTES_CODE(s[*i])) {
      result = (uint32_t)(s[*i] & 0x0F) << 12;
      (*i)++;

      if (IS_INVALID_CODE(s[*i])) return 0;
      result += (uint32_t)(s[*i] & 0x3F) << 6;
      (*i)++;

      if (IS_INVALID_CODE(s[*i])) return 0;
      result += (s[*i] & 0x3F);
      (*i)++;
    } else if (IS_4BYTES_CODE(s[*i])) {
      result = (uint32_t)(s[*i] & 0x07) << 18;
      (*i)++;

      if (IS_INVALID_CODE(s[*i])) return 0;
      result += (uint32_t)(s[*i] & 0x3F) << 12;
      (*i)++;

      if (IS_INVALID_CODE(s[*i])) return 0;
      result += (uint32_t)(s[*i] & 0x3F) << 6;
      (*i)++;

      if (IS_INVALID_CODE(s[*i])) return 0;
      result += s[*i] & 0x3F;
      (*i)++;
    } else {
      (*i)++; /* not a lead byte: skip it */
    }
  }
  return result;
}

uint32_t mosaico_text_utf8_prev(const char *txt, uint32_t *i) {
  uint8_t c_size;
  uint8_t cnt = 0;

  /* Step back to a byte that starts a letter, at most four times. */
  (*i)--;
  do {
    if (cnt >= 4) return 0;

    c_size = mosaico_text_utf8_size(&txt[*i]);
    if (c_size == 0) {
      if (*i != 0) (*i)--;
      else return 0;
    }
    cnt++;
  } while (c_size == 0);

  uint32_t i_tmp = *i;
  return mosaico_text_utf8_next(txt, &i_tmp);
}

uint32_t mosaico_text_utf8_byte_id(const char *txt, uint32_t char_id) {
  uint32_t i;
  uint32_t byte_cnt = 0;
  for (i = 0; i < char_id && txt[byte_cnt] != '\0'; i++) {
    uint8_t c_size = mosaico_text_utf8_size(&txt[byte_cnt]);
    /* An invalid byte counts as one letter of one byte. */
    byte_cnt += c_size ? c_size : 1;
  }
  return byte_cnt;
}

uint32_t mosaico_text_utf8_char_id(const char *txt, uint32_t byte_id) {
  uint32_t i = 0;
  uint32_t char_cnt = 0;

  while (i < byte_id) {
    mosaico_text_utf8_next(txt, &i);
    char_cnt++;
  }
  return char_cnt;
}

uint32_t mosaico_text_utf8_length(const char *txt) {
  uint32_t len = 0;
  uint32_t i = 0;

  while (txt[i] != '\0') {
    mosaico_text_utf8_next(txt, &i);
    len++;
  }
  return len;
}

/* lv_text_encoded_letter_next_2(): the letter at *ofs and the one after it,
 * which may lie beyond the line or the length being measured. */
static void letter_next_2(const char *txt, uint32_t *letter, uint32_t *letter_next, uint32_t *ofs) {
  *letter = mosaico_text_utf8_next(txt, ofs);
  *letter_next = *letter != '\0' ? mosaico_text_utf8_next(&txt[*ofs], NULL) : 0;
}

/* ---- character classes (lv_text_private.h) ------------------------------------ */

bool mosaico_text_is_break_char(uint32_t letter) {
  static const char break_chars[] = MOSAICO_TEXT_BREAK_CHARS;
  for (uint8_t i = 0; break_chars[i] != '\0'; i++) {
    if (letter == (uint32_t)break_chars[i]) return true;
  }
  return false;
}

bool mosaico_text_is_a_word(uint32_t letter) {
  if (letter == 0) return false;
  if (letter >= 0x4E00 && letter <= 0x9FFF) return true;  /* CJK unified ideographs */
  if (letter >= 0xFF01 && letter <= 0xFF5E) return true;  /* fullwidth ASCII variants */
  if (letter >= 0x3000 && letter <= 0x303F) return true;  /* CJK symbols and punctuation */
  if (letter >= 0x2E80 && letter <= 0x2EFF) return true;  /* CJK radicals supplement */
  if (letter >= 0x31C0 && letter <= 0x31EF) return true;  /* CJK strokes */
  if (letter >= 0x3040 && letter <= 0x30FF) return true;  /* hiragana and katakana */
  if (letter >= 0xFE10 && letter <= 0xFE1F) return true;  /* vertical forms */
  if (letter >= 0xFE30 && letter <= 0xFE4F) return true;  /* CJK compatibility forms */
  return false;
}

bool mosaico_text_is_marker(uint32_t letter) {
  if (letter < 0x20) return true;
  if (letter == 0x061C) return true;                    /* Arabic letter mark */
  if (letter == 0x115F) return true;                    /* Hangul fillers */
  if (letter == 0x1160) return true;
  if (letter >= 0x180B && letter <= 0x180E) return true;
  if (letter >= 0x200B && letter <= 0x200F) return true;
  if (letter >= 0x2028 && letter <= 0x202F) return true;
  if (letter >= 0x205F && letter <= 0x206F) return true;
  if (letter == 0xFEFF) return true;                    /* zero width no-break space */
  if (letter == 0xF8FF) return true;                    /* LV_SYMBOL_DUMMY */
  return false;
}

/* ---- fonts (lv_font.c) -------------------------------------------------------- */

bool mosaico_text_font_glyph(const mosaico_text_font_t *font_p, uint32_t letter,
                             uint32_t letter_next, mosaico_text_glyph_dsc_t *dsc_out) {
  const mosaico_text_font_t *placeholder_font = NULL;
  const mosaico_text_font_t *f = font_p;
  /* The first font decides whether the chain kerns. */
  const bool has_kerning = !f->kerning_none;

  memset(dsc_out, 0, sizeof *dsc_out);

  while (f) {
    bool found = f->get_glyph(f, letter, has_kerning ? letter_next : 0, dsc_out);
    if (found) {
      if (!dsc_out->is_placeholder) {
        dsc_out->resolved_font = f;
        return true;
      } else if (placeholder_font == NULL) {
        placeholder_font = f;
      }
    }
    f = f->fallback;
  }

  if (placeholder_font != NULL) {
    placeholder_font->get_glyph(placeholder_font, letter, has_kerning ? letter_next : 0, dsc_out);
    dsc_out->resolved_font = placeholder_font;
    return true;
  }

  /* LV_USE_FONT_PLACEHOLDER: a box half the line height wide. */
  dsc_out->box_w = (uint16_t)(font_p->line_height / 2);
  dsc_out->adv_w = (uint16_t)(dsc_out->box_w + 2);
  dsc_out->resolved_font = NULL;
  dsc_out->box_h = (uint16_t)font_p->line_height;
  dsc_out->ofs_x = 0;
  dsc_out->ofs_y = 0;
  dsc_out->is_placeholder = true;
  return false;
}

uint16_t mosaico_text_glyph_width(const mosaico_text_font_t *font, uint32_t letter,
                                  uint32_t letter_next) {
  mosaico_text_glyph_dsc_t g;
  if (mosaico_text_is_marker(letter)) return 0;
  mosaico_text_font_glyph(font, letter, letter_next, &g);
  return g.adv_w;
}

/* ---- line breaking and widths (lv_text.c) ------------------------------------- */

/* lv_text_get_next_word(): the byte length of the word at txt, which ends at
 * a break character, a newline or a CJK letter; 0 when it does not fit and
 * may move to the next line. word_w receives its width. */
static uint32_t next_word(const char *txt, const mosaico_text_font_t *font, int32_t letter_space,
                          int32_t max_width, uint32_t flag, uint32_t *word_w_ptr) {
  if (txt == NULL || txt[0] == '\0') return 0;
  if (font == NULL) return 0;

  if (flag & MOSAICO_TEXT_FLAG_EXPAND) max_width = MOSAICO_TEXT_COORD_MAX;

  uint32_t i = 0, i_next = 0, i_next_next = 0;
  uint32_t letter = 0;
  uint32_t letter_next = 0;
  int32_t letter_w;
  int32_t cur_w = 0;                     /* width of the letters so far */
  uint32_t word_len = 0;                 /* letters so far */
  uint32_t break_index = NO_BREAK_FOUND; /* the first letter that overflows */

  letter = mosaico_text_utf8_next(txt, &i_next);
  i_next_next = i_next;

  /* Walk the whole word, whether or not it fits. */
  while (txt[i] != '\0') {
    letter_next = mosaico_text_utf8_next(txt, &i_next_next);
    word_len++;

    letter_w = mosaico_text_glyph_width(font, letter, letter_next);
    cur_w += letter_w;

    if (letter_w > 0) cur_w += letter_space;

    /* The letter that overflows, measured without its letter space. */
    if (break_index == NO_BREAK_FOUND && (cur_w - letter_space) > max_width) {
      break_index = i;
      if (flag & MOSAICO_TEXT_FLAG_BREAK_ALL) break;
    }

    if (letter == '\n' || letter == '\r' || mosaico_text_is_break_char(letter)) {
      /* A break character first is a word of its own, when it fits. */
      if (i == 0 && break_index == NO_BREAK_FOUND && word_w_ptr != NULL) *word_w_ptr = (uint32_t)cur_w;
      word_len--;
      break;
    } else if (mosaico_text_is_a_word(letter_next) || mosaico_text_is_a_word(letter)) {
      /* A CJK letter is a word; LVGL writes the width even past the limit. */
      *word_w_ptr = (uint32_t)cur_w;
      i = i_next;
      break;
    }

    if (word_w_ptr != NULL && break_index == NO_BREAK_FOUND) *word_w_ptr = (uint32_t)cur_w;

    i = i_next;
    i_next = i_next_next;
    letter = letter_next;
  }

  /* The whole word fits. */
  if (break_index == NO_BREAK_FOUND) {
    if (word_len == 0 || (letter == '\r' && letter_next == '\n')) i = i_next;
    return i;
  }

  /* LV_TXT_LINE_BREAK_LONG_LEN == 0: a word that does not fit is broken only
   * when it starts the line (BREAK_ALL), else it moves to the next line. */
  if (flag & MOSAICO_TEXT_FLAG_BREAK_ALL) return break_index;
  if (word_w_ptr != NULL) *word_w_ptr = 0;
  return 0;
}

uint32_t mosaico_text_next_line(const char *txt, uint32_t len, const mosaico_text_font_t *font,
                                int32_t *used_width, mosaico_text_attrs_t *attrs) {
  if (used_width) *used_width = 0;

  if (txt == NULL) return 0;
  if (txt[0] == '\0') return 0;
  if (font == NULL) return 0;

  int32_t line_w = 0;

  /* Without a width limit a line ends only at a newline. */
  if ((attrs->flags & MOSAICO_TEXT_FLAG_EXPAND) || (attrs->flags & MOSAICO_TEXT_FLAG_FIT)) {
    uint32_t i;
    for (i = 0; i < len && txt[i] != '\n' && txt[i] != '\r' && txt[i] != '\0'; i++) {
    }
    if (i < len && txt[i] != '\0') i++; /* past the newline */
    if (used_width) *used_width = -1;
    return i;
  }

  if (attrs->flags & MOSAICO_TEXT_FLAG_EXPAND) attrs->max_width = MOSAICO_TEXT_COORD_MAX;

  uint32_t i = 0;
  /* Unsigned, as in LVGL: a word wider than what is left wraps it around. */
  uint32_t max_width = (uint32_t)attrs->max_width;
  bool explicit_new_line = false;

  while (i < len && txt[i] != '\0' && max_width > 0) {
    uint32_t word_flag = attrs->flags;

    /* The line's first word breaks anywhere rather than not at all. */
    if (i == 0) word_flag |= MOSAICO_TEXT_FLAG_BREAK_ALL;

    uint32_t word_w = 0;
    uint32_t advance = next_word(&txt[i], font, attrs->letter_space, (int32_t)max_width,
                                 word_flag, &word_w);
    max_width -= word_w;
    line_w = (int32_t)((uint32_t)line_w + word_w);

    if (advance == 0) break;

    i += advance;

    if (txt[0] == '\n' || txt[0] == '\r') {
      explicit_new_line = true;
      break;
    }

    if (txt[i] == '\n' || txt[i] == '\r') {
      i++; /* the newline belongs to this line */
      explicit_new_line = true;
      break;
    }
  }

  /* Always step at least one letter. */
  if (i == 0) {
    uint32_t letter = mosaico_text_utf8_next(txt, &i);
    if (used_width != NULL) line_w = mosaico_text_glyph_width(font, letter, '\0');
  }

  if (used_width != NULL) *used_width = line_w;

  /* After a wrap the next line's leading spaces stay on this one. */
  if (!explicit_new_line) {
    while (i < len && txt[i] == ' ') i++;
  }

  return i;
}

int32_t mosaico_text_width(const char *txt, uint32_t length, const mosaico_text_font_t *font,
                           const mosaico_text_attrs_t *attrs) {
  if (txt == NULL) return 0;
  if (font == NULL) return 0;
  if (txt[0] == '\0') return 0;

  uint32_t i = 0;
  int32_t width = 0;

  if (length != 0) {
    while (txt[i] != '\0' && i < length) {
      uint32_t letter;
      uint32_t letter_next;
      letter_next_2(txt, &letter, &letter_next, &i);

      int32_t char_width = mosaico_text_glyph_width(font, letter, letter_next);
      if (char_width > 0) {
        width += char_width;
        width += attrs->letter_space;
      }
    }

    /* Trim the last letter space, unless the sum is not positive. */
    if (width > 0) width -= attrs->letter_space;
  }

  return width;
}

void mosaico_text_size(int32_t *width, int32_t *height, const char *text,
                       const mosaico_text_font_t *font, mosaico_text_attrs_t *attrs) {
  uint32_t line_start = 0;
  uint32_t new_line_start = 0;
  uint16_t letter_height = 0;
  *width = 0;
  *height = 0;

  letter_height = (uint16_t)font->line_height;

  if (attrs->flags & MOSAICO_TEXT_FLAG_EXPAND) attrs->max_width = MOSAICO_TEXT_COORD_MAX;

  /* The height and the longest line. */
  while (text[line_start] != '\0') {
    new_line_start += mosaico_text_next_line(&text[line_start], MOSAICO_TEXT_LEN_MAX, font, NULL, attrs);

    /* LVGL's overflow guard, with the device's 32-bit unsigned long: a
     * negative line space larger than the line height ends the walk. */
    if ((uint32_t)*height + (uint32_t)letter_height + (uint32_t)attrs->line_space > (uint32_t)INT32_MAX) {
      return;
    } else {
      *height += letter_height;
      *height += attrs->line_space;
    }

    int32_t act_line_length = mosaico_text_width(&text[line_start], new_line_start - line_start, font, attrs);

    *width = TEXT_MAX(act_line_length, *width);
    line_start = new_line_start;
  }

  /* A final newline adds an empty line. */
  if ((line_start != 0) && (text[line_start - 1] == '\n' || text[line_start - 1] == '\r')) {
    *height += letter_height + attrs->line_space;
  }

  /* No line space after the last line; an empty text is one line tall. */
  if (*height == 0) *height = letter_height;
  else *height -= attrs->line_space;
}

/* ---- labels (lv_label.c) ------------------------------------------------------ */

uint32_t mosaico_text_label_flags(const mosaico_text_label_t *label) {
  uint32_t flag = MOSAICO_TEXT_FLAG_NONE;
  if (label->long_mode == MOSAICO_TEXT_LONG_CLIP) flag |= MOSAICO_TEXT_FLAG_EXPAND;
  if (label->width_content && label->max_width == MOSAICO_TEXT_COORD_MAX) flag |= MOSAICO_TEXT_FLAG_FIT;
  return flag;
}

/* lv_bidi_calculate_align() without BiDi. */
static mosaico_text_align_t resolve_align(mosaico_text_align_t align) {
  return align == MOSAICO_TEXT_ALIGN_AUTO ? MOSAICO_TEXT_ALIGN_LEFT : align;
}

/* calculate_x_coordinate() of lv_label.c: its own rounding for centring. */
static void calculate_x_coordinate(int32_t *x, mosaico_text_align_t align, const char *txt,
                                   uint32_t length, const mosaico_text_font_t *font, int32_t w,
                                   const mosaico_text_attrs_t *attrs) {
  if (align == MOSAICO_TEXT_ALIGN_CENTER) {
    const int32_t line_w = mosaico_text_width(txt, length, font, attrs);
    *x += w / 2 - line_w / 2;
  } else if (align == MOSAICO_TEXT_ALIGN_RIGHT) {
    const int32_t line_w = mosaico_text_width(txt, length, font, attrs);
    *x += w - line_w;
  }
}

static mosaico_text_attrs_t label_attrs(const mosaico_text_label_t *label) {
  mosaico_text_attrs_t attrs = {0};
  attrs.flags = mosaico_text_label_flags(label);
  attrs.line_space = label->line_space;
  attrs.letter_space = label->letter_space;
  attrs.max_width = label->content_w;
  return attrs;
}

uint32_t mosaico_text_letter_on(const mosaico_text_label_t *label, const char *txt,
                                int32_t x_in, int32_t y_in) {
  int32_t pos_x = x_in - label->pad_left;
  int32_t pos_y = y_in - label->pad_top;

  uint32_t line_start = 0;
  uint32_t new_line_start = 0;
  const int32_t max_h = label->content_h;
  const mosaico_text_font_t *font = label->font;
  const int32_t letter_height = font->line_height;
  int32_t y = 0;

  mosaico_text_attrs_t attrs = label_attrs(label);

  /* Find the line. A dotted label's last full line breaks anywhere. */
  while (txt[line_start] != '\0') {
    bool last_line = y + letter_height + attrs.line_space + letter_height > max_h;
    if (last_line && label->long_mode == MOSAICO_TEXT_LONG_DOT) attrs.flags |= MOSAICO_TEXT_FLAG_BREAK_ALL;

    new_line_start += mosaico_text_next_line(&txt[line_start], MOSAICO_TEXT_LEN_MAX, font, NULL, &attrs);

    if (pos_y <= y + letter_height) {
      /* The last line also counts its terminator. */
      uint32_t tmp = new_line_start;
      uint32_t letter = mosaico_text_utf8_prev(txt, &tmp);
      if (letter != '\n' && txt[new_line_start] == '\0') new_line_start++;
      break;
    }
    y += letter_height + attrs.line_space;

    line_start = new_line_start;
  }

  const char *bidi_txt = txt + line_start;

  int32_t x = 0;
  const mosaico_text_align_t align = resolve_align(label->align);
  uint32_t length = new_line_start - line_start;
  calculate_x_coordinate(&x, align, bidi_txt, length, font, label->content_w, &attrs);

  uint32_t i = 0;
  uint32_t i_act = i;

  if (new_line_start > 0) {
    while (i + line_start < new_line_start) {
      uint32_t letter;
      uint32_t letter_next;
      letter_next_2(bidi_txt, &letter, &letter_next, &i);

      int32_t gw = mosaico_text_glyph_width(font, letter, letter_next);

      /* Stop at the point, at the line's last letter or at the end. */
      if (pos_x < x + gw || i + line_start == new_line_start || txt[i_act + line_start] == '\0') {
        i = i_act;
        break;
      }
      x += gw;
      x += attrs.letter_space;
      i_act = i;
    }
  }

  uint32_t logical_pos = mosaico_text_utf8_char_id(bidi_txt, i);
  return logical_pos + mosaico_text_utf8_char_id(txt, line_start);
}

void mosaico_text_letter_pos(const mosaico_text_label_t *label, const char *txt,
                             uint32_t char_id, int32_t *pos_x, int32_t *pos_y) {
  const mosaico_text_align_t align = resolve_align(label->align);

  if (txt[0] == '\0') {
    *pos_y = 0;
    switch (align) {
      case MOSAICO_TEXT_ALIGN_RIGHT: *pos_x = label->content_w; break;
      case MOSAICO_TEXT_ALIGN_CENTER: *pos_x = label->content_w / 2; break;
      default: *pos_x = 0; break;
    }
    return;
  }

  const uint32_t byte_id = mosaico_text_utf8_byte_id(txt, char_id);
  mosaico_text_attrs_t attrs = label_attrs(label);

  const mosaico_text_font_t *font = label->font;
  const int32_t letter_height = font->line_height;
  const int32_t max_h = label->content_h;

  /* Find the line, breaking a dotted label's last full line anywhere. */
  int32_t y = 0;
  uint32_t line_start = 0;
  uint32_t new_line_start = 0;
  while (txt[new_line_start] != '\0') {
    bool last_line = y + letter_height + attrs.line_space + letter_height > max_h;
    if (last_line && label->long_mode == MOSAICO_TEXT_LONG_DOT) attrs.flags |= MOSAICO_TEXT_FLAG_BREAK_ALL;

    new_line_start += mosaico_text_next_line(&txt[line_start], MOSAICO_TEXT_LEN_MAX, font, NULL, &attrs);

    if (byte_id < new_line_start || txt[new_line_start] == '\0') break;

    y += letter_height + attrs.line_space;
    line_start = new_line_start;
  }

  /* After a final newline the end is on a line of its own. */
  if (byte_id > 0) {
    if ((txt[byte_id - 1] == '\n' || txt[byte_id - 1] == '\r') && txt[byte_id] == '\0') {
      y += letter_height + attrs.line_space;
      line_start = byte_id;
    }
  }

  const char *bidi_txt = &txt[line_start];
  uint32_t visual_byte_pos = byte_id - line_start;

  int32_t x = mosaico_text_width(bidi_txt, visual_byte_pos, font, &attrs);
  /* LVGL compares a letter index with a byte offset here. */
  if (char_id != line_start) x += attrs.letter_space;

  uint32_t length = new_line_start - line_start;
  calculate_x_coordinate(&x, align, bidi_txt, length, font, label->content_w, &attrs);
  *pos_x = x;
  *pos_y = y;
}

/* The dots of LV_LABEL_LONG_DOT (lv_label_refr_text()): where they start in
 * the text, or MOSAICO_TEXT_NO_DOTS. size_h is the text height. */
static uint32_t dot_begin_of(const mosaico_text_label_t *label, int32_t size_h) {
  const mosaico_text_font_t *font = label->font;
  const char *text = label->text;
  const int32_t line_height = font->line_height;

  if (!(size_h > label->content_h &&                          /* overflows */
        size_h > line_height &&                               /* more than one line */
        mosaico_text_utf8_length(text) > MOSAICO_TEXT_DOT_NUM)) { /* not all dots */
    return MOSAICO_TEXT_NO_DOTS;
  }

  /* LVGL divides by the line pitch below: undefined when it is 0. */
  if (line_height + label->line_space == 0) return MOSAICO_TEXT_NO_DOTS;

  int32_t p_x;
  int32_t p_y;
  int32_t y_overed;
  /* Room for the dots at the end of the last line that fits. */
  p_x = label->content_w -
        (mosaico_text_glyph_width(font, '.', '.') + label->letter_space) * (int32_t)MOSAICO_TEXT_DOT_NUM;
  p_y = label->content_h;
  y_overed = p_y % (line_height + label->line_space);
  if (y_overed >= line_height) {
    p_y -= y_overed;
    p_y += line_height;
  } else {
    p_y -= y_overed;
    p_y -= label->line_space;
  }

  uint32_t letter_id = mosaico_text_letter_on(label, text, p_x, p_y);

  /* Keep MOSAICO_TEXT_DOT_NUM bytes for the dots. */
  size_t txt_len = strlen(text);
  uint32_t byte_id = mosaico_text_utf8_byte_id(text, letter_id);
  while (byte_id + MOSAICO_TEXT_DOT_NUM > txt_len) {
    mosaico_text_utf8_prev(text, &byte_id);
    letter_id--;
  }
  return byte_id;
}

/* ---- the draw path (lv_draw_label.c) -------------------------------------------- */

/* The letters of one line as the draw path's inner loop places them. */
static void place_line(const mosaico_text_label_t *label, const char *text, uint32_t line_start,
                       uint32_t line_end, mosaico_text_line_t *line, mosaico_text_layout_t *out) {
  const mosaico_text_font_t *font = label->font;
  const int32_t line_height = font->line_height + label->line_space;
  const char *bidi_txt = text + line_start;
  int32_t pos_x = line->x;
  const int32_t pos_y = line->y;
  uint32_t next_char_offset = 0;

  line->first_glyph = (uint32_t)out->glyph_count;
  line->glyph_count = 0;
  line->kerned_pairs = 0;

  while (next_char_offset < line_end - line_start) {
    mosaico_text_glyph_t g;
    mosaico_text_glyph_dsc_t dsc;
    uint32_t letter;
    uint32_t letter_next;

    memset(&g, 0, sizeof g);
    g.offset = line_start + next_char_offset;
    /* letter_next may be the next line's first letter: it kerns too. */
    letter_next_2(bidi_txt, &letter, &letter_next, &next_char_offset);

    mosaico_text_font_glyph(font, letter, letter_next, &dsc);
    const int32_t letter_w = mosaico_text_is_marker(letter) ? 0 : dsc.adv_w;

    /* A kerned pair: kerning changed this advance and the next letter is on
     * the same line, where a label without kerning would put it elsewhere. */
    if (next_char_offset < line_end - line_start && !mosaico_text_is_marker(letter) &&
        mosaico_text_glyph_width(font, letter, 0) != dsc.adv_w) {
      line->kerned_pairs++;
    }

    g.letter = letter;
    g.pen_x = pos_x;
    g.pen_y = pos_y;
    g.advance = letter_w;
    g.font = dsc.resolved_font;

    /* The placeholder box: the letter's cell, letter space shared. */
    g.bg_x1 = pos_x - label->letter_space / 2;
    g.bg_y1 = pos_y;
    g.bg_x2 = pos_x + letter_w - 1 + (label->letter_space + 1) / 2;
    g.bg_y2 = pos_y + line_height - 1;

    /* lv_draw_unit_draw_letter(): markers and empty boxes draw nothing. */
    g.box_x1 = pos_x + dsc.ofs_x;
    g.box_x2 = g.box_x1 + dsc.box_w - 1;
    g.box_y1 = pos_y + (font->line_height - font->base_line) - dsc.box_h - dsc.ofs_y;
    g.box_y2 = g.box_y1 + dsc.box_h - 1;
    g.drawn = !mosaico_text_is_marker(letter) && dsc.box_h != 0 && dsc.box_w != 0;
    g.placeholder = g.drawn && dsc.resolved_font == NULL;

    if (out->glyph_count < out->glyph_capacity) out->glyphs[out->glyph_count] = g;
    out->glyph_count++;
    line->glyph_count++;

    if (letter_w > 0) pos_x += letter_w + label->letter_space;
  }
}

bool mosaico_text_layout(const mosaico_text_label_t *label, mosaico_text_layout_t *out) {
  const mosaico_text_font_t *font = label->font;
  bool complete = true;

  out->text = label->text;
  out->dot_begin = MOSAICO_TEXT_NO_DOTS;
  out->line_count = 0;
  out->glyph_count = 0;

  /* The text size (lv_label_refr_text()), with the label's flags. */
  mosaico_text_attrs_t attrs = label_attrs(label);
  mosaico_text_size(&out->text_w, &out->text_h, label->text, font, &attrs);

  /* The self size (LV_EVENT_GET_SELF_SIZE): without FIT, and wrapped at the
   * max width when the width follows the content. */
  {
    mosaico_text_attrs_t self_attrs = {0};
    int32_t w = label->width_content ? MOSAICO_TEXT_COORD_MAX : label->content_w;
    w = TEXT_MIN(w, label->max_width);
    self_attrs.letter_space = label->letter_space;
    self_attrs.line_space = label->line_space;
    self_attrs.flags = label->long_mode == MOSAICO_TEXT_LONG_CLIP ? MOSAICO_TEXT_FLAG_EXPAND : 0;
    self_attrs.max_width = w;
    int32_t self_w, self_h;
    mosaico_text_size(&self_w, &self_h, label->text, font, &self_attrs);
    self_h = TEXT_MIN(self_h, label->max_height);
    /* lv_obj_get_self_width/height() start from 0. */
    out->self_w = TEXT_MAX(0, self_w);
    out->self_h = TEXT_MAX(0, self_h);
  }

  /* LV_LABEL_LONG_DOT writes the dots over a copy of the text; LVGL cannot
   * write into static text and leaves it whole. */
  if (label->long_mode == MOSAICO_TEXT_LONG_DOT) {
    const uint32_t dot_begin = dot_begin_of(label, out->text_h);
    if (dot_begin != MOSAICO_TEXT_NO_DOTS && !label->static_text) {
      const size_t len = strlen(label->text);
      if (out->text_buf == NULL || out->text_buf_size < len + 1) return false;
      memcpy(out->text_buf, label->text, len + 1);
      uint32_t i = 0;
      for (; i < MOSAICO_TEXT_DOT_NUM && out->text_buf[dot_begin + i]; i++) {
        out->text_buf[dot_begin + i] = '.';
      }
      out->text_buf[dot_begin + i] = '\0';
      out->text = out->text_buf;
      out->dot_begin = dot_begin;
    }
  }

  /* draw_main(): CLIP clips to the content box; WRAP and DOT only at its
   * bottom, else at the label's area grown by its extra draw size. */
  if (label->long_mode == MOSAICO_TEXT_LONG_CLIP) {
    out->clip_x1 = 0;
    out->clip_y1 = 0;
    out->clip_x2 = label->content_w - 1;
    out->clip_y2 = label->content_h - 1;
  } else {
    const int32_t ext = font->line_height / 4;
    out->clip_x1 = -label->pad_left - ext;
    out->clip_y1 = -label->pad_top - ext;
    out->clip_x2 = label->content_w - 1 + label->pad_right + ext;
    out->clip_y2 = label->content_h - 1;
  }

  /* An empty content box has no common area with any clip, and
   * lv_draw_label() refuses empty text. */
  const char *text = out->text;
  out->hidden = label->content_w <= 0 || label->content_h <= 0 || text[0] == '\0';

  /* lv_draw_label_iterate_characters(): the width limit is the content's;
   * with EXPAND the text's own width, which line breaking then ignores. */
  mosaico_text_attrs_t draw_attrs = {0};
  draw_attrs.letter_space = label->letter_space;
  draw_attrs.flags = attrs.flags;
  draw_attrs.max_width = (attrs.flags & MOSAICO_TEXT_FLAG_EXPAND) ? out->text_w : label->content_w;

  const mosaico_text_align_t align = resolve_align(label->align);
  const int32_t line_height = font->line_height + label->line_space;
  const int32_t w = label->content_w;
  int32_t pos_y = 0;
  uint32_t line_start = 0;
  uint32_t line_end = mosaico_text_next_line(text, MOSAICO_TEXT_LEN_MAX, font, NULL, &draw_attrs);

  while (text[line_start] != '\0') {
    mosaico_text_line_t line;
    memset(&line, 0, sizeof line);
    line.start = line_start;
    line.end = line_end;
    line.y = pos_y;
    line.width = mosaico_text_width(&text[line_start], line_end - line_start, font, &draw_attrs);
    /* The draw path's centring, which rounds unlike lv_label.c's. */
    line.x = 0;
    if (align == MOSAICO_TEXT_ALIGN_CENTER) line.x += (w - line.width) / 2;
    else if (align == MOSAICO_TEXT_ALIGN_RIGHT) line.x += w - line.width;

    place_line(label, text, line_start, line_end, &line, out);
    if (out->line_count < out->line_capacity) out->lines[out->line_count] = line;
    out->line_count++;

    line_start = line_end;
    line_end += mosaico_text_next_line(&text[line_start], MOSAICO_TEXT_LEN_MAX, font, NULL, &draw_attrs);
    pos_y += line_height;
  }

  if (out->line_count > out->line_capacity || out->glyph_count > out->glyph_capacity) complete = false;
  return complete;
}

void mosaico_text_clip_lines(const mosaico_text_label_t *label, const mosaico_text_layout_t *layout,
                             int32_t clip_y1, int32_t clip_y2, size_t *first, size_t *end) {
  const int32_t line_height_font = label->font->line_height;
  const int32_t line_height = line_height_font + label->line_space;
  size_t k = 0;

  *first = 0;
  *end = 0;
  if (layout->hidden) return;

  /* "Go the first visible line"; past the last line nothing is drawn. */
  while (k < layout->line_count && (int32_t)k * line_height + line_height_font < clip_y1) k++;
  if (k >= layout->line_count) return;
  *first = k;

  /* That line is drawn; the loop then breaks at a line below the rows. */
  k++;
  while (k < layout->line_count && (int32_t)k * line_height <= clip_y2) k++;
  *end = k;
}
