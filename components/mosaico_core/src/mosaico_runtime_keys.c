/* Owns: the physical keys' cycles, click timing and cancellation guard.
 * Tested by: runtime_key_interaction (includes it), board_source_contracts,
 * ui_seam_boundary; the parity lock and tools/gsp_runtime_run.py run it. */
#include "mosaico_runtime_internal.h"
#include "mosaico_key_cancel_guard.h"

/* A key can bounce, or its UP edge can arrive hundreds of milliseconds after a
 * screen gesture cancelled the voice turn. Keep physical-key input suppressed
 * until the key surface has stayed released. */
#define KEY_CANCEL_RELEASE_SETTLE_MS 1000u
#define KEY_CANCEL_FAIL_SAFE_MS 5000u

static void product_emit_key_releases(uint8_t release_mask, uint32_t now);

static struct {
  uint32_t key_down_ms;
  uint8_t key_down_mask;
  mosaico_key_cancel_guard_t key_cancel_guard;
  bool key_held, key_product_owned;
  /* This lock-key cycle only lit the screen back up, or only interrupted a
   * voice turn. Either way its release must not also navigate. */
  bool key_wake_consumed, key_interrupted_voice;
  bool click_pending;
  uint32_t click_deadline;
} s_keys;

mosaico_rt_back_t mosaico_rt_back(void) {
  uint32_t now = runtime_now();
#if MOSAICO_WITH_CLAW_WEB
  if (runtime_pairing_visible()) {
    runtime_pairing_event(MOSAICO_UI_EV_PAIRING_CANCEL);
    return MOSAICO_RT_BACK_OVERLAY;
  }
#endif
#if MOSAICO_WITH_WIFI_SETUP_UI
  if (R.st.boot_stage) {
    runtime_wifi_setup_back(now);
    return MOSAICO_RT_BACK_OVERLAY;
  }
#endif
  if (R.reset_press_ms) reset_progress_cancel(mosaico_elapsed_ms(now, R.reset_press_ms));
  /* Dismiss the topmost visible overlay first. */
  if (runtime_voice_activation_visible()) {
    ch_voice_activation_defer_action();
    return MOSAICO_RT_BACK_OVERLAY;
  }
  if (chrome_guide_visible()) {
    chrome_guide_dismiss();
    return MOSAICO_RT_BACK_OVERLAY;
  }
  if (R.st.panel_open) {
    chrome_panel_set(false, now);
    chrome_cue(MOSAICO_UI_CUE_PANEL_CLOSE);
    return MOSAICO_RT_BACK_OVERLAY;
  }
  if (runtime_product_modal()) {
    /* A product that receives the raw key edges owns what closing its modal
     * means; report the step as consumed so the screen does not sleep
     * underneath it. A product without on_event never hears the key: keep its
     * modal and report nothing left to leave, so the lock key still works. */
    return runtime_product_receives_events() ? MOSAICO_RT_BACK_PRODUCT
                                             : MOSAICO_RT_BACK_NONE;
  }
  if (mosaico_rt_voice_cancel_for_interaction()) return MOSAICO_RT_BACK_VOICE;
  const uint8_t default_style = product_default_style(R.st.mode);
  if (!product_owns_style_navigation(R.st.mode) &&
      R.st.style[R.st.mode] != default_style) {
    chrome_style_transition_start(default_style, now);
    chrome_cue(MOSAICO_UI_CUE_STYLE);
    return MOSAICO_RT_BACK_STYLE;
  }
  if (R.st.mode != 0) {
    mosaico_rt_go_home();
    return MOSAICO_RT_BACK_MODE;
  }
  return MOSAICO_RT_BACK_NONE;
}

/* Double click = unconditional Home: close the system overlays and land on
 * mode 0 at its first style. */
static void lock_key_home(uint32_t now) {
  if (chrome_guide_visible()) {
    chrome_guide_dismiss();
  }
  if (runtime_voice_activation_visible()) {
    ch_voice_activation_defer_action();
  }
  (void)mosaico_rt_voice_cancel_for_interaction();
  /* Home means mode 0 at its first style. Commit the style directly instead of
   * starting a transition: mosaico_rt_go_home() cancels and settles gestures on
   * entry, so an animation started here would be force-finished before its
   * first frame — and would still fire a stray "样式 1/N" toast on the way. */
  mosaico_rt_go_home();
  (void)now;
}

