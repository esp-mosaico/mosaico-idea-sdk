/* Owns: the control centre's page, routing, settings, notifications, slider
 * detent, reset hold and settle deadline. The control centre draws behind the
 * UI seam; its controls report here through runtime_ui_event().
 * Tested by: board_source_contracts, ui_seam_boundary; the parity lock and
 * tools/gsp_runtime_run.py run it. */
#include "mosaico_runtime_internal.h"
#include "mosaico_interaction.h"

typedef mosaico_ui_panel_page_t panel_page_t;
#define PANEL_MAIN MOSAICO_UI_PANEL_MAIN
#define PANEL_CONNECTION MOSAICO_UI_PANEL_CONNECTION
#define PANEL_SETTINGS MOSAICO_UI_PANEL_SETTINGS
#define PANEL_WIFI MOSAICO_UI_PANEL_WIFI
#define PANEL_AI MOSAICO_UI_PANEL_AI
#define PANEL_CLAW MOSAICO_UI_PANEL_CLAW
#define PANEL_BRIGHTNESS MOSAICO_UI_PANEL_BRIGHTNESS
#define PANEL_VOLUME MOSAICO_UI_PANEL_VOLUME
#define PANEL_SLEEP MOSAICO_UI_PANEL_SLEEP
#define PANEL_NOTIFICATIONS MOSAICO_UI_PANEL_NOTIFICATIONS
#define PANEL_APPEARANCE MOSAICO_UI_PANEL_APPEARANCE

_Static_assert(MOSAICO_UI_PANEL_STYLES == MOSAICO_SPEC_MAX_STYLES,
               "one App appearance row per style");

static struct {
  /* The sheet is built: refreshes and page changes draw from here on. */
  bool built;
  bool reset_prompted;
  uint32_t ai_launch_ms;
  panel_page_t page;
  mosaico_interaction_detent_t detent;
  char notifications[5][120];
  uint8_t notification_count;
  /* The current mode's style names as the App appearance rows show them. */
  char style_names[MOSAICO_UI_PANEL_STYLES][MOSAICO_UI_PANEL_STYLE_BYTES];
  /* The Wi-Fi page's line for the product's station page. */
  char wifi_address[64];
} s_panel;

/* A style's name: the product's, or "样式 N" / "Style N". */
static void panel_style_name(uint8_t style, char *out, size_t capacity) {
  const mosaico_mode_t *mode = &R.ad->modes[R.st.mode];
  if (mode->style_names && style < mode->style_name_count) {
    const mosaico_style_name_t *name = &mode->style_names[style];
    const char *text = R.lang_en ? name->en : name->zh;
    if (text && text[0]) {
      mosaico_ui_text_filter(MOSAICO_UI_FONT_CONVERSATION, out, capacity, text);
      if (out[0]) return;
    }
  }
  snprintf(out, capacity, R.lang_en ? "Style %u" : "样式 %u", (unsigned)style + 1u);
}

/* What the control centre shows. The connection pages also get a fresh
 * platform sample; no other page reads one. */
static void panel_model(mosaico_ui_panel_t *model) {
  memset(model, 0, sizeof *model);
  model->page = (uint8_t)s_panel.page;
  model->lang_en = R.lang_en;
  model->brightness = R.st.bri;
  model->volume = runtime_effective_volume();
  model->sounds = R.st.sounds;
  model->haptic = R.st.haptic_feedback;
  model->sleep_configurable = product_idle_sleep_user_configurable();
  model->sleep_option = product_idle_sleep_current_option();
  model->appearance = !product_owns_style_navigation(R.st.mode);
  const uint8_t styles = R.ad->modes[R.st.mode].styles;
  model->style_count = styles < MOSAICO_UI_PANEL_STYLES ? styles : MOSAICO_UI_PANEL_STYLES;
  model->style = R.st.style[R.st.mode];
  for (uint8_t i = 0; i < model->style_count; i++)
    panel_style_name(i, s_panel.style_names[i], sizeof s_panel.style_names[i]);
  model->style_names = (const char (*)[MOSAICO_UI_PANEL_STYLE_BYTES])s_panel.style_names;
  if (s_panel.page == PANEL_CONNECTION || s_panel.page == PANEL_WIFI ||
      s_panel.page == PANEL_AI || s_panel.page == PANEL_CLAW) {
    mosaico_chrome_status_t status = {.battery_percent=-1,.hour=-1,.minute=-1};
    mosaico_hw_chrome_status(&status);
    model->wifi_online = status.wifi_online;
    model->wifi_connecting = status.wifi_connecting;
    model->ai_ready = status.ai_ready;
    model->ai_connecting = status.ai_connecting;
    model->ai_claw = status.ai_claw;
    model->binding = runtime_voice_activation_available();
    model->wifi_setup = mosaico_rt_setup_available(MOSAICO_SETUP_WIFI);
    model->ai_setup = !status.ai_disabled && mosaico_rt_setup_available(MOSAICO_SETUP_XIAOZHI);
    model->claw_console = mosaico_hw_claw_console();
    char ssid[33];
    model->wifi_known = mosaico_hw_network_ssid(ssid, sizeof ssid);
    char address[40];
    s_panel.wifi_address[0] = '\0';
    if (status.wifi_online && mosaico_hw_network_station_page(address, sizeof address))
      snprintf(s_panel.wifi_address, sizeof s_panel.wifi_address,
               R.lang_en ? "Open %s in a browser" : "浏览器打开 %s", address);
  }
  model->wifi_address = s_panel.wifi_address;
  model->notification_count = s_panel.notification_count;
  model->notifications = (const char (*)[120])s_panel.notifications;
  model->accent = runtime_accent();
}

