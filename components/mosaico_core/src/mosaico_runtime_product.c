/* Owns: the product's callbacks and their lifetime, its policies and the
 * frame scheduler.
 * Tested by: board_source_contracts, ui_seam_boundary; the parity lock and
 * tools/gsp_runtime_run.py run it. */
#include "mosaico_runtime_internal.h"

static uint32_t product_frame_interval(void);
static bool product_system_covers(void);

static struct {
  mosaico_product_descriptor_t descriptor;
  bool started, modal, dirty, content_visible_last;
  /* The last pause covered the content, so resuming needs a fresh capture. */
  bool resume_capture;
  uint32_t frame_due_ms, last_frame_ms;
  /* The legacy adapter's data with its callbacks revoked, used after stop. */
  mosaico_content_adapter_t stopped_ui;
} s_product;

uint8_t product_default_style(uint8_t mode) {
  if (mode >= MOSAICO_SPEC_MAX_MODES ||
      s_product.descriptor.struct_size <
          MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_SIZE) {
    return 0;
  }
  return s_product.descriptor.navigation.default_style[mode];
}

bool product_owns_style_navigation(uint8_t mode) {
  if (mode >= MOSAICO_SPEC_MAX_MODES ||
      s_product.descriptor.struct_size <
          MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_SIZE) {
    return false;
  }
  return (s_product.descriptor.navigation.product_owned_style_mode_mask &
          (uint8_t)(1u << mode)) != 0u;
}

bool product_bounded_navigation(void) {
  return (s_product.descriptor.capabilities & MOSAICO_PRODUCT_CAP_BOUNDED_NAVIGATION) != 0;
}

void runtime_product_init(const mosaico_product_descriptor_t *product) {
  memset(&s_product, 0, sizeof s_product);
  const size_t size = product->struct_size < sizeof s_product.descriptor
      ? product->struct_size : sizeof s_product.descriptor;
  memcpy(&s_product.descriptor, product, size);
}

void runtime_product_start(uint32_t now) {
  s_product.last_frame_ms = now;
  s_product.frame_due_ms = mosaico_deadline_after(now, product_frame_interval());
  s_product.started = true;
  if (s_product.descriptor.ops && s_product.descriptor.ops->on_start)
    s_product.descriptor.ops->on_start(s_product.descriptor.context);
  mosaico_rt_refresh_voice_policy();
}

void runtime_product_stop(void) {
  if (!s_product.started) return;
  /* Revoke callbacks before on_stop: it may recursively request shutdown. */
  s_product.started = false;
  /* The legacy adapter's callbacks share the product's lifetime, and on_stop()
   * may release what they read. The UI keeps running after stop (factory
   * reset waits for voice shutdown with the pump live), so keep the adapter's
   * data (modes, themes) for the chrome but drop every callback first. */
  if (R.ad) {
    s_product.stopped_ui = *R.ad;
    s_product.stopped_ui.content_update = NULL;
    s_product.stopped_ui.on_center_tap = NULL;
    s_product.stopped_ui.on_sense = NULL;
    R.ad = &s_product.stopped_ui;
  }
  if (s_product.descriptor.ops && s_product.descriptor.ops->on_stop)
    s_product.descriptor.ops->on_stop(s_product.descriptor.context);
}

bool runtime_product_modal(void) { return s_product.modal; }

bool runtime_product_receives_events(void) {
  return s_product.started && s_product.descriptor.ops &&
      s_product.descriptor.ops->on_event;
}

bool runtime_product_owns_voice_ui(void) {
  return s_product.started && s_product.descriptor.policy.owns_voice_ui;
}

bool runtime_product_supports_voice(void) {
  return s_product.started &&
      (s_product.descriptor.capabilities & MOSAICO_PRODUCT_CAP_VOICE);
}

bool runtime_product_tap(const mosaico_ctx_t *ctx, int16_t x, int16_t y) {
  return s_product.started && s_product.descriptor.ops &&
      s_product.descriptor.ops->on_tap &&
      s_product.descriptor.ops->on_tap(s_product.descriptor.context, ctx, x, y);
}

bool runtime_product_scene_controls_enabled(void) {
  return s_product.started && !product_system_covers() &&
      !runtime_voice_overlay_visible() && !runtime_pairing_visible();
}

