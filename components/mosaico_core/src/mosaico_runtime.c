/* Owns: the screen state, navigation, persistence, display power and the
 * tick, and the routing of what the UI seam reports (runtime_ui_event()).
 * Tested by: runtime_core_behavior (compiles it), board_source_contracts,
 * device_preferences, ui_seam_boundary; the parity lock and
 * tools/gsp_runtime_run.py run it. */
#include "mosaico_runtime_internal.h"

/* Settings are written once a burst of changes has been quiet for 2 s, and
 * never more than 10 s after the first unwritten change. */
#define PERSIST_QUIET_MS 2000u
#define PERSIST_MAX_DELAY_MS 10000u
/* Screen-off fades the black overlay in over 150 ms, then the panel goes
 * dark; while charging, the charging screen stays lit this long first. */
#define OFF_FADE_MS 150u
#define CHARGING_SCREEN_MS 8000u

static struct {
  uint32_t mono_last;
  mosaico_write_coalescer_t persist;
  uint32_t display_blank_ms;
  bool external_power;
  bool external_power_known;
  bool charging;
} s_runtime;


/* The single definition of the shared runtime state. */
mosaico_runtime_state_t R;

_Static_assert((int)MOSAICO_RT_VOICE_OFFLINE == (int)MOSAICO_PRODUCT_VOICE_OFFLINE &&
               (int)MOSAICO_RT_VOICE_CONNECTING == (int)MOSAICO_PRODUCT_VOICE_CONNECTING &&
               (int)MOSAICO_RT_VOICE_ACTIVATION == (int)MOSAICO_PRODUCT_VOICE_ACTIVATION &&
               (int)MOSAICO_RT_VOICE_READY == (int)MOSAICO_PRODUCT_VOICE_READY &&
               (int)MOSAICO_RT_VOICE_LISTENING == (int)MOSAICO_PRODUCT_VOICE_LISTENING &&
               (int)MOSAICO_RT_VOICE_PROCESSING == (int)MOSAICO_PRODUCT_VOICE_PROCESSING &&
               (int)MOSAICO_RT_VOICE_SPEAKING == (int)MOSAICO_PRODUCT_VOICE_SPEAKING &&
               (int)MOSAICO_RT_VOICE_USER_TEXT == (int)MOSAICO_PRODUCT_VOICE_USER_TEXT &&
               (int)MOSAICO_RT_VOICE_ASSISTANT_TEXT ==
                   (int)MOSAICO_PRODUCT_VOICE_ASSISTANT_TEXT &&
               (int)MOSAICO_RT_VOICE_ERROR == (int)MOSAICO_PRODUCT_VOICE_ERROR &&
               (int)MOSAICO_RT_VOICE_WAKE == (int)MOSAICO_PRODUCT_VOICE_WAKE,
               "product and runtime voice status values must stay aligned");

/* Callback context for any mode: the style is that mode's own current style;
 * the accent comes from the style palette, falling back to the theme accent
 * when out of range or absent. ctx_now() and the neighbour-page preview share
 * this one resolution. */
mosaico_ctx_t ctx_for_mode(uint8_t mode) {
  mosaico_ctx_t c = { mode, R.st.style[mode], R.lang_en,
                    R.ad->style_accents &&
                            R.st.style[mode] < R.ad->style_accent_count
                      ? R.ad->style_accents[R.st.style[mode]]
                      : R.ad->themes[R.theme].acc };
  return c;
}

mosaico_ctx_t ctx_now(void) { return ctx_for_mode(R.st.mode); }

/* Clock guard: every now_ms comes from one clock (mosaico_ui_clock_ms()). A
 * value that steps backwards is clamped so the double-click and wake-guard
 * windows cannot be scrambled. */
uint32_t clock_guard(uint32_t now) {
  if ((int32_t)(now - s_runtime.mono_last) < 0) return s_runtime.mono_last;
  s_runtime.mono_last = now; return now;
}