static void panel_page_show(panel_page_t page);

/* A panel control may act only on the settled, open sheet. */
bool runtime_panel_controls_live(void) {
  return R.st.panel_open && !R.panel_motion_settle_ms;
}

void chrome_panel_drag_begin(void) {
  mosaico_ui_panel_drag_begin();
}

/* The moving sheet is 70% opaque; it settles onto opaque OLED black. */
uint8_t panel_opa_motion_pct(void) {
  return MOSAICO_SPEC_PANEL_OPA_MOTION_PCT;
}

uint8_t panel_opa_settled_pct(void) {
  return 100;
}

void chrome_panel_set(bool open, uint32_t now) {
  const bool was_open = R.st.panel_open;
  R.st.panel_open = open;
  if (!open) {
      chrome_panel_home();
  }
  chrome_status_refresh(now);
  if (open) {
    mosaico_ui_toast_hide();
    R.toast_hide_ms = 0;
  }
  if (was_open != open) {
    mosaico_product_panel_payload_t payload = {
      .open = open ? 1u : 0u,
      .reserved = { (uint8_t)s_panel.page, 0u, 0u },
    };
    product_emit(MOSAICO_PRODUCT_EVENT_PANEL, &payload, sizeof(payload), now);
  }
  /* The sheet animates unless it already rests at its target; the settle
   * deadline backs the animation's own end (MOSAICO_UI_EV_PANEL_SETTLED). */
  if (!mosaico_ui_panel_move(open, R.panel_motion_settle_ms != 0, now)) {
    if (open) R.panel_touch_ms = now;
    return;
  }
  R.panel_motion_settle_ms = mosaico_deadline_after(now, MOSAICO_SPEC_PANEL_SETTLE_MS + 32);
  if (open) R.panel_touch_ms = now;
}

void chrome_panel_motion_finish_now(uint32_t now) {
  if (!R.panel_motion_settle_ms) return;
  mosaico_ui_panel_settle_now(now);
}

/* Keep the sound caption stable; the bell and tint expose its state. */
void chrome_sound_btn_refresh(void) {
  if (!s_panel.built) return;
  mosaico_ui_panel_sound(R.st.sounds, R.lang_en);
}

static void panel_wifi_setup(bool password) {
  if (!mosaico_rt_setup_available(MOSAICO_SETUP_WIFI)) return;
  chrome_tap_feedback();
  chrome_panel_set(false, runtime_now());
  if (!runtime_setup_from_panel(MOSAICO_SETUP_WIFI, password)) chrome_panel_set(true, runtime_now());
}

void mosaico_rt_wifi_change_result(mosaico_wifi_change_result_t result) {
#if MOSAICO_WITH_WIFI_SETUP_UI
  if (chrome_keyboard_wifi_result(result)) return;
#endif
  const char *message;
  switch (result) {
    case MOSAICO_WIFI_CHANGE_CONNECTED:
      message = R.lang_en ? "Wi-Fi connected" : "Wi-Fi 已连接";
      break;
    case MOSAICO_WIFI_CHANGE_CONNECTED_UNSAVED:
      message = R.lang_en ? "Wi-Fi connected, but not saved" : "Wi-Fi 已连接，但未能保存";
      break;
    case MOSAICO_WIFI_CHANGE_BUSY:
      message = R.lang_en ? "Wi-Fi is busy, try again shortly" : "网络忙，请稍后再试";
      break;
    case MOSAICO_WIFI_CHANGE_FAILED:
    default:
      message = R.lang_en ? "Couldn't connect; previous Wi-Fi restored"
                          : "连接失败，已恢复原来的网络";
      break;
  }
  chrome_haptic(result == MOSAICO_WIFI_CHANGE_CONNECTED ? MOSAICO_HAPTIC_CLICK
                                                        : MOSAICO_HAPTIC_DOUBLE);
  chrome_toast_show(message, runtime_now());
  chrome_panel_refresh();
}

