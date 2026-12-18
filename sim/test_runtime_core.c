/* Behavior tests of the actual screen, navigation and tick owner
 * (mosaico_runtime.c). It draws nothing: the other runtime owners and the UI
 * seam's surfaces are stubs that record what the core asked of them; the
 * surfaces' own drawing is the GSP gates' (tools/gsp_chrome_gate.py). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "mosaico_runtime_internal.h"

void mosaico_private_scheduler_tick(uint32_t now) { (void)now; }

static struct {
  uint32_t tick;
  bool idle_enabled, idle_ignores_power, voice_active, idle_managed;
  uint8_t home_style;
  unsigned panel_refreshes;
  uint32_t idle_ms;
  unsigned reset_cancels, reset_commits, persists, display_off;
  mosaico_state_t saved;
  unsigned power_events, cues;
  uint8_t power_reason;
  bool power_off;
  unsigned navigation_events;
  mosaico_product_event_type_t navigation_type[4];
  uint8_t navigation_previous_style[4], navigation_style[4];
  /* A transition in flight that gesture_cancel_and_settle() commits. */
  bool settle_commits_style;
  uint8_t settle_style;
  /* What the core asked of the surfaces. */
  unsigned off_shows, off_hides, pill_shows, pill_hides;
  bool charging;
  int charge_percent;
  /* What reached the control centre's owner. */
  unsigned panel_events;
  mosaico_ui_event_t panel_event;
} E;

uint32_t mosaico_ui_clock_ms(void) { return E.tick; }


/* The UI seam's small chrome surfaces. */
void mosaico_ui_power_set_off(bool off) { if (off) E.off_shows++; else E.off_hides++; }
void mosaico_ui_power_set_charging(bool charging, int percent) {
  E.charging = charging;
  E.charge_percent = percent;
}
void mosaico_ui_pill_show(void) { E.pill_shows++; }
void mosaico_ui_pill_hide(void) { E.pill_hides++; }
void mosaico_ui_hud_hide(void) {}
void mosaico_ui_toast_hide(void) {}
void mosaico_ui_dots_hide(void) {}
void mosaico_ui_homebar_hide(void) {}
void mosaico_ui_apply_theme(mosaico_rgb_t accent) { (void)accent; }
void mosaico_ui_boot_theme(mosaico_rgb_t accent) { (void)accent; }
void runtime_boot_event(mosaico_ui_event_t event, int32_t arg) { (void)event; (void)arg; }
void runtime_guide_event(mosaico_ui_event_t event) { (void)event; }
void runtime_language_event(int32_t arg) { (void)arg; }
void runtime_pairing_tick(uint32_t now) { (void)now; }
static unsigned s_pairing_events;
void runtime_pairing_event(mosaico_ui_event_t event) {
  if (event == MOSAICO_UI_EV_PAIRING_CANCEL) s_pairing_events++;
}