/* The pump samples one now and passes it to every entry point, but UI
 * events (GSP's scene calls and input), board hooks and product callbacks
 * run later in the same pump. Reading the time through the guard keeps their
 * stamps and the tick that follows on one monotonic value: a raw, fresher
 * clock stamp compared against the pump's older now made the unsigned
 * elapsed time wrap, which cancelled the factory-reset hold and turned the
 * screen off right after a USB plug-in. */
uint32_t runtime_now(void) { return clock_guard(mosaico_ui_clock_ms()); }

/* Protect the NVS flash from a write per change during gestures. */
void persist_later(uint32_t now) {
  mosaico_write_coalescer_mark(&s_runtime.persist, now, PERSIST_QUIET_MS,
                               PERSIST_MAX_DELAY_MS);
}

/* ───────────────────────── tick ───────────────────────────── */
void mosaico_rt_tick(uint32_t now) {
  now = clock_guard(now);
#if MOSAICO_WITH_WIFI_SETUP_UI
  chrome_boot_tick(now);
#endif
  runtime_voice_tick(now);
  mosaico_private_scheduler_tick(now);
  chrome_status_refresh(now);
#if MOSAICO_WITH_ONBOARDING_UI
  chrome_guide_tick(now);
#endif
#if MOSAICO_WITH_CLAW_WEB
  runtime_pairing_tick(now);
#endif
  runtime_keys_tick(now);
  runtime_gesture_tick(now);
  /* The wake guard ends at its deadline. Clear it there: a deadline left in
   * place reads as pending again 2^31 ms later and would pause every system
   * gesture for another 24.9 days. */
  if (mosaico_deadline_reached(now, R.st.suspend_until_ms)) R.st.suspend_until_ms = 0;
  /* Factory-reset hold: the fill grows to the button width over the 3 s hold,
   * the panel stays open, and a full hold resets. A heartbeat older than
   * 200 ms (no PRESSING) means the finger really left, which tolerates the
   * capacitive panel's brief PRESS_LOST. Ages are measured with
   * mosaico_elapsed_ms() so a stamp taken later in this pump reads as fresh,
   * never as a 49-day-old heartbeat or a completed hold. */
  if (R.reset_press_ms) {
    const uint32_t held = mosaico_elapsed_ms(now, R.reset_press_ms);
    if (mosaico_elapsed_ms(now, R.reset_beat_ms) > 200) {    /* The finger left. */
      reset_progress_cancel(held);
    } else {
      if (!R.reset_holding) {
        R.reset_holding = true;
      }
      mosaico_ui_panel_reset_fill(held);
      R.panel_touch_ms = now;                        /* Keep the panel open while held. */
      if (held >= MOSAICO_SPEC_RESET_HOLD_MS) reset_progress_commit();
    }
  }
  /* Idle screen-off (spec.power.idleSleepMs): outside off, boot, a voice turn
   * and the panel, inactivity past the timeout turns the screen off. On
   * external power the screen never sleeps by default
   * (spec.power.chargingNeverSleep); IDLE_SLEEP_ALWAYS drops that rule and
   * idle_sleep_minutes shortens the timeout for USB-powered desk products.
   * A timeout the user selected applies on battery and USB power alike.
   * The guard asks voice_turn_in_flight(), not st.ptt: ptt covers only the
   * capture window, which closes as soon as the server moves to PROCESSING
   * while the assistant still speaks for many seconds (measured on the
   * device: the screen went dark 200 ms after TTS started). */
  if (product_idle_sleep_enabled() &&
      (!s_runtime.external_power || product_idle_sleep_ignores_external_power()) &&
      !R.st.off && !R.st.boot_stage && !voice_turn_in_flight() &&
      !R.st.panel_open && R.last_activity_ms &&
      mosaico_elapsed_ms(now, R.last_activity_ms) > product_idle_sleep_ms()) {
    runtime_set_off_reason(true, MOSAICO_OFF_REASON_IDLE);
  }
  /* Once the off fade ends, stop the panel emitting (GSP keeps running, so
   * the wake path is unaffected). */
  if (s_runtime.display_blank_ms && mosaico_deadline_reached(now, s_runtime.display_blank_ms)) {
    s_runtime.display_blank_ms = 0;
    if (R.st.off) mosaico_hw_set_display_off(true);
  }
  /* The wake-guard pill fades out at its deadline (runtime_lock_pill_show). */
  if (mosaico_deadline_reached(now, R.lock_hide_ms)) {
    mosaico_ui_pill_hide();
    R.lock_hide_ms = 0;
  }
  /* The control center has no inactivity auto-dismiss. */
  if (mosaico_deadline_reached(now, R.panel_motion_settle_ms))
    chrome_panel_motion_finish_now(now);
  /* The sheet's own timers: its opacity after a drag, the handle hint's
   * resume on the open main page, and the closed sheet's cache refresh. */
  mosaico_ui_panel_tick(now,
      R.st.panel_open && !R.st.off &&
      !chrome_panel_is_detail() && !runtime_gesture_active(),
      !R.st.panel_open);
  /* The stage's page transitions advance on their phase and settle
   * deadlines. */
  mosaico_ui_stage_tick(now);
  /* HUD, toast and dots hide at their deadlines (shown only while useful). */
  if (mosaico_deadline_reached(now, R.hud_hide_ms)) { mosaico_ui_hud_hide(); R.hud_hide_ms = 0; }
  if (mosaico_deadline_reached(now, R.toast_hide_ms)) { mosaico_ui_toast_hide(); R.toast_hide_ms = 0; }
  if (mosaico_deadline_reached(now, R.dots_hide_ms)) {
    mosaico_ui_dots_hide();
    R.dots_hide_ms = 0;
  }
  if (R.homebar_hide_ms && !runtime_gesture_active() &&
      mosaico_deadline_reached(now, R.homebar_hide_ms)) {
    mosaico_ui_homebar_hide();
    R.homebar_hide_ms = 0;
  }
  /* A stationary pressed finger remains an active gesture. Release/cancel is
   * the only commit point; treating silence as release caused frozen frames. */
  /* Coalesced NVS write. */
  if (mosaico_write_coalescer_take(&s_runtime.persist, now)) mosaico_hw_persist(&R.st);
  /* Product frames never catch up in a loop and run only when the content is
   * actually visible. This bounds work after boot, panel and sleep pauses. */
  product_content_scheduler(now);
}