/* End a reset hold: clear the fill and restore the label (it snaps back to
 * zero with no rollback animation). */
static void reset_progress_clear(void) {
  R.reset_press_ms = 0; R.reset_holding = false; s_panel.reset_prompted = false;
  mosaico_ui_panel_reset_hold(false, R.lang_en);
}

void reset_progress_cancel(uint32_t held_ms) {
  bool prompted = s_panel.reset_prompted;
  if (prompted) mosaico_hw_spoken_prompt_cancel();
  reset_progress_clear();
  if (prompted && held_ms >= RESET_CANCEL_CONFIRM_MIN_MS && R.st.sounds)
    mosaico_hw_spoken_prompt(MOSAICO_SPOKEN_PROMPT_RESET_CANCELLED, R.lang_en);
}

void reset_progress_commit(void) {
  if (s_panel.reset_prompted) mosaico_hw_spoken_prompt_cancel();
  reset_progress_clear();
  mosaico_hw_factory_reset();
}

/* A reset hold belongs to the original press. Lost focus or pointer ownership
 * cancels it immediately; later PRESSING events cannot resurrect that hold.
 * inside: the finger is on the button. */
static void panel_reset_event(mosaico_ui_event_t event, bool inside) {
  uint32_t now = runtime_now();
  if (event == MOSAICO_UI_EV_RESET_PRESS) {
    R.reset_press_ms = now; R.reset_beat_ms = now;
    mosaico_ui_panel_reset_hold(true, R.lang_en);
    s_panel.reset_prompted = R.st.sounds;
    if (s_panel.reset_prompted)
      mosaico_hw_spoken_prompt(MOSAICO_SPOKEN_PROMPT_RESET_HOLD, R.lang_en);
  } else if (event == MOSAICO_UI_EV_RESET_HOLDING) {
    if (!R.reset_press_ms) return;
    if (!inside) {
      reset_progress_cancel(mosaico_elapsed_ms(now, R.reset_press_ms));
      return;
    }
    R.reset_beat_ms = now;                          /* Heartbeat: the finger is still down. */
  } else if (event == MOSAICO_UI_EV_RESET_RELEASE) {
    uint32_t held_ms = R.reset_press_ms ? mosaico_elapsed_ms(now, R.reset_press_ms) : 0;
    if (inside && held_ms >= MOSAICO_SPEC_RESET_HOLD_MS) reset_progress_commit();
    else reset_progress_cancel(held_ms);
  } else {
    reset_progress_cancel(R.reset_press_ms ? mosaico_elapsed_ms(now, R.reset_press_ms) : 0);
  }
  mosaico_rt_touch_panel();
}

void chrome_panel_record_notification(const char *message) {
  if (!message || !message[0]) return;
  /* Compare the stored (display, bounded) copy: a message longer than an
   * entry would otherwise never match and repeat through the whole list. */
  char entry[sizeof s_panel.notifications[0]];
  mosaico_ui_text_filter(MOSAICO_UI_FONT_CONVERSATION, entry, sizeof entry, message);
  if (!entry[0]) return;
  if (s_panel.notification_count && strcmp(s_panel.notifications[0], entry) == 0) return;
  const unsigned count = s_panel.notification_count;
  for (unsigned i = count < 5u ? count : 4u; i > 0u; i--)
    memcpy(s_panel.notifications[i], s_panel.notifications[i-1u],
           sizeof s_panel.notifications[i]);
  memcpy(s_panel.notifications[0], entry, sizeof entry);
  if (s_panel.notification_count < 5u) s_panel.notification_count++;
  if (s_panel.built && s_panel.page == PANEL_NOTIFICATIONS && R.st.panel_open)
    panel_page_show(PANEL_NOTIFICATIONS);
}

static void panel_ai_connect(void) {
  mosaico_chrome_status_t status = {.battery_percent=-1,.hour=-1,.minute=-1};
  mosaico_hw_chrome_status(&status);
  if (!status.wifi_online) {
    panel_wifi_setup(false);
    return;
  }
  const uint32_t now = runtime_now();
  chrome_tap_feedback(); chrome_panel_set(false,now);
  if (!status.ai_ready && !runtime_setup_from_panel(MOSAICO_SETUP_XIAOZHI, false))
    chrome_panel_set(true, now);
  if (status.ai_ready) s_panel.ai_launch_ms = mosaico_deadline_after(now,300);
}