void chrome_boot_tick(uint32_t now) { (void)now; }
void runtime_voice_tick(uint32_t now) { (void)now; }
void chrome_status_refresh(uint32_t now) { (void)now; }
void chrome_guide_tick(uint32_t now) { (void)now; }
void runtime_keys_tick(uint32_t now) { (void)now; }
void runtime_gesture_tick(uint32_t now) { (void)now; }
void runtime_gesture_native_outcome(mosaico_ui_event_t event, int32_t arg, uint32_t now) {
  (void)event;
  (void)arg;
  (void)now;
}
void reset_progress_cancel(uint32_t held_ms) {
  (void)held_ms; R.reset_press_ms = 0; R.reset_holding = false; E.reset_cancels++;
}
void reset_progress_commit(void) {
  R.reset_press_ms = 0; R.reset_holding = false; E.reset_commits++;
}
bool product_idle_sleep_enabled(void) { return E.idle_enabled; }
bool product_idle_sleep_ignores_external_power(void) { return E.idle_ignores_power; }
uint32_t product_idle_sleep_ms(void) { return E.idle_ms; }
bool product_idle_sleep_user_configurable(void) { return !E.idle_managed; }
uint8_t runtime_home_style(void) { return E.home_style; }
bool voice_turn_in_flight(void) { return E.voice_active; }
void mosaico_hw_set_display_off(bool off) { if (off) E.display_off++; }
void chrome_panel_motion_finish_now(uint32_t now) { (void)now; R.panel_motion_settle_ms = 0; }
bool chrome_panel_is_detail(void) { return false; }
/* The UI seam's control centre. */
void mosaico_ui_panel_reset_fill(uint32_t held_ms) { (void)held_ms; }
void mosaico_ui_panel_tick(uint32_t now, bool hint_allowed, bool closed) {
  (void)now; (void)hint_allowed; (void)closed;
}
void mosaico_ui_panel_changed(uint32_t now, bool closed) { (void)now; (void)closed; }
void runtime_panel_event(mosaico_ui_event_t event, int32_t arg) {
  (void)arg;
  E.panel_events++;
  E.panel_event = event;
}
bool runtime_gesture_active(void) { return false; }
bool runtime_gesture_swipe_active(void) { return false; }
/* The UI seam's stage. */
void mosaico_ui_stage_tick(uint32_t now) { (void)now; }
bool mosaico_ui_stage_busy(void) { return false; }
void mosaico_ui_stage_invalidate_page(uint32_t now) { (void)now; }
void mosaico_ui_stage_mark_dirty(uint32_t now, uint32_t delay_ms) {
  (void)now; (void)delay_ms;
}
void mosaico_ui_stage_refresh_idle(uint32_t now, bool quiet) { (void)now; (void)quiet; }
bool runtime_product_modal(void) { return false; }
void mosaico_hw_persist(const mosaico_state_t *s) { E.saved = *s; E.persists++; }
void product_content_scheduler(uint32_t now) { (void)now; }
void chrome_toast_show(const char *txt, uint32_t now) { (void)txt; (void)now; }
void product_emit_navigation(mosaico_product_event_type_t type, uint8_t previous_mode,
                             uint8_t previous_style, uint32_t now) {
  (void)previous_mode; (void)now;
  assert(E.navigation_events < 4);
  E.navigation_type[E.navigation_events] = type;
  E.navigation_previous_style[E.navigation_events] = previous_style;
  E.navigation_style[E.navigation_events] = R.st.style[R.st.mode];
  E.navigation_events++;
}
bool mosaico_rt_voice_cancel_for_interaction(void) { return false; }
void gesture_cancel_and_settle(uint32_t now, bool animate_content) {
  (void)animate_content;
  if (!E.settle_commits_style) return;
  /* Like a style exit phase force-finished by the settle: it commits its
   * own style and reports it. */
  E.settle_commits_style = false;
  const uint8_t previous = R.st.style[R.st.mode];
  R.st.style[R.st.mode] = E.settle_style;
  product_emit_navigation(MOSAICO_PRODUCT_EVENT_STYLE, R.st.mode, previous, now);
}
void chrome_panel_home(void) {}
void chrome_panel_set(bool open, uint32_t now) { (void)now; R.st.panel_open = open; }
bool product_nav_toast_hidden(void) { return true; }
void chrome_mode_hint(uint8_t mode, uint32_t now) { (void)mode; (void)now; }
void chrome_homebar_show(uint32_t now) { (void)now; }
void product_emit(mosaico_product_event_type_t type, const void *payload,
                  size_t payload_size, uint32_t now) {
  (void)now;
  if (type != MOSAICO_PRODUCT_EVENT_POWER) return;
  mosaico_product_power_payload_t power;
  assert(payload_size == sizeof power);
  memcpy(&power, payload, sizeof power);
  E.power_events++;
  E.power_off = power.off != 0;
  /* What a product's on_event would read through mosaico_rt_state(). */
  E.power_reason = mosaico_rt_state()->off_reason;
}
void chrome_cue(mosaico_ui_cue_t cue) { (void)cue; E.cues++; }
void chrome_haptic(mosaico_haptic_t pattern) { (void)pattern; }
void chrome_sound_btn_refresh(void) {}
void runtime_voice_event(mosaico_ui_event_t event) { (void)event; }
void prov_remember_style_apply(void) {}
void chrome_apply_lang(void) {}
void product_emit_value(mosaico_product_event_type_t type, uint8_t previous_value,
                        uint8_t value, uint32_t now) {
  (void)type; (void)previous_value; (void)value; (void)now;
}
void chrome_panel_refresh(void) { E.panel_refreshes++; }
bool chrome_panel_adjustment_visible(bool volume) { (void)volume; return false; }
void chrome_hud_show(bool vol, uint32_t now) { (void)vol; (void)now; }
void mosaico_hw_set_backlight(uint8_t pct) { (void)pct; }
void mosaico_hw_set_volume(uint8_t pct) { (void)pct; }
void mosaico_hw_haptic_stop(void) {}
void ch_language_select(bool lang_en) { R.lang_en = lang_en; R.st.lang_en = lang_en; }
void mosaico_hw_factory_reset(void) {}

