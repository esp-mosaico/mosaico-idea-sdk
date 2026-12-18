/* Hardware and UI-seam boundary for behavior tests of the actual gesture
 * owner. GSP's page flow and drawer are not here: a test hands the runtime
 * their outcome (runtime_gesture_native_outcome()) as the seam would. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "mosaico_spec.h"
#include "mosaico_time.h"

#define CONTENT_SNAPSHOT_PREWARM_PX 6
#define MOSAICO_PRODUCT_ACTIVITY_TOUCH 1
#define MOSAICO_HAPTIC_TICK 1
#define MOSAICO_HAPTIC_CLICK 2
#define MOSAICO_UI_CUE_MODE_NEXT 1
#define MOSAICO_UI_CUE_MODE_PREV 2
#define MOSAICO_UI_CUE_PANEL_OPEN 3
#define MOSAICO_UI_CUE_VOL 4
/* Mirror of mosaico_product_gesture_outcome_t (mosaico_product.h). */
enum { MOSAICO_PRODUCT_EVENT_BRIGHTNESS = 12, MOSAICO_PRODUCT_EVENT_VOLUME = 13 };
enum {
  MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT = 0,
  MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED = 1,
  MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED = 2,
  MOSAICO_PRODUCT_GESTURE_OUTCOME_ADJUSTED = 3,
};

typedef struct { int unused; } mosaico_ctx_t;
typedef struct { unsigned mode_count; void (*on_center_tap)(mosaico_ctx_t *); } adapter_t;
static adapter_t adapter;
static struct {
  struct { bool panel_open, off, ptt, speaker_muted; uint8_t boot_stage, mode, bri, vol;
           uint32_t suspend_until_ms; } st;
  adapter_t *ad;
  bool lang_en;
  uint32_t panel_motion_settle_ms, panel_touch_ms;
  uint32_t hud_hide_ms, last_activity_ms, lock_hide_ms, dots_hide_ms;
  uint32_t homebar_hide_ms;
} R;
static struct {
  bool activation, guide, controls, modal, voice, reply, preview;
  bool touch_capture, pending_click, product_voice_ui;
  /* The stage parked the page behind its cached image. */
  unsigned pending_cancel, voice_cancel, raw_down, raw_up, taps;
  unsigned home, mode, hud, brightness_writes, volume_writes;
  unsigned ticks, clicks, consumed, unconsumed;
  int last_dx, last_dy, hud_value;
  /* The page swipes and control-centre pulls handed to GSP. */
  unsigned dots, panel_pulls;
  bool hud_volume;
  int last_outcome;
  uint16_t hud_level;
  unsigned notifies;
  unsigned guide_calls, activation_calls;
  unsigned value_events;
  int value_type, value_previous, value;
} E;