/* ─────────────────── Controlled operations / queries ──────────────────── */
const mosaico_state_t *mosaico_rt_state(void) { return &R.st; }
uint32_t mosaico_rt_now_ms(void) { return runtime_now(); }

bool mosaico_rt_swipe_render_active(void) {
  return runtime_gesture_swipe_active() ||
         R.panel_motion_settle_ms || mosaico_ui_stage_busy();
}


void mosaico_rt_touch_panel(void) {
  R.panel_touch_ms = runtime_now();
}

void mosaico_rt_toast(const char *t) { chrome_toast_show(t, runtime_now()); }

/* What the drawing reports back: GSP's scene calls and settled animations,
 * translated by the GSP implementation of the seam. */
void runtime_ui_event(mosaico_ui_event_t event, int32_t arg) {
  switch (event) {
    case MOSAICO_UI_EV_BOOT_HIDDEN:
      R.boot_covering = false;
      break;
    case MOSAICO_UI_EV_LANG_SELECT:
      runtime_language_event(arg);
      break;
    case MOSAICO_UI_EV_VOICE_END: case MOSAICO_UI_EV_VOICE_EXPAND_TOGGLE:
    case MOSAICO_UI_EV_ACTIVATION_LATER:
      runtime_voice_event(event);
      break;
    case MOSAICO_UI_EV_PAIRING_CANCEL:
#if MOSAICO_WITH_CLAW_WEB
      runtime_pairing_event(event);
#endif
      break;
    case MOSAICO_UI_EV_PROV_PRIMARY: case MOSAICO_UI_EV_PROV_RETRY:
    case MOSAICO_UI_EV_PROV_NET: case MOSAICO_UI_EV_PROV_RESCAN:
    case MOSAICO_UI_EV_PROV_NET_PHONE:
    case MOSAICO_UI_EV_PROV_KEY_BACK: case MOSAICO_UI_EV_PROV_KEY_OK:
    case MOSAICO_UI_EV_PROV_KEY_TAP:
#if MOSAICO_WITH_WIFI_SETUP_UI
      runtime_boot_event(event, arg);
#endif
      break;
    case MOSAICO_UI_EV_GUIDE_NEXT: case MOSAICO_UI_EV_GUIDE_SKIP:
#if MOSAICO_WITH_ONBOARDING_UI
      runtime_guide_event(event);
#endif
      break;
    case MOSAICO_UI_EV_PANEL_ROUTE: case MOSAICO_UI_EV_PANEL_CLOSE:
    case MOSAICO_UI_EV_PANEL_BACK: case MOSAICO_UI_EV_PANEL_SOUND_TOGGLE:
    case MOSAICO_UI_EV_PANEL_HAPTIC_TOGGLE: case MOSAICO_UI_EV_PANEL_LANGUAGE:
    case MOSAICO_UI_EV_PANEL_SLEEP_NOW: case MOSAICO_UI_EV_PANEL_STYLE:
    case MOSAICO_UI_EV_PANEL_SLIDER: case MOSAICO_UI_EV_PANEL_WIFI_SETUP:
    case MOSAICO_UI_EV_PANEL_WIFI_PASSWORD: case MOSAICO_UI_EV_PANEL_HELP:
    case MOSAICO_UI_EV_PANEL_AI_CONNECT: case MOSAICO_UI_EV_RESET_PRESS:
    case MOSAICO_UI_EV_RESET_HOLDING: case MOSAICO_UI_EV_RESET_RELEASE:
    case MOSAICO_UI_EV_RESET_CANCEL: case MOSAICO_UI_EV_PANEL_SETTLED:
      runtime_panel_event(event, arg);
      break;
    case MOSAICO_UI_EV_NAV_MODE_COMMITTED: case MOSAICO_UI_EV_NAV_MODE_REBOUNDED:
    case MOSAICO_UI_EV_NAV_PANEL_RELEASED:
      runtime_gesture_native_outcome(event, arg, runtime_now());
      break;
    default:
      break;
  }
}