static const mosaico_theme_t THEME = { .key = "t", .zh = "测", .en = "T" };
static const mosaico_mode_t MODES[3] = {
  { .zh = "零", .en = "Zero", .styles = 2 },
  { .zh = "一", .en = "One", .styles = 3 },
  { .zh = "二", .en = "Two", .styles = 3 },
};
static const mosaico_content_adapter_t ADAPTER = {
  .id = "core-test", .version = "1", .themes = &THEME, .theme_count = 1,
  .modes = MODES, .mode_count = 3,
};

static void reset(uint32_t now) {
  memset(&E, 0, sizeof E);
  E.tick = now;
  E.idle_ms = 60000;
  runtime_core_init(now);
  R.ad = &ADAPTER;
}

/* The pump samples now once; the reset button's UI events run later in
 * the same pump (GSP's scene calls) and read the clock through the
 * guard. A tick of the UI clock in between must not read as a heartbeat
 * that stopped 49.7 days ago. */
static void test_reset_hold_survives_a_clock_tick_inside_the_pump(void) {
  reset(1000);
  E.tick = 1001;                                  /* The pressed callback. */
  R.reset_press_ms = R.reset_beat_ms = runtime_now();
  mosaico_rt_tick(1000);
  assert(E.reset_cancels == 0 && E.reset_commits == 0);
  for (uint32_t pump = 1010; pump < 4100 && !E.reset_commits; pump += 10) {
    E.tick = pump + 1;                            /* The PRESSING callback. */
    R.reset_beat_ms = runtime_now();
    mosaico_rt_tick(pump);
    assert(E.reset_cancels == 0);
  }
  assert(E.reset_commits == 1);

  /* A stamp from outside the guard that is ahead of now is fresh, not old,
   * and never a completed hold. */
  reset(5000);
  R.reset_press_ms = R.reset_beat_ms = 5007;
  mosaico_rt_tick(5000);
  assert(E.reset_cancels == 0 && E.reset_commits == 0 && R.reset_press_ms == 5007);
  /* A finger that really left still cancels. */
  mosaico_rt_tick(5208);
  assert(E.reset_cancels == 1 && E.reset_commits == 0);
}