/* A settled single click (after the double-click window): off -> on,
 * Home -> off, anything else -> back one level. */
static void lock_key_click(void) {
  if (R.st.off) {                       /* DOWN already woke it; this is a fallback. */
    mosaico_rt_set_off(false);
    return;
  }
  if (mosaico_rt_back() != MOSAICO_RT_BACK_NONE) return;
  /* At Home with nothing left to leave: sleep. */
  runtime_set_off_reason(true, MOSAICO_OFF_REASON_LOCK_KEY);
}

void mosaico_rt_key(uint8_t key, bool pressed, uint32_t now) {
  if (key > KEY_ACTION) return;
  now = clock_guard(now);
  R.last_activity_ms = now;
  if (key == KEY_ACTION) {
    /* The action key has no system meaning: raw edges go straight to the
     * product, which does its own click, double-click and hold. */
    product_emit_activity(MOSAICO_PRODUCT_ACTIVITY_KEY, key, -1, pressed, now);
    return;
  }
  if (chrome_guide_key(pressed, now)) {
    s_keys.click_pending = false;
    s_keys.click_deadline = 0;
    return;
  }

  const uint8_t key_bit = (uint8_t)(1u << key);
  if (mosaico_key_cancel_guard_consume(
          &s_keys.key_cancel_guard, key_bit, pressed,
          product_keys_start_voice_on_press(), now,
          KEY_CANCEL_RELEASE_SETTLE_MS)) {
    /* Screen interaction owns this release cycle. */
    return;
  }

  if (pressed) {
    if (s_keys.key_down_mask & key_bit) return;            /* Ignore duplicate DOWN. */
    /* The double-click window closed before a tick settled the previous
     * click: it was a single. Settle it now so this press starts a new cycle
     * instead of completing a double click. */
    if (s_keys.click_pending &&
        mosaico_deadline_reached(now, s_keys.click_deadline)) {
      s_keys.click_pending = false;
      s_keys.click_deadline = 0;
      lock_key_click();
    }
    if (R.reset_press_ms) reset_progress_cancel(mosaico_elapsed_ms(now, R.reset_press_ms));
    s_keys.key_down_mask = key_bit;
    s_keys.key_down_ms = now;
    s_keys.key_held = false;
    s_keys.key_wake_consumed = false;
    s_keys.key_interrupted_voice = false;
    s_keys.key_product_owned = product_can_own_lock_key();
    if (s_keys.key_product_owned || !product_keys_are_exclusive()) {
      product_emit_activity(MOSAICO_PRODUCT_ACTIVITY_KEY, key, -1, true, now);
    }
    if (R.st.off) {
      /* Screen off: this press cycle only wakes the screen; it starts
       * neither a click nor a hold. */
      s_keys.key_wake_consumed = true;
      s_keys.click_pending = false;
      mosaico_rt_set_off(false);
      R.st.suspend_until_ms = mosaico_deadline_after(now, MOSAICO_SPEC_WAKE_SUSPEND_MS);
      runtime_lock_pill_show(now);
      return;
    }
    /* Highest-priority interrupt: end any gesture, drag or wake guard and
     * switch to key semantics at once. */
    runtime_gesture_interrupt_for_key(now);
    R.st.suspend_until_ms = 0;
    if (s_keys.key_product_owned) {
      /* A pending system click must not navigate inside a product-owned press,
       * and product ownership bypasses every voice path below. */
      s_keys.click_pending = false;
      return;
    }
    s_keys.key_interrupted_voice = runtime_voice_interrupt_for_key();
    /* Boot and provisioning own the lock key (a click skips them); a
     * press-to-talk product must not open the microphone behind them. */
    if (product_keys_start_voice_on_press() && !R.st.boot_stage) {
      s_keys.key_held = true;
      runtime_voice_key_begin(now);
      return;
    }
    chrome_cue(MOSAICO_UI_CUE_KEY);
    chrome_haptic(MOSAICO_HAPTIC_TICK);
    return;
  }

  /* release */
  if (!(s_keys.key_down_mask & key_bit)) return;           /* Ignore an unmatched UP. */
  s_keys.key_down_mask = 0;
  const uint32_t held = mosaico_elapsed_ms(now, s_keys.key_down_ms);
  s_keys.key_down_ms = 0;
  const bool product_owned = s_keys.key_product_owned;
  const bool woke = s_keys.key_wake_consumed;
  const bool interrupted = s_keys.key_interrupted_voice;
  const bool hold_fired = s_keys.key_held;
  s_keys.key_product_owned = false;
  s_keys.key_wake_consumed = false;
  s_keys.key_interrupted_voice = false;
  s_keys.key_held = false;
  product_emit_key_releases(
      mosaico_key_cancel_product_release_mask(key_bit, product_owned,
                                            product_keys_are_exclusive()),
      now);
  runtime_voice_key_disarm();
  if (product_owned) return;
  if (runtime_voice_key_release(now)) return;
  if (woke) return;                                  /* This cycle only woke the screen. */
  if (hold_fired) return;                            /* Hands-free is on; it keeps listening. */
#if MOSAICO_WITH_WIFI_SETUP_UI
  if (R.st.boot_stage) {
    runtime_wifi_setup_back(now);
    return;
  }
#endif
  if (held >= MOSAICO_SPEC_KEY_HOLD_MS) {
    /* The hold deadline passed in the same pump as this release, before a
     * tick could fire it: the press was still a hold. */
    s_keys.click_pending = false;
    s_keys.click_deadline = 0;
    runtime_voice_handsfree_begin(now);
    return;
  }
  if (interrupted) return;                           /* This press only interrupted voice. */
  if (s_keys.click_pending) {                             /* Double click -> Home. */
    s_keys.click_pending = false;
    lock_key_home(now);
  } else {
    s_keys.click_pending = true;
    s_keys.click_deadline = mosaico_deadline_after(now, MOSAICO_SPEC_KEY_DBL_WINDOW_MS);
  }
}