void chrome_panel_tick(uint32_t now) {
  /* Keep the affordance available on every visit, but suspend invisible or
   * competing work during touch, navigation, sleep and sheet settlement. */
  const bool hint_running = R.st.panel_open && !R.st.off && !R.st.boot_stage &&
      s_panel.page == PANEL_MAIN && !R.panel_motion_settle_ms &&
      !runtime_gesture_active() && !runtime_keys_down();
  mosaico_ui_panel_hint(hint_running);
  /* A full-screen system overlay owns the screen: no pull may open the
   * sheet under it, where it would take the overlay's taps. */
  mosaico_ui_panel_pullable(!R.st.boot_stage &&
                            !chrome_guide_visible() &&
                            !runtime_voice_activation_visible() &&
                            !runtime_pairing_visible() &&
                            !runtime_product_modal());
  if (!s_panel.ai_launch_ms || !mosaico_deadline_reached(now,s_panel.ai_launch_ms)) return;
  if (R.st.off || R.st.boot_stage || R.st.panel_open || voice_turn_in_flight()) {
    s_panel.ai_launch_ms = 0; return;
  }
  if (R.panel_motion_settle_ms) return;
  if (runtime_gesture_active() || runtime_keys_down()) {
    s_panel.ai_launch_ms = 0; return;
  }
  s_panel.ai_launch_ms = 0;
  runtime_voice_handsfree_begin(now);
}

/* The slider reports its raw value; the detent snaps it and applies it. The
 * auto-sleep slider's six detents are the options themselves. */
static void panel_slider_changed(int32_t raw) {
  if (s_panel.page == PANEL_SLEEP) {
    const uint8_t option = raw < 0 ? 0u : raw >= MOSAICO_IDLE_SLEEP_OPTION_COUNT
        ? (uint8_t)(MOSAICO_IDLE_SLEEP_OPTION_COUNT - 1) : (uint8_t)raw;
    if (option != product_idle_sleep_current_option() &&
        mosaico_rt_set_idle_sleep_option((mosaico_idle_sleep_option_t)option))
      chrome_haptic(MOSAICO_HAPTIC_TICK);
    chrome_panel_refresh(); mosaico_rt_touch_panel();
    return;
  }
  bool crossed = false;
  uint8_t value = mosaico_interaction_detent(&s_panel.detent,
      raw, s_panel.page == PANEL_BRIGHTNESS ? 10 : 0,
      false, &crossed);
  mosaico_ui_panel_slider_snap(value);
  if (s_panel.page == PANEL_BRIGHTNESS) mosaico_rt_set_brightness(value);
  else mosaico_rt_set_volume(value);
  if (crossed) chrome_haptic(MOSAICO_HAPTIC_TICK);
  chrome_panel_refresh(); mosaico_rt_touch_panel();
}

static void panel_page_show(panel_page_t page) {
  if (R.reset_press_ms) reset_progress_cancel(mosaico_elapsed_ms(runtime_now(), R.reset_press_ms));
  s_panel.page = page;
  if (R.st.panel_open) {
    mosaico_product_panel_payload_t payload = {
      .open = 1u,
      .reserved = { (uint8_t)page, 0u, 0u },
    };
    product_emit(MOSAICO_PRODUCT_EVENT_PANEL, &payload, sizeof(payload), runtime_now());
  }
  mosaico_ui_panel_t model;
  panel_model(&model);
  mosaico_ui_panel_show_page(&model);
  /* The adjustment pages start their detent at the value their slider
   * shows (within its range). */
  if (page == PANEL_BRIGHTNESS || page == PANEL_VOLUME) {
    const uint8_t minimum = page == PANEL_BRIGHTNESS ? 10u : 0u;
    const uint8_t shown = page == PANEL_BRIGHTNESS ? model.brightness : model.volume;
    mosaico_interaction_detent_init(&s_panel.detent,
        shown < minimum ? minimum : shown > 100u ? 100u : shown);
  }
  chrome_status_refresh(runtime_now());
}

bool chrome_panel_is_detail(void) { return s_panel.page != PANEL_MAIN; }
bool chrome_panel_adjustment_visible(bool volume) {
  return R.st.panel_open &&
      s_panel.page == (volume ? PANEL_VOLUME : PANEL_BRIGHTNESS);
}

