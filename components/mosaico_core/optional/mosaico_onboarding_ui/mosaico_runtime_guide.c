/* Owns: the gesture guide's state machine: the five practice pages, the
 * practice stroke and the key hold on them, and when the guide shows. The
 * guide draws behind the UI seam; its footer reports here through
 * runtime_ui_event().
 * Tested by: board_source_contracts, ui_seam_boundary; the parity lock's
 * guide_* scenarios and check_dev.py --flow guide. */
#include "mosaico_runtime_internal.h"
#if MOSAICO_WITH_ONBOARDING_UI

#include "mosaico_interaction.h"

/* The tutorial owns its pointer cycle; practicing never navigates the app. */
static struct {
  /* The guide is built, so it can show. */
  bool built;
  uint8_t step;
  bool pointer, footer_pointer, cued;
  /* The language the guide was last drawn in. */
  bool language_en;
  /* The lock-key press in progress was taken by the key practice. */
  bool key_owned;
  /* The practice stroke's kind, locked once at the axis-lock distance. */
  mosaico_drag_kind_t kind;
  int16_t x, y;
  uint32_t next_ms, key_ms;
} s_guide;

enum { GUIDE_BUTTON_Y = MOSAICO_UI_GUIDE_FOOTER_Y, GUIDE_BUTTON_H = MOSAICO_UI_GUIDE_FOOTER_H };
/* Edges adjust continuously and have no commit distance; the practice asks
 * for a deliberate stroke as long as the vertical system commits. */
enum { GUIDE_EDGE_STROKE_PX = MOSAICO_SPEC_HOME_CONFIRM_PX };

bool chrome_guide_visible(void) {
  return R.guide_visible;
}

/* Each practice page rehearses one real gesture. Its origin zone and commit
 * rule come from the policy the device applies (mosaico_interaction.h), so
 * the tutorial accepts exactly the strokes the device does. */
static const mosaico_drag_kind_t GUIDE_KIND[4] = {
  MOSAICO_DRAG_MODE, MOSAICO_DRAG_PANEL, MOSAICO_DRAG_HOME, MOSAICO_DRAG_BRIGHTNESS,
};

static bool guide_origin_valid(int x, int y) {
  const char zone = mosaico_interaction_zone(x, y);
  switch (s_guide.step) {
    case 0: return zone == 'C' || zone == 'L' || zone == 'R';
    case 1: return zone == 'T';
    case 2: return zone == 'B';
    default: return zone == 'L' || zone == 'R';
  }
}

static bool guide_kind_matches(mosaico_drag_kind_t kind) {
  if (s_guide.step == 3)
    return kind == MOSAICO_DRAG_BRIGHTNESS || kind == MOSAICO_DRAG_VOLUME;
  return kind == GUIDE_KIND[s_guide.step];
}

/* A practice stroke that started at the right edge moves the edge page's
 * finger there. */
static bool guide_right_edge(void) {
  return s_guide.pointer && s_guide.x >= MOSAICO_SPEC_SCREEN_D - MOSAICO_SPEC_EDGE_ORIGIN_PX;
}

static void guide_render(void) {
  s_guide.language_en = R.lang_en;
  mosaico_ui_guide_render(s_guide.step, R.lang_en, guide_right_edge());
}

static void guide_next(void) {
  s_guide.next_ms = 0; s_guide.key_ms = 0; s_guide.pointer = false;
  if (s_guide.step < 4) { s_guide.step++; guide_render(); }
  else chrome_guide_dismiss();
}

/* The guide is built at start-up in the language of the saved state. */
void chrome_guide_built(void) {
  s_guide.built = true;
  s_guide.language_en = R.lang_en;
}

static void guide_complete(uint32_t now) {
  if (s_guide.next_ms) return;
  s_guide.next_ms = mosaico_deadline_after(now, 500);
  mosaico_ui_guide_complete(R.lang_en);
  chrome_haptic(MOSAICO_HAPTIC_CLICK);
}