static void test_idle_timeout_ignores_a_fresher_activity_stamp(void) {
  reset(1000);
  E.idle_enabled = true;
  E.idle_ignores_power = true;
  mosaico_rt_set_external_power(false);
  E.tick = 1003;                                  /* Plug-in seen after the touch read. */
  mosaico_rt_set_external_power(true);
  mosaico_rt_tick(1000);
  assert(!R.st.off && E.power_events == 1);
  mosaico_rt_tick(1003 + 60000);
  assert(!R.st.off);
  mosaico_rt_tick(1003 + 60001);
  assert(R.st.off && R.st.off_reason == MOSAICO_OFF_REASON_IDLE);
  /* The POWER event already carried the reason. */
  assert(E.power_off && E.power_reason == MOSAICO_OFF_REASON_IDLE);

  reset(2000);
  E.idle_enabled = true;
  R.last_activity_ms = 2009;                      /* A raw stamp ahead of now. */
  mosaico_rt_tick(2000);
  assert(!R.st.off);
}

static void test_wake_guard_deadline_is_cleared_when_it_ends(void) {
  reset(1000);
  R.st.suspend_until_ms = 2000;
  mosaico_rt_tick(1999);
  assert(R.st.suspend_until_ms == 2000);
  mosaico_rt_tick(2000);
  assert(R.st.suspend_until_ms == 0);
}

static void test_setting_writes_are_coalesced_but_bounded(void) {
  reset(100);
  persist_later(100);
  persist_later(900);
  mosaico_rt_tick(2899);
  assert(E.persists == 0);
  mosaico_rt_tick(2900);
  assert(E.persists == 1);
  mosaico_rt_tick(9000);
  assert(E.persists == 1);
  /* A change every second keeps postponing the quiet period, but the first
   * change is written within 10 s. */
  for (uint32_t t = 20000; t <= 40000; t += 1000) {
    persist_later(t);
    mosaico_rt_tick(t);
    if (E.persists == 2) {
      assert(t == 30000);
      break;
    }
  }
  assert(E.persists == 2);
}

static void test_go_home_saves_a_mode_change(void) {
  reset(1000);
  R.st.mode = 2;
  mosaico_rt_go_home();
  assert(R.st.mode == 0);
  mosaico_rt_tick(3000);
  assert(E.persists == 1 && E.saved.mode == 0);
  /* Already Home: nothing to save. */
  mosaico_rt_go_home();
  mosaico_rt_tick(9000);
  assert(E.persists == 1);
}

static void test_navigate_reports_from_the_settled_page(void) {
  reset(1000);
  R.st.mode = 1;
  R.st.style[1] = 2;
  /* A style transition back to 0 is still in flight; the settle commits it
   * and reports 2 -> 0. Returning to style 2 must then report 0 -> 2. */
  E.settle_commits_style = true;
  E.settle_style = 0;
  assert(mosaico_rt_navigate(1, 2));
  assert(E.navigation_events == 2);
  assert(E.navigation_type[0] == MOSAICO_PRODUCT_EVENT_STYLE &&
         E.navigation_previous_style[0] == 2 && E.navigation_style[0] == 0);
  assert(E.navigation_type[1] == MOSAICO_PRODUCT_EVENT_STYLE &&
         E.navigation_previous_style[1] == 0 && E.navigation_style[1] == 2);
  assert(R.st.style[1] == 2);
  mosaico_rt_tick(4000);
  assert(E.persists == 1);
  /* Navigating to the page already shown changes nothing and saves nothing. */
  assert(mosaico_rt_navigate(1, 2));
  assert(E.navigation_events == 2);
  mosaico_rt_tick(9000);
  assert(E.persists == 1);
}

/* Home returns to the style the product's navigation policy names. */
static void test_go_home_restores_the_product_home_style(void) {
  reset(1000);
  E.home_style = 1;
  R.st.mode = 2;
  mosaico_rt_go_home();
  assert(R.st.mode == 0 && R.st.style[0] == 1);
  mosaico_rt_tick(3000);
  assert(E.persists == 1 && E.saved.style[0] == 1);
}

/* Home's style changes in place, is checked against Home's styles and saved;
 * a hidden Home changes without a navigation event. */
