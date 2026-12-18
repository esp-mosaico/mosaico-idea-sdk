/* Owns: the dots, the home bar, the HUD, the toast, the pill and the
 * screen-off overlay on GSP.
 * Tested by: ui_gsp_chrome_quick (tools/gsp_chrome_gate.py),
 * ui_seam_boundary; tools/gsp_runtime_run.py. */
/* GSP implementation of the seam's small chrome surfaces (private/
 * mosaico_ui.h): the position dots, the home bar, the brightness and volume
 * HUD, the toast, the wake-guard pill and the screen-off overlay. Their
 * objects are precompiled in the system scene (components/mosaico_core/ui/
 * fragments/); this file drives them through the generated typed helpers of
 * mosaico_system_gsp.h. They reproduce the LVGL UI's (the parity reference),
 * and tools/gsp_chrome_gate.py drives them with seam calls and holds their
 * settled frames to the pinned ones that matched the LVGL UI's.
 *
 * The native way (docs/GSP-UI-ARCHITECTURE.md; O9, O10):
 * - The dots are indicator states: each position holds its dot left of the
 *   selection, its selected pill and its dot right of it as static objects,
 *   and C shows the state a position is in. The home bar is a plain pill,
 *   the toast a fixed-width box whose message GSP lays out itself (a
 *   runtime label in the conversation font, O13), the HUD's capsule a
 *   native progress.
 * - A transition is one call GSP runs on its render task: a fill fades with
 *   its generated animate_opacity helper, the toast rises with animate_y, the
 *   capsule follows a drag with a value tween. LVGL's ease_out becomes
 *   ESP_GSP_EASE_OUT and linear stays linear, with LVGL's durations. Text,
 *   icons and strokes (a stroke-only rect has no runtime opacity) switch at
 *   once instead of fading. C never steps a value from a timer.
 * - A surface is hidden once its fade-out has ended: the deadline is
 *   application time, checked at the GSP tick (mosaico_ui_gsp_chrome_tick).
 * - Opacities go through GSP's 0..100 rail (mosaico_opa_gsp_fill_percent()).
 * - Each call writes only what changes: GSP repaints on every write.
 */
#include "mosaico_ui_gsp_surface.h"

#include <stdio.h>
#include <string.h>

#include "mosaico_opa.h"
#include "mosaico_spec.h"
/* The value property's key, only to tween and stop the capsule's value: gspc
 * generates set and get for a progress value but no tween or stop. */
#define GSP_BUNDLE_ENABLE_RAW_IDS 1
#include "mosaico_system_gsp.h"

enum {
  SCREEN_D = MOSAICO_SPEC_SCREEN_D,
  /* One frame after a tween's end, so its last step is on screen before the
   * surface is hidden. */
  FADE_END_MARGIN_MS = 20,
  /* The LVGL UI's durations (the parity reference). */
  DOTS_IN_MS = 120, DOTS_OUT_MS = 250,
  HOMEBAR_OUT_MS = 250,
  HUD_IN_MS = 100, HUD_OUT_MS = 160, HUD_FOLLOW_MS = 60,
  TOAST_IN_MS = 180,
  PILL_IN_MS = 150, PILL_OUT_MS = 200,
  OFF_IN_MS = 150, OFF_OUT_MS = 120,
  /* LVGL's fill opacities. */
  DOT_IDLE_OPA = 77, HOMEBAR_OPA = 108, TOAST_OPA = 240, PILL_OPA = 235,
  /* The dots' row: x = 228 - 10 (count - 1) centres count positions
   * (fragments/dots.json). */
  DOTS_ROW_X1 = 228, DOTS_ROW_STEP = 10,
  /* The HUD (mosaico_hud.c, fragments/hud.json). */
  HUD_NUMBER_ADVANCE = 57,          /* mosaico_hudValue_104: tabular digits */
  HUD_PERCENT_ADVANCE = 22,         /* mosaico_unitNumber_24: '%' */
  HUD_CARD_X = (SCREEN_D - 280) / 2,
  HUD_CARD_OPA = MOSAICO_SPEC_HUD_CARD_OPA,
  TOAST_Y = 79, TOAST_ENTRY_Y = 90,
};