bool runtime_product_panel_controls_enabled(void) {
  return s_product.started && runtime_panel_controls_live() &&
      !chrome_panel_is_detail() && !R.st.off && !R.st.boot_stage &&
      !chrome_guide_visible() && !runtime_voice_activation_visible() &&
      !runtime_voice_overlay_visible() && !runtime_pairing_visible();
}

bool runtime_product_panel_scene_event(const void *event) {
  if (!event || !runtime_product_panel_controls_enabled() ||
      !s_product.descriptor.ops || !s_product.descriptor.ops->on_scene_event) return false;
  const mosaico_ctx_t ctx = ctx_now();
  return s_product.descriptor.ops->on_scene_event(
      s_product.descriptor.context, &ctx, event);
}

bool runtime_product_scene_event(const void *event) {
  if (!event || !s_product.started || product_system_covers() ||
      !mosaico_ui_stage_product_input_ready() || !runtime_gesture_scene_input_allowed() ||
      runtime_voice_overlay_visible() || runtime_pairing_visible() ||
      !s_product.descriptor.ops ||
      !s_product.descriptor.ops->on_scene_event) return false;
  const mosaico_ctx_t ctx = ctx_now();
  return s_product.descriptor.ops->on_scene_event(
      s_product.descriptor.context, &ctx, event);
}

void runtime_product_voice(const mosaico_product_voice_event_t *voice) {
  if (!s_product.started || !s_product.descriptor.ops ||
      !s_product.descriptor.ops->on_voice) return;
  s_product.descriptor.ops->on_voice(s_product.descriptor.context, voice);
  mosaico_rt_refresh_voice_policy();
}

bool product_nav_toast_hidden(void) {
  return s_product.descriptor.policy.nav_toast_policy ==
      MOSAICO_PRODUCT_NAV_TOAST_HIDDEN;
}

static uint32_t product_frame_interval(void) {
  uint32_t interval = s_product.descriptor.policy.frame_interval_ms;
  return interval ? interval : MOSAICO_PRODUCT_FRAME_INTERVAL_DEFAULT_MS;
}

bool product_idle_sleep_user_configurable(void) {
  return s_product.descriptor.struct_size < MOSAICO_PRODUCT_DESCRIPTOR_V2_POWER_SIZE ||
         s_product.descriptor.power.idle_sleep_policy !=
             MOSAICO_PRODUCT_IDLE_SLEEP_DISABLED;
}

static uint8_t idle_sleep_option_for_minutes(uint8_t minutes) {
  switch (minutes) {
    case 1: return MOSAICO_IDLE_SLEEP_1_MIN;
    case 5: return MOSAICO_IDLE_SLEEP_5_MIN;
    case 10: return MOSAICO_IDLE_SLEEP_10_MIN;
    case 15: return MOSAICO_IDLE_SLEEP_15_MIN;
    case 30: return MOSAICO_IDLE_SLEEP_30_MIN;
    default: return MOSAICO_IDLE_SLEEP_NEVER;
  }
}

bool product_idle_sleep_enabled(void) {
  if (!product_idle_sleep_user_configurable() ||
      R.st.idle_sleep_minutes == 255u) {
    return false;
  }
  if (R.st.idle_sleep_minutes != 0u) return true;
  if (s_product.descriptor.struct_size >= MOSAICO_PRODUCT_DESCRIPTOR_V2_POWER_SIZE) {
    if (s_product.descriptor.power.idle_sleep_policy ==
        MOSAICO_PRODUCT_IDLE_SLEEP_NEVER) {
      return false;
    }
    if (s_product.descriptor.power.idle_sleep_minutes != 0u) return true;
  }
  return MOSAICO_SPEC_IDLE_SLEEP_MS != 0u;
}

uint8_t product_idle_sleep_current_option(void) {
  if (R.st.idle_sleep_minutes == 255u) return MOSAICO_IDLE_SLEEP_NEVER;
  uint8_t minutes = R.st.idle_sleep_minutes;
  if (minutes == 0u) {
    if (!product_idle_sleep_enabled()) return MOSAICO_IDLE_SLEEP_NEVER;
    if (s_product.descriptor.struct_size >= MOSAICO_PRODUCT_DESCRIPTOR_V2_POWER_SIZE &&
        s_product.descriptor.power.idle_sleep_minutes != 0u) {
      minutes = s_product.descriptor.power.idle_sleep_minutes;
    } else {
      const uint32_t spec_minutes = MOSAICO_SPEC_IDLE_SLEEP_MS / 60000u;
      minutes = spec_minutes > UINT8_MAX ? 0u : (uint8_t)spec_minutes;
    }
  }
  return idle_sleep_option_for_minutes(minutes);
}