static void test_home_style_is_checked_and_saved(void) {
  reset(1000);
  assert(!mosaico_rt_set_home_style(2));
  assert(mosaico_rt_set_home_style(1));
  assert(R.st.style[0] == 1 && E.navigation_events == 1 &&
         E.navigation_type[0] == MOSAICO_PRODUCT_EVENT_STYLE);
  assert(mosaico_rt_set_home_style(1));
  assert(E.navigation_events == 1);
  R.st.mode = 2;
  assert(mosaico_rt_set_home_style(0));
  assert(R.st.style[0] == 0 && E.navigation_events == 1);
  mosaico_rt_tick(4000);
  assert(E.persists == 1 && E.saved.style[0] == 0);
}

/* The auto-sleep options are stored as minutes; a new choice restarts the
 * inactivity count and refreshes the control centre. A product that manages
 * sleep refuses them. */
static void test_idle_sleep_options_store_minutes(void) {
  static const uint8_t minutes[MOSAICO_IDLE_SLEEP_OPTION_COUNT] = {255, 1, 5, 10, 15, 30};
  reset(1000);
  R.last_activity_ms = 10;
  for (unsigned option = 0; option < MOSAICO_IDLE_SLEEP_OPTION_COUNT; option++) {
    E.tick = 2000 + option;
    assert(mosaico_rt_set_idle_sleep_option((mosaico_idle_sleep_option_t)option));
    assert(R.st.idle_sleep_minutes == minutes[option]);
    assert(R.last_activity_ms == 2000 + option);
  }
  assert(E.panel_refreshes == MOSAICO_IDLE_SLEEP_OPTION_COUNT);
  assert(!mosaico_rt_set_idle_sleep_option(MOSAICO_IDLE_SLEEP_OPTION_COUNT));
  E.idle_managed = true;
  assert(!mosaico_rt_set_idle_sleep_option(MOSAICO_IDLE_SLEEP_1_MIN));
  assert(R.st.idle_sleep_minutes == 30);
  mosaico_rt_tick(9000);
  assert(E.persists == 1 && E.saved.idle_sleep_minutes == 30);
}

static void test_off_reason_precedes_the_power_event(void) {
  reset(1000);
  runtime_set_off_reason(true, MOSAICO_OFF_REASON_LOCK_KEY);
  assert(E.power_events == 1 && E.power_off);
  assert(E.power_reason == MOSAICO_OFF_REASON_LOCK_KEY);
  mosaico_rt_set_off(false);
  assert(E.power_events == 2 && !E.power_off);
  assert(E.power_reason == MOSAICO_OFF_REASON_NONE);
  mosaico_rt_set_off(true);
  assert(E.power_reason == MOSAICO_OFF_REASON_SYSTEM);
}

/* The static overlay changes only when power state changes. */
static void test_off_overlay_tracks_power_changes(void) {
  reset(1000);
  mosaico_rt_set_off(true);
  assert(E.off_shows == 1 && E.off_hides == 0);
  mosaico_rt_tick(1010);
  assert(E.off_shows == 1 && E.off_hides == 0);
  mosaico_rt_set_off(false);
  assert(E.off_hides == 1);
  mosaico_rt_tick(1020);
  assert(E.off_shows == 1 && E.off_hides == 1);
}

/* A wake shows the wake-guard pill for the whole guard, then hides it. */
static void test_wake_guard_pill_shows_for_the_guard(void) {
  reset(1000);
  runtime_lock_pill_show(1000);
  assert(E.pill_shows == 1);
  assert(R.lock_hide_ms == 1000 + MOSAICO_SPEC_WAKE_SUSPEND_MS);
  mosaico_rt_tick(1000 + MOSAICO_SPEC_WAKE_SUSPEND_MS - 1);
  assert(E.pill_hides == 0);
  mosaico_rt_tick(1000 + MOSAICO_SPEC_WAKE_SUSPEND_MS);
  assert(R.lock_hide_ms == 0 && E.pill_hides == 1);
}

/* The first power report tells the initial state; only a later change is a
 * plug-in worth a chime, also after a battery boot. */