typedef esp_err_t (*fade_fn)(esp_gsp_handle_t, int32_t, int32_t, uint32_t, esp_gsp_ease_t);
typedef esp_err_t (*fade_to_fn)(esp_gsp_handle_t, int32_t, uint32_t, esp_gsp_ease_t);

/* A fill that shows, hides and fades: its generated helpers. */
typedef struct {
  const char *name;
  visible_fn visible;
  value_fn opacity;
  fade_fn fade;
  fade_to_fn fade_to;
  stop_fn stop;
} fill_t;

#define FILL(object)                                                                  \
  {#object, gsp_system_##object##_set_visible, gsp_system_##object##_set_opacity,     \
   gsp_system_##object##_animate_opacity, gsp_system_##object##_animate_opacity_to,        \
   gsp_system_##object##_stop_opacity}

/* The dots' states per position: left of the selection, selected, right of
 * it; position 0 has no right-hand state, position 5 no left-hand one. */
enum { DOT_LEFT, DOT_ON, DOT_RIGHT, DOT_STATES, DOT_NONE = -1 };
static const fill_t k_dot[MOSAICO_UI_GSP_DOT_COUNT][DOT_STATES] = {
  {FILL(dot0_left), FILL(dot0_on), {0}},
  {FILL(dot1_left), FILL(dot1_on), FILL(dot1_right)},
  {FILL(dot2_left), FILL(dot2_on), FILL(dot2_right)},
  {FILL(dot3_left), FILL(dot3_on), FILL(dot3_right)},
  {FILL(dot4_left), FILL(dot4_on), FILL(dot4_right)},
  {{0}, FILL(dot5_on), FILL(dot5_right)},
};
static const fill_t k_homebar = FILL(homebar);
static const fill_t k_off = FILL(off);

/* The capsule per kind: a native progress at the kind's edge (a progress with
 * a runtime x draws no fill in GSP 1.4.0, so each kind has its own). */
static const visible_fn k_hud_bar_visible[2] = {gsp_system_hud_bar_bri_set_visible,
                                                gsp_system_hud_bar_vol_set_visible};
static const value_fn k_hud_bar_value[2] = {gsp_system_hud_bar_bri_set_value,
                                            gsp_system_hud_bar_vol_set_value};
static const gsp_component_key_t k_hud_bar_key[2] = {GSP_SYSTEM_OBJ_KEY_HUD_BAR_BRI,
                                                     GSP_SYSTEM_OBJ_KEY_HUD_BAR_VOL};
/* Hints by [language]. */
static const visible_fn k_hud_hint[2] = {gsp_system_hud_hint_zh_set_visible,
                                         gsp_system_hud_hint_en_set_visible};
/* The pill per language: container, border and label visibility, box fill. */
typedef struct {
  visible_fn container, border, text;
  fade_fn fade;
  fade_to_fn fade_to;
  value_fn opacity;
  stop_fn stop;
} pill_t;
static const pill_t k_pill[2] = {
  {gsp_system_pill_zh_set_visible, gsp_system_pill_zh_border_set_visible,
   gsp_system_pill_zh_text_set_visible, gsp_system_pill_zh_box_animate_opacity,
   gsp_system_pill_zh_box_animate_opacity_to, gsp_system_pill_zh_box_set_opacity,
   gsp_system_pill_zh_box_stop_opacity},
  {gsp_system_pill_en_set_visible, gsp_system_pill_en_border_set_visible,
   gsp_system_pill_en_text_set_visible, gsp_system_pill_en_box_animate_opacity,
   gsp_system_pill_en_box_animate_opacity_to, gsp_system_pill_en_box_set_opacity,
   gsp_system_pill_en_box_stop_opacity},
};

static const esp_gsp_ease_t k_ease_out = ESP_GSP_EASE_OUT;   /* LVGL lv_anim_path_ease_out */
static const esp_gsp_ease_t k_linear = ESP_GSP_EASE_LINEAR;  /* LVGL lv_anim_path_linear */

/* A pending end of a fade-out: the surface is hidden when it is reached. */
typedef struct {
  bool pending;
  uint32_t at;
} deadline_t;

static struct {
  esp_gsp_handle_t ui;
  uint32_t now;
  bool lang_en;
  uint16_t accent, hud_accent;
  struct {
    int8_t count;                          /* the row's count; -1: not placed */
    int8_t state[MOSAICO_UI_GSP_DOT_COUNT]; /* the shown state per position */
    bool shown;
    deadline_t hide;
  } dots;
  struct { bool shown; deadline_t hide; } bar;
  struct {
    bool shown, closing;
    int8_t kind, language;
    int16_t value;
    int32_t bar;
    deadline_t hide;
  } hud;
  struct { bool shown; } toast;
  struct { bool shown; int8_t language; deadline_t hide; } pill;
  struct { bool shown; deadline_t hide; } off;
  /* The charging screen, shown instead of the off overlay while charging. */
  struct { bool charging, shown; int percent; } charge;
  /* The pairing card. */
  struct { bool shown; } pairing;
} s;

#if MOSAICO_WITH_CLAW_WEB
static void pairing_language(void) {
  CALL(gsp_system_pairing_title_zh_set_visible(s.ui, !s.lang_en), "pairing title zh");
  CALL(gsp_system_pairing_title_en_set_visible(s.ui, s.lang_en), "pairing title en");
  CALL(gsp_system_pairing_hint_zh_set_visible(s.ui, !s.lang_en), "pairing hint zh");
  CALL(gsp_system_pairing_hint_en_set_visible(s.ui, s.lang_en), "pairing hint en");
  CALL(gsp_system_pairing_expiry_zh_set_visible(s.ui, !s.lang_en), "pairing expiry zh");
  CALL(gsp_system_pairing_expiry_en_set_visible(s.ui, s.lang_en), "pairing expiry en");
  CALL(gsp_system_pairing_cancel_zh_set_visible(s.ui, !s.lang_en), "pairing cancel zh");
  CALL(gsp_system_pairing_cancel_en_set_visible(s.ui, s.lang_en), "pairing cancel en");
}
#endif

static void charging_language(void) {
  CALL(gsp_system_charging_title_zh_set_visible(s.ui, !s.lang_en), "charging title zh");
  CALL(gsp_system_charging_title_en_set_visible(s.ui, s.lang_en), "charging title en");
  CALL(gsp_system_charging_hint_zh_set_visible(s.ui, !s.lang_en), "charging hint zh");
  CALL(gsp_system_charging_hint_en_set_visible(s.ui, s.lang_en), "charging hint en");
}

static void charging_render(void) {
  char percent[12];
  if (s.charge.percent < 0) snprintf(percent, sizeof percent, "--");
  else snprintf(percent, sizeof percent, "%d%%", s.charge.percent);
  CALL(gsp_system_charging_percent_set_text(s.ui, percent), "charging percent");
  CALL(gsp_system_charging_level_set_value(s.ui, s.charge.percent < 0 ? 0 : s.charge.percent),
       "charging level");
  charging_language();
}

static void charging_hide(void) {
  if (!s.charge.shown) return;
  CALL(gsp_system_charging_set_visible(s.ui, false), "charging hide");
  s.charge.shown = false;
}

/* ─────────── helpers ─────────── */
static void fill_show(const fill_t *fill, int32_t opacity, uint32_t fade_in_ms) {
  CALL(fill->visible(s.ui, true), fill->name);
  if (fade_in_ms) {
    CALL(fill->fade(s.ui, 0, opacity, fade_in_ms, k_ease_out), fill->name);
  } else {
    (void)fill->stop(s.ui);   /* a fade-out in progress gives way */
    CALL(fill->opacity(s.ui, opacity), fill->name);
  }
}

static void fill_fade_out(const fill_t *fill, uint32_t duration_ms) {
  CALL(fill->fade_to(s.ui, 0, duration_ms, k_ease_out), fill->name);
}

static void fill_hide(const fill_t *fill) { CALL(fill->visible(s.ui, false), fill->name); }

static void deadline_set(deadline_t *d, uint32_t duration_ms) {
  d->pending = true;
  d->at = s.now + duration_ms + FADE_END_MARGIN_MS;
}

static bool deadline_due(deadline_t *d) {
  if (!d->pending || (int32_t)(s.now - d->at) < 0) return false;
  d->pending = false;
  return true;
}

static void set_accent(uint16_t colour) {
  if (s.accent == colour) return;
  s.accent = colour;
  CALL(gsp_system_theme_set_accent(s.ui, colour), "gsp_system_theme_set_accent");
}

/* ─────────── S2 position dots ─────────── */
static int32_t dot_opacity(int state) {
  return fill_opacity(state == DOT_ON ? MOSAICO_OPA_COVER : DOT_IDLE_OPA);
}

void mosaico_ui_dots_show(uint8_t mode, uint8_t count, mosaico_rgb_t accent) {
  if (!s.ui || count == 0) return;
  if (count > MOSAICO_UI_GSP_DOT_COUNT) count = MOSAICO_UI_GSP_DOT_COUNT;
  set_accent((uint16_t)mosaico_ui_gsp_rgb565(accent));
  if (s.dots.count != (int8_t)count) {
    CALL(gsp_system_dots_set_x(s.ui, DOTS_ROW_X1 - DOTS_ROW_STEP * (count - 1)),
         "gsp_system_dots_set_x");
    s.dots.count = (int8_t)count;
  }
  /* A fresh reveal fades in; a new selection or a re-grab during the
   * fade-out shows the states at once (mosaico_ui_reveal()). */
  const bool fresh = !s.dots.shown, fading = s.dots.hide.pending;
  s.dots.hide.pending = false;
  for (unsigned i = 0; i < MOSAICO_UI_GSP_DOT_COUNT; i++) {
    const int state = i >= count ? DOT_NONE : i < mode ? DOT_LEFT : i == mode ? DOT_ON : DOT_RIGHT;
    const int old = s.dots.state[i];
    if (old != state && old != DOT_NONE) fill_hide(&k_dot[i][old]);
    if (state != DOT_NONE && (fresh || fading || old != state))
      fill_show(&k_dot[i][state], dot_opacity(state), fresh ? DOTS_IN_MS : 0);
    s.dots.state[i] = (int8_t)state;
  }
  s.dots.shown = true;
}

/* A 250 ms fade out, then the states are hidden. */
void mosaico_ui_dots_hide(void) {
  if (!s.ui || !s.dots.shown || s.dots.hide.pending) return;
  for (unsigned i = 0; i < MOSAICO_UI_GSP_DOT_COUNT; i++)
    if (s.dots.state[i] != DOT_NONE) fill_fade_out(&k_dot[i][s.dots.state[i]], DOTS_OUT_MS);
  deadline_set(&s.dots.hide, DOTS_OUT_MS);
}


/* ─────────── S3 home bar ─────────── */
void mosaico_ui_homebar_show(void) {
  if (!s.ui) return;
  if (s.bar.shown && !s.bar.hide.pending) return;
  s.bar.hide.pending = false;
  fill_show(&k_homebar, fill_opacity(HOMEBAR_OPA), 0);
  s.bar.shown = true;
}

void mosaico_ui_homebar_hide(void) {
  if (!s.ui || !s.bar.shown || s.bar.hide.pending) return;
  fill_fade_out(&k_homebar, HOMEBAR_OUT_MS);
  deadline_set(&s.bar.hide, HOMEBAR_OUT_MS);
}

/* The bar is the top chrome but the off overlay, so it needs no raise over
 * the panel. */
void mosaico_ui_homebar_cover(bool covered, bool keep_shown) {
  if (!s.ui) return;
  if (covered) {
    if (s.bar.shown) fill_hide(&k_homebar);
    s.bar.shown = false;
    s.bar.hide.pending = false;
  } else if (keep_shown) {
    mosaico_ui_homebar_show();
  }
}

/* ─────────── S5 brightness and volume HUD ─────────── */
/* The capsule's value: whole percent (a progress resolves 100 steps, and
 * LVGL's settled fill is the value's percentage of 184 px). */
static int32_t hud_percent(uint16_t level) { return ((int32_t)level + 50) / 100; }

static void hud_value_now(int32_t percent) {
  const int k = s.hud.kind;
  (void)esp_gsp_component_stop_animation(s.ui, k_hud_bar_key[k], GSP_SYSTEM_PROP_KEY_VALUE);
  CALL(k_hud_bar_value[k](s.ui, percent), "hud bar value");
  s.hud.bar = percent;
}

void mosaico_ui_hud_show(mosaico_ui_hud_kind_t kind, uint8_t value, bool lang_en,
                         mosaico_rgb_t accent) {
  if (!s.ui) return;
  if (value > 100) value = 100;
  const uint16_t hud_accent = (uint16_t)mosaico_ui_gsp_rgb565(accent);
  if (s.hud_accent != hud_accent) {
    s.hud_accent = hud_accent;
    CALL(gsp_system_theme_set_hud_accent(s.ui, hud_accent), "gsp_system_theme_set_hud_accent");
  }
  const bool hidden = !s.hud.shown;
  const int8_t k = kind == MOSAICO_UI_HUD_VOLUME ? 1 : 0;
  const bool kind_changed = s.hud.kind != k;
  if (kind_changed) {
    CALL(k_hud_bar_visible[!k](s.ui, false), "hud bar");
    CALL(k_hud_bar_visible[k](s.ui, true), "hud bar");
    CALL(gsp_system_hud_icon_sun_set_visible(s.ui, !k), "gsp_system_hud_icon_sun_set_visible");
    s.hud.kind = k;
    s.hud.value = -1;
  }
  if (hidden || kind_changed) hud_value_now(value);
  const int8_t language = lang_en ? 1 : 0;
  if (kind_changed || s.hud.language != language) {
    for (int j = 0; j < 2; j++) CALL(k_hud_hint[j](s.ui, j == language), "hud hint");
    s.hud.language = language;
  }
  if (s.hud.value != value) {
    char digits[4];
    snprintf(digits, sizeof digits, "%u", (unsigned)value);
    const int32_t width = (int32_t)strlen(digits) * HUD_NUMBER_ADVANCE;
    /* The number and its % are one group centred in the card; the % follows
     * the number 4 px after it. */
    const int32_t group = width + 4 + HUD_PERCENT_ADVANCE;
    const int32_t x = HUD_CARD_X + (MOSAICO_SPEC_HUD_CARD_W - group) / 2;
    CALL(gsp_system_hud_number_set_text(s.ui, digits), "gsp_system_hud_number_set_text");
    CALL(gsp_system_hud_number_set_x(s.ui, x), "gsp_system_hud_number_set_x");
    CALL(gsp_system_hud_percent_set_x(s.ui, x + width + 4), "gsp_system_hud_percent_set_x");
    /* The volume icon's muted mask at 0 (LV_STATE_DISABLED on the sound icon). */
    CALL(gsp_system_hud_icon_volume_set_visible(s.ui, k && value != 0), "hud volume icon");
    CALL(gsp_system_hud_icon_volume_off_set_visible(s.ui, k && value == 0), "hud muted icon");
    s.hud.value = value;
  }
  if (hidden) {
    CALL(gsp_system_hud_set_visible(s.ui, true), "gsp_system_hud_set_visible");
    CALL(gsp_system_hud_body_set_visible(s.ui, true), "gsp_system_hud_body_set_visible");
    CALL(gsp_system_hud_card_animate_opacity(s.ui, 0, fill_opacity(HUD_CARD_OPA), HUD_IN_MS,
                                             k_ease_out),
         "gsp_system_hud_card_animate_opacity");
    s.hud.shown = true;
  } else if (s.hud.closing) {
    /* A re-grab cancels the exit at once (mosaico_ui_reveal(root, 0)). */
    s.hud.hide.pending = false;
    CALL(gsp_system_hud_body_set_visible(s.ui, true), "gsp_system_hud_body_set_visible");
    (void)gsp_system_hud_card_stop_opacity(s.ui);
    CALL(gsp_system_hud_card_set_opacity(s.ui, fill_opacity(HUD_CARD_OPA)),
         "gsp_system_hud_card_set_opacity");
  }
  s.hud.closing = false;
}

/* The capsule follows the level with a native linear value tween over 60 ms,
 * as LVGL retargets its fill. */
void mosaico_ui_hud_follow(uint16_t level) {
  if (!s.ui || s.hud.kind < 0) return;
  if (level > 10000) level = 10000;
  const int32_t percent = hud_percent(level);
  if (percent == s.hud.bar) return;
  s.hud.bar = percent;
  CALL(esp_gsp_component_animate_value_to(s.ui, k_hud_bar_key[s.hud.kind], percent, HUD_FOLLOW_MS,
                                          k_linear),
       "hud bar: value tween");
}

void mosaico_ui_hud_hide(void) {
  if (!s.ui || s.hud.closing || !s.hud.shown) return;
  s.hud.closing = true;
  CALL(gsp_system_hud_body_set_visible(s.ui, false), "gsp_system_hud_body_set_visible");
  CALL(gsp_system_hud_card_animate_opacity_to(s.ui, 0, HUD_OUT_MS, k_ease_out),
       "gsp_system_hud_card_animate_opacity_to");
  deadline_set(&s.hud.hide, HUD_OUT_MS);
}

/* ─────────── S6 toast ─────────── */
/* A 180 ms entry: the fill fades in and the box rises from y 90 to 79; no exit
 * animation. GSP lays the message out itself: one runtime label centred in the
 * box, in the conversation font, whose pack the `font` partition's catalog
 * holds (decision O13). The box keeps its compiled width - GSP sizes a box at
 * compile time, so it cannot hug a message given at run time - which leaves it
 * wider than LVGL's hugging box for a short message. That difference is
 * proposed, not approved: tools/gsp_chrome_gate.py measures it. */
void mosaico_ui_toast_show(const char *text) {
  if (!s.ui) return;
  CALL(gsp_system_toast_text_set_text(s.ui, text ? text : ""), "gsp_system_toast_text_set_text");
  CALL(gsp_system_toast_set_visible(s.ui, true), "gsp_system_toast_set_visible");
  CALL(gsp_system_toast_text_set_visible(s.ui, true), "gsp_system_toast_text_set_visible");
  CALL(gsp_system_toast_border_set_visible(s.ui, true), "gsp_system_toast_border_set_visible");
  CALL(gsp_system_toast_animate_y(s.ui, TOAST_ENTRY_Y, TOAST_Y, TOAST_IN_MS, k_ease_out),
       "gsp_system_toast_animate_y");
  CALL(gsp_system_toast_fill_animate_opacity(s.ui, 0, fill_opacity(TOAST_OPA), TOAST_IN_MS,
                                             k_ease_out),
       "gsp_system_toast_fill_animate_opacity");
  s.toast.shown = true;
}

void mosaico_ui_toast_hide(void) {
  if (!s.ui || !s.toast.shown) return;
  CALL(gsp_system_toast_set_visible(s.ui, false), "gsp_system_toast_set_visible");
  s.toast.shown = false;
}

void mosaico_ui_toast_dismiss(void) { mosaico_ui_toast_hide(); }

/* ─────────── S7 wake-guard pill ─────────── */
static void pill_switch(int language, bool shown) {
  CALL(k_pill[language].border(s.ui, shown), "pill border");
  CALL(k_pill[language].text(s.ui, shown), "pill text");
}

void mosaico_ui_pill_show(void) {
  if (!s.ui) return;
  const int language = s.lang_en ? 1 : 0;
  CALL(k_pill[!language].container(s.ui, false), "pill");
  CALL(k_pill[language].container(s.ui, true), "pill");
  pill_switch(language, true);
  CALL(k_pill[language].fade(s.ui, 0, fill_opacity(PILL_OPA), PILL_IN_MS, k_ease_out), "pill box");
  s.pill.hide.pending = false;
  s.pill.language = (int8_t)language;
  s.pill.shown = true;
}

void mosaico_ui_pill_hide(void) {
  if (!s.ui || !s.pill.shown || s.pill.hide.pending) return;
  const int language = s.pill.language;
  pill_switch(language, false);
  CALL(k_pill[language].fade_to(s.ui, 0, PILL_OUT_MS, k_ease_out), "pill box");
  deadline_set(&s.pill.hide, PILL_OUT_MS);
}

/* ─────────── S13 power ─────────── */
static void off_overlay_show(void) {
  s.off.hide.pending = false;
  fill_show(&k_off, MOSAICO_OPA_COVER, OFF_IN_MS);
  s.off.shown = true;
}

/* Screen-off: the charging screen while charging, the black overlay
 * otherwise. The runtime turns the panel dark after either. */
void mosaico_ui_power_set_off(bool off) {
  if (!s.ui) return;
  if (off) {
    if (s.charge.charging) {
      if (s.off.shown && !s.off.hide.pending) {
        (void)k_off.stop(s.ui);
        fill_hide(&k_off);
        s.off.shown = false;
      }
      charging_render();
      CALL(gsp_system_charging_set_visible(s.ui, true), "charging show");
      s.charge.shown = true;
      return;
    }
    off_overlay_show();
  } else {
    charging_hide();
    if (s.off.shown && !s.off.hide.pending) {
      fill_fade_out(&k_off, OFF_OUT_MS);
      deadline_set(&s.off.hide, OFF_OUT_MS);
    }
  }
}

void mosaico_ui_power_set_charging(bool charging, int percent) {
  if (!s.ui) return;
  s.charge.charging = charging;
  s.charge.percent = percent;
  if (!s.charge.shown) return;
  if (charging) {
    charging_render();
  } else {
    /* Unplugged while the charging screen shows: the black overlay. */
    charging_hide();
    off_overlay_show();
  }
}

/* ─────────── the pairing card ─────────── */
#if MOSAICO_WITH_CLAW_WEB
void mosaico_ui_pairing_show(const char *code, bool lang_en) {
  if (!s.ui || !code) return;
  mosaico_ui_gsp_stage_cover(MOSAICO_GSP_COVER_PAIRING, true);
  /* "123456" reads as "123  456": two halves with a gap. */
  char head[4], tail[4];
  snprintf(head, sizeof head, "%.3s", code);
  snprintf(tail, sizeof tail, "%.3s", code + 3);
  s.lang_en = lang_en;
  CALL(gsp_system_pairing_code_head_set_text(s.ui, head), "pairing code");
  CALL(gsp_system_pairing_code_tail_set_text(s.ui, tail), "pairing code");
  pairing_language();
  CALL(gsp_system_pairing_set_visible(s.ui, true), "pairing show");
  s.pairing.shown = true;
}

void mosaico_ui_pairing_hide(void) {
  if (!s.ui || !s.pairing.shown) return;
  mosaico_ui_gsp_stage_cover(MOSAICO_GSP_COVER_PAIRING, false);
  CALL(gsp_system_pairing_code_head_set_text(s.ui, "---"), "pairing code");
  CALL(gsp_system_pairing_code_tail_set_text(s.ui, "---"), "pairing code");
  CALL(gsp_system_pairing_set_visible(s.ui, false), "pairing hide");
  s.pairing.shown = false;
}

void mosaico_ui_gsp_chrome_event(const esp_gsp_event_t *event) {
  gsp_system_call_event_t call;
  if (!gsp_system_event_decode_call(event, &call)) return;
  if (call.action == GSP_SYSTEM_ACTION_PAIRING_CANCEL)
    runtime_ui_event(MOSAICO_UI_EV_PAIRING_CANCEL, 0);
}

#else
void mosaico_ui_gsp_chrome_event(const esp_gsp_event_t *event) { (void)event; }
#endif



/* ─────────── lifecycle ─────────── */
void mosaico_ui_gsp_chrome_apply_theme(mosaico_rgb_t accent) {
  if (s.ui) set_accent((uint16_t)mosaico_ui_gsp_rgb565(accent));
}

/* LVGL relabels the shown pill at once (the runtime's i18n registry); the
 * HUD takes its language from each hud_show. */
void mosaico_ui_gsp_chrome_apply_language(bool lang_en) {
  if (s.lang_en == lang_en) return;
  s.lang_en = lang_en;
  if (s.ui && s.charge.shown) charging_language();
#if MOSAICO_WITH_CLAW_WEB
  if (s.ui && s.pairing.shown) pairing_language();
#endif
  if (!s.ui || !s.pill.shown || s.pill.hide.pending) return;
  const int language = lang_en ? 1 : 0;
  CALL(k_pill[!language].container(s.ui, false), "pill");
  CALL(k_pill[language].container(s.ui, true), "pill");
  pill_switch(language, true);
  (void)k_pill[language].stop(s.ui);
  CALL(k_pill[language].opacity(s.ui, fill_opacity(PILL_OPA)), "pill box");
  s.pill.language = (int8_t)language;
}

void mosaico_ui_gsp_chrome_tick(uint32_t now) {
  s.now = now;
  if (!s.ui) return;
  if (deadline_due(&s.dots.hide)) {
    for (unsigned i = 0; i < MOSAICO_UI_GSP_DOT_COUNT; i++) {
      if (s.dots.state[i] != DOT_NONE) fill_hide(&k_dot[i][s.dots.state[i]]);
      s.dots.state[i] = DOT_NONE;
    }
    s.dots.shown = false;
  }
  if (deadline_due(&s.bar.hide)) {
    fill_hide(&k_homebar);
    s.bar.shown = false;
  }
  if (deadline_due(&s.hud.hide)) {
    CALL(gsp_system_hud_set_visible(s.ui, false), "gsp_system_hud_set_visible");
    s.hud.shown = false;
    s.hud.closing = false;
  }
  if (deadline_due(&s.pill.hide)) {
    CALL(k_pill[s.pill.language].container(s.ui, false), "pill");
    s.pill.shown = false;
  }
  if (deadline_due(&s.off.hide)) {
    fill_hide(&k_off);
    s.off.shown = false;
  }
}

/* The scene starts with every surface hidden; the build sets the runtime
 * colours and checks that the bundle holds the chrome. */
bool mosaico_ui_gsp_chrome_build(esp_gsp_handle_t ui, const mosaico_ui_init_t *init) {
  if (!ui || !init) return false;
  esp_gsp_component_info_t info;
  if (gsp_system_dots_get_info(ui, &info) != ESP_GSP_OK ||
      gsp_system_homebar_get_info(ui, &info) != ESP_GSP_OK ||
      gsp_system_hud_get_info(ui, &info) != ESP_GSP_OK ||
      gsp_system_toast_get_info(ui, &info) != ESP_GSP_OK ||
      gsp_system_pill_zh_get_info(ui, &info) != ESP_GSP_OK ||
      gsp_system_off_get_info(ui, &info) != ESP_GSP_OK ||
      gsp_system_charging_get_info(ui, &info) != ESP_GSP_OK ||
      gsp_system_charging_level_get_info(ui, &info) != ESP_GSP_OK)
    return false;
  memset(&s, 0, sizeof s);
  s.ui = ui;
  s.lang_en = init->lang_en;
  s.dots.count = -1;
  for (unsigned i = 0; i < MOSAICO_UI_GSP_DOT_COUNT; i++) s.dots.state[i] = DOT_NONE;
  s.hud.kind = -1;
  s.hud.language = -1;
  s.hud.value = -1;
  s.hud.bar = -1;
  s.charge.percent = -1;
  s.accent = s.hud_accent = 0xFFFF;   /* force the first writes */
  set_accent((uint16_t)mosaico_ui_gsp_rgb565(init->accent));
  s.hud_accent = (uint16_t)mosaico_ui_gsp_rgb565(MOSAICO_SPEC_COLOR_ACTIVITY_DEMO);
  CALL(gsp_system_theme_set_hud_accent(ui, s.hud_accent), "gsp_system_theme_set_hud_accent");
  return true;
}
