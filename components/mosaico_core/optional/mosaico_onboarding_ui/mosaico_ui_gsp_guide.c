#include "mosaico_setup.h"
#if MOSAICO_WITH_ONBOARDING_UI
/* Owns: the gesture guide on GSP.
 * Tested by: ui_gsp_surface_quick (tools/gsp_surface_gate.py),
 * ui_seam_boundary. */
/* GSP implementation of the seam's gesture guide (S10 in
 * private/mosaico_ui.h): the five practice pages, their illustration, the
 * practice feedback, the key-hold demo and the footer, as the LVGL UI drew
 * them (the parity reference); tools/gsp_surface_gate.py drives it with seam
 * calls and holds its settled frames to the pinned ones that matched LVGL's.
 *
 * The guide is precompiled in the system scene
 * (components/mosaico_core/ui/fragments/guide.json) as a full-screen `layer`
 * with block_scene_swipe, above the boot overlay (LVGL raises it over the
 * overlay's fade-out). The runtime owns the page, the practice stroke and
 * every deadline; GSP draws and animates. Which GSP construct carries what:
 * - each page is a container of static objects (its count, progress marks,
 *   illustration, arrows and origin markers) with a static container of copy
 *   per language (title, two lines, the Next label); C shows the page and the
 *   language;
 * - the feedback line is one static label per message and language (the
 *   page's hint, "Keep going", "Release to finish", "Got it"); C shows the
 *   one the state names;
 * - the illustration's idle loop is GSP's: while no stroke is practised, the
 *   finger, the swipe or pull card and the lit origin markers play a repeating
 *   tween (the generated play_x/play_y/play_opacity: 700 ms each way,
 *   alternating, linear) over the travel LVGL's C-timed loop steps through
 *   (offset 0..10 and back every 1.4 s; the markers' opacity 145..255). C
 *   starts it when a page is drawn and stops it when a stroke begins, so
 *   mosaico_ui_guide_idle() has nothing to do;
 * - a practice stroke moves the finger and the card to the offset the stroke
 *   has reached (input, not time), through the generated position setters;
 * - the key-hold demo is a native `progress`: on the hold's first sample C
 *   starts one linear value tween to full over the rest of the hold time, and
 *   a release empties it. Its fill is the theme token guide_key_fill, the
 *   accent pre-blended at LVGL's opacity 80 over the key's #181818, since the
 *   fill lies on that uniform ground (O3);
 * - the footer buttons declare `call` events (guide_skip, guide_next);
 * - the ground fades in natively over 250 ms (EASE_OUT) and the content
 *   switches on at once (O10, D15); the guide hides at once, as LVGL's.
 *
 * GSP repaints on every write, so each visibility is written only when it
 * changes. */
#include "mosaico_ui_gsp_surface.h"

#include <string.h>

#include "mosaico_opa.h"
#include "mosaico_spec.h"
/* The key fill's value property key, to tween and stop it: gspc generates set
 * and get for a progress value but no tween or stop. */
#define GSP_BUNDLE_ENABLE_RAW_IDS 1
#include "mosaico_system_gsp.h"

enum {
  STEPS = 5,
  SHOW_MS = 250,
  /* chrome_guide_tick(): offset = (now / 70) % 20, folded to 0..10..0. */
  IDLE_HALF_MS = 700,
  ORIGIN_LOW_OPA = 145,
  /* The illustration's box on the overlay (the LVGL UI's). */
  ILL_X = 24, ILL_Y = 126,
};

/* The key cap's own fill under the key fill (the LVGL UI's). */
#define KEY_GROUND 0x181818u
#define KEY_FILL_OPA 80

static const visible_fn k_page[STEPS][3] = {
  {gsp_system_guide_s0_set_visible, gsp_system_guide_s0_zh_set_visible, gsp_system_guide_s0_en_set_visible},
  {gsp_system_guide_s1_set_visible, gsp_system_guide_s1_zh_set_visible, gsp_system_guide_s1_en_set_visible},
  {gsp_system_guide_s2_set_visible, gsp_system_guide_s2_zh_set_visible, gsp_system_guide_s2_en_set_visible},
  {gsp_system_guide_s3_set_visible, gsp_system_guide_s3_zh_set_visible, gsp_system_guide_s3_en_set_visible},
  {gsp_system_guide_s4_set_visible, gsp_system_guide_s4_zh_set_visible, gsp_system_guide_s4_en_set_visible},
};
/* The feedback line: the page's hint, then keep going, release, done; per
 * language. */