/* A wake from off guards the edges for MOSAICO_SPEC_WAKE_SUSPEND_MS and says
 * so. Like a toast, the pill is raised over the chrome built after it. */
void runtime_lock_pill_show(uint32_t now) {
  R.lock_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_WAKE_SUSPEND_MS);
  mosaico_ui_pill_show();
}

/* Apply committed navigation, invalidate the affected snapshot and emit one
 * navigation event. Home restores both mode 0 and its default style. */
static void navigate_apply(uint8_t previous_mode, uint8_t previous_style,
                           bool style_changed, uint32_t now) {
  const bool mode_changed = previous_mode != R.st.mode;
  mosaico_ctx_t c = ctx_now();
  if (R.ad->content_update) {
    R.ad->content_update(&c);
  }
  if (mode_changed) {
    product_emit_navigation(MOSAICO_PRODUCT_EVENT_MODE, previous_mode,
                            previous_style, now);
  } else if (style_changed) {
    product_emit_navigation(MOSAICO_PRODUCT_EVENT_STYLE, previous_mode,
                            previous_style, now);
  }
}

void mosaico_rt_go_home(void) {
  const uint32_t now = runtime_now();
  (void)mosaico_rt_voice_cancel_for_interaction();
  /* Settle first: an in-flight transition commits its own navigation (and
   * event) here, so the previous page reported below is the one on screen. */
  gesture_cancel_and_settle(now, false);
  const uint8_t previous_mode = R.st.mode;
  const uint8_t previous_style = R.st.style[previous_mode];
  const uint8_t home_style = runtime_home_style();
  const bool style_changed = R.st.style[0] != home_style;
  chrome_panel_home();
  R.st.mode = 0; R.st.style[0] = home_style; chrome_panel_set(false, now);
  if (R.st.off) mosaico_rt_set_off(false);
  navigate_apply(previous_mode, previous_style, style_changed, now);
  /* The saved state includes the mode; boot restores it. */
  if (style_changed || previous_mode != R.st.mode) persist_later(now);
  /* Navigation is silent: no haptic on Home by gesture, key or program. */
  /* Reuse the app-name and position cue without covering app content. */
  if (previous_mode != R.st.mode && !product_nav_toast_hidden())
    chrome_mode_hint(R.st.mode, now);
}

