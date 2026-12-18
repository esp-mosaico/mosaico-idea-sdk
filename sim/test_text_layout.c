/* mosaico_text_layout: LVGL 9.5's label text layout, as the GSP runtime uses it.
 *
 * The GSP runtime places every letter with mosaico_text_layout.h, and the
 * parity rule needs each one where the reference (LVGL 9.5's label,
 * configured like the device) drew it. While LVGL was part of the framework
 * this test ran real LVGL and the port side by side, over the fonts of the
 * glyph store (components/mosaico_fonts/glyphs/) read through the port's font
 * interface, and proved them equal:
 * - the configuration, the character classes over every code point, the
 *   UTF-8 codec over random bytes, and the font fallback chain;
 * - line breaking, line widths and text sizes for random texts, fonts,
 *   widths, spacing and flags;
 * - thousands of random labels in every generated font and the conversation
 *   font with its fallback: Chinese, English, mixed and real UI text with
 *   spaces, break characters, long words, newlines, markers, missing glyphs
 *   and invalid bytes; WRAP, DOT and CLIP; every alignment; letter and line
 *   spacing; paddings; fixed and content sizes; static and copied text;
 *   parents that clip. For each: the label's size after layout, the drawn
 *   text with its dots, the text and self sizes, lv_label_get_letter_pos()
 *   for every letter, lv_label_get_letter_on() at random points, every glyph
 *   box and placeholder box LVGL's own draw loop produced, the clip area, and
 *   the RGB565 frame LVGL rendered against the port's glyphs blended with the
 *   store's coverage and LVGL's blend (mosaico_opa);
 * - the O2 count: a line without kerned pairs lays out the same without
 *   kerning, and a line with one does not.
 * LVGL is gone. What the port gives over those same cases (the same random
 * streams) is frozen as SHA-256 digests, one per part, recorded from that
 * proof and checked here, with the O2 count; a change of one pixel or one
 * coordinate anywhere fails the test. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glyph_store_font.h"
#include "mosaico_opa.h"
#include "mosaico_text_layout.h"
#include "test_digest.h"

/* Layout vectors recorded against LVGL 9.5. The glyph and random-label
 * digests include the system font additions shipped with framework 8.1.0. */
#define FROZEN_CONFIG "492a7ba271a21bdb8d4c00b05083a7b3bb32b10c6719c39cb151415c8bf63c70"
#define FROZEN_CLASSES "72d1dd2480c59b4a23e040ea34d87526e2a3cd7a2e7474ce57a57f7e16af46f1"
#define FROZEN_UTF8 "e44fb61cb0d6861cfff8e5a14d898a6ce8003e8eedc8d0c7cef5fc7ccca3b103"
#define FROZEN_GLYPHS "7748451876f84ec9a7b6545b74db6fd069ec5daae58e310323fd2ccede7377bd"
#define FROZEN_MEASURE "1eeb08a2d4df5a93e94caddeba320221b4986cca4cd1e87469ecf4d503d914e5"
#define FROZEN_EDGE_LABELS "9af4b7537ff1f07d649e5ec6dd6f47da5327ff3c202af367aa623eed047a0178"
#define FROZEN_RUNTIME_LABELS "01451e7aa412dfee479d8fa62b4307b0b9b9204926b36f3805ffefe00a81b6bd"
#define FROZEN_RANDOM_LABELS "c193482df21a6b18499c2d0cb3cbcee31a5e00860096f7718bcbfda83ceac6ce"

enum { W = 480, H = 480 };

static uint16_t s_port[W * H];
static uint32_t s_seed;
static int s_failures;

static uint32_t rnd(void) {
  s_seed ^= s_seed << 13;
  s_seed ^= s_seed >> 17;
  s_seed ^= s_seed << 5;
  return s_seed;
}
static int32_t rnd_range(int32_t lo, int32_t hi) {
  return lo + (int32_t)(rnd() % (uint32_t)(hi - lo + 1));
}
static bool chance(uint32_t percent) { return rnd() % 100 < percent; }

/* An area as lv_area_t holds it: inclusive corners. */
typedef struct {
  int32_t x1, y1, x2, y2;
} box_t;

static int32_t box_width(const box_t *a) { return a->x2 - a->x1 + 1; }
static int32_t box_height(const box_t *a) { return a->y2 - a->y1 + 1; }

/* lv_area_intersect(): res is written in any case. */
static bool box_intersect(box_t *res, const box_t *a, const box_t *b) {
  const box_t r = {a->x1 > b->x1 ? a->x1 : b->x1, a->y1 > b->y1 ? a->y1 : b->y1,
                   a->x2 < b->x2 ? a->x2 : b->x2, a->y2 < b->y2 ? a->y2 : b->y2};
  *res = r;
  return r.x1 <= r.x2 && r.y1 <= r.y2;
}

/* lv_area_is_out() with radius 0. */
static bool box_is_out(const box_t *a, const box_t *holder) {
  return a->x2 < holder->x1 || a->y2 < holder->y1 || a->x1 > holder->x2 || a->y1 > holder->y2;
}

static bool in_box(const box_t *a, int32_t x, int32_t y) {
  return x >= a->x1 && x <= a->x2 && y >= a->y1 && y <= a->y2;
}

/* ---- fonts ------------------------------------------------------------------- */

/* A store font as the port reads it, with the chain and the kerning switch of
 * a runtime font. */
typedef struct {
  const char *stem;
  const glyph_store_font_t *store;
  /* Answers CJK letters with placeholder glyphs, which the chain uses only
   * when no later font has the letter. */
  bool placeholder_cjk;
  mosaico_text_font_t port;
} test_font_t;

enum { TEST_FONT_MAX = 40 };
static test_font_t s_test_fonts[TEST_FONT_MAX];
static size_t s_test_font_count;

static bool store_glyph(const mosaico_text_font_t *font, uint32_t letter, uint32_t letter_next,
                        mosaico_text_glyph_dsc_t *out) {
  const test_font_t *tf = font->user_data;
  glyph_store_dsc_t g;
  if (!glyph_store_font_dsc(tf->store, letter, letter_next, &g)) return false;
  out->adv_w = g.adv_w;
  out->box_w = g.box_w;
  out->box_h = g.box_h;
  out->ofs_x = g.ofs_x;
  out->ofs_y = g.ofs_y;
  out->is_placeholder = tf->placeholder_cjk && mosaico_text_is_a_word(letter);
  return true;
}

static const glyph_store_font_t *store_font(const char *stem) {
  static struct {
    const char *stem;
    glyph_store_font_t *font;
  } loaded[TEST_FONT_MAX];
  static size_t count;
  for (size_t i = 0; i < count; i++) {
    if (strcmp(loaded[i].stem, stem) == 0) return loaded[i].font;
  }
  assert(count < TEST_FONT_MAX);
  char path[512];
  snprintf(path, sizeof path, "%s/%s.mgf", MOSAICO_GLYPH_DIR, stem);
  loaded[count].stem = stem;
  loaded[count].font = glyph_store_font_load(path);
  return loaded[count++].font;
}