void runtime_keys_tick(uint32_t now) {
  (void)mosaico_key_cancel_guard_expire(&s_keys.key_cancel_guard, now);
  /* The double-click window closed: a single click goes back, or sleeps at Home. */
  if (s_keys.click_pending && !s_keys.key_down_mask &&
      mosaico_deadline_reached(now, s_keys.click_deadline)) {
    s_keys.click_pending = false;
    lock_key_click();
  }
  /* Lock-key hold -> hands-free AI voice (it keeps listening after release).
   * Press-to-talk products opened the microphone and set key_held on DOWN,
   * so they never get here. */
  if (s_keys.key_down_mask && !s_keys.key_product_owned && !s_keys.key_held &&
      !s_keys.key_wake_consumed && !R.st.boot_stage &&
      mosaico_elapsed_ms(now, s_keys.key_down_ms) >= MOSAICO_SPEC_KEY_HOLD_MS) {
    s_keys.key_held = true;
    s_keys.click_pending = false;
    s_keys.click_deadline = 0;
    runtime_voice_handsfree_begin(now);
  }
}

bool runtime_keys_down(void) { return s_keys.key_down_mask != 0; }

void runtime_keys_cancel_pending_click(void) {
  s_keys.click_pending = false;
  s_keys.click_deadline = 0;
}

void runtime_keys_reset(void) { memset(&s_keys, 0, sizeof s_keys); }

static void product_emit_key_releases(uint8_t release_mask, uint32_t now) {
  for (uint8_t key = 0; key < 2; key++) {
    if ((release_mask & (uint8_t)(1u << key)) != 0) {
      product_emit_activity(MOSAICO_PRODUCT_ACTIVITY_KEY, key, -1, false, now);
    }
  }
}

static void product_release_cancelled_keys(uint32_t now) {
  product_emit_key_releases(mosaico_key_cancel_product_release_mask(
      s_keys.key_down_mask, s_keys.key_product_owned,
      product_keys_are_exclusive()), now);
}


void runtime_keys_cancel_for_touch(uint32_t now) {
  product_release_cancelled_keys(now);
  mosaico_key_cancel_guard_arm(&s_keys.key_cancel_guard, now,
      KEY_CANCEL_RELEASE_SETTLE_MS, KEY_CANCEL_FAIL_SAFE_MS);
  s_keys.key_down_mask = 0;
  s_keys.key_down_ms = 0;
  s_keys.key_held = false;
  s_keys.key_product_owned = false;
  s_keys.key_wake_consumed = false;
  s_keys.key_interrupted_voice = false;
  s_keys.click_pending = false;
  s_keys.click_deadline = 0;
}