enum { FB_HINT0, FB_KEEP = STEPS, FB_RELEASE, FB_DONE, FB_COUNT };
static const visible_fn k_feedback[FB_COUNT][2] = {
  {gsp_system_guide_hint0_zh_set_visible, gsp_system_guide_hint0_en_set_visible},
  {gsp_system_guide_hint1_zh_set_visible, gsp_system_guide_hint1_en_set_visible},
  {gsp_system_guide_hint2_zh_set_visible, gsp_system_guide_hint2_en_set_visible},
  {gsp_system_guide_hint3_zh_set_visible, gsp_system_guide_hint3_en_set_visible},
  {gsp_system_guide_hint4_zh_set_visible, gsp_system_guide_hint4_en_set_visible},
  {gsp_system_guide_keep_zh_set_visible, gsp_system_guide_keep_en_set_visible},
  {gsp_system_guide_release_zh_set_visible, gsp_system_guide_release_en_set_visible},
  {gsp_system_guide_done_zh_set_visible, gsp_system_guide_done_en_set_visible},
};
/* The lit origin markers, with what their pulse plays. */
typedef struct {
  play_fn play;
  stop_fn stop;
  value_fn set;
} pulse_t;
static const pulse_t k_origin[4] = {
  {gsp_system_guide_origin_top_play_opacity, gsp_system_guide_origin_top_stop_opacity,
   gsp_system_guide_origin_top_set_opacity},
  {gsp_system_guide_origin_home_play_opacity, gsp_system_guide_origin_home_stop_opacity,
   gsp_system_guide_origin_home_set_opacity},
  {gsp_system_guide_origin_left_play_opacity, gsp_system_guide_origin_left_stop_opacity,
   gsp_system_guide_origin_left_set_opacity},
  {gsp_system_guide_origin_right_play_opacity, gsp_system_guide_origin_right_stop_opacity,
   gsp_system_guide_origin_right_set_opacity},
};

enum {
  V_GUIDE, V_BODY, V_ZH, V_EN, V_FINGER,
  V_PAGE0, V_FEEDBACK0 = V_PAGE0 + 3 * STEPS, V_COUNT = V_FEEDBACK0 + 2 * FB_COUNT,
};

static struct {
  esp_gsp_handle_t ui;
  bool shown, lang_en, right_edge, idle, key_filling;
  int8_t practice_at;   /* the stroke's pose last written; -1: none since the page was drawn */
  uint8_t step;
  int8_t feedback;
  int8_t written[V_COUNT];
} s;

