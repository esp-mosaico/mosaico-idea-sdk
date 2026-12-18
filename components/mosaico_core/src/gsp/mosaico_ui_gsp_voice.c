/* Owns: the voice card and the activation page on GSP.
 * Tested by: ui_gsp_voice_quick (tools/gsp_voice_gate.py),
 * ui_seam_boundary. */
/* GSP implementation of the voice card (S11 in private/mosaico_ui.h) and the
 * XiaoZhi activation page (S12). Both are precompiled in the system scene
 * (components/mosaico_core/ui/fragments/voice.json and activation.json); this
 * file feeds them state and intent through gspc's generated typed helpers of
 * mosaico_system_gsp.h, and never draws, lays out, wraps or steps a value.
 * They reproduce the LVGL UI's (the parity reference), and
 * tools/gsp_voice_gate.py drives them with seam calls and holds their settled
 * frames to the pinned ones that matched the LVGL UI's.
 *
 * Which GSP construct carries what (docs/GSP-UI-ARCHITECTURE.md):
 * - the card: an opaque layer shown and hidden through its visibility bind;
 * - the collapsed and the expanded layout: the status row is one container
 *   whose y C sets (the collapsed card sits 148 px lower), the "current app"
 *   caption shows only while collapsed, and each layout has its own
 *   transcript box; the End button does not move;
 * - the status line: one static label per state and language (framework
 *   copy), C shows the one the state names; the expanded row is 72 px
 *   narrower, and three English states show the shorter copy LVGL shows
 *   there;
 * - the level bars: rects whose height and y GSP plays itself, repeating and
 *   alternating (O10: the bars change height); C starts them, moves them
 *   between the layouts, and stops them. Hidden bars pause, as GSP pauses a
 *   hidden target's playback;
 * - the transcript: one runtime paragraph in the conversation font (O13), in
 *   a box of two lines (collapsed) or eight (expanded) that GSP wraps and
 *   clips itself. A text-bound label's colour is static in gspc 0.5.0, so
 *   each box exists once per speaker's colour and C shows the pair it needs;
 * - the End, expand and Later buttons report their taps with a scene `call`
 *   (mosaico_ui_gsp_voice_event);
 * - the activation page: an opaque full-screen layer; its QR code is a
 *   precompiled image (the payload never changes), its copy static labels per
 *   language, its binding code one runtime label.
 *
 * What GSP cannot answer: the seam asks whether a transcript needs more than
 * the collapsed card's two lines, and GSP 1.4.0 exposes no laid-out text
 * height or line count. Rather than break lines in C, an assistant's reply
 * always opens the reading layout (mosaico_ui_voice_detail_overflows), where
 * the whole transcript (MOSAICO_RUNTIME_VOICE_DETAIL_CAPACITY bytes) fits;
 * the gate measures that as a proposed deviation.
 *
 * GSP suppresses no no-op write, so every setter is guarded by the value last
 * written.
 */
#include "mosaico_ui_gsp_surface.h"

#include <string.h>

#include "mosaico_spec.h"
#include "mosaico_system_gsp.h"

enum {
  LANGS = 2,
  LABELS = MOSAICO_UI_VOICE_ERROR + 1,
  BARS = 5,
  /* The status row's y in the transparent overlay container (fragments/voice.json). */
  HEAD_Y_COLLAPSED = 318, HEAD_Y_EXPANDED = 72,
  /* Bar pulse: scale_y 72..256 of 256 around the bar's middle, 450 ms each way,
   * ease-in-out, 140 ms apart. */
  BAR_PULSE_MS = 450, BAR_STAGGER_MS = 140, BAR_LOW = 72, BAR_FULL = 256,
  /* Floating capsule (collapsed) and centered reading card (expanded). */
  CARD_X0 = 20, CARD_X1 = 459,
  CARD_Y0_COLLAPSED = 312, CARD_Y1_COLLAPSED = 447,
  CARD_Y0_EXPANDED = 64, CARD_Y1_EXPANDED = 439,
};

/* The status labels, by [label][language]; a narrow variant where the
 * expanded row cannot hold the English copy. */
