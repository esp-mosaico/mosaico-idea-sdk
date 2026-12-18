/* Minimal hardware/chrome boundary for tests of the actual key state machine. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "mosaico_spec.h"
#include "mosaico_time.h"

#define KEY_ACTION 1
#define MOSAICO_PRODUCT_ACTIVITY_KEY 1
#define MOSAICO_UI_CUE_STYLE 1
#define MOSAICO_UI_CUE_KEY 2
#define MOSAICO_UI_CUE_PANEL_CLOSE 3
#define MOSAICO_HAPTIC_TICK 1
#define MOSAICO_OFF_REASON_LOCK_KEY 1

typedef enum { MOSAICO_RT_BACK_NONE, MOSAICO_RT_BACK_OVERLAY,
  MOSAICO_RT_BACK_PRODUCT, MOSAICO_RT_BACK_VOICE, MOSAICO_RT_BACK_STYLE,
  MOSAICO_RT_BACK_MODE } mosaico_rt_back_t;

static struct {
  struct { bool off, panel_open; uint8_t mode, style[8], boot_stage, off_reason;
           uint32_t suspend_until_ms; } st;
  bool lang_en;
  uint32_t reset_press_ms, last_activity_ms, lock_hide_ms;
} R;
static struct {
  uint32_t now;
  bool guide, activation, panel, panel_detail, modal, voice;
  bool guide_key, product_owned, exclusive, press_voice, product_events, key_active;
  bool setup_from_panel, owns_style[8];
  uint8_t default_style[8];
  unsigned home, sleeps, wakes, handsfree, key_voice, reset_cancel;
  unsigned raw_down, raw_up, interrupts, haptics, style;
} E;

static inline uint32_t clock_guard(uint32_t now) { E.now = now; return now; }
static inline uint32_t runtime_now(void) { return E.now; }
static inline bool chrome_guide_visible(void) { return E.guide; }
static inline bool runtime_pairing_visible(void) { return false; }
static inline bool runtime_product_receives_events(void) { return E.product_events; }
static inline void chrome_guide_dismiss(void) { E.guide = false; }
static inline bool runtime_voice_activation_visible(void) { return E.activation; }
static inline void ch_voice_activation_defer_action(void) { E.activation = false; }
static inline bool chrome_panel_back(void) {
  if (!E.panel || !E.panel_detail) return false;
  E.panel_detail = false;
  return true;
}
static inline void chrome_panel_set(bool open, uint32_t now) {
  (void)now; R.st.panel_open = E.panel = open;
}
static inline bool runtime_product_modal(void) { return E.modal; }
static inline bool mosaico_rt_voice_cancel_for_interaction(void) {
  bool was = E.voice; E.voice = false; return was;
}
static inline void chrome_style_transition_start(uint8_t style, uint32_t now) {
  (void)now; R.st.style[R.st.mode] = style; E.style++;
}
static inline void chrome_cue(int cue) { (void)cue; }
static inline void mosaico_rt_go_home(void) {
  R.st.mode = 0; R.st.style[0] = 0; E.panel = E.panel_detail = false; E.home++;
}
static inline void runtime_set_off_reason(bool off, int reason) {
  R.st.off = off; R.st.off_reason = off ? (uint8_t)reason : 0;
  if (off) E.sleeps++; else E.wakes++;
}
static inline void mosaico_rt_set_off(bool off) { runtime_set_off_reason(off, 0); }
static inline void product_emit_activity(int source, int x, int y, bool pressed, uint32_t now) {
  (void)source; (void)x; (void)y; (void)now;
  if (pressed) E.raw_down++; else E.raw_up++;
}
static inline bool chrome_guide_key(bool pressed, uint32_t now) {
  (void)pressed; (void)now; return E.guide_key;
}
static inline bool product_keys_start_voice_on_press(void) { return E.press_voice; }
static inline bool product_can_own_lock_key(void) { return E.product_owned; }
static inline bool product_keys_are_exclusive(void) { return E.exclusive; }
static inline uint8_t product_default_style(uint8_t mode) {
  return E.default_style[mode];
}
static inline bool product_owns_style_navigation(uint8_t mode) {
  return E.owns_style[mode];
}
static inline void reset_progress_cancel(uint32_t held) {
  (void)held; R.reset_press_ms = 0; E.reset_cancel++;
}
static inline void mosaico_ui_fade(void *obj, bool visible, int duration) {
  (void)obj; (void)visible; (void)duration;
}
static inline void runtime_lock_pill_show(uint32_t now) {
  R.lock_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_WAKE_SUSPEND_MS);
}
static inline void runtime_gesture_interrupt_for_key(uint32_t now) { (void)now; E.interrupts++; }
static inline bool runtime_voice_interrupt_for_key(void) { return mosaico_rt_voice_cancel_for_interaction(); }
static inline void runtime_voice_key_begin(uint32_t now) { (void)now; E.key_voice++; E.key_active = true; }
static inline void runtime_voice_key_disarm(void) {}
static inline bool runtime_voice_key_release(uint32_t now) {
  (void)now; const bool was = E.key_active; E.key_active = false; return was;
}
static inline void runtime_voice_handsfree_begin(uint32_t now) { (void)now; E.handsfree++; }
static inline void chrome_haptic(int pattern) { (void)pattern; E.haptics++; }
static inline void runtime_wifi_setup_back(uint32_t now) {
  (void)now;
  R.st.boot_stage = 0;
  if (E.setup_from_panel) R.st.panel_open = E.panel = true;
  E.setup_from_panel = false;
}
static inline void chrome_toast_show(const char *text, uint32_t now) { (void)text; (void)now; }