bool mosaico_ui_gsp_guide_safe_inset(uint8_t inset_px) {
  if (inset_px > 24u) return false;
  if (!s.ui) return true;
  const int32_t inset = inset_px, half = inset / 2;
  bool ok = true;
#define INSET(call) do { if ((call) != ESP_GSP_OK) ok = false; } while (0)
  INSET(gsp_system_guide_footer_square_set_visible(s.ui, inset == 0));
  INSET(gsp_system_guide_footer_rounded_set_visible(s.ui, inset != 0));
  INSET(gsp_system_guide_eyebrow_zh_set_x(s.ui, 24 + inset));
  INSET(gsp_system_guide_eyebrow_en_set_x(s.ui, 24 + inset));
  INSET(gsp_system_guide_zh_footer_set_x(s.ui, 75 + half));
  INSET(gsp_system_guide_en_footer_set_x(s.ui, 66 + half));
#define STEP(n, zh, en) \
  INSET(gsp_system_guide_count##n##_set_x(s.ui, 368 - inset)); \
  INSET(gsp_system_guide_s##n##_zh_footer_set_x(s.ui, (zh) - half)); \
  INSET(gsp_system_guide_s##n##_en_footer_set_x(s.ui, (en) - half))
  STEP(0, 321, 332); STEP(1, 321, 332); STEP(2, 321, 332);
  STEP(3, 321, 332); STEP(4, 333, 328);
#undef STEP
#undef INSET
  return ok;
}

static void show(int index, bool visible) {
  visible_fn set;
  switch (index) {
    case V_GUIDE: set = gsp_system_guide_set_visible; break;
    case V_BODY: set = gsp_system_guide_body_set_visible; break;
    case V_ZH: set = gsp_system_guide_zh_set_visible; break;
    case V_EN: set = gsp_system_guide_en_set_visible; break;
    case V_FINGER: set = gsp_system_guide_finger_set_visible; break;
    default:
      set = index < V_FEEDBACK0 ? k_page[(index - V_PAGE0) / 3][(index - V_PAGE0) % 3]
                                : k_feedback[(index - V_FEEDBACK0) / 2][(index - V_FEEDBACK0) % 2];
  }
  show_changed(s.ui, set, &s.written[index], visible, "guide visibility");
}

static void apply(void) {
  show(V_GUIDE, s.shown);
  show(V_BODY, s.shown);
  show(V_ZH, !s.lang_en);
  show(V_EN, s.lang_en);
  show(V_FINGER, s.step < 4);
  for (int i = 0; i < STEPS; i++) {
    show(V_PAGE0 + 3 * i, s.step == i);
    show(V_PAGE0 + 3 * i + 1, !s.lang_en);
    show(V_PAGE0 + 3 * i + 2, s.lang_en);
  }
  for (int i = 0; i < FB_COUNT; i++) {
    show(V_FEEDBACK0 + 2 * i, s.feedback == i && !s.lang_en);
    show(V_FEEDBACK0 + 2 * i + 1, s.feedback == i && s.lang_en);
  }
}

/* guide_scene_update(): where the finger and the moving card are at an
 * offset (0..10) along the page's gesture, on the overlay; right: a stroke
 * practised at the right edge (the idle loop is always the left one's). */
typedef struct {
  int32_t finger_x, finger_y, card;
} pose_t;

static pose_t pose(int offset, bool right) {
  pose_t p = {0, 0, 0};
  switch (s.step) {
    case 0:
      p.finger_x = ILL_X + 170 + offset * 6;
      p.finger_y = ILL_Y + 96;
      p.card = ILL_X + 166 + offset / 2;
      break;
    case 1:
      p.finger_x = ILL_X + 208;
      p.finger_y = ILL_Y + 38 + offset * 4;
      p.card = ILL_Y + 16 + offset;
      break;
    default:
      p.finger_x = ILL_X + (s.step == 3 ? (right ? 260 : 156) : 208);
      p.finger_y = ILL_Y + 108 - offset * 4;
      break;
  }
  return p;
}

static const pulse_t *origins(int *count) {
  *count = s.step == 1 || s.step == 2 ? 1 : s.step == 3 ? 2 : 0;
  return &k_origin[s.step == 1 ? 0 : s.step == 2 ? 1 : 2];
}

static void idle_stop(void) {
  if (!s.idle) return;
  s.idle = false;
  (void)gsp_system_guide_finger_stop_x(s.ui);
  (void)gsp_system_guide_finger_stop_y(s.ui);
  (void)gsp_system_guide_card_swipe_stop_x(s.ui);
  (void)gsp_system_guide_card_pull_stop_y(s.ui);
  /* The lit origin rests at the loop's low end, the idle loop's first frame:
   * where a stroke stops the loop is not a state worth keeping (LVGL keeps the
   * last frame its C loop drew). */
  int count;
  const pulse_t *origin = origins(&count);
  for (int i = 0; i < count; i++) {
    (void)origin[i].stop(s.ui);
    CALL(origin[i].set(s.ui, fill_opacity(ORIGIN_LOW_OPA)), "guide origin");
  }
}

/* The page's resting pose, then its idle loop, which GSP plays. */
static void idle_start(void) {
  idle_stop();
  if (s.step >= 4) return;
  const pose_t from = pose(0, false), to = pose(10, false);
  CALL(gsp_system_guide_finger_set_x(s.ui, from.finger_x), "guide finger");
  CALL(gsp_system_guide_finger_set_y(s.ui, from.finger_y), "guide finger");
  const esp_gsp_animation_config_t loop = {.duration_ms = IDLE_HALF_MS, .delay_ms = 0,
                                           .iterations = 0, .alternate = true,
                                           .ease = ESP_GSP_EASE_LINEAR};
  if (s.step == 0) {
    CALL(gsp_system_guide_card_swipe_set_x(s.ui, from.card), "guide card");
    CALL(gsp_system_guide_finger_play_x(s.ui, from.finger_x, to.finger_x, &loop), "guide finger");
    CALL(gsp_system_guide_card_swipe_play_x(s.ui, from.card, to.card, &loop), "guide card");
  } else {
    if (s.step == 1) {
      CALL(gsp_system_guide_card_pull_set_y(s.ui, from.card), "guide card");
      CALL(gsp_system_guide_card_pull_play_y(s.ui, from.card, to.card, &loop), "guide card");
    }
    CALL(gsp_system_guide_finger_play_y(s.ui, from.finger_y, to.finger_y, &loop), "guide finger");
  }
  int count;
  const pulse_t *origin = origins(&count);
  for (int i = 0; i < count; i++)
    CALL(origin[i].play(s.ui, fill_opacity(ORIGIN_LOW_OPA), fill_opacity(MOSAICO_OPA_COVER), &loop),
         "guide origin");
  s.idle = true;
}

static void key_empty(void) {
  if (s.key_filling) (void)esp_gsp_component_stop_animation(s.ui, GSP_SYSTEM_OBJ_KEY_GUIDE_KEY_FILL,
                                                            GSP_SYSTEM_PROP_KEY_VALUE);
  s.key_filling = false;
  CALL(gsp_system_guide_key_fill_set_value(s.ui, 0), "guide key fill");
}

void mosaico_ui_guide_render(uint8_t step, bool lang_en, bool right_edge) {
  if (!s.ui) return;
  idle_stop();
  s.practice_at = -1;
  s.step = step < STEPS ? step : STEPS - 1;
  s.lang_en = lang_en;
  s.right_edge = right_edge;
  s.feedback = (int8_t)(FB_HINT0 + s.step);
  apply();
  if (s.step == 4) key_empty();
  if (!right_edge) {
    idle_start();
  } else if (s.step < 4) {
    /* The runtime passes the right edge only while a stroke that started
     * there is held, when LVGL's C-timed loop does not run: the finger rests
     * at the right edge's origin. */
    const pose_t p = pose(0, true);
    CALL(gsp_system_guide_finger_set_x(s.ui, p.finger_x), "guide finger");
    CALL(gsp_system_guide_finger_set_y(s.ui, p.finger_y), "guide finger");
  }
}

/* The guide is tinted with the theme: the accent token, and the key fill's
 * colour, pre-blended as LVGL blends it over the key cap. */
void mosaico_ui_guide_accent(mosaico_rgb_t accent) {
  if (!s.ui) return;
  mosaico_ui_gsp_chrome_apply_theme(accent);
  /* A button's fill does not follow a theme token in GSP 1.4.0: Next takes the
   * accent through its colour bind. */
  const uint32_t colour = mosaico_ui_gsp_rgb565(accent);
  CALL(gsp_system_guide_next_set_color(s.ui, colour), "guide next button");
  CALL(gsp_system_guide_next_rounded_set_color(s.ui, colour), "guide rounded next button");
  CALL(gsp_system_guide_progress_0_set_tint(s.ui, colour), "guide progress");
  CALL(gsp_system_guide_progress_1_set_tint(s.ui, colour), "guide progress");
  CALL(gsp_system_guide_progress_2_set_tint(s.ui, colour), "guide progress");
  CALL(gsp_system_guide_progress_3_set_tint(s.ui, colour), "guide progress");
  CALL(gsp_system_guide_progress_4_set_tint(s.ui, colour), "guide progress");
  /* The accent arrows: compiled SVG strokes tinted at run time. */
  CALL(gsp_system_guide_arrow_swipe_set_tint(s.ui, colour), "guide arrow");
  CALL(gsp_system_guide_arrow_pull_set_tint(s.ui, colour), "guide arrow");
  CALL(gsp_system_guide_arrow_home_set_tint(s.ui, colour), "guide arrow");
  CALL(gsp_system_guide_arrow_edge_set_tint(s.ui, colour), "guide arrow");
  const uint32_t fg = mosaico_ui_gsp_rgb565(accent), bg = mosaico_ui_gsp_rgb565(KEY_GROUND);
  const uint32_t fill =
      (uint32_t)mosaico_opa_lvgl_mix((int32_t)(fg >> 11), (int32_t)(bg >> 11), KEY_FILL_OPA) << 11 |
      (uint32_t)mosaico_opa_lvgl_mix((int32_t)((fg >> 5) & 63u), (int32_t)((bg >> 5) & 63u), KEY_FILL_OPA) << 5 |
      (uint32_t)mosaico_opa_lvgl_mix((int32_t)(fg & 31u), (int32_t)(bg & 31u), KEY_FILL_OPA);
  CALL(gsp_system_theme_set_guide_key_fill(s.ui, fill), "guide key fill colour");
}

void mosaico_ui_guide_show(void) {
  if (!s.ui) return;
  mosaico_ui_gsp_stage_cover(MOSAICO_GSP_COVER_GUIDE, true);
  s.shown = true;
  apply();
  CALL(gsp_system_guide_ground_animate_opacity(s.ui, 0, MOSAICO_OPA_COVER, SHOW_MS, ESP_GSP_EASE_OUT),
       "guide ground");
}

void mosaico_ui_guide_hide(void) {
  if (!s.ui) return;
  mosaico_ui_gsp_stage_cover(MOSAICO_GSP_COVER_GUIDE, false);
  idle_stop();
  s.shown = false;
  apply();
}

void mosaico_ui_guide_practice(int8_t offset, bool right_edge, mosaico_ui_guide_fb_t feedback,
                               bool ready, bool lang_en) {
  if (!s.ui) return;
  (void)ready;   /* a ready stroke is the release feedback, drawn in the ready colour */
  idle_stop();
  s.right_edge = right_edge;
  s.lang_en = lang_en;
  /* Every touch sample of a stroke arrives here; the pose changes only with
   * the offset (0..10), and GSP repaints on every write. */
  const int8_t at = (int8_t)((offset > 10 ? 10 : offset) + (right_edge ? 16 : 0));
  if (offset >= 0 && s.step < 4 && at != s.practice_at) {
    s.practice_at = at;
    const pose_t p = pose(offset > 10 ? 10 : offset, right_edge);
    CALL(gsp_system_guide_finger_set_x(s.ui, p.finger_x), "guide finger");
    CALL(gsp_system_guide_finger_set_y(s.ui, p.finger_y), "guide finger");
    if (s.step == 0) CALL(gsp_system_guide_card_swipe_set_x(s.ui, p.card), "guide card");
    if (s.step == 1) CALL(gsp_system_guide_card_pull_set_y(s.ui, p.card), "guide card");
  }
  s.feedback = (int8_t)(feedback == MOSAICO_UI_GUIDE_HINT      ? FB_HINT0 + s.step
                        : feedback == MOSAICO_UI_GUIDE_RELEASE ? FB_RELEASE
                                                               : FB_KEEP);
  apply();
}

void mosaico_ui_guide_complete(bool lang_en) {
  if (!s.ui) return;
  idle_stop();
  s.lang_en = lang_en;
  s.feedback = FB_DONE;
  apply();
}

/* GSP plays the illustration's loop itself (idle_start()). */

/* The first sample of a hold starts the fill's tween to full over the rest of
 * the hold; later samples find it running. */
void mosaico_ui_guide_key_fill(uint32_t held_ms) {
  if (!s.ui || s.key_filling) return;
  s.key_filling = true;
  if (held_ms >= MOSAICO_SPEC_KEY_HOLD_MS) {
    CALL(gsp_system_guide_key_fill_set_value(s.ui, 100), "guide key fill");
    return;
  }
  const int32_t from = (int32_t)(held_ms * 100u / MOSAICO_SPEC_KEY_HOLD_MS);
  CALL(esp_gsp_component_animate_value(s.ui, GSP_SYSTEM_OBJ_KEY_GUIDE_KEY_FILL, from, 100,
                                       MOSAICO_SPEC_KEY_HOLD_MS - held_ms, ESP_GSP_EASE_LINEAR),
       "guide key fill");
}

void mosaico_ui_guide_key_release(void) {
  if (s.ui) key_empty();
}

void mosaico_ui_gsp_guide_event(const esp_gsp_event_t *event) {
  gsp_system_call_event_t call;
  if (!s.ui || !gsp_system_event_decode_call(event, &call)) return;
  if (call.action == GSP_SYSTEM_ACTION_GUIDE_NEXT) runtime_ui_event(MOSAICO_UI_EV_GUIDE_NEXT, 0);
  else if (call.action == GSP_SYSTEM_ACTION_GUIDE_SKIP) runtime_ui_event(MOSAICO_UI_EV_GUIDE_SKIP, 0);
}

/* The scene starts with the guide hidden (every named object hidden); the
 * build takes the accent. */
bool mosaico_ui_gsp_guide_build(esp_gsp_handle_t ui, const mosaico_ui_init_t *init) {
  esp_gsp_component_info_t info;
  if (!ui || !init || gsp_system_guide_get_info(ui, &info) != ESP_GSP_OK) return false;
  memset(&s, 0, sizeof s);
  s.ui = ui;
  s.lang_en = init->lang_en;
  s.feedback = -1;
  s.practice_at = -1;
  mosaico_ui_guide_accent(init->accent);
  return true;
}

#endif