bool chrome_panel_back(void) {
  if (!R.st.panel_open || s_panel.page == PANEL_MAIN) return false;
  const panel_page_t parent = s_panel.page == PANEL_NOTIFICATIONS ? PANEL_MAIN :
      s_panel.page == PANEL_WIFI || s_panel.page == PANEL_AI || s_panel.page == PANEL_CLAW
      ? PANEL_CONNECTION : s_panel.page == PANEL_CONNECTION || s_panel.page == PANEL_SETTINGS
      ? PANEL_MAIN : PANEL_SETTINGS;
  panel_page_show(parent); return true;
}

void chrome_panel_home(void) {
  s_panel.ai_launch_ms = 0;
  if (s_panel.built && s_panel.page != PANEL_MAIN) panel_page_show(PANEL_MAIN);
  mosaico_ui_panel_home();
  if (R.reset_press_ms) reset_progress_cancel(mosaico_elapsed_ms(runtime_now(), R.reset_press_ms));
}

void chrome_panel_refresh(void) {
  if (!s_panel.built) return;
  mosaico_ui_panel_t model;
  panel_model(&model);
  mosaico_ui_panel_refresh(&model);
}

/* What the control centre's controls report. */
void runtime_panel_event(mosaico_ui_event_t event, int32_t arg) {
  switch (event) {
    case MOSAICO_UI_EV_PANEL_SETTLED:
      R.panel_motion_settle_ms = 0;
      break;
    case MOSAICO_UI_EV_PANEL_ROUTE:
      /* The Claw page exists only while its console runs. */
      if (arg == PANEL_CLAW && !mosaico_hw_claw_console()) break;
      chrome_tap_feedback();
      panel_page_show((panel_page_t)arg);
      mosaico_rt_touch_panel();
      break;
    case MOSAICO_UI_EV_PANEL_CLOSE:
      chrome_tap_feedback();
      chrome_panel_set(false,runtime_now());
      break;
    case MOSAICO_UI_EV_PANEL_BACK:
      chrome_tap_feedback();
      (void)chrome_panel_back();
      break;
    case MOSAICO_UI_EV_PANEL_SOUND_TOGGLE:
      mosaico_rt_set_ui_sounds(!R.st.sounds);
      chrome_haptic(MOSAICO_HAPTIC_TICK);
      break;
    case MOSAICO_UI_EV_PANEL_HAPTIC_TOGGLE:
      mosaico_rt_set_haptic_feedback(!R.st.haptic_feedback);
      chrome_tap_feedback(); chrome_panel_refresh(); mosaico_rt_touch_panel();
      break;
    case MOSAICO_UI_EV_PANEL_LANGUAGE:
      ch_language_select(arg != 0);
      chrome_panel_refresh(); mosaico_rt_touch_panel();
      break;
    case MOSAICO_UI_EV_PANEL_SLEEP_NOW:
      chrome_tap_feedback(); chrome_panel_set(false,runtime_now());
      mosaico_rt_set_off(true);
      break;
    case MOSAICO_UI_EV_PANEL_STYLE:
      /* A style row selects that style of the current mode and closes the
       * control centre on it. */
      if (arg >= 0 && arg < MOSAICO_UI_PANEL_STYLES &&
          mosaico_rt_navigate(R.st.mode, (uint8_t)arg))
        chrome_tap_feedback();
      chrome_panel_home();
      chrome_panel_set(false, runtime_now());
      break;
    case MOSAICO_UI_EV_PANEL_SLIDER:
      panel_slider_changed(arg);
      break;
    case MOSAICO_UI_EV_PANEL_WIFI_SETUP:
      panel_wifi_setup(false);
      break;
    case MOSAICO_UI_EV_PANEL_WIFI_PASSWORD:
      panel_wifi_setup(true);
      break;
    case MOSAICO_UI_EV_PANEL_HELP:
      chrome_panel_set(false, runtime_now());
      (void)mosaico_rt_setup_open(MOSAICO_SETUP_HELP);
      break;
    case MOSAICO_UI_EV_PANEL_AI_CONNECT:
      panel_ai_connect();
      break;
    case MOSAICO_UI_EV_RESET_PRESS:
    case MOSAICO_UI_EV_RESET_HOLDING:
    case MOSAICO_UI_EV_RESET_RELEASE:
    case MOSAICO_UI_EV_RESET_CANCEL:
      panel_reset_event(event, arg != 0);
      break;
    default:
      break;
  }
}

/* The sheet is built closed on its main page, from this model; refreshes
 * and page changes draw once it is ready. */
void chrome_panel_model(mosaico_ui_panel_t *model) { panel_model(model); }

void chrome_panel_ready(void) { s_panel.built = true; }