#define STATUS(key)                                                   \
  {gsp_system_voice_status_##key##_zh_set_visible,                   \
   gsp_system_voice_status_##key##_en_set_visible}
static const visible_fn k_status[LABELS][LANGS] = {
  [MOSAICO_UI_VOICE_CONNECTING] = STATUS(connecting),
  [MOSAICO_UI_VOICE_LISTENING_SPEAK] = STATUS(speak),
  [MOSAICO_UI_VOICE_LISTENING_TAP] = STATUS(tap),
  [MOSAICO_UI_VOICE_LISTENING_RELEASE] = STATUS(release),
  [MOSAICO_UI_VOICE_THINKING] = STATUS(thinking),
  [MOSAICO_UI_VOICE_REPLYING] = STATUS(replying),
  [MOSAICO_UI_VOICE_REPLY] = STATUS(reply),
  [MOSAICO_UI_VOICE_TRANSCRIBED] = STATUS(transcribed),
  [MOSAICO_UI_VOICE_OFFLINE] = STATUS(offline),
  [MOSAICO_UI_VOICE_ERROR] = STATUS(error),
};
static const visible_fn k_status_narrow[LABELS] = {
  [MOSAICO_UI_VOICE_CONNECTING] = gsp_system_voice_status_connecting_en_narrow_set_visible,
  [MOSAICO_UI_VOICE_LISTENING_SPEAK] = gsp_system_voice_status_speak_en_narrow_set_visible,
  [MOSAICO_UI_VOICE_LISTENING_TAP] = gsp_system_voice_status_tap_en_narrow_set_visible,
};

/* The transcript boxes, by [expanded][assistant]. */
typedef struct {
  visible_fn visible;
  text_fn text;
  const char *name;
} paragraph_t;
#define PARAGRAPH(box, who)                                                               \
  {gsp_system_voice_text_##box##_##who##_set_visible,                                     \
   gsp_system_voice_text_##box##_##who##_set_text, "voice_text_" #box "_" #who}
static const paragraph_t k_paragraph[2][2] = {
  {PARAGRAPH(short, user), PARAGRAPH(short, assistant)},
  {PARAGRAPH(long, user), PARAGRAPH(long, assistant)},
};

/* The bars' helpers. */
typedef struct {
  visible_fn visible;
  value_fn x, y, h;
  play_fn play_y, play_h;
  stop_fn stop_y, stop_h;
} bar_t;
#define BAR(i)                                                                               \
  {gsp_system_voice_bar##i##_set_visible, gsp_system_voice_bar##i##_set_x,                   \
   gsp_system_voice_bar##i##_set_y, gsp_system_voice_bar##i##_set_h,                         \
   gsp_system_voice_bar##i##_play_y, gsp_system_voice_bar##i##_play_h,                       \
   gsp_system_voice_bar##i##_stop_y, gsp_system_voice_bar##i##_stop_h}
static const bar_t k_bar[BARS] = {BAR(0), BAR(1), BAR(2), BAR(3), BAR(4)};

/* Compact header-row bars in both floating capsule and expanded reading card. */
typedef struct {
  int16_t x0, step, top, height;
} bar_box_t;
static const bar_box_t k_bar_box[2][2] = {
  {{334, 9, 332, 20}, {334, 9, 339, 6}},
  {{334, 9, 86, 20},  {334, 9, 93, 6}},
};

static const char *const k_waiting[LANGS] = {"等待中…", "Waiting…"};

/* Static copy by language: [0] Chinese, [1] English. */
static const visible_fn k_end[LANGS] = {gsp_system_voice_end_zh_set_visible,
                                        gsp_system_voice_end_en_set_visible};
/* What was last written; -1: unknown or none. */
static struct {
  esp_gsp_handle_t ui;
  int8_t card;                 /* shown */
  int8_t focused;                    /* the layout applied */
  bool processing;                   /* the layout's bars are the thinking ones */
  int16_t rendered_status;           /* the voice status the layout was applied for */
  int8_t status, status_lang, status_narrow;   /* the status label shown */
  int8_t end_lang;                   /* End's language shown */
  int8_t capsule_shown, expanded_shown;
  int8_t bars_visible, bars_running; /* the bars' state */
  int8_t bars_layout;                /* the geometry index they stand in */
  const char *detail;                /* the transcript last written */
  int8_t detail_shown, assistant;    /* the transcript's visibility and colour */
  int8_t paragraph[2][2];            /* each box's visibility */
} s;

static bool ready(void) {
  if (!s.ui) s.ui = mosaico_ui_gsp_handle();
  return s.ui != NULL;
}

/* ─────────── the status line ─────────── */
static void status_label_set(int8_t label, int8_t lang, bool narrow) {
  if (label >= 0 && !k_status_narrow[label]) narrow = false;
  if (lang == 0) narrow = false;
  if (s.status == label && s.status_lang == lang && s.status_narrow == (int8_t)narrow) return;
  if (s.status >= 0) {
    visible_fn old = s.status_narrow > 0 ? k_status_narrow[s.status] : k_status[s.status][s.status_lang];
    CALL(old(s.ui, false), "voice status");
  }
  if (label >= 0) {
    visible_fn now = narrow ? k_status_narrow[label] : k_status[label][lang];
    CALL(now(s.ui, true), "voice status");
  }
  s.status = label;
  s.status_lang = lang;
  s.status_narrow = (int8_t)narrow;
}

/* ─────────── the bars ─────────── */
static void bars_place(bool running) {
  const bar_box_t *box = &k_bar_box[s.focused > 0][s.processing];
  const int32_t low = (box->height * BAR_LOW + BAR_FULL / 2) / BAR_FULL;
  const int32_t low_top = box->top + (box->height - low + 1) / 2;
  for (unsigned i = 0; i < BARS; i++) {
    const bar_t *bar = &k_bar[i];
    CALL(bar->stop_h(s.ui), "voice bar h");
    CALL(bar->stop_y(s.ui), "voice bar y");
    CALL(bar->x(s.ui, box->x0 + box->step * (int32_t)i), "voice bar x");
    /* A bar rests at its full height, as LVGL's does before its pulse starts. */
    CALL(bar->y(s.ui, box->top), "voice bar y");
    CALL(bar->h(s.ui, box->height), "voice bar h");
    if (running) {
      /* LVGL's pulse starts short, grows to the full height and plays back;
       * each bar starts 140 ms after the one before it. */
      const esp_gsp_animation_config_t pulse = {
        .duration_ms = BAR_PULSE_MS, .delay_ms = BAR_STAGGER_MS * i,
        .iterations = 0, .alternate = true, .ease = ESP_GSP_EASE_IN_OUT};
      CALL(bar->play_h(s.ui, low, box->height, &pulse), "voice bar play h");
      CALL(bar->play_y(s.ui, low_top, box->top, &pulse), "voice bar play y");
    }
  }
  s.bars_layout = (int8_t)((s.focused > 0) * 2 + s.processing);
}

/* Show or hide the bars, running or still; a change of layout moves them. */
static void bars_show(bool show_bars, bool running) {
  const bool run = show_bars && running;
  const int8_t layout = (int8_t)((s.focused > 0) * 2 + s.processing);
  if (s.bars_visible == (int8_t)show_bars && s.bars_running == (int8_t)run &&
      s.bars_layout == layout)
    return;
  if (s.bars_running != (int8_t)run || s.bars_layout != layout) bars_place(run);
  if (s.bars_visible != (int8_t)show_bars)
    for (unsigned i = 0; i < BARS; i++) CALL(k_bar[i].visible(s.ui, show_bars), "voice bar");
  s.bars_visible = (int8_t)show_bars;
  s.bars_running = (int8_t)run;
}

/* ─────────── the transcript ─────────── */
static void paragraphs_show(void) {
  for (int box = 0; box < 2; box++)
    for (int who = 0; who < 2; who++) {
      const bool on = s.detail_shown > 0 && (s.focused > 0) == box && s.assistant == who;
      show_changed(s.ui, k_paragraph[box][who].visible, &s.paragraph[box][who], on,
                   k_paragraph[box][who].name);
    }
}

static void paragraphs_write(const char *text, int8_t assistant) {
  for (int box = 0; box < 2; box++)
    CALL(k_paragraph[box][assistant].text(s.ui, text), k_paragraph[box][assistant].name);
}

/* ─────────── the layout ─────────── */
static void apply_layout(bool focused) {
  const bool changed = s.focused != (int8_t)focused;
  s.focused = (int8_t)focused;
  if (changed) {
    CALL(gsp_system_voice_head_set_y(s.ui, focused ? HEAD_Y_EXPANDED : HEAD_Y_COLLAPSED),
         "gsp_system_voice_head_set_y");
    CALL(gsp_system_voice_expand_set_visible(s.ui, !focused), "gsp_system_voice_expand_set_visible");
    CALL(gsp_system_voice_minimize_set_visible(s.ui, focused), "gsp_system_voice_minimize_set_visible");
  }
  show_changed(s.ui, gsp_system_voice_capsule_set_visible, &s.capsule_shown, !focused, "voice_capsule");
  CALL(gsp_system_voice_glow_set_visible(s.ui, !focused), "voice_glow");
  show_changed(s.ui, gsp_system_voice_card_set_visible, &s.expanded_shown, focused, "voice_card");
  CALL(gsp_system_voice_scrim_set_visible(s.ui, focused), "voice_scrim");
  /* Header always shares space with the compact 5-bar indicator: use narrow
   * English copy consistently so status text never collides with the bars. */
  if (s.status >= 0) status_label_set(s.status, s.status_lang, true);
  paragraphs_show();
  /* The bars move with the layout. */
  bars_show(s.bars_visible > 0, s.bars_running > 0);
}

void mosaico_ui_voice_layout(bool focused) {
  if (!ready()) return;
  apply_layout(focused);
}


bool mosaico_ui_voice_card_contains(int16_t x, int16_t y) {
  const int16_t top = s.focused > 0 ? CARD_Y0_EXPANDED : CARD_Y0_COLLAPSED;
  const int16_t bottom = s.focused > 0 ? CARD_Y1_EXPANDED : CARD_Y1_COLLAPSED;
  return x >= CARD_X0 && x <= CARD_X1 && y >= top && y <= bottom;
}

/* Estimate whether a 24 px conversation transcript overflows the floating
 * capsule's 2-line box (320 px per line). Short replies remain in the
 * non-blocking capsule; long multi-line replies expand to the reading card. */
bool mosaico_ui_voice_detail_overflows(const char *text) {
  if (!text || !text[0]) return false;
  const int max_line_px = 320;
  int lines = 1;
  int line_px = 0;
  for (const uint8_t *p = (const uint8_t *)text; *p; ) {
    if (*p == '\n') {
      lines++;
      line_px = 0;
      p++;
      continue;
    }
    int glyph_px;
    if (*p < 0x80u) {
      glyph_px = (*p == 'W' || *p == 'M' || *p == '@') ? 21
               : (*p == ' ' || *p == 'i' || *p == 'l' || *p == '.' || *p == ',') ? 7
               : 13;
      p++;
    } else if ((*p & 0xE0u) == 0xC0u) {
      glyph_px = 14;
      p += (p[1] ? 2 : 1);
    } else if ((*p & 0xF0u) == 0xE0u) {
      glyph_px = 24;
      p += (p[1] && p[2] ? 3 : 1);
    } else {
      glyph_px = 24;
      p += (p[1] && p[2] && p[3] ? 4 : 1);
    }
    if (line_px + glyph_px > max_line_px) {
      lines++;
      line_px = glyph_px;
      if (lines > 2) return true;
    } else {
      line_px += glyph_px;
    }
  }
  return lines > 2;
}

/* ─────────── the card ─────────── */
void mosaico_ui_voice_card_show(bool on) {
  if (!ready()) return;
  mosaico_ui_gsp_stage_cover(MOSAICO_GSP_COVER_VOICE, on);
  show_changed(s.ui, gsp_system_voice_set_visible, &s.card, on, "gsp_system_voice_set_visible");
}

void mosaico_ui_voice_bars(bool on, bool running) {
  if (!ready()) return;
  bars_show(on, running);
}

static void detail_hide(void) {
  s.detail_shown = 0;
  paragraphs_show();
}

void mosaico_ui_voice_hide(void) {
  if (!ready()) return;
  bars_show(true, false);
  detail_hide();
  mosaico_ui_voice_card_show(false);
}

bool mosaico_ui_voice_present(const mosaico_ui_voice_t *v) {
  if (!v || !ready()) return false;
  const int8_t lang = v->lang_en ? 1 : 0;
  bool drawn = false;
  status_label_set((int8_t)(v->label < LABELS ? v->label : MOSAICO_UI_VOICE_CONNECTING), lang,
                   true);
  /* A new status relayouts the card (below); the bars take its height. */
  const bool relayout = s.rendered_status != v->status;
  if (relayout) {
    s.rendered_status = v->status;
    s.processing = v->processing;
  }
  bars_show(v->bars, v->animate);
  /* End button language. */
  if (s.end_lang != lang) {
    if (s.end_lang >= 0) CALL(k_end[s.end_lang](s.ui, false), "voice end");
    CALL(k_end[lang](s.ui, true), "voice end");
    s.end_lang = lang;
  }
  if (relayout) apply_layout(v->focused);
  if (v->detail) {
    const char *detail = v->detail[0] ? v->detail : k_waiting[lang];
    const int8_t assistant = v->assistant ? 1 : 0;
    if (v->detail_dirty || s.detail != detail || s.assistant != assistant) {
      paragraphs_write(detail, assistant);
      s.detail = detail;
      drawn = true;
    }
    s.assistant = assistant;
    s.detail_shown = 1;
    paragraphs_show();
  } else {
    detail_hide();
  }
  return drawn;
}

#if !MOSAICO_WITH_XIAOZHI_SETUP_UI
void mosaico_ui_gsp_voice_apply_language(bool lang_en) { (void)lang_en; }
bool mosaico_ui_activation_show(const char *code, bool dirty, bool en) {
  (void)code; (void)dirty; (void)en;
  return false;
}
void mosaico_ui_activation_page_show(bool on) { (void)on; }
mosaico_ui_act_hit_t mosaico_ui_activation_hit(int16_t x, int16_t y) {
  (void)x; (void)y;
  return MOSAICO_UI_ACT_NONE;
}
#endif
/* ─────────── lifecycle ─────────── */
bool mosaico_ui_gsp_voice_build(esp_gsp_handle_t ui, bool lang_en) {
  if (!ui) return false;
  esp_gsp_component_info_t info;
  if (gsp_system_voice_get_info(ui, &info) != ESP_GSP_OK ||
      gsp_system_voice_head_get_info(ui, &info) != ESP_GSP_OK)
    return false;
  memset(&s, 0, sizeof s);
  s.ui = ui;
  /* The scene starts with both surfaces hidden, collapsed, with the expand
   * icon, still bars at their collapsed rest and no transcript. */
  s.card = 0;
  s.focused = 0;
  s.rendered_status = -1;
  s.status = s.status_lang = -1;
  s.end_lang = -1;
  s.capsule_shown = -1;
  s.expanded_shown = -1;
  s.bars_visible = 0;
  s.bars_running = 0;
  s.bars_layout = 0;
  s.detail_shown = 0;
  s.assistant = 0;
#if MOSAICO_WITH_XIAOZHI_SETUP_UI
  return mosaico_ui_gsp_activation_build(ui, lang_en);
#else
  (void)lang_en;
  return true;
#endif
}

void mosaico_ui_gsp_voice_event(const esp_gsp_event_t *event) {
  gsp_system_call_event_t call;
  if (!gsp_system_event_decode_call(event, &call)) return;
  switch (call.action) {
    case GSP_SYSTEM_ACTION_VOICE_END:
      runtime_ui_event(MOSAICO_UI_EV_VOICE_END, 0);
      break;
    case GSP_SYSTEM_ACTION_VOICE_EXPAND:
      runtime_ui_event(MOSAICO_UI_EV_VOICE_EXPAND_TOGGLE, 0);
      break;
#if MOSAICO_WITH_XIAOZHI_SETUP_UI
    case GSP_SYSTEM_ACTION_ACTIVATION_LATER:
      runtime_ui_event(MOSAICO_UI_EV_ACTIVATION_LATER, 0);
      break;
#endif
    default:
      break;
  }
}