static inline uint32_t clock_guard(uint32_t now) { return now; }
static inline bool runtime_voice_activation_touch(int x, int y, bool down) {
  (void)x; (void)y; (void)down; E.activation_calls++; return E.activation;
}
static inline bool chrome_guide_touch(int x, int y, bool down, uint32_t now) {
  (void)x; (void)y; (void)down; (void)now; E.guide_calls++; return E.guide;
}
/* A visible overlay claims every press it is offered. */
static inline bool runtime_voice_activation_visible(void) { return E.activation; }
static inline bool chrome_guide_visible(void) { return E.guide; }
static inline bool runtime_pairing_visible(void) { return false; }
static inline void product_emit_value(int type, uint8_t previous, uint8_t value, uint32_t now) {
  (void)now; E.value_events++; E.value_type = type; E.value_previous = previous; E.value = value;
}
static inline bool runtime_voice_controls_touch(int x, int y, bool down) {
  (void)x; (void)y; (void)down; return E.controls;
}
static inline bool runtime_voice_overlay_visible(void) { return E.voice || E.reply; }
static inline bool runtime_product_owns_voice_ui(void) { return E.product_voice_ui; }
static inline bool voice_turn_in_flight(void) { return E.voice; }
static inline void runtime_voice_navigation_preview(bool active) { E.preview = active; }
static inline bool mosaico_rt_voice_cancel_for_interaction(void) {
  if (!E.voice && !E.reply) return false;
  E.voice_cancel++; E.voice = E.reply = false; return true;
}
static inline void runtime_keys_cancel_pending_click(void) {
  E.pending_click = false; E.pending_cancel++;
}
static inline bool runtime_voice_touch_capturing(void) { return E.touch_capture; }
static inline bool runtime_product_modal(void) { return E.modal; }
static inline mosaico_ctx_t ctx_now(void) { return (mosaico_ctx_t){0}; }
static inline bool runtime_product_tap(mosaico_ctx_t *ctx, int x, int y) {
  (void)ctx; (void)x; (void)y; E.taps++; return true;
}
static inline void product_emit_activity(int source, int x, int y, bool down, uint32_t now) {
  (void)source; (void)x; (void)y; (void)now;
  if (down) E.raw_down++; else E.raw_up++;
}
static inline bool product_gesture_notify(int x0, int y0, int x1, int y1, int outcome) {
  (void)x0; (void)y0; (void)x1; (void)y1;
  const bool consumed = outcome != MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT;
  E.last_outcome = outcome; E.notifies++;
  if (consumed) E.consumed++; else E.unconsumed++; return consumed;
}
static inline void chrome_panel_set(bool open, uint32_t now) {
  (void)now; R.st.panel_open=open;
}
static inline void chrome_panel_motion_finish_now(uint32_t now) { (void)now; R.panel_motion_settle_ms=0; }
static inline void mosaico_rt_set_off(bool off) { R.st.off=off; }
static inline void runtime_lock_pill_show(uint32_t now) {
  R.lock_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_WAKE_SUSPEND_MS);
}
static inline void progressive_hint(uint32_t now) { (void)now; }
static inline void persist_later(uint32_t now) { (void)now; }
static inline void chrome_tap_feedback(void) {}
static inline void chrome_cue(int cue) { (void)cue; }
static inline void chrome_haptic(int pattern) {
  if (pattern == MOSAICO_HAPTIC_TICK) E.ticks++; else E.clicks++;
}
static inline void chrome_toast_show(const char *text, uint32_t now) { (void)text; (void)now; }
static inline void chrome_mode_transition_start(int dx, uint32_t now) {
  (void)now; E.mode++; R.st.mode=(R.st.mode+(dx<0 ? 1 : R.ad->mode_count-1))%R.ad->mode_count;
}
static inline void mosaico_rt_go_home(void) { E.home++; R.st.mode=0; R.st.panel_open=false; }
static inline void mosaico_ui_stage_home_commit(uint32_t now) { (void)now; mosaico_rt_go_home(); }
static inline void chrome_dots_show(uint32_t now) { (void)now; E.dots++; }
static inline void chrome_panel_drag_begin(void) { E.panel_pulls++; }
static inline void chrome_homebar_show(uint32_t now) { (void)now; }
static inline uint8_t runtime_effective_volume(void) { return R.st.speaker_muted ? 0 : R.st.vol; }
static inline void chrome_hud_show(bool volume, uint32_t now) {
  (void)now; E.hud++; E.hud_volume=volume;
  E.hud_value=volume ? runtime_effective_volume() : R.st.bri;
}
static inline void chrome_hud_follow(bool volume, uint16_t level, uint32_t now) {
  chrome_hud_show(volume, now); E.hud_level=level;
}
static inline void mosaico_hw_set_backlight(uint8_t value) { (void)value; E.brightness_writes++; }
static inline void mosaico_hw_set_volume(uint8_t value) { (void)value; E.volume_writes++; }
static inline void mosaico_ui_stage_follow(int dx, int dy) { E.last_dx=dx; E.last_dy=dy; }
/* Mirror of the UI seam's navigation events (mosaico_ui.h), which carry
 * GSP's outcome of a page swipe or a control-centre pull. */
typedef enum {
  MOSAICO_UI_EV_NAV_MODE_COMMITTED = 1,   /* arg: direction */
  MOSAICO_UI_EV_NAV_MODE_REBOUNDED,
  MOSAICO_UI_EV_NAV_PANEL_RELEASED,       /* arg: 1 open */
} mosaico_ui_event_t;
void runtime_gesture_native_outcome(mosaico_ui_event_t event, int32_t arg, uint32_t now);
/* The release outcomes gesture.c defines (declared by the UI seam). */
void runtime_nav_mode_released(bool committed, int dx, int16_t x0, int16_t y0,
                               int16_t x1, int16_t y1, uint32_t now);
void runtime_nav_panel_released(bool open, int16_t x0, int16_t y0,
                                int16_t x1, int16_t y1, uint32_t now);