static test_font_t *new_font(const char *stem, const test_font_t *fallback, bool kerning_none,
                             bool placeholder_cjk) {
  assert(s_test_font_count < TEST_FONT_MAX);
  test_font_t *tf = &s_test_fonts[s_test_font_count++];
  tf->stem = stem;
  tf->store = store_font(stem);
  tf->placeholder_cjk = placeholder_cjk;
  tf->port.get_glyph = store_glyph;
  tf->port.line_height = tf->store->line_height;
  tf->port.base_line = tf->store->base_line;
  tf->port.kerning_none = kerning_none;
  tf->port.fallback = fallback ? &fallback->port : NULL;
  tf->port.user_data = tf;
  return tf;
}

/* The runtime's fonts, each once. */
static test_font_t *plain_font(const char *stem) {
  for (size_t i = 0; i < s_test_font_count; i++) {
    test_font_t *tf = &s_test_fonts[i];
    if (strcmp(tf->stem, stem) == 0 && !tf->port.fallback && !tf->port.kerning_none && !tf->placeholder_cjk) {
      return tf;
    }
  }
  return new_font(stem, NULL, false, false);
}

static uint32_t font_index(const mosaico_text_font_t *font) {
  return font ? (uint32_t)((const test_font_t *)font->user_data - s_test_fonts) + 1 : 0;
}

typedef struct {
  const char *name;
  const char *stem;
  uint32_t weight;
  test_font_t *tf;
  /* The letters the font chain has, by kind. */
  uint32_t *cjk, *alnum, *punct, *other, *breaks;
  size_t cjk_n, alnum_n, punct_n, other_n, breaks_n;
  uint32_t missing[8];
  size_t missing_n;
} font_case_t;

static font_case_t s_fonts[] = {
    {.name = "conversation (font_noto_common_24_4 + body_24)", .stem = NULL, .weight = 6},
    {.name = "emphasis_20", .stem = "mosaico_emphasis_20", .weight = 8},
    {.name = "body_24", .stem = "mosaico_body_24", .weight = 10},
    {.name = "title_36", .stem = "mosaico_title_36", .weight = 7},
    {.name = "unitNumber_24", .stem = "mosaico_unitNumber_24", .weight = 1},
    {.name = "dataValue_64", .stem = "mosaico_dataValue_64", .weight = 1},
    {.name = "hudValue_104", .stem = "mosaico_hudValue_104", .weight = 1},
    {.name = "wordmark_56", .stem = "mosaico_wordmark_56", .weight = 2},
    /* Chains used to exercise the fallback rules without retired page fonts. */
    {.name = "title_36 falling back to body_24", .stem = NULL, .weight = 2},
    {.name = "hudValue_104 without kerning, falling back to body_24", .stem = NULL, .weight = 2},
    {.name = "body_24 answering CJK with placeholders, then title_36", .stem = NULL, .weight = 2},
};
enum { FONT_COUNT = sizeof s_fonts / sizeof s_fonts[0] };

/* The conversation font with body_24 as its fallback; a fallback with another
 * line height and base line; a first font without kerning, which switches
 * kerning off for its fallback too; and a font that answers CJK letters with
 * placeholder glyphs. */
static void build_fonts(void) {
  for (int i = 1; i < FONT_COUNT - 3; i++) s_fonts[i].tf = plain_font(s_fonts[i].stem);
  s_fonts[0].tf = new_font("font_noto_common_24_4", plain_font("mosaico_body_24"), false, false);
  s_fonts[FONT_COUNT - 3].tf = new_font("mosaico_title_36", plain_font("mosaico_body_24"), false, false);
  s_fonts[FONT_COUNT - 2].tf = new_font("mosaico_hudValue_104", plain_font("mosaico_body_24"), true, false);
  s_fonts[FONT_COUNT - 1].tf = new_font("mosaico_body_24", plain_font("mosaico_title_36"), false, true);
}


static bool chain_has(const test_font_t *tf, uint32_t letter) {
  mosaico_text_glyph_dsc_t g;
  const bool found = mosaico_text_font_glyph(&tf->port, letter, 0, &g);
  return found;
}

static void push(uint32_t **list, size_t *n, uint32_t letter) {
  if ((*n & (*n - 1)) == 0) {
    *list = realloc(*list, sizeof **list * (*n ? *n * 2 : 1));
    assert(*list != NULL);
  }
  (*list)[(*n)++] = letter;
}