/* Screen off is a 150 ms fade of the black overlay (spec.power.dim); waking
 * fades it out in 120 ms. The reason is recorded before the POWER event, so
 * a product reading mosaico_rt_state()->off_reason from on_event sees it. */
void runtime_set_off_reason(bool off, mosaico_off_reason_t reason) {
  if (R.st.off == off) return;
  const uint32_t now = runtime_now();
  R.st.off = off;
  R.st.off_reason = off ? (uint8_t)reason : (uint8_t)MOSAICO_OFF_REASON_NONE;
  mosaico_ui_power_set_off(off);
  if (off) {
    /* Blank the panel only once the overlay has finished fading to black, so
     * the transition stays visible instead of cutting out mid-fade; while
     * charging, once the charging screen has been seen. */
    s_runtime.display_blank_ms = mosaico_deadline_after(
        now, s_runtime.charging ? CHARGING_SCREEN_MS : OFF_FADE_MS);
  } else {
    s_runtime.display_blank_ms = 0;
    mosaico_hw_set_display_off(false);
    if (!R.st.boot_stage) chrome_homebar_show(now);
  }
  mosaico_product_power_payload_t payload = {
    .off = off ? 1u : 0u,
    .external_power = s_runtime.external_power ? 1u : 0u,
  };
  product_emit(MOSAICO_PRODUCT_EVENT_POWER, &payload, sizeof(payload), now);
}

void mosaico_rt_set_off(bool off) {
  runtime_set_off_reason(off, MOSAICO_OFF_REASON_SYSTEM);
}

bool runtime_external_power_present(void) {
  return s_runtime.external_power;
}

void mosaico_rt_set_external_power(bool present) {
  /* The first report tells the initial state, even an unchanged "no power"
   * after a battery boot; the plug-in after it is then a real event. */
  const bool was_known = s_runtime.external_power_known;
  s_runtime.external_power_known = true;
  if (s_runtime.external_power == present) return;
  s_runtime.external_power = present;
  if (present) {
    /* Only a real plug-in event is worth announcing. The first report is
     * the board discovering the initial state, which on a USB-powered desk
     * product is "already charging" on every single boot — chiming and
     * buzzing through the brand screen every time it is switched on. */
    if (was_known && !R.st.boot_stage) {
      chrome_cue(MOSAICO_UI_CUE_CONFIRM);
      chrome_haptic(MOSAICO_HAPTIC_CLICK);   /* charger-connected chime */
    }
    R.last_activity_ms = runtime_now();
    if (R.st.off) {
      mosaico_rt_set_off(false);
      return;
    }
  }
  mosaico_product_power_payload_t payload = {
    .off = R.st.off ? 1u : 0u,
    .external_power = present ? 1u : 0u,
  };
  product_emit(MOSAICO_PRODUCT_EVENT_POWER, &payload, sizeof(payload),
               runtime_now());
}

void mosaico_rt_set_charging(bool charging, int percent) {
  if (percent < 0) percent = -1;
  if (percent > 100) percent = 100;
  const bool stopped = s_runtime.charging && !charging;
  s_runtime.charging = charging;
  mosaico_ui_power_set_charging(charging, percent);
  /* Unplugged while the charging screen is lit: the black overlay replaces
   * it, and the panel goes dark after that fade instead. */
  if (stopped && R.st.off && s_runtime.display_blank_ms)
    s_runtime.display_blank_ms = mosaico_deadline_after(runtime_now(), OFF_FADE_MS);
}