bool product_idle_sleep_ignores_external_power(void) {
  if (R.st.idle_sleep_minutes != 0u) return true;
  return s_product.descriptor.struct_size >= MOSAICO_PRODUCT_DESCRIPTOR_V2_POWER_SIZE &&
         s_product.descriptor.power.idle_sleep_policy == MOSAICO_PRODUCT_IDLE_SLEEP_ALWAYS;
}

uint32_t product_idle_sleep_ms(void) {
  if (!product_idle_sleep_enabled()) return 0;
  if (R.st.idle_sleep_minutes != 0u && R.st.idle_sleep_minutes != 255u)
    return (uint32_t)R.st.idle_sleep_minutes * 60u * 1000u;
  if (s_product.descriptor.struct_size >= MOSAICO_PRODUCT_DESCRIPTOR_V2_POWER_SIZE &&
      s_product.descriptor.power.idle_sleep_minutes) {
    return (uint32_t)s_product.descriptor.power.idle_sleep_minutes * 60u * 1000u;
  }
  return MOSAICO_SPEC_IDLE_SLEEP_MS;
}

static bool product_dispatch_internal(const mosaico_product_event_t *event) {
  if (!event || event->type == MOSAICO_PRODUCT_EVENT_NONE ||
      event->payload_size > MOSAICO_PRODUCT_EVENT_PAYLOAD_CAPACITY ||
      (event->flags & ~MOSAICO_PRODUCT_EVENT_FLAG_MASK)) {
    return false;
  }
  if (event->type == MOSAICO_PRODUCT_EVENT_INVALIDATE ||
      (event->flags & MOSAICO_PRODUCT_EVENT_FLAG_INVALIDATE_CONTENT)) {
    s_product.dirty = true;
  }
  if (event->flags & MOSAICO_PRODUCT_EVENT_FLAG_INVALIDATE_PANEL) {
    chrome_panel_refresh();
  }
  if (s_product.started && s_product.descriptor.ops && s_product.descriptor.ops->on_event) {
    s_product.descriptor.ops->on_event(s_product.descriptor.context, event);
    mosaico_rt_refresh_voice_policy();
  }
  return true;
}

void product_emit(mosaico_product_event_type_t type,
                         const void *payload, size_t payload_size,
                         uint32_t now) {
  if (!s_product.started || !s_product.descriptor.ops || !s_product.descriptor.ops->on_event) return;
  mosaico_product_event_t event;
  mosaico_product_event_init(&event, type, now);
  if (!mosaico_product_event_set_payload(&event, payload, payload_size)) return;
  (void)product_dispatch_internal(&event);
}

void product_emit_navigation(mosaico_product_event_type_t type,
                                    uint8_t previous_mode,
                                    uint8_t previous_style,
                                    uint32_t now) {
  const bool event_refreshes_policy =
      s_product.started && s_product.descriptor.ops && s_product.descriptor.ops->on_event;
  mosaico_product_navigation_payload_t payload = {
    .previous_mode = previous_mode,
    .mode = R.st.mode,
    .previous_style = previous_style,
    .style = R.st.style[R.st.mode],
  };
  product_emit(type, &payload, sizeof(payload), now);
  if (!event_refreshes_policy) mosaico_rt_refresh_voice_policy();
}

void product_emit_value(mosaico_product_event_type_t type,
                               uint8_t previous_value, uint8_t value,
                               uint32_t now) {
  mosaico_product_value_payload_t payload = {
    .previous_value = previous_value,
    .value = value,
  };
  product_emit(type, &payload, sizeof(payload), now);
}

void product_emit_activity(mosaico_product_activity_source_t source,
                                  int16_t x, int16_t y, bool pressed,
                                  uint32_t now) {
  mosaico_product_activity_payload_t payload = {
    .x = x,
    .y = y,
    .source = (uint8_t)source,
    .pressed = pressed ? 1u : 0u,
  };
  product_emit(MOSAICO_PRODUCT_EVENT_ACTIVITY, &payload, sizeof(payload), now);
}

static mosaico_product_gesture_direction_t product_gesture_direction(int dx,
                                                                    int dy) {
  if ((dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy)) {
    return dx < 0 ? MOSAICO_PRODUCT_GESTURE_LEFT : MOSAICO_PRODUCT_GESTURE_RIGHT;
  }
  return dy < 0 ? MOSAICO_PRODUCT_GESTURE_UP : MOSAICO_PRODUCT_GESTURE_DOWN;
}