bool chrome_guide_touch(int16_t x, int16_t y, bool pressed, uint32_t now) {
  if (!chrome_guide_visible()) return false;
  if (s_guide.footer_pointer) {
    if (!pressed) s_guide.footer_pointer = false;
    return true;
  }
  if (s_guide.next_ms || s_guide.step == 4) return true;
  if (pressed && !s_guide.pointer) {
    /* The footer buttons overlap real gesture origins: the Home strip starts
     * at y 456 and the side edges reach into the button row. A press in the
     * current page's origin zone rehearses the gesture; any other footer
     * press belongs to the buttons. */
    const bool footer = y >= GUIDE_BUTTON_Y && y < GUIDE_BUTTON_Y + GUIDE_BUTTON_H;
    if (footer && !guide_origin_valid(x, y)) { s_guide.footer_pointer = true; return true; }
    s_guide.pointer = true; s_guide.cued = false; s_guide.x = x; s_guide.y = y;
    s_guide.kind = MOSAICO_DRAG_PENDING;
    return true;
  }
  if (!s_guide.pointer) return true;
  const int dx = x - s_guide.x, dy = y - s_guide.y;
  const int abs_dx = dx < 0 ? -dx : dx, abs_dy = dy < 0 ? -dy : dy;
  const bool origin_valid = guide_origin_valid(s_guide.x, s_guide.y);
  if (s_guide.kind == MOSAICO_DRAG_PENDING) {
    s_guide.kind = mosaico_interaction_classify(s_guide.x, s_guide.y, dx, dy,
                                                false, false);
    /* The drawing received the same press: a practice stroke that started on
     * a footer button must not also click it on release. */
  }
  const bool kind_known = s_guide.kind != MOSAICO_DRAG_PENDING;
  const bool kind_ok = guide_kind_matches(s_guide.kind);
  const bool ready = origin_valid && kind_ok &&
      (s_guide.step == 3 ? abs_dy >= GUIDE_EDGE_STROKE_PX
                         : mosaico_interaction_confirm(GUIDE_KIND[s_guide.step], dx, dy));
  if (pressed) {
    int offset = -1;
    if (origin_valid) {
      int distance = s_guide.step == 0 ? abs_dx : abs_dy;
      int target = s_guide.step == 0 ? MOSAICO_SPEC_MODE_CONFIRM_PX : MOSAICO_SPEC_HOME_CONFIRM_PX;
      offset = distance * 10 / target;
      if (offset > 10) offset = 10;
    }
    mosaico_ui_guide_practice((int8_t)offset, guide_right_edge(),
        !origin_valid || (kind_known && !kind_ok) ? MOSAICO_UI_GUIDE_HINT :
        ready ? MOSAICO_UI_GUIDE_RELEASE : MOSAICO_UI_GUIDE_KEEP_GOING,
        ready, R.lang_en);
    if (ready && !s_guide.cued) { s_guide.cued = true; chrome_haptic(MOSAICO_HAPTIC_TICK); }
  } else {
    s_guide.pointer = false;
    if (ready) guide_complete(now); else guide_render();
  }
  return true;
}

bool chrome_guide_key(bool pressed, uint32_t now) {
  if (!pressed) {
    /* A release belongs to whoever took its press; the key owner must see
     * both edges of every cycle it accepted. */
    if (!s_guide.key_owned) return false;
    s_guide.key_owned = false;
    s_guide.key_ms = 0;
    if (!s_guide.next_ms) mosaico_ui_guide_key_release();
    return true;
  }
  /* Only the visible practice page can consume this press. */
  if (!chrome_guide_visible() || s_guide.step != 4 || R.st.off ||
      runtime_voice_activation_visible()) {
    return false;
  }
  s_guide.key_owned = true;
  if (!s_guide.key_ms) s_guide.key_ms = now ? now : 1;
  return true;
}

void chrome_guide_tick(uint32_t now) {
  if (!chrome_guide_visible()) {
    s_guide.pointer = false; s_guide.footer_pointer = false;
    s_guide.key_ms = 0; s_guide.next_ms = 0; return;
  }
  if (s_guide.language_en != R.lang_en) guide_render();
  if (s_guide.key_ms && s_guide.step == 4) {
    const uint32_t held = mosaico_elapsed_ms(now, s_guide.key_ms);
    mosaico_ui_guide_key_fill(held < MOSAICO_SPEC_KEY_HOLD_MS ? held : MOSAICO_SPEC_KEY_HOLD_MS);
  }
  if (s_guide.key_ms && mosaico_elapsed_ms(now, s_guide.key_ms) >= MOSAICO_SPEC_KEY_HOLD_MS) guide_complete(now);
  if (mosaico_deadline_reached(now, s_guide.next_ms)) { guide_next(); return; }
}

void chrome_guide_dismiss(void) {
  s_guide.pointer = s_guide.footer_pointer = false;
  s_guide.key_ms = s_guide.next_ms = 0;
  R.guide_visible = false;
  mosaico_ui_guide_hide();
  if (!R.st.onboarded) { R.st.onboarded = true; persist_later(runtime_now()); }
  chrome_cue(MOSAICO_UI_CUE_TAP);
  chrome_voice_refresh();
}

static void guide_skip_pressed(void) {
  chrome_haptic(MOSAICO_HAPTIC_TICK);
  chrome_guide_dismiss();
}

void mosaico_rt_show_guide(void) {
  if (!s_guide.built || mosaico_rt_setup_active() || R.st.panel_open || voice_turn_in_flight()) return;
  mosaico_ui_guide_accent(runtime_accent());   /* It follows the theme. */
  s_guide.step = 0; s_guide.pointer = s_guide.footer_pointer = false;
  s_guide.next_ms = s_guide.key_ms = 0;
  guide_render();
  R.guide_visible = true;
  mosaico_ui_guide_show();   /* A 250 ms fade in. */
}

/* What the guide reports. */
void runtime_guide_event(mosaico_ui_event_t event) {
  switch (event) {
    case MOSAICO_UI_EV_GUIDE_NEXT: guide_next(); break;
    case MOSAICO_UI_EV_GUIDE_SKIP: guide_skip_pressed(); break;
    default: break;
  }
}
#else
bool chrome_guide_visible(void) { return false; }
void mosaico_rt_show_guide(void) {}
void chrome_guide_dismiss(void) {}
bool chrome_guide_key(bool pressed, uint32_t now) { (void)pressed; (void)now; return false; }
bool chrome_guide_touch(int16_t x, int16_t y, bool pressed, uint32_t now) {
  (void)x; (void)y; (void)pressed; (void)now;
  return false;
}
#endif