bool mosaico_rt_navigate(uint8_t mode, uint8_t style) {
  if (!R.ad || mode >= R.ad->mode_count ||
      style >= R.ad->modes[mode].styles) {
    return false;
  }
  const uint32_t now = runtime_now();
  /* Settle first: an in-flight transition commits its own navigation (and
   * event) here, and the change reported below starts from that page. */
  gesture_cancel_and_settle(now, false);
  const uint8_t previous_mode = R.st.mode;
  const uint8_t previous_style = R.st.style[previous_mode];
  const bool changed = mode != previous_mode || style != previous_style;
  if (changed) (void)mosaico_rt_voice_cancel_for_interaction();
  R.st.mode = mode;
  R.st.style[mode] = style;
  navigate_apply(previous_mode, previous_style, previous_style != style, now);
  if (changed) persist_later(now);
  return true;
}

bool mosaico_rt_set_home_style(uint8_t style) {
  if (!R.ad || R.ad->mode_count == 0 || style >= R.ad->modes[0].styles) {
    return false;
  }
  const uint32_t now = runtime_now();
  const bool home_visible = R.st.mode == 0;
  if (home_visible) gesture_cancel_and_settle(now, false);
  const uint8_t previous_style = R.st.style[0];
  if (previous_style == style) return true;
  R.st.style[0] = style;
  if (home_visible) navigate_apply(0, previous_style, true, now);
  persist_later(now);
  return true;
}

static void chrome_theme_apply(void) {
  chrome_sound_btn_refresh();
  /* The toast, the pills and the activation page, then the boot overlay's
   * spinner and retry, then its remembered-skip control. */
  mosaico_ui_apply_theme(runtime_accent());
#if MOSAICO_WITH_WIFI_SETUP_UI
  mosaico_ui_boot_theme(runtime_accent());
#endif
}

bool mosaico_rt_set_theme(uint8_t theme) {
  if (!R.ad || theme >= R.ad->theme_count) return false;
  if (R.theme == theme) return true;
  uint8_t previous = R.theme;
  R.theme = theme;
  chrome_theme_apply();
  chrome_apply_lang();
  product_emit_value(MOSAICO_PRODUCT_EVENT_THEME, previous, theme,
                     runtime_now());
  return true;
}

static void setting_feedback(bool volume) {
  if (!R.ad || !R.hud_ready || R.st.off || R.st.boot_stage) return;
  chrome_panel_refresh();
  if (runtime_product_modal()) return;
  /* The settings slider already supplies a live value; keep it unobscured. */
  if (chrome_panel_adjustment_visible(volume)) return;
  const uint32_t now = runtime_now();
  chrome_hud_show(volume, now);
  R.hud_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HUD_COMMAND_HOLD_MS);
}

bool mosaico_rt_set_brightness(uint8_t pct) {
  if (pct < MOSAICO_SPEC_BRI_MIN || pct > MOSAICO_SPEC_BRI_MAX) return false;
  if (R.st.bri == pct) {
    /* Logical idempotence must not freeze a prior failed hardware write. */
    mosaico_hw_set_backlight(pct);
    setting_feedback(false);
    return true;
  }
  uint8_t previous = R.st.bri;
  R.st.bri = pct;
  mosaico_hw_set_backlight(pct);
  persist_later(runtime_now());
  product_emit_value(MOSAICO_PRODUCT_EVENT_BRIGHTNESS, previous, pct,
                     runtime_now());
  setting_feedback(false);
  return true;
}

uint8_t runtime_effective_volume(void) {
  return R.st.speaker_muted ? 0u : R.st.vol;
}