bool product_gesture_notify(int16_t start_x, int16_t start_y,
                                   int16_t end_x, int16_t end_y,
                                   mosaico_product_gesture_outcome_t outcome) {
  if (!s_product.started || !s_product.descriptor.ops || !s_product.descriptor.ops->on_gesture) {
    return false;
  }
  const bool handled_by_system = outcome != MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT;
  if (handled_by_system && !s_product.descriptor.policy.receive_system_gestures) return false;
  const int dx = end_x - start_x;
  const int dy = end_y - start_y;
  mosaico_product_gesture_event_t gesture = {
    .start_x = start_x,
    .start_y = start_y,
    .end_x = end_x,
    .end_y = end_y,
    .delta_x = (int16_t)dx,
    .delta_y = (int16_t)dy,
    .direction = (uint8_t)product_gesture_direction(dx, dy),
    .handled_by_system = handled_by_system ? 1u : 0u,
    .outcome = (uint8_t)outcome,
  };
  mosaico_ctx_t ctx = ctx_now();
  return s_product.descriptor.ops->on_gesture(s_product.descriptor.context, &ctx, &gesture);
}

bool product_voice_allowed(mosaico_product_voice_source_t source) {
  /* on_stop() is terminal and may release the product context. Physical key
   * events can still arrive while board producers unwind, so never consult a
   * stopped product or re-arm its audio consent path. */
  if (!s_product.started) return false;
  if (s_product.descriptor.ops && s_product.descriptor.ops->voice_allowed) {
    return s_product.descriptor.ops->voice_allowed(s_product.descriptor.context, source);
  }
  if (source == MOSAICO_PRODUCT_VOICE_SOURCE_MANUAL_PTT) {
    return s_product.descriptor.policy.manual_ptt_policy != MOSAICO_PRODUCT_MANUAL_PTT_DENY;
  }
  return true;
}

void mosaico_rt_refresh_voice_policy(void) {
  const bool wake_allowed = s_product.started &&
      product_voice_allowed(MOSAICO_PRODUCT_VOICE_SOURCE_WAKE_WORD);
  const bool manual_allowed = s_product.started &&
      product_voice_allowed(MOSAICO_PRODUCT_VOICE_SOURCE_MANUAL_PTT);
  const bool processing_allowed = wake_allowed || manual_allowed;
  /* The board keeps a gate per permission: WakeNet follows the wake word and
   * the lock-key hands-free turn the manual permission, so a product may deny
   * the wake word and still offer the hold. Gates close before processing is
   * suspended and open after it resumes. */
  if (!processing_allowed) {
    mosaico_hw_set_wake_allowed(false);
    mosaico_hw_set_manual_voice_allowed(false);
  }
  mosaico_hw_set_voice_processing_allowed(processing_allowed);
  if (processing_allowed) {
    mosaico_hw_set_wake_allowed(wake_allowed);
    mosaico_hw_set_manual_voice_allowed(manual_allowed);
  }
}

/* Something other than a finger on the screen hides or replaces the content. */
static bool product_system_covers(void) {
  return R.st.off || R.st.boot_stage || R.st.panel_open ||
      R.panel_motion_settle_ms ||
      /* The guide and the activation card each cover the whole screen. */
      chrome_guide_visible() || runtime_voice_activation_visible();
}

static bool product_content_covered(void) {
  return product_system_covers() || mosaico_ui_stage_busy();
}

bool product_content_visible(void) {
  return !s_product.modal && !product_content_covered() && !runtime_gesture_active();
}

bool mosaico_rt_setup_active(void) {
  return R.st.boot_stage || R.boot_covering || chrome_guide_visible() ||
      runtime_voice_activation_visible() || runtime_pairing_visible();
}

bool mosaico_rt_open_control_center(void) {
  if (!s_product.started || s_product.modal || product_system_covers()) return false;
  chrome_panel_set(true, runtime_now());
  return true;
}

bool product_keys_are_exclusive(void) {
  if (s_product.descriptor.struct_size < MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_SIZE) {
    return false;
  }
  return s_product.descriptor.input.key_policy == MOSAICO_PRODUCT_KEY_CONTENT_EXCLUSIVE ||
         s_product.descriptor.input.key_policy == MOSAICO_PRODUCT_KEY_CONTENT_CHORD_PTT;
}