static void load_charsets(font_case_t *f) {
  static const uint32_t ranges[][2] = {{0x21, 0x7E},     {0xA0, 0x2FFF},   {0x3000, 0x30FF},
                                       {0x31C0, 0x31EF}, {0x4E00, 0x9FFF}, {0xFE10, 0xFE4F},
                                       {0xFF01, 0xFFEF}};
  for (size_t r = 0; r < sizeof ranges / sizeof ranges[0]; r++) {
    for (uint32_t c = ranges[r][0]; c <= ranges[r][1]; c++) {
      if (!chain_has(f->tf, c) || mosaico_text_is_marker(c)) continue;
      if (mosaico_text_is_a_word(c)) push(&f->cjk, &f->cjk_n, c);
      else if (c < 0x80 && ((c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z')))
        push(&f->alnum, &f->alnum_n, c);
      else if (c < 0x80 && mosaico_text_is_break_char(c)) push(&f->breaks, &f->breaks_n, c);
      else if (c < 0x80) push(&f->punct, &f->punct_n, c);
      else push(&f->other, &f->other_n, c);
    }
  }
  static const uint32_t absent[] = {0x1F600, 0x2603, 0x0E01, 0x05D0, 0x03A9, 0x20AC, 0x4E28, 0x9F98};
  for (size_t i = 0; i < sizeof absent / sizeof absent[0]; i++) {
    if (!chain_has(f->tf, absent[i])) f->missing[f->missing_n++] = absent[i];
  }
  assert(f->missing_n > 0);
}

static bool check(test_digest_t *digest, const char *name, const char *frozen) {
  if (test_digest_check(digest, name, frozen)) return true;
  s_failures++;
  return false;
}

/* ---- the configuration ------------------------------------------------------- */

static void test_config(void) {
  test_digest_t digest;
  test_digest_init(&digest);
  test_digest_bytes(&digest, MOSAICO_TEXT_BREAK_CHARS, sizeof MOSAICO_TEXT_BREAK_CHARS);
  const uint32_t values[] = {MOSAICO_TEXT_DOT_NUM, MOSAICO_TEXT_COORD_MAX, MOSAICO_TEXT_LEN_MAX,
                             MOSAICO_TEXT_NO_DOTS, MOSAICO_TEXT_FLAG_EXPAND, MOSAICO_TEXT_FLAG_FIT,
                             MOSAICO_TEXT_FLAG_BREAK_ALL, MOSAICO_TEXT_ALIGN_AUTO, MOSAICO_TEXT_ALIGN_LEFT,
                             MOSAICO_TEXT_ALIGN_CENTER, MOSAICO_TEXT_ALIGN_RIGHT, MOSAICO_TEXT_LONG_WRAP,
                             MOSAICO_TEXT_LONG_DOT, MOSAICO_TEXT_LONG_CLIP};
  for (size_t i = 0; i < sizeof values / sizeof values[0]; i++) test_digest_u32(&digest, values[i]);
  check(&digest, "configuration", FROZEN_CONFIG);
}

/* ---- characters -------------------------------------------------------------- */

static void test_char_classes(void) {
  test_digest_t digest;
  test_digest_init(&digest);
  for (uint32_t c = 0; c <= 0x110000; c++) {
    const uint8_t classes = (uint8_t)(mosaico_text_is_break_char(c) | mosaico_text_is_a_word(c) << 1 |
                                      mosaico_text_is_marker(c) << 2);
    test_digest_bytes(&digest, &classes, 1);
  }
  check(&digest, "character classes", FROZEN_CLASSES);
}

static size_t test_utf8(void) {
  /* Bytes that make valid, truncated and stray sequences. Four zero bytes
   * follow the terminator, so LVGL's byte counting may overrun it without
   * leaving the buffer, and both sides read the same bytes. */
  static const uint8_t alphabet[] = {'a', ' ', '\n', 0x7F, 0xC3, 0xA9, 0xE4, 0xB8, 0xAD, 0xF0,
                                     0x9F, 0x98, 0x80, 0xBF, 0xFF, 0xC0, 0xEF, 0xF7};
  test_digest_t digest;
  test_digest_init(&digest);
  size_t checks = 0;
  s_seed = 0x6A09E667u;
  for (int run = 0; run < 20000; run++) {
    char txt[48 + 5];
    const int len = (int)(rnd() % 48);
    for (int i = 0; i < len; i++) {
      txt[i] = (char)(rnd() % 3 ? alphabet[rnd() % sizeof alphabet] : (uint8_t)(1 + rnd() % 255));
    }
    memset(txt + len, 0, 5);
    const uint32_t n = (uint32_t)strlen(txt);
    test_digest_u32(&digest, mosaico_text_utf8_length(txt));
    for (uint32_t i = 0; i <= n; i++) {
      uint32_t a = i;
      const uint32_t next = mosaico_text_utf8_next(txt, &a);
      const uint8_t size = mosaico_text_utf8_size(&txt[i]);
      const uint32_t char_id = mosaico_text_utf8_char_id(txt, i);
      test_digest_u32(&digest, next);
      test_digest_u32(&digest, a);
      test_digest_u32(&digest, size);
      test_digest_u32(&digest, char_id);
      if (i > 0) {
        a = i;
        const uint32_t prev = mosaico_text_utf8_prev(txt, &a);
        test_digest_u32(&digest, prev);
        test_digest_u32(&digest, a);
      }
      checks += 4;
    }
    for (uint32_t c = 0; c <= n + 2; c++) {
      const uint32_t byte_id = mosaico_text_utf8_byte_id(txt, c);
      test_digest_u32(&digest, byte_id);
      checks++;
    }
  }
  check(&digest, "UTF-8 codec", FROZEN_UTF8);
  return checks;
}

/* ---- text generation ----------------------------------------------------------- */

enum { TEXT_MAX = 640 };

typedef struct {
  char buf[TEXT_MAX];
  size_t len;
} text_t;

static void put_bytes(text_t *t, const char *bytes, size_t n) {
  if (t->len + n + 1 > TEXT_MAX) return;
  memcpy(t->buf + t->len, bytes, n);
  t->len += n;
  t->buf[t->len] = '\0';
}

static void put_letter(text_t *t, uint32_t c) {
  char b[4];
  size_t n;
  if (c < 0x80) {
    b[0] = (char)c;
    n = 1;
  } else if (c < 0x800) {
    b[0] = (char)(0xC0 | (c >> 6));
    b[1] = (char)(0x80 | (c & 0x3F));
    n = 2;
  } else if (c < 0x10000) {
    b[0] = (char)(0xE0 | (c >> 12));
    b[1] = (char)(0x80 | ((c >> 6) & 0x3F));
    b[2] = (char)(0x80 | (c & 0x3F));
    n = 3;
  } else {
    b[0] = (char)(0xF0 | (c >> 18));
    b[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    b[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    b[3] = (char)(0x80 | (c & 0x3F));
    n = 4;
  }
  put_bytes(t, b, n);
}

static uint32_t pick(const uint32_t *list, size_t n, uint32_t fallback) {
  return n ? list[rnd() % n] : fallback;
}

/* Frozen LVGL test inputs. Current labels come from the GSP scene tests. */
static const char *const COPY[] = {
    "Scan to connect", "扫码连接设备", "Continue on phone", "在手机上设置", "Connecting to Wi-Fi",
    "正在连接网络", "Let's try again", "连接未完成", "Edges guarded 1s", "防误触 · 边缘挂起 1s",
    "Swipe up or down", "上下滑动", "Getting ready…", "正在准备设备…", "QUICK START", "快速上手",
    "Auto-skip when offline", "下次无网自动跳过", "Single click = skip", "单击 = 跳过",
    "Wi-Fi connected", "Wi-Fi 已连接", "AI is connecting · try again shortly",
    "AI 正在连接 · 请稍后重试", "Network and AI connect independently", "XiaoZhi linked · ready to talk",
    "Listening · release", "Released · transcribing…", "No Wi-Fi · auto-skipped by memory",
    "https://xiaozhi.me/console/agents", "Set up device · 2 / 3", "Try holding the physical key",
    "Check Wi-Fi name and password", "View activation to continue", "从底部横杠开始", "可以开始语音对话",
    "将清除设备设置", "MOSAICO", "12:34", "09:05:59", "+1.25%", "-0.73%", "3 / 5", "100%",
};

static void gen_text(text_t *t, const font_case_t *f, int flavor) {
  t->len = 0;
  t->buf[0] = '\0';
  /* Display fonts hold only digits and a few signs. */
  const bool text_font = f->cjk_n > 100;
  if (!text_font && flavor != 3) flavor = 0;
  if (flavor == 4) {
    /* Real copy, sometimes several pieces. */
    const int pieces = chance(70) ? 1 : rnd_range(2, 4);
    for (int p = 0; p < pieces; p++) {
      if (p) put_bytes(t, chance(50) ? " " : "\n", 1);
      const char *s = COPY[rnd() % (sizeof COPY / sizeof COPY[0])];
      put_bytes(t, s, strlen(s));
    }
    return;
  }
  /* 0 English, 1 Chinese, 2 mixed, 3 soup. */
  static const char break_chars[] = MOSAICO_TEXT_BREAK_CHARS;
  const int cjk_percent = flavor == 0 ? 0 : flavor == 1 ? 70 : 30;
  const int target = chance(8) ? rnd_range(0, 4) : chance(80) ? rnd_range(4, 60) : rnd_range(60, 200);
  int letters = 0;
  if (chance(8)) put_bytes(t, "  ", (size_t)rnd_range(1, 2)); /* leading spaces */
  while (letters < target && t->len < TEXT_MAX - 64) {
    const uint32_t roll = rnd() % 1000;
    if (roll < 40) {
      const uint32_t nl = rnd() % 20;
      put_bytes(t, nl < 17 ? "\n" : nl < 18 ? "\r" : "\r\n", nl < 19 ? 1 : 2);
    } else if (roll < 180) {
      put_bytes(t, "   ", chance(85) ? 1 : (size_t)rnd_range(2, 3));
    } else if (roll < 260) {
      /* Break characters, now and then one the font lacks. */
      put_letter(t, chance(95) && f->breaks_n ? pick(f->breaks, f->breaks_n, '.')
                                              : (uint8_t)break_chars[1 + rnd() % (sizeof break_chars - 2)]);
      letters++;
    } else if (roll < 300) {
      put_letter(t, pick(f->punct, f->punct_n, '!'));
      letters++;
    } else if (roll < 300 + (uint32_t)cjk_percent * 6) {
      const int run = rnd_range(1, 8);
      for (int i = 0; i < run; i++) put_letter(t, f->cjk_n ? pick(f->cjk, f->cjk_n, 0) : pick(f->alnum, f->alnum_n, 'a'));
      letters += run;
    } else if (roll < 960 || flavor != 3) {
      const int n = chance(6) ? rnd_range(12, 40) : rnd_range(1, 10);
      for (int i = 0; i < n; i++) put_letter(t, pick(f->alnum, f->alnum_n, 'a'));
      letters += n;
      if (chance(3) && f->other_n) put_letter(t, pick(f->other, f->other_n, 0));
    } else if (roll < 970) {
      static const uint32_t markers[] = {'\t', 0x01, 0x200B, 0xFEFF, 0x2060};
      put_letter(t, markers[rnd() % (sizeof markers / sizeof markers[0])]);
    } else if (roll < 985) {
      put_letter(t, f->missing[rnd() % f->missing_n]);
      letters++;
    } else if (roll < 992) {
      /* A stray or truncated sequence, then enough bytes that LVGL's byte
       * counting cannot run past the terminator. */
      static const char *const invalid[] = {"\x80", "\xBF", "\xE4" "a", "\xF0\x9F" "b", "\xC3", "\xFF"};
      const char *s = invalid[rnd() % (sizeof invalid / sizeof invalid[0])];
      put_bytes(t, s, strlen(s));
      put_bytes(t, "abc", 3);
      letters += 3;
    } else {
      put_letter(t, pick(f->other, f->other_n, 0x00B7));
      letters++;
    }
  }
}

static void escape(const char *s, char *out, size_t cap) {
  size_t o = 0;
  for (; *s && o + 5 < cap; s++) {
    const uint8_t c = (uint8_t)*s;
    if (c == '\n') o += (size_t)snprintf(out + o, cap - o, "\\n");
    else if (c == '\r') o += (size_t)snprintf(out + o, cap - o, "\\r");
    else if (c < 0x20 || c == 0x7F) o += (size_t)snprintf(out + o, cap - o, "\\x%02X", c);
    else out[o++] = (char)c;
  }
  out[o] = '\0';
}

/* ---- measurement -------------------------------------------------------------- */

static size_t test_measure(void) {
  test_digest_t digest;
  test_digest_init(&digest);
  size_t checks = 0;
  s_seed = 0xBB67AE85u;
  for (int run = 0; run < 30000; run++) {
    font_case_t *f = &s_fonts[rnd() % FONT_COUNT];
    const mosaico_text_font_t *pf = &f->tf->port;
    text_t t;
    gen_text(&t, f, (int)(rnd() % 5));
    mosaico_text_attrs_t pa = {0};
    pa.letter_space = chance(50) ? 0 : rnd_range(-8, 12);
    pa.line_space = rnd_range(-10, 12);
    pa.max_width = chance(10) ? rnd_range(-5, 5) : chance(80) ? rnd_range(1, 480)
                 : chance(50) ? MOSAICO_TEXT_COORD_MAX : rnd_range(480, 5000);
    const uint32_t flags = chance(60) ? 0 : rnd() % 8;
    pa.flags = flags;

    /* Line by line, as lv_text_get_size_attributes() walks. */
    uint32_t start = 0;
    while (t.buf[start] != '\0') {
      const uint32_t len = chance(90) ? MOSAICO_TEXT_LEN_MAX : (uint32_t)rnd_range(0, 50);
      int32_t pw = 7;
      const uint32_t pn = mosaico_text_next_line(&t.buf[start], len, pf, &pw, &pa);
      test_digest_u32(&digest, pn);
      test_digest_i32(&digest, pw);
      test_digest_i32(&digest, pa.max_width);
      const uint32_t wl = (uint32_t)rnd_range(0, 80);
      const int32_t width = mosaico_text_width(&t.buf[start], wl, pf, &pa);
      test_digest_i32(&digest, width);
      checks += 2;
      if (pn == 0) break;
      start += pn;
    }
    int32_t pw, ph;
    mosaico_text_size(&pw, &ph, t.buf, pf, &pa);
    test_digest_i32(&digest, pw);
    test_digest_i32(&digest, ph);
    test_digest_i32(&digest, pa.max_width);
    checks++;
  }
  check(&digest, "measurement", FROZEN_MEASURE);
  return checks;
}

static size_t test_glyphs(void) {
  test_digest_t digest;
  test_digest_init(&digest);
  size_t checks = 0;
  s_seed = 0x3C6EF372u;
  for (size_t fi = 0; fi < FONT_COUNT; fi++) {
    font_case_t *f = &s_fonts[fi];
    const mosaico_text_font_t *pf = &f->tf->port;
    for (int run = 0; run < 4000; run++) {
      uint32_t letters[2];
      for (int k = 0; k < 2; k++) {
        const uint32_t roll = rnd() % 10;
        letters[k] = roll < 3 ? pick(f->alnum, f->alnum_n, 'a') : roll < 5 ? pick(f->punct, f->punct_n, '.')
                   : roll < 7 ? pick(f->cjk, f->cjk_n, 0x4E2D) : roll < 8 ? f->missing[rnd() % f->missing_n]
                   : roll < 9 ? (uint32_t)rnd_range(0, 0x20) : pick(f->other, f->other_n, ' ');
      }
      mosaico_text_glyph_dsc_t pg;
      const bool pfound = mosaico_text_font_glyph(pf, letters[0], letters[1], &pg);
      const uint16_t width = mosaico_text_glyph_width(pf, letters[0], letters[1]);
      const int32_t values[] = {pfound, pg.adv_w, pg.box_w, pg.box_h, pg.ofs_x, pg.ofs_y,
                                pg.is_placeholder, (int32_t)font_index(pg.resolved_font), width};
      for (size_t v = 0; v < sizeof values / sizeof values[0]; v++) test_digest_i32(&digest, values[v]);
      checks += 2;
    }
  }
  check(&digest, "glyphs", FROZEN_GLYPHS);
  return checks;
}

/* ---- labels -------------------------------------------------------------------- */

/* A glyph's 8-bit coverage from the store, as the reference blended it (4 bpp
 * level k is k * 17). */
typedef struct {
  const glyph_store_font_t *font;
  uint32_t letter;
  uint16_t w, h;
  uint8_t *coverage;
} bitmap_t;
enum { BITMAP_SLOTS = 1 << 15 };
static bitmap_t s_bitmaps[BITMAP_SLOTS];

static const bitmap_t *glyph_bitmap(const mosaico_text_font_t *font, uint32_t letter) {
  const glyph_store_font_t *store = ((const test_font_t *)font->user_data)->store;
  uint32_t h = (uint32_t)((uintptr_t)store >> 4) * 2654435761u ^ letter * 40503u;
  for (;; h++) {
    bitmap_t *b = &s_bitmaps[h % BITMAP_SLOTS];
    if (b->font == store && b->letter == letter) return b;
    if (b->font != NULL) continue;
    const uint32_t gid = glyph_store_font_glyph_id(store, letter);
    assert(gid != 0);
    b->w = store->glyphs[gid].box_w;
    b->h = store->glyphs[gid].box_h;
    b->coverage = malloc((size_t)b->w * b->h + 1);
    assert(b->coverage != NULL);
    glyph_store_font_coverage(store, gid, b->coverage);
    b->font = store;
    b->letter = letter;
    return b;
  }
}

static int32_t channel(uint16_t v, int index) {
  return index == 0 ? v >> 11 : index == 1 ? (v >> 5) & 0x3F : v & 0x1F;
}

static void blend(int32_t x, int32_t y, uint16_t fg, uint8_t coverage) {
  const uint16_t bg = s_port[y * W + x];
  int32_t c[3];
  for (int k = 0; k < 3; k++) c[k] = mosaico_opa_lvgl_glyph(channel(fg, k), channel(bg, k), coverage, 255);
  s_port[y * W + x] = (uint16_t)((c[0] << 11) | (c[1] << 5) | c[2]);
}

static void fill_rect(box_t a, const box_t *clip, uint16_t color) {
  if (!box_intersect(&a, &a, clip)) return;
  for (int32_t y = a.y1; y <= a.y2; y++) {
    for (int32_t x = a.x1; x <= a.x2; x++) s_port[y * W + x] = color;
  }
}

/* A missing glyph: lv_draw_sw_border() of width 1 on the placeholder box,
 * i.e. draw_border_simple(), which also draws rows of a box without height.
 * (A box of negative height takes LVGL's masked path; the cases avoid it.) */
static void placeholder_border(const box_t *outer, const box_t *clip, uint16_t color) {
  assert(box_width(outer) >= 0 && box_height(outer) >= 0);
  const box_t inner = {outer->x1 + 1, outer->y1 + 1, outer->x2 - 1, outer->y2 - 1};
  const bool top = outer->y1 <= inner.y1, bottom = outer->y2 >= inner.y2;
  const bool left = outer->x1 <= inner.x1, right = outer->x2 >= inner.x2;
  box_t a = {outer->x1, outer->y1, outer->x2, inner.y1 - 1};
  if (top) fill_rect(a, clip, color);
  a.y1 = inner.y2 + 1;
  a.y2 = outer->y2;
  if (bottom) fill_rect(a, clip, color);
  a.x1 = outer->x1;
  a.x2 = inner.x1 - 1;
  a.y1 = top ? inner.y1 : outer->y1;
  a.y2 = bottom ? inner.y2 : outer->y2;
  if (left) fill_rect(a, clip, color);
  a.x1 = inner.x2 + 1;
  a.x2 = outer->x2;
  if (right) fill_rect(a, clip, color);
}

/* Whether a text has a letter that no font of the chain has. */
static bool has_missing(const test_font_t *tf, const char *text) {
  uint32_t i = 0;
  while (text[i] != 0) {
    const uint32_t letter = mosaico_text_utf8_next(text, &i);
    if (!mosaico_text_is_marker(letter) && !chain_has(tf, letter)) return true;
  }
  return false;
}

typedef struct {
  int font;
  text_t text;
  bool static_text;
  mosaico_text_long_mode_t long_mode;
  mosaico_text_align_t align;
  int32_t letter_space, line_space;
  bool width_content, height_content;
  int32_t width, height, max_width, max_height;
  int32_t pad[4]; /* left, top, right, bottom */
  int32_t x, y;
  bool in_parent;
  box_t parent;
  uint16_t fg, bg;
} label_case_t;

static struct {
  size_t labels, dotted, dotted_static, clipped, hidden, lines, glyphs_compared, placeholders;
  size_t letter_positions, letter_on, pixels, kerned_lines, lines_checked_o2, skipped_lines, edge_labels;
  size_t plain_frames;
  size_t by_mode[3];
} s_stats;

static void describe(const label_case_t *c, const char *why) {
  char e[2 * TEXT_MAX];
  escape(c->text.buf, e, sizeof e);
  fprintf(stderr, "%s\n  font %s, mode %d, align %d, %s text, letter space %d, line space %d,\n"
          "  size %s%d x %s%d, max %d x %d, pad %d %d %d %d, at %d,%d%s\n  text \"%s\"\n",
          why, s_fonts[c->font].name, (int)c->long_mode, (int)c->align,
          c->static_text ? "static" : "copied", (int)c->letter_space, (int)c->line_space,
          c->width_content ? "content/" : "", (int)c->width, c->height_content ? "content/" : "",
          (int)c->height, (int)c->max_width, (int)c->max_height, (int)c->pad[0], (int)c->pad[1],
          (int)c->pad[2], (int)c->pad[3], (int)c->x, (int)c->y, c->in_parent ? " in a clipping parent" : "", e);
}

static void fail(const label_case_t *c, const char *why) {
  describe(c, why);
  abort();
}

static int32_t clamp_max(int32_t v, int32_t max) { return v < 0 ? 0 : v > max ? max : v; }

typedef struct {
  char text_buf[TEXT_MAX];
  mosaico_text_line_t lines[TEXT_MAX + 1];
  mosaico_text_glyph_t glyphs[TEXT_MAX + 1];
} layout_store_t;

static void lay_out(const label_case_t *c, const mosaico_text_label_t *spec, layout_store_t *store,
                    mosaico_text_layout_t *layout) {
  memset(layout, 0, sizeof *layout);
  layout->text_buf = store->text_buf;
  layout->text_buf_size = sizeof store->text_buf;
  layout->lines = store->lines;
  layout->line_capacity = sizeof store->lines / sizeof store->lines[0];
  layout->glyphs = store->glyphs;
  layout->glyph_capacity = sizeof store->glyphs / sizeof store->glyphs[0];
  if (!mosaico_text_layout(spec, layout)) fail(c, "layout storage too small");
}

/* The label as the runtime knows it after layout (lv_obj_refr_size()): a
 * content width follows the self width, which LVGL measures without a width
 * limit other than the max width; a content height follows the self height
 * at the final width; both are clamped to the max size (the minimum is 0),
 * and the content box is the size less the padding. */
static void label_spec(const label_case_t *c, mosaico_text_label_t *spec, layout_store_t *store,
                       mosaico_text_layout_t *layout) {
  memset(spec, 0, sizeof *spec);
  spec->font = &s_fonts[c->font].tf->port;
  spec->text = c->text.buf;
  spec->static_text = c->static_text;
  spec->long_mode = c->long_mode;
  spec->align = c->align;
  spec->letter_space = c->letter_space;
  spec->line_space = c->line_space;
  spec->pad_left = c->pad[0];
  spec->pad_top = c->pad[1];
  spec->pad_right = c->pad[2];
  spec->pad_bottom = c->pad[3];
  spec->width_content = c->width_content;
  spec->max_width = c->max_width;
  spec->max_height = c->max_height;
  const int32_t pad_w = c->pad[0] + c->pad[2], pad_h = c->pad[1] + c->pad[3];
  if (c->width_content) {
    lay_out(c, spec, store, layout);
    spec->content_w = clamp_max(layout->self_w + pad_w, c->max_width) - pad_w;
  } else {
    spec->content_w = clamp_max(c->width, c->max_width) - pad_w;
  }
  if (c->height_content) {
    lay_out(c, spec, store, layout);
    spec->content_h = clamp_max(layout->self_h + pad_h, c->max_height) - pad_h;
  } else {
    spec->content_h = clamp_max(c->height, c->max_height) - pad_h;
  }
  lay_out(c, spec, store, layout);
}


static void digest_layout(test_digest_t *digest, const mosaico_text_layout_t *layout) {
  test_digest_bytes(digest, layout->text, strlen(layout->text) + 1);
  const int32_t head[] = {(int32_t)layout->dot_begin, (int32_t)layout->line_count, (int32_t)layout->glyph_count,
                          layout->text_w, layout->text_h, layout->self_w, layout->self_h, layout->hidden,
                          layout->clip_x1, layout->clip_y1, layout->clip_x2, layout->clip_y2};
  for (size_t i = 0; i < sizeof head / sizeof head[0]; i++) test_digest_i32(digest, head[i]);
  for (size_t li = 0; li < layout->line_count; li++) {
    const mosaico_text_line_t *l = &layout->lines[li];
    const int32_t v[] = {(int32_t)l->start, (int32_t)l->end, (int32_t)l->first_glyph, (int32_t)l->glyph_count,
                         l->x, l->y, l->width, (int32_t)l->kerned_pairs};
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) test_digest_i32(digest, v[i]);
  }
  for (size_t gi = 0; gi < layout->glyph_count; gi++) {
    const mosaico_text_glyph_t *g = &layout->glyphs[gi];
    const int32_t v[] = {(int32_t)g->offset, (int32_t)g->letter, g->pen_x, g->pen_y, g->advance,
                         g->box_x1, g->box_y1, g->box_x2, g->box_y2, (int32_t)font_index(g->font),
                         g->drawn, g->placeholder, g->bg_x1, g->bg_y1, g->bg_x2, g->bg_y2};
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) test_digest_i32(digest, v[i]);
  }
}

static void run_label(label_case_t *c, test_digest_t *digest) {
  static layout_store_t store;
  mosaico_text_label_t spec;
  mosaico_text_layout_t layout;
  label_spec(c, &spec, &store, &layout);
  digest_layout(digest, &layout);

  /* Where the label and its content box are. */
  const int32_t origin_x = c->in_parent ? c->parent.x1 : 0, origin_y = c->in_parent ? c->parent.y1 : 0;
  const box_t coords = {origin_x + c->x, origin_y + c->y,
                        origin_x + c->x + spec.content_w + c->pad[0] + c->pad[2] - 1,
                        origin_y + c->y + spec.content_h + c->pad[1] + c->pad[3] - 1};
  const box_t content = {coords.x1 + c->pad[0], coords.y1 + c->pad[1], coords.x2 - c->pad[2],
                         coords.y2 - c->pad[3]};

  /* A content size follows the self size. */
  if (c->width_content && c->max_width == MOSAICO_TEXT_COORD_MAX) assert(spec.content_w == layout.self_w);
  if (c->height_content && c->max_height == MOSAICO_TEXT_COORD_MAX) assert(spec.content_h == layout.self_h);

  /* lv_label_get_letter_pos() for every letter and the end. */
  const uint32_t letters = mosaico_text_utf8_length(layout.text);
  for (uint32_t i = 0; i <= letters; i++) {
    int32_t x, y;
    mosaico_text_letter_pos(&spec, layout.text, i, &x, &y);
    test_digest_i32(digest, x);
    test_digest_i32(digest, y);
    s_stats.letter_positions++;
  }
  /* lv_label_get_letter_on() at random points around the label. */
  for (int k = 0; k < 6; k++) {
    const struct {
      int32_t x, y;
    } p = {rnd_range(-20, spec.content_w + 40), rnd_range(-20, spec.content_h + 60)};
    const uint32_t on = mosaico_text_letter_on(&spec, layout.text, p.x, p.y);
    test_digest_u32(digest, on);
    s_stats.letter_on++;
  }

  /* The clip area: the port's, within the parents'. */
  box_t parent_clip = {0, 0, W - 1, H - 1};
  if (c->in_parent && !box_intersect(&parent_clip, &parent_clip, &c->parent)) parent_clip.x2 = parent_clip.x1 - 1;
  box_t visible;
  const bool drawn = !layout.hidden && box_intersect(&visible, &content, &parent_clip);
  box_t clip = {content.x1 + layout.clip_x1, content.y1 + layout.clip_y1, content.x1 + layout.clip_x2,
                content.y1 + layout.clip_y2};
  if (drawn) (void)box_intersect(&clip, &clip, &parent_clip);
  test_digest_u32(digest, drawn);

  /* Every glyph box the draw loop produces, in order: the glyphs of the lines
   * it draws within the clip rows, unless both boxes miss the clip. The
   * frame: the store's coverage at the port's boxes, the reference's blend. */
  for (size_t i = 0; i < (size_t)W * H; i++) s_port[i] = c->bg;
  size_t rec = 0;
  if (drawn) {
    size_t first, end;
    mosaico_text_clip_lines(&spec, &layout, clip.y1 - content.y1, clip.y2 - content.y1, &first, &end);
    test_digest_u32(digest, (uint32_t)first);
    test_digest_u32(digest, (uint32_t)end);
    const size_t glyph_begin = first < end ? layout.lines[first].first_glyph : 0;
    const size_t glyph_end = first < end ? layout.lines[end - 1].first_glyph + layout.lines[end - 1].glyph_count : 0;
    if (glyph_end - glyph_begin < layout.glyph_count) s_stats.skipped_lines++;
    for (size_t gi = glyph_begin; gi < glyph_end; gi++) {
      const mosaico_text_glyph_t *g = &layout.glyphs[gi];
      if (!g->drawn) continue;
      const box_t box = {content.x1 + g->box_x1, content.y1 + g->box_y1, content.x1 + g->box_x2,
                         content.y1 + g->box_y2};
      const box_t bg = {content.x1 + g->bg_x1, content.y1 + g->bg_y1, content.x1 + g->bg_x2,
                        content.y1 + g->bg_y2};
      if (box_is_out(&box, &clip) && box_is_out(&bg, &clip)) continue;
      rec++;
      test_digest_u32(digest, (uint32_t)gi);
      s_stats.glyphs_compared++;
      if (g->placeholder) {
        s_stats.placeholders++;
        placeholder_border(&bg, &clip, c->fg);
        continue;
      }
      const bitmap_t *bitmap = glyph_bitmap(g->font, g->letter);
      if (box_width(&box) != bitmap->w || box_height(&box) != bitmap->h) fail(c, "a glyph box is not its bitmap's size");
      for (int32_t y = box.y1; y <= box.y2; y++) {
        for (int32_t x = box.x1; x <= box.x2; x++) {
          if (!in_box(&clip, x, y)) continue;
          blend(x, y, c->fg, bitmap->coverage[(y - box.y1) * bitmap->w + (x - box.x1)]);
        }
      }
    }
    /* The frame's drawn part: nothing outside the clip area changes. */
    for (int32_t y = clip.y1; y <= clip.y2; y++) {
      for (int32_t x = clip.x1; x <= clip.x2; x++) test_digest_u32(digest, s_port[y * W + x]);
    }
  }
  s_stats.pixels += (size_t)W * H;

  /* O2: a line keeps its positions without kerning exactly when it has no
   * kerned pairs. */
  if (c->letter_space == 0) {
    for (size_t li = 0; li < layout.line_count; li++) {
      const mosaico_text_line_t *line = &layout.lines[li];
      int32_t pen = line->x;
      bool same = true;
      for (uint32_t k = 0; k < line->glyph_count; k++) {
        const mosaico_text_glyph_t *g = &layout.glyphs[line->first_glyph + k];
        if (g->pen_x != pen) same = false;
        if (!mosaico_text_is_marker(g->letter)) pen += mosaico_text_glyph_width(spec.font, g->letter, 0);
      }
      if (same != (line->kerned_pairs == 0)) fail(c, "the kerned-pair count is wrong");
      s_stats.lines_checked_o2++;
      if (line->kerned_pairs) s_stats.kerned_lines++;
    }
  }

  s_stats.labels++;
  s_stats.by_mode[c->long_mode]++;
  s_stats.lines += layout.line_count;
  if (layout.dot_begin != MOSAICO_TEXT_NO_DOTS) s_stats.dotted++;
  if (layout.hidden || !drawn) s_stats.hidden++;
  size_t drawn_glyphs = 0;
  for (size_t gi = 0; gi < layout.glyph_count; gi++) drawn_glyphs += layout.glyphs[gi].drawn;
  if (drawn && rec < drawn_glyphs) s_stats.clipped++;

}

static void random_case(label_case_t *c) {
  memset(c, 0, sizeof *c);
  uint32_t total = 0, roll;
  for (int i = 0; i < FONT_COUNT; i++) total += s_fonts[i].weight;
  roll = rnd() % total;
  for (c->font = 0; roll >= s_fonts[c->font].weight; c->font++) roll -= s_fonts[c->font].weight;
  const font_case_t *f = &s_fonts[c->font];
  const int32_t lh = f->tf->port.line_height;

  gen_text(&c->text, f, (int)(rnd() % 5));
  c->long_mode = (mosaico_text_long_mode_t)(chance(40) ? 0 : chance(67) ? 1 : 2);
  c->align = (mosaico_text_align_t)(rnd() % 4);
  c->static_text = chance(50);
  c->letter_space = chance(55) ? 0 : chance(70) ? rnd_range(-3, 6) : rnd_range(-8, 12);
  c->line_space = chance(30) ? 0 : chance(75) ? rnd_range(-3, 10) : chance(80) ? rnd_range(-lh / 2, 20)
                : rnd_range(-lh - 4, -lh + 2);
  /* LVGL divides by the line pitch when it places the dots, and draws a
   * placeholder box of negative height through a masked path. */
  if (c->line_space < -lh && has_missing(f->tf, c->text.buf)) c->line_space = -lh;
  if (c->long_mode == MOSAICO_TEXT_LONG_DOT && lh + c->line_space == 0) c->line_space++;

  c->width_content = chance(15);
  c->max_width = MOSAICO_TEXT_COORD_MAX;
  if (c->width_content) {
    if (chance(40)) c->max_width = rnd_range(10, 400);
  } else {
    c->width = chance(60) ? rnd_range(60, 460) : chance(60) ? rnd_range(1, 60) : rnd_range(30, 200);
  }
  c->height_content = c->long_mode == MOSAICO_TEXT_LONG_WRAP ? chance(60) : chance(10);
  c->max_height = chance(10) ? rnd_range(0, 3 * lh) : MOSAICO_TEXT_COORD_MAX;
  if (!c->height_content) {
    const int32_t pitch = lh + c->line_space;
    c->height = chance(50) && pitch > 0 ? pitch * rnd_range(0, 4) + rnd_range(-3, 3) : rnd_range(0, 4 * lh + 20);
    if (c->height < 0) c->height = 0;
  }
  if (chance(30)) {
    for (int k = 0; k < 4; k++) c->pad[k] = chance(50) ? 0 : rnd_range(0, 12);
  }
  /* Mostly on screen; now and then across an edge. */
  const int32_t w = c->width_content ? 200 : c->width, h = c->height_content ? 3 * lh : c->height;
  if (chance(85)) {
    c->x = rnd_range(-4, W - w > 0 ? W - w : 0);
    c->y = rnd_range(-4, H - h > 0 ? H - h : 0);
  } else {
    c->x = rnd_range(-w, W - 8);
    c->y = rnd_range(-h, H - 8);
  }
  /* A parent that clips the label on some sides. */
  c->in_parent = chance(30);
  if (c->in_parent) {
    c->parent.x1 = c->x + rnd_range(-30, w / 2);
    c->parent.y1 = c->y + rnd_range(-30, h / 2 + 1);
    c->parent.x2 = c->parent.x1 + rnd_range(8, w + 60);
    c->parent.y2 = c->parent.y1 + rnd_range(8, h + 60);
    c->x -= c->parent.x1;
    c->y -= c->parent.y1;
  }
  c->bg = (uint16_t)rnd();
  do {
    c->fg = (uint16_t)rnd();
  } while (c->fg == c->bg);
}

/* Edge cases in two fonts, every mode, alignment and a range of sizes. */
static void edge_cases(void) {
  static const char *const texts[] = {
      "", " ", "   ", "\n", "\n\n", "a\n", "\na", "\r\n", "a\r\nb", "\r\n\r\nx", "a\rb",
      "   leading", "trailing   ", "a  b   c", "中", "中文", "Supercalifragilisticexpialidocious",
      "https://example.com/a/very/long/path_with-break.chars;and:more", "1234567890",
      "a.b,c;d:e-f_g)h}i]j", "（全角）括号", "你好，世界。再见！", "…", "a\tb\x01c", "x\xE2\x80\x8By",
      "Wi-Fi 已连接", "AVAVAV To Ty Wa", "A", ". . . .", "abcd", "abc", "-----------------------",
  };
  static const int fonts[] = {2, 3};
  static const int32_t widths[] = {1, 9, 40, 100, 432};
  test_digest_t digest;
  test_digest_init(&digest);
  size_t count = 0;
  for (size_t ti = 0; ti < sizeof texts / sizeof texts[0]; ti++) {
    for (size_t fi = 0; fi < 2; fi++) {
      const int32_t lh = s_fonts[fonts[fi]].tf->port.line_height;
      for (int mode = 0; mode < 3; mode++) {
        for (int align = 0; align < 4; align++) {
          for (size_t wi = 0; wi < sizeof widths / sizeof widths[0]; wi++) {
            label_case_t c;
            memset(&c, 0, sizeof c);
            c.font = fonts[fi];
            put_bytes(&c.text, texts[ti], strlen(texts[ti]));
            c.static_text = (ti + wi) % 2;
            c.long_mode = (mosaico_text_long_mode_t)mode;
            c.align = (mosaico_text_align_t)align;
            c.width = widths[wi];
            c.height_content = mode == 0 && wi % 2;
            c.height = (int32_t)(wi % 3) * (lh + 4) + lh - 1 + (int32_t)(ti % 3);
            c.letter_space = (int32_t)(ti % 3) - 1;
            c.line_space = 4;
            c.max_width = c.max_height = MOSAICO_TEXT_COORD_MAX;
            c.x = 20;
            c.y = 30;
            c.fg = 0xFFFF;
            c.bg = 0x0000;
            run_label(&c, &digest);
            count++;
          }
        }
      }
    }
  }
  s_stats.edge_labels = count;
  check(&digest, "edge labels", FROZEN_EDGE_LABELS);
}

/* The runtime's own label configurations, with real and overlong text. */
static void runtime_cases(void) {
  typedef struct {
    int font;
    int mode;
    int align;
    int32_t w, h, letter_space, line_space;
    const char *text;
  } fixed_t;
  static const fixed_t fixed[] = {
      /* status name (chrome): emphasis_20, 188 x 34, centred dots */
      {1, 1, 2, 188, 34, 0, 0, "A rather long application name that overflows"},
      {1, 1, 2, 188, 34, 0, 0, "设置中心与连接状态的一个很长的应用名称"},
      /* setup and guide titles: title_36, 432 x 50, centred, line space 4 */
      {3, 0, 2, 432, 50, 0, 4, "Continue on phone"},
      {3, 0, 2, 432, 50, 0, 4, "正在准备设备…"},
      /* guide copy: body_24, 432 x 64 */
      {2, 0, 2, 432, 64, 0, 4, "Start at the bottom bar and swipe up to return Home from any app."},
      /* activation code: body_24, right, letter space 5, dots */
      {2, 1, 3, 260, 28, 5, 0, "123456"},
      {2, 1, 3, 260, 28, 5, 0, "------"},
      /* boot title: wordmark_56, letter space 1 and 5 */
      {7, 0, 2, 432, 78, 1, 4, "MOSAICO"},
      {7, 0, 2, 432, 78, 5, 4, "MOSAICO"},
      /* System numeric values use the active data and HUD tiers. */
      {5, 0, 2, 456, 80, -2, 0, "12:34"},
      {6, 0, 2, 432, 120, -2, 0, "09:41"},
      /* panel summary: right, dots, 190 wide */
      {2, 1, 3, 190, 28, 0, 0, "Network and AI connect independently"},
      /* voice detail: 424 wide, line space 4, wrap */
      {0, 0, 1, 424, 120, 0, 4, "你好！我是小智，可以帮你查询天气、设置提醒，或者陪你聊聊天。What can I do for you today?"},
  };
  test_digest_t digest;
  test_digest_init(&digest);
  for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++) {
    for (int variant = 0; variant < 2; variant++) {
      label_case_t c;
      memset(&c, 0, sizeof c);
      c.font = fixed[i].font;
      put_bytes(&c.text, fixed[i].text, strlen(fixed[i].text));
      c.static_text = variant == 1;
      c.long_mode = (mosaico_text_long_mode_t)fixed[i].mode;
      c.align = (mosaico_text_align_t)fixed[i].align;
      c.width = fixed[i].w;
      c.height = fixed[i].h;
      c.letter_space = fixed[i].letter_space;
      c.line_space = fixed[i].line_space;
      c.max_width = c.max_height = MOSAICO_TEXT_COORD_MAX;
      c.x = 12;
      c.y = 40;
      c.fg = 0xF79E;
      c.bg = 0x0841;
      run_label(&c, &digest);
    }
  }
  check(&digest, "runtime labels", FROZEN_RUNTIME_LABELS);
}

int main(void) {
  build_fonts();
  for (int i = 0; i < FONT_COUNT; i++) load_charsets(&s_fonts[i]);

  test_config();
  test_char_classes();
  const size_t utf8_checks = test_utf8();
  const size_t glyph_checks = test_glyphs();
  const size_t measure_checks = test_measure();

  edge_cases();
  runtime_cases();
  enum { LABELS = 6000 };
  s_seed = 0xA54FF53Au;
  test_digest_t digest;
  test_digest_init(&digest);
  for (int run = 0; run < LABELS; run++) {
    static label_case_t c;
    random_case(&c);
    run_label(&c, &digest);
  }
  check(&digest, "random labels", FROZEN_RANDOM_LABELS);

  printf("text_layout: %zu UTF-8, %zu glyph and %zu measurement checks\n", utf8_checks, glyph_checks,
         measure_checks);
  printf("text_layout: %zu labels, %zu of them edge cases (wrap %zu, dot %zu, clip %zu; %zu dotted, "
         "%zu hidden, %zu clipped), %zu lines\n", s_stats.labels, s_stats.edge_labels, s_stats.by_mode[0],
         s_stats.by_mode[1], s_stats.by_mode[2], s_stats.dotted, s_stats.hidden, s_stats.clipped, s_stats.lines);
  printf("text_layout: %zu letter positions, %zu letters under points, %zu glyph boxes (%zu placeholders)\n",
         s_stats.letter_positions, s_stats.letter_on, s_stats.glyphs_compared, s_stats.placeholders);
  printf("text_layout: %zu labels with lines skipped by the clip; %zu of %zu lines without letter spacing "
         "hold kerned pairs\n", s_stats.skipped_lines, s_stats.kerned_lines, s_stats.lines_checked_o2);
  if (s_failures) {
    fprintf(stderr, "text_layout: %d parts changed\n", s_failures);
    return 1;
  }
  return 0;
}
