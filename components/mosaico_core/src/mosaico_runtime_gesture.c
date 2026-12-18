/* Owns: the pointer cycle, gesture classification and navigation dispatch.
 * Tested by: runtime_gesture_interaction (includes it),
 * board_source_contracts, device_preferences, ui_seam_boundary; the parity
 * lock and tools/gsp_runtime_run.py run it. */
#include "mosaico_runtime_internal.h"
#include "mosaico_interaction.h"

typedef enum { G_NONE=0, G_PENDING, G_BRI, G_VOL, G_HOME, G_CONTENT, G_DEAD,
               /* A page swipe or a control-centre pull that GSP's page flow or
                * drawer owns; C watches it and applies GSP's outcome. */
               G_NATIVE_MODE, G_NATIVE_PANEL,
             } gest_t;

/* A released native stroke waits this long for GSP's outcome (the UI seam
 * reports a settled page flow or drawer, MOSAICO_UI_EV_NAV_*); without one it
 * rebounded. GSP settles within 220 ms of the release. */
#define NATIVE_OUTCOME_MS 450u

static struct {
  gest_t g;
  int16_t x0;
  int16_t y0;
  int16_t lx;
  int16_t ly;
  int16_t sample_x, sample_y;
  int16_t edge_raw;
  mosaico_interaction_detent_t edge_detent;
  bool endpoint_cued;
  bool pointer_down;
  /* The current contact's press reached the system gesture path. */
  bool system_contact;
  bool suppress_product_touch;
  uint8_t dispatch_depth;
  uint32_t sus_toast_ms;
  /* The last released native stroke, until GSP reports its outcome. */
  gest_t native;
  int16_t native_x0, native_y0, native_x1, native_y1;
  uint32_t native_deadline;
} s_gesture;


static char zone_of(int16_t x, int16_t y) {
  return mosaico_interaction_zone(x, y);
}

void gesture_cancel_and_settle(uint32_t now, bool animate_content) {
  gest_t interrupted = s_gesture.g;
  (void)animate_content;
  if (interrupted == G_BRI || interrupted == G_VOL) {
    R.hud_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HUD_FADE_MS);
    persist_later(now);
  }
  s_gesture.endpoint_cued = false;
  s_gesture.edge_raw = 0;
  /* A settle from outside this touch's dispatch (the lock key's delayed
   * click, a product event, a modal opening) ends the gesture under a finger
   * that is still down. Keep the rest of that contact dead: reading its next
   * sample as a fresh press would start a gesture, or deliver a tap, that the
   * user never began. */
  s_gesture.g = s_gesture.pointer_down && s_gesture.dispatch_depth == 0 ? G_DEAD : G_NONE;
  runtime_voice_navigation_preview(false);
}

/* A full-screen system overlay: the activation card, the guide or the
 * pairing card. */
static bool system_overlay_covers(void) {
  return runtime_voice_activation_visible() || chrome_guide_visible() ||
         runtime_pairing_visible();
}

/* A voice event raised a full-screen overlay over a contact the system
 * already owns. End its gesture as a cancel, so the HUD, the parked snapshot
 * and the navigation preview are released instead of left behind, tell the
 * product what became of it, and leave the rest of the contact dead. */