bool product_keys_start_voice_on_press(void) {
  return s_product.descriptor.policy.manual_ptt_policy ==
         MOSAICO_PRODUCT_MANUAL_PTT_PRESS_TO_TALK;
}

/* A visible product may claim the lock key outright and receive its raw edges
 * instead of the system back/home/hold semantics. Boot, power-off, guide and
 * settings surfaces keep system ownership. */
bool product_can_own_lock_key(void) {
  if (!s_product.started || R.st.off ||
      R.st.boot_stage || R.st.panel_open ||
      R.panel_motion_settle_ms) {
    return false;
  }
  /* The full-screen system surfaces keep the key even over a product modal:
   * the lock key must reach the guide or the activation card on top. */
  if (chrome_guide_visible() || runtime_voice_activation_visible() ||
      runtime_voice_overlay_visible() || runtime_pairing_visible()) {
    return false;
  }
  /* A product modal still belongs to the product. This is required for
   * physical approve/deny flows while generic system overlays stay protected. */
  if (s_product.modal) return runtime_product_receives_events();
  return product_keys_are_exclusive() && !mosaico_ui_stage_busy() &&
      !runtime_gesture_content_swipe_active() && product_content_visible();
}

void product_content_scheduler(uint32_t now) {
  if (!s_product.started) return;
  const uint32_t interval = product_frame_interval();
  const bool covered = product_content_covered();
  const bool visible = !covered && !runtime_gesture_active();
  if (!visible) {
    if (covered) s_product.resume_capture = true;
    s_product.content_visible_last = false;
    s_product.frame_due_ms = mosaico_deadline_after(now, interval);
    s_product.last_frame_ms = now;
    return;
  }
  if (!s_product.content_visible_last) {
    /* Resume with one fresh frame instead of displaying a snapshot that may
     * be as old as a long product interval. There is still no catch-up loop.
     * Only a covering pause also forces a full cache capture: a touch that
     * merely paused frames left the page as it was, and recapturing all
     * 480x480 pixels after every tap delayed the next touch for nothing. */
    s_product.content_visible_last = true;
    if (s_product.resume_capture) {
      s_product.resume_capture = false;
      s_product.dirty = true;
    }
    s_product.frame_due_ms = mosaico_deadline_after(now, 0);
  }

  bool periodic_due = mosaico_deadline_reached(now, s_product.frame_due_ms);
  if (!s_product.dirty && !periodic_due) return;

  mosaico_ctx_t ctx = ctx_now();
  bool dirty = s_product.dirty;
  s_product.dirty = false;
  if (dirty && R.ad->content_update) {
    R.ad->content_update(&ctx);
  }

  if (periodic_due) {
    uint32_t elapsed = now - s_product.last_frame_ms;
    s_product.last_frame_ms = now;
    s_product.frame_due_ms = mosaico_periodic_deadline_after(
        now, s_product.frame_due_ms, interval);
    if (s_product.descriptor.ops && s_product.descriptor.ops->on_frame) {
      s_product.descriptor.ops->on_frame(s_product.descriptor.context, &ctx, now, elapsed);
    } else if (!dirty && R.ad->content_update) {
      R.ad->content_update(&ctx);
    }
  }
}

bool mosaico_rt_product_dispatch(const mosaico_product_event_t *event) {
  if (!event) return false;
  const mosaico_product_event_t copy = *event;
  return product_dispatch_internal(&copy);
}

void mosaico_rt_product_invalidate(void) {
  s_product.dirty = true;
}

void mosaico_rt_product_content_changed(void) {
  /* GSP renders live bindings. Retain the ABI for existing products. */
}

void mosaico_rt_set_product_modal(bool visible) {
  if (s_product.modal == visible) return;
  uint32_t now = runtime_now();
  if (visible) {
    gesture_cancel_and_settle(now, false);
  }
  s_product.modal = visible;
  if (!visible) s_product.dirty = true;
}

void mosaico_rt_sense(mosaico_sense_evt_t evt) {
  if (R.st.boot_stage || R.st.panel_open || R.st.off) return;   /* No motion events under modal surfaces. */
  product_emit(MOSAICO_PRODUCT_EVENT_SENSOR, &evt, sizeof(evt), runtime_now());
  mosaico_ctx_t c = ctx_now(); if (R.ad->on_sense) R.ad->on_sense(evt, &c);
}