bool mosaico_rt_set_volume(uint8_t pct) {
  if (pct > MOSAICO_SPEC_VOL_MAX) return false;
  const uint8_t previous = runtime_effective_volume();
  if (previous == pct) {
    /* Re-publish to the async audio mailbox without duplicating state events. */
    mosaico_hw_set_volume(pct);
    setting_feedback(true);
    return true;
  }
  if (pct == 0u) {
    R.st.speaker_muted = true;
  } else {
    R.st.vol = pct;
    R.st.speaker_muted = false;
  }
  mosaico_hw_set_volume(pct);
  persist_later(runtime_now());
  product_emit_value(MOSAICO_PRODUCT_EVENT_VOLUME, previous, pct,
                     runtime_now());
  setting_feedback(true);
  return true;
}

bool mosaico_rt_set_speaker_muted(bool muted) {
  if (R.st.speaker_muted == muted) {
    mosaico_hw_set_volume(runtime_effective_volume());
    setting_feedback(true);
    return true;
  }
  const uint8_t previous = runtime_effective_volume();
  R.st.speaker_muted = muted;
  const uint8_t current = runtime_effective_volume();
  mosaico_hw_set_volume(current);
  persist_later(runtime_now());
  product_emit_value(MOSAICO_PRODUCT_EVENT_VOLUME, previous, current,
                     runtime_now());
  setting_feedback(true);
  return true;
}

bool mosaico_rt_set_idle_sleep_minutes(uint8_t minutes) {
  if (!product_idle_sleep_user_configurable()) return false;
  if (minutes != 0u && minutes != 1u && minutes != 2u && minutes != 5u &&
      minutes != 10u && minutes != 15u && minutes != 30u && minutes != 255u) {
    return false;
  }
  if (R.st.idle_sleep_minutes == minutes) return true;
  R.st.idle_sleep_minutes = minutes;
  const uint32_t now = runtime_now();
  R.last_activity_ms = now;
  persist_later(now);
  chrome_panel_refresh();
  return true;
}

bool mosaico_rt_set_idle_sleep_option(mosaico_idle_sleep_option_t option) {
  if ((unsigned)option >= (unsigned)MOSAICO_IDLE_SLEEP_OPTION_COUNT ||
      !product_idle_sleep_user_configurable()) {
    return false;
  }
  static const uint8_t minutes[MOSAICO_IDLE_SLEEP_OPTION_COUNT] = {
    255u, 1u, 5u, 10u, 15u, 30u,
  };
  return mosaico_rt_set_idle_sleep_minutes(minutes[option]);
}

bool mosaico_rt_external_power(bool *external) {
  if (!external || !s_runtime.external_power_known) return false;
  *external = s_runtime.external_power;
  return true;
}

void mosaico_rt_set_language(bool lang_en) {
  ch_language_select(lang_en);
}

void mosaico_rt_factory_reset(void) {
  mosaico_hw_factory_reset();
}

void mosaico_rt_set_ui_sounds(bool on) {
  if (R.st.sounds == on) return;
  R.st.sounds = on;
  persist_later(runtime_now());
  chrome_sound_btn_refresh();
  /* Audible confirmation only when cues just became available. */
  if (on) chrome_cue(MOSAICO_UI_CUE_TAP);
}

bool mosaico_rt_set_haptic_feedback(bool enabled) {
  if (R.st.haptic_feedback == enabled) {
    if (!enabled) mosaico_hw_haptic_stop();
    return true;
  }
  R.st.haptic_feedback = enabled;
  if (!enabled) mosaico_hw_haptic_stop();
  persist_later(runtime_now());
  return true;
}

void mosaico_rt_ui_cue(mosaico_ui_cue_t cue) {
  if ((unsigned)cue >= (unsigned)MOSAICO_UI_CUE_COUNT) return;
  chrome_cue(cue);
}

void mosaico_rt_haptic(mosaico_haptic_t pattern) {
  if ((unsigned)pattern >= (unsigned)MOSAICO_HAPTIC_COUNT) return;
  chrome_haptic(pattern);
}

void runtime_core_init(uint32_t now) {
  memset(&R, 0, sizeof R);
  memset(&s_runtime, 0, sizeof s_runtime);
  s_runtime.mono_last = now;
}

uint32_t runtime_clock_now(void) { return s_runtime.mono_last; }