static void gesture_abandon(uint32_t now) {
  const gest_t interrupted = s_gesture.g;
  gesture_cancel_and_settle(now, false);
  s_gesture.g = G_DEAD;
  if (interrupted == G_HOME) {
    R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
    (void)product_gesture_notify(s_gesture.x0, s_gesture.y0, s_gesture.lx, s_gesture.ly,
        MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  } else if (interrupted == G_BRI || interrupted == G_VOL) {
    (void)product_gesture_notify(s_gesture.x0, s_gesture.y0, s_gesture.lx, s_gesture.ly,
        MOSAICO_PRODUCT_GESTURE_OUTCOME_ADJUSTED);
  }
}

/* Axis lock -> zone decision -> threshold confirmation. */
static void touch_dispatch(int16_t x, int16_t y, bool pressed, uint32_t now) {
  now = clock_guard(now);
  /* Hardware and simulator input are expected in screen coordinates. Clamp a
   * malformed producer before distance arithmetic or zone classification. */
  x = x < 0 ? 0 : x >= MOSAICO_SPEC_SCREEN_D ? MOSAICO_SPEC_SCREEN_D - 1 : x;
  y = y < 0 ? 0 : y >= MOSAICO_SPEC_SCREEN_D ? MOSAICO_SPEC_SCREEN_D - 1 : y;
  s_gesture.sample_x = x;
  s_gesture.sample_y = y;
  const bool new_pointer = pressed && !s_gesture.pointer_down;
  s_gesture.pointer_down = pressed;
  /* A contact belongs to whoever took its press. Overlays claim only a new
   * press: one raised mid-contact (a voice event can show the guide or the
   * activation card between two samples) must not take over a finger the
   * system is already tracking. */
  const bool system_owned = s_gesture.system_contact && !new_pointer;
  if (!pressed) s_gesture.system_contact = false;
  /* Waking comes first. The screen can sleep under the guide, the activation
   * card or a reply card, and the waking touch must reach the wake path below
   * instead of a surface the user cannot see (spec power.offFirstTap). */
  const bool waking = new_pointer && R.st.off;
  if (waking) s_gesture.system_contact = true;
  if (new_pointer) {
    runtime_keys_cancel_pending_click();
    /* A conversation owns its exposed app backdrop too. System navigation
     * may preview there, but a small tap must not activate the covered app. */
    s_gesture.suppress_product_touch = !runtime_product_owns_voice_ui() &&
        (runtime_voice_overlay_visible() || voice_turn_in_flight());
  }
  if (!system_owned && !waking) {
    if (runtime_voice_activation_touch(x, y, pressed)) {
      R.last_activity_ms = now;
      s_gesture.g = G_NONE;
      return;
    }
    if (chrome_guide_touch(x, y, pressed, now)) {
      R.last_activity_ms = now;
      s_gesture.g = pressed ? G_DEAD : G_NONE;
      return;
    }
    if (runtime_voice_controls_touch(x, y, pressed)) {
      R.last_activity_ms = now;
      s_gesture.g = pressed ? G_DEAD : G_NONE;
      return;
    }
    if (new_pointer) s_gesture.system_contact = true;
  } else if (s_gesture.g != G_NONE && s_gesture.g != G_DEAD &&
             system_overlay_covers()) {
    gesture_abandon(now);
    if (pressed) {
      R.last_activity_ms = now;
      s_gesture.lx = x; s_gesture.ly = y;
      return;
    }
  }
  if (!s_gesture.suppress_product_touch &&
      ((pressed && s_gesture.g == G_NONE) || (!pressed && s_gesture.g != G_NONE))) {
    product_emit_activity(MOSAICO_PRODUCT_ACTIVITY_TOUCH, x, y, pressed, now);
  }
  R.last_activity_ms = now;   /* Any activity restarts the idle timer. */
  if (pressed && s_gesture.g == G_NONE && runtime_voice_touch_capturing()) {
    /* A product hold-to-talk press is committed by the copied activity edge
     * above. Capture the pointer before axis classification so small finger
     * drift cannot steal the release into page/style/volume handling. */
    gesture_cancel_and_settle(now, false);
    s_gesture.x0 = s_gesture.lx = x;
    s_gesture.y0 = s_gesture.ly = y;
    s_gesture.edge_raw = 0;
    s_gesture.g = G_DEAD;
    return;
  }
  if (pressed && s_gesture.g == G_NONE) {                    /* down */
    /* A new touch interrupts a rebound and starts from a settled page. */
    gesture_cancel_and_settle(now, false);
    s_gesture.lx = x; s_gesture.ly = y;   /* Refresh the sample before any early return. */
    if (R.panel_motion_settle_ms) {
      if (mosaico_deadline_reached(now, R.panel_motion_settle_ms))
        chrome_panel_motion_finish_now(now);
      else {
        s_gesture.g = G_DEAD;
        return;
      }
    }
    if (R.st.boot_stage) { s_gesture.g = G_DEAD; return; }   /* Boot/provisioning is modal: no screen gestures. */
    if (R.st.off) {                                  /* Wake and guard the edges for 1 s; the waking touch is swallowed. */
      mosaico_rt_set_off(false);
      R.st.suspend_until_ms = mosaico_deadline_after(now, MOSAICO_SPEC_WAKE_SUSPEND_MS);
      R.last_activity_ms = now;
      chrome_haptic(MOSAICO_HAPTIC_TICK);
      runtime_lock_pill_show(now);
      progressive_hint(now);                         /* Progressive hints on the first three wakes. */
      s_gesture.g = G_DEAD; return;
    }
    if (y >= MOSAICO_SPEC_HOME_ORIGIN_Y && !runtime_product_modal()) chrome_homebar_show(now);
    /* GSP owns panel buttons, slider drags and native list inertia. Only a
     * pointer originating on the Home strip is reserved for system Home. */
    if (R.st.panel_open && y < MOSAICO_SPEC_HOME_ORIGIN_Y) {
      s_gesture.g = G_DEAD;
      R.panel_touch_ms = now;
      return;
    }
    s_gesture.g = G_PENDING; s_gesture.x0 = s_gesture.lx = x; s_gesture.y0 = s_gesture.ly = y;
    s_gesture.edge_raw = 0;
    return;
  }
  if (!pressed) {                                    /* Up: settle the gesture. */
    s_gesture.lx = x;
    s_gesture.ly = y;
    gest_t g = s_gesture.g; s_gesture.g = G_NONE;
    bool suppress_product_touch = s_gesture.suppress_product_touch;
    s_gesture.suppress_product_touch = false;
    if (g == G_PENDING) {                            /* A tap anywhere goes to the content layer. */
      if (s_gesture.y0 >= MOSAICO_SPEC_HOME_ORIGIN_Y)
        R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
      /* A short touch on the voice backdrop is neither End nor an app tap. */
      if (suppress_product_touch || R.st.panel_open ||
          zone_of(s_gesture.x0, s_gesture.y0) == 'B') return;
      mosaico_ctx_t c = ctx_now();
      bool ptt_before = R.st.ptt;
      bool consumed = runtime_product_tap(&c, x, y);
      if (!consumed && R.ad->on_center_tap) R.ad->on_center_tap(&c);
      /* Tick only a tap that reached a handler. A tap that opened or closed a
       * microphone turn already produced its voice cue. */
      if (consumed && R.st.ptt == ptt_before)
        chrome_tap_feedback();
      return;
    }
    if (g == G_HOME) {
      int dy = s_gesture.ly - s_gesture.y0;
      const bool committed = mosaico_interaction_confirm(MOSAICO_DRAG_HOME,
                                                         s_gesture.lx - s_gesture.x0, dy);
      if (committed) {
        (void)mosaico_rt_voice_cancel_for_interaction();
        runtime_voice_navigation_preview(false);
        chrome_haptic(MOSAICO_HAPTIC_TICK);
        if (R.st.panel_open) mosaico_rt_go_home();
        else mosaico_ui_stage_home_commit(now);
      } else {
        runtime_voice_navigation_preview(false);
      }
      (void)product_gesture_notify(s_gesture.x0, s_gesture.y0, s_gesture.lx, s_gesture.ly,
          committed ? MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED
                    : MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
      R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
    } else if (g == G_BRI || g == G_VOL) {
      R.hud_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HUD_FADE_MS);      /* Fade after release. */
      persist_later(now);
      (void)product_gesture_notify(s_gesture.x0, s_gesture.y0, s_gesture.lx, s_gesture.ly,
          MOSAICO_PRODUCT_GESTURE_OUTCOME_ADJUSTED);
    } else if (g == G_CONTENT) {
      (void)product_gesture_notify(s_gesture.x0, s_gesture.y0, s_gesture.lx, s_gesture.ly,
          MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT);
    }
    if (g == G_NATIVE_MODE || g == G_NATIVE_PANEL) {
      /* GSP settles the stroke itself; its outcome arrives through
       * runtime_ui_event() (runtime_gesture_native_outcome()). */
      s_gesture.native = g;
      s_gesture.native_x0 = s_gesture.x0;
      s_gesture.native_y0 = s_gesture.y0;
      s_gesture.native_x1 = s_gesture.lx;
      s_gesture.native_y1 = s_gesture.ly;
      s_gesture.native_deadline = mosaico_deadline_after(now, NATIVE_OUTCOME_MS);
      R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
    }
    return;
  }
  /* move */
  if (s_gesture.g == G_DEAD || s_gesture.g == G_CONTENT || s_gesture.g == G_NONE) {
    s_gesture.lx = x; s_gesture.ly = y; return;
  }
  int dx = x - s_gesture.x0, dy = y - s_gesture.y0;
  if (s_gesture.g == G_PENDING) {
    if (!mosaico_interaction_axis_ready(s_gesture.x0, s_gesture.y0, dx, dy)) { s_gesture.lx = x; s_gesture.ly = y; return; }
    /* GSP owns the page swipe (its page flow) and the control-centre pull
     * (its drawer): C only watches them. The wake guard cannot veto GSP's
     * own gestures, so they are not refused with the guard's toast. */
    static const gest_t kinds[] = {G_PENDING, G_CONTENT, G_NATIVE_MODE, G_HOME,
                                   G_NATIVE_PANEL, G_BRI, G_VOL, G_DEAD};
    gest_t dec = kinds[mosaico_interaction_classify(s_gesture.x0, s_gesture.y0,
        dx, dy, runtime_product_modal(), R.st.panel_open)];
    if (runtime_product_modal() && !R.st.panel_open &&
        (dec == G_HOME || dec == G_NATIVE_PANEL)) {
      dec = G_CONTENT;
    }
    if (dec != G_CONTENT && dec != G_DEAD &&
        dec != G_NATIVE_MODE && dec != G_NATIVE_PANEL &&
        mosaico_deadline_pending(now, R.st.suspend_until_ms)) {
      dec = G_DEAD;                                            /* Wake guard window. */
      if (now - s_gesture.sus_toast_ms > MOSAICO_SPEC_SUS_TOAST_COOLDOWN_MS) {   /* 2 s toast cooldown. */
        s_gesture.sus_toast_ms = now;
        chrome_toast_show(R.lang_en ? "System gestures paused" : "系统手势挂起中 · 已忽略", now);
      }
    }
    s_gesture.g = dec;
    /* Build gesture hints only on the classification edge. */
    if (dec == G_HOME) {
      chrome_homebar_show(now);
    } else if (dec == G_NATIVE_MODE) {
      chrome_dots_show(now);
      chrome_homebar_show(now);
    } else if (dec == G_NATIVE_PANEL) {
      chrome_panel_drag_begin();
      chrome_homebar_show(now);
    }
    if ((dec == G_NATIVE_MODE && R.ad->mode_count >= 2) || dec == G_NATIVE_PANEL ||
        dec == G_HOME) {
      runtime_voice_navigation_preview(true);
    }
    if (dec == G_BRI || dec == G_VOL) {
      int value = dec == G_BRI ? R.st.bri : runtime_effective_volume();
      s_gesture.edge_raw = (int16_t)(value * 100);
      mosaico_interaction_detent_init(&s_gesture.edge_detent, value);
      /* Apply travel accumulated during axis detection once, so a slowly
       * sampled drag adjusts by the same amount as one delivered at once. */
      s_gesture.ly = s_gesture.y0;
    }
  }
  /* Page, Home and panel drags give no haptic threshold cue: navigation is
   * silent, only accepted taps, keys and edge detents are tactile. */
  if (s_gesture.g == G_BRI || s_gesture.g == G_VOL) {
    int minimum = s_gesture.g == G_BRI ? MOSAICO_SPEC_BRI_MIN : MOSAICO_SPEC_VOL_MIN;
    s_gesture.edge_raw = (int16_t)mosaico_interaction_edge_raw(
        s_gesture.edge_raw, y - s_gesture.ly, minimum);
    bool crossed_band;
    uint8_t value = mosaico_interaction_detent(&s_gesture.edge_detent,
        (s_gesture.edge_raw + 50) / 100, minimum, false, &crossed_band);
    const bool endpoint = value == minimum || value == 100;
    if (endpoint ? mosaico_interaction_threshold(&s_gesture.endpoint_cued, true)
                 : crossed_band) chrome_haptic(MOSAICO_HAPTIC_TICK);
    /* Each change is reported like the settings API reports it, so a product
     * tracking brightness or volume also sees edge adjustments. */
    if (s_gesture.g == G_BRI) {
      const uint8_t previous = R.st.bri;
      if (value != previous) {
        R.st.bri = value;
        mosaico_hw_set_backlight(value);
        product_emit_value(MOSAICO_PRODUCT_EVENT_BRIGHTNESS, previous, value, now);
      }
    } else {
      const uint8_t previous = runtime_effective_volume();
      if (value != previous) {
        if (value == 0) {
          R.st.speaker_muted = true;
        } else {
          R.st.vol = value;
          R.st.speaker_muted = false;
        }
        mosaico_hw_set_volume(value);
        product_emit_value(MOSAICO_PRODUCT_EVENT_VOLUME, previous, value, now);
      }
    }
    /* Continuous pointer travel has no magnetic midpoint. The fill keeps
     * fractional progress while hardware writes remain integer and bounded. */
    chrome_hud_follow(s_gesture.g == G_VOL, s_gesture.edge_raw, now);
  } else if (s_gesture.g == G_HOME) {
    R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
  } else if (s_gesture.g == G_NATIVE_MODE) {
    R.dots_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HINT_FADEOUT_MS);
    R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
  } else if (s_gesture.g == G_NATIVE_PANEL) {
    R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
  }
  s_gesture.lx = x; s_gesture.ly = y;
}