static void test_plug_in_after_a_battery_boot_chimes(void) {
  reset(1000);
  mosaico_rt_set_external_power(false);             /* Battery boot. */
  assert(E.cues == 0 && E.power_events == 0);
  mosaico_rt_set_external_power(true);
  assert(E.cues == 1 && E.power_events == 1);
  reset(1000);
  mosaico_rt_set_external_power(true);              /* USB boot: already powered. */
  assert(E.cues == 0 && E.power_events == 1);
}

/* Every control-centre event reaches the panel's owner, the Wi-Fi keyboard's
 * too: a case missing from the router once dropped its OK silently. */
static void test_panel_events_reach_the_panel_owner(void) {
  reset(1000);
  for (int event = MOSAICO_UI_EV_PANEL_ROUTE; event <= MOSAICO_UI_EV_PANEL_SETTLED; event++) {
    E.panel_events = 0;
    runtime_ui_event((mosaico_ui_event_t)event, 0);
    assert(E.panel_events == 1 && E.panel_event == (mosaico_ui_event_t)event);
  }
  /* The pairing card's Cancel reaches its owner, and no panel owner. */
  E.panel_events = 0;
  runtime_ui_event(MOSAICO_UI_EV_PAIRING_CANCEL, 0);
  assert(s_pairing_events == 1 && E.panel_events == 0);
}

/* Screen-off while charging leaves the charging screen lit for a moment
 * before the panel goes dark; on battery the panel goes dark after the
 * overlay's fade. Unplugging while it is lit falls back to the fade. */
static void test_charging_screen_is_seen_before_the_panel_goes_dark(void) {
  reset(1000);
  mosaico_rt_set_charging(true, 140);
  assert(E.charging && E.charge_percent == 100);
  mosaico_rt_set_off(true);
  mosaico_rt_tick(1000 + 150);
  assert(E.display_off == 0);
  mosaico_rt_tick(1000 + 8000 - 1);
  assert(E.display_off == 0);
  mosaico_rt_tick(1000 + 8000);
  assert(E.display_off == 1);

  reset(1000);
  mosaico_rt_set_charging(false, 60);
  mosaico_rt_set_off(true);
  mosaico_rt_tick(1000 + 150);
  assert(E.display_off == 1);

  reset(1000);
  mosaico_rt_set_charging(true, 60);
  mosaico_rt_set_off(true);
  E.tick = 3000;
  mosaico_rt_set_charging(false, 60);
  assert(!E.charging);
  mosaico_rt_tick(3000 + 149);
  assert(E.display_off == 0);
  mosaico_rt_tick(3000 + 150);
  assert(E.display_off == 1);
}

static void test_public_clock_uses_the_runtime_guard(void) {
  reset(100);
  assert(mosaico_rt_now_ms() == 100);
  E.tick = 125;
  assert(mosaico_rt_now_ms() == 125);
  E.tick = 110;
  assert(mosaico_rt_now_ms() == 125);
}

int main(void) {
  test_public_clock_uses_the_runtime_guard();
  test_reset_hold_survives_a_clock_tick_inside_the_pump();
  test_idle_timeout_ignores_a_fresher_activity_stamp();
  test_wake_guard_deadline_is_cleared_when_it_ends();
  test_setting_writes_are_coalesced_but_bounded();
  test_go_home_saves_a_mode_change();
  test_navigate_reports_from_the_settled_page();
  test_go_home_restores_the_product_home_style();
  test_home_style_is_checked_and_saved();
  test_idle_sleep_options_store_minutes();
  test_off_reason_precedes_the_power_event();
  test_off_overlay_tracks_power_changes();
  test_plug_in_after_a_battery_boot_chimes();
  test_wake_guard_pill_shows_for_the_guard();
  test_panel_events_reach_the_panel_owner();
  test_charging_screen_is_seen_before_the_panel_goes_dark();
  puts("runtime core: 16 behavioral tests passed");
  return 0;
}