/* A page swipe's release, as GSP's page flow reports it: commit towards dx's
 * side, or spring back. */
void runtime_nav_mode_released(bool committed, int dx, int16_t x0, int16_t y0,
                               int16_t x1, int16_t y1, uint32_t now) {
  if (committed) {
    /* Continue in the same direction. */
    (void)mosaico_rt_voice_cancel_for_interaction();
    runtime_voice_navigation_preview(false);
    chrome_mode_transition_start(dx, now);
    chrome_haptic(MOSAICO_HAPTIC_TICK);
  } else {
    runtime_voice_navigation_preview(false);
  }
  /* The product learns whether this release navigated or was declined:
   * a rebounded press that started on a product control is still that
   * control's press, and nothing else will ever deliver it. */
  (void)product_gesture_notify(x0, y0, x1, y1,
      committed ? MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED
                : MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
}

/* A control-centre pull's release, as GSP's drawer reports it: open, or
 * fall back. */
void runtime_nav_panel_released(bool open, int16_t x0, int16_t y0,
                                int16_t x1, int16_t y1, uint32_t now) {
  bool was_open = R.st.panel_open;
  /* A pull that still opened the sheet under a full-screen system overlay
   * (before its tick turned the pull off) closes it again: an open drawer
   * takes every tap, so the overlay's buttons would stop responding. */
  if (open && !was_open && system_overlay_covers()) {
    chrome_panel_set(false, now);
    return;
  }
  if (open && !was_open) (void)mosaico_rt_voice_cancel_for_interaction();
  runtime_voice_navigation_preview(false);
  chrome_panel_set(open, now);
  if (R.st.panel_open != was_open) chrome_haptic(MOSAICO_HAPTIC_TICK);
  (void)product_gesture_notify(x0, y0, x1, y1,
      R.st.panel_open != was_open ? MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED
                                  : MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
}

void mosaico_rt_touch(int16_t x, int16_t y, bool pressed, uint32_t now) {
  s_gesture.dispatch_depth++;
  touch_dispatch(x, y, pressed, now);
  s_gesture.dispatch_depth--;
}

/* GSP's outcome of a page swipe or a control-centre pull (the UI seam's
 * MOSAICO_UI_EV_NAV_* events): applied to the stroke C watched, or to the
 * last one when GSP moved on a contact C did not hand to it (a key
 * interrupted it, say), because the state follows what is on screen. */
void runtime_gesture_native_outcome(mosaico_ui_event_t event, int32_t arg, uint32_t now) {
  const gest_t expected = event == MOSAICO_UI_EV_NAV_PANEL_RELEASED ? G_NATIVE_PANEL : G_NATIVE_MODE;
  int16_t x0 = s_gesture.x0, y0 = s_gesture.y0, x1 = s_gesture.lx, y1 = s_gesture.ly;
  if (s_gesture.native == expected) {
    x0 = s_gesture.native_x0; y0 = s_gesture.native_y0;
    x1 = s_gesture.native_x1; y1 = s_gesture.native_y1;
    s_gesture.native = G_NONE;
    s_gesture.native_deadline = 0;
  }
  if (event == MOSAICO_UI_EV_NAV_PANEL_RELEASED) {
    runtime_nav_panel_released(arg != 0, x0, y0, x1, y1, now);
  } else if (event == MOSAICO_UI_EV_NAV_MODE_COMMITTED && arg != 0) {
    runtime_nav_mode_released(true, arg < 0 ? -1 : 1, x0, y0, x1, y1, now);
  } else if (event == MOSAICO_UI_EV_NAV_MODE_REBOUNDED) {
    runtime_nav_mode_released(false, x1 - x0, x0, y0, x1, y1, now);
  }
}

/* A native stroke GSP did not settle elsewhere within NATIVE_OUTCOME_MS
 * rebounded. */
static void native_outcome_expire(uint32_t now) {
  if (s_gesture.native == G_NONE || !mosaico_deadline_reached(now, s_gesture.native_deadline))
    return;
  const gest_t kind = s_gesture.native;
  s_gesture.native = G_NONE;
  s_gesture.native_deadline = 0;
  if (kind == G_NATIVE_MODE)
    runtime_nav_mode_released(false, s_gesture.native_x1 - s_gesture.native_x0,
                              s_gesture.native_x0, s_gesture.native_y0,
                              s_gesture.native_x1, s_gesture.native_y1, now);
  else
    runtime_nav_panel_released(R.st.panel_open, s_gesture.native_x0, s_gesture.native_y0,
                               s_gesture.native_x1, s_gesture.native_y1, now);
}

bool runtime_gesture_pointer_cycle(void) {
  return s_gesture.pointer_down || s_gesture.dispatch_depth != 0;
}

bool runtime_gesture_active(void) { return s_gesture.g != G_NONE; }

bool runtime_gesture_scene_input_allowed(void) {
  return s_gesture.native == G_NONE &&
      (s_gesture.g == G_NONE || s_gesture.g == G_PENDING || s_gesture.g == G_CONTENT);
}

/* A released native stroke whose outcome never came rebounded. */
void runtime_gesture_tick(uint32_t now) {
  native_outcome_expire(now);
}

bool runtime_gesture_content_swipe_active(void) {
  return s_gesture.g == G_NATIVE_MODE || s_gesture.g == G_HOME;
}

bool runtime_gesture_swipe_active(void) {
  return runtime_gesture_content_swipe_active() || s_gesture.g == G_NATIVE_PANEL;
}

void runtime_gesture_interrupt_for_key(uint32_t now) {
  const bool interrupted = runtime_gesture_active();
  gesture_cancel_and_settle(now, true);
  if (interrupted) s_gesture.g = G_DEAD;
}

/* Keep raw sampling separate from the gesture's origin/last point: overlays
 * and release arbitration may return before those navigation fields update. */
bool mosaico_rt_pointer_sample(int16_t *x, int16_t *y) {
  if (x) *x = s_gesture.sample_x;
  if (y) *y = s_gesture.sample_y;
  return s_gesture.pointer_down;
}
