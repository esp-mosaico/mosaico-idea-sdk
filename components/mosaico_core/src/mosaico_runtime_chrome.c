/* Owns: the shared chrome's state and feedback: language,
 * cues and haptics, the lifetimes of the toast, the dots, the home bar and
 * the HUD, the status bar's sampling and coverage, and the mode hint. Every
 * surface draws behind the UI seam.
 * Tested by: board_source_contracts, device_preferences, ui_seam_boundary;
 * the parity lock and tools/gsp_runtime_run.py run it. */
#include "mosaico_runtime_internal.h"

static struct {
  uint32_t haptic_tick_last_ms;
  uint32_t haptic_status_last_ms;
  uint8_t hint_count;
} s_chrome;


void chrome_apply_lang(void) {
  mosaico_ui_apply_language(R.lang_en);               /* The i18n registry. */
  mosaico_ui_panel_language(R.lang_en, R.reset_holding);   /* The reset label, unless held. */
  chrome_sound_btn_refresh();
  chrome_panel_refresh();
#if MOSAICO_WITH_WIFI_SETUP_UI
  if (R.st.boot_stage == 2) mosaico_ui_boot_setup_language(R.lang_en);
#endif
  mosaico_ctx_t c = ctx_now();
  if (R.ad->content_update) {
    R.ad->content_update(&c);
  }
  chrome_voice_refresh();
}

/* ─────────────────── Minimal system UI ─────────────────── */
/* Apart from the one-shot boot identity, system cues fire only at explicit
 * user actions (gesture commits, key edges, voice boundaries), never from
 * programmatic navigation, so mosaico_rt_navigate()/go_home() stay silent. The
 * user switch gates every cue; the platform hook only queues and never blocks. */
void chrome_cue(mosaico_ui_cue_t cue) {
  if (!R.st.sounds) return;
  mosaico_hw_ui_cue(cue);
}

/* Haptics funnel. Deliberately not coupled to the sounds preference — the
 * motor is an independent physical channel with its own preference. The
 * platform hook coalesces and never blocks.
 *
 * The rate limit is not cosmetic. A cue is transient sound behind a user
 * switch, while status sources can repeat without bound: an unreachable
 * XiaoZhi server retries on a backoff
 * that caps at 30 s and reports an error every attempt, which would have
 * the unit buzzing all night. Ordinary tap/key ticks use their own short
 * lane so quick keypad input stays tactile and cannot suppress an error or
 * reminder pattern. */
void chrome_haptic(mosaico_haptic_t pattern) {
  if (!R.st.haptic_feedback) return;
  const uint32_t now = runtime_now();
  uint32_t *last_ms = pattern == MOSAICO_HAPTIC_TICK
      ? &s_chrome.haptic_tick_last_ms : &s_chrome.haptic_status_last_ms;
  const uint32_t min_gap_ms = pattern == MOSAICO_HAPTIC_TICK
      ? MOSAICO_SPEC_HAPTIC_TICK_MIN_GAP_MS : MOSAICO_SPEC_HAPTIC_MIN_GAP_MS;
  if (*last_ms && (uint32_t)(now - *last_ms) < min_gap_ms) {
    return;
  }
  *last_ms = now ? now : 1u;
  mosaico_hw_haptic(pattern);
}

/* Accepted taps get a light physical acknowledgement independently of the
 * sounds preference. Keeping this explicit prevents programmatic TAP cues
 * from vibrating the device and leaves drag/swipe commits silent. */
void chrome_tap_feedback(void) {
  chrome_haptic(MOSAICO_HAPTIC_TICK);
  chrome_cue(MOSAICO_UI_CUE_TAP);
}

/* One slot, last wins, shown for 1.7 s. The text is filtered first, so the
 * notification list records what the toast shows. */
void chrome_toast_show(const char *txt, uint32_t now) {
  char visible[MOSAICO_RUNTIME_VOICE_DETAIL_CAPACITY + 40u];
  mosaico_ui_text_filter(MOSAICO_UI_FONT_CONVERSATION, visible, sizeof visible,
                         txt);
  chrome_panel_record_notification(visible);
  mosaico_ui_toast_show(visible);
  R.toast_hide_ms = mosaico_deadline_after(now, 1700);
}

void chrome_toast_dismiss(void) {
  R.toast_hide_ms = 0;
  mosaico_ui_toast_dismiss();
}


void chrome_dots_show(uint32_t now) {
  chrome_mode_hint(R.st.mode, now);
}

/* Reveal the Home affordance briefly; the bottom gesture band stays active. */
void chrome_homebar_show(uint32_t now) {
  mosaico_ui_homebar_show();
  R.homebar_hide_ms = mosaico_deadline_after(now, MOSAICO_SPEC_HOMEBAR_VISIBLE_MS);
}

void progressive_hint(uint32_t now) {
  if (R.st.boot_stage || R.st.off) return;
  if (s_chrome.hint_count >= MOSAICO_SPEC_HINT_PROGRESSIVE_SHOTS) return;
  s_chrome.hint_count++;
  chrome_dots_show(now); chrome_homebar_show(now);
  R.dots_hide_ms =
      mosaico_deadline_after(now, MOSAICO_SPEC_HINT_PROGRESSIVE_MS);   /* Longer, 3 s. */
}

void ch_language_select(bool lang_en) {
  if (R.lang_en == lang_en) return;
  R.lang_en = lang_en;
  R.st.lang_en = lang_en;
  persist_later(runtime_clock_now());
  chrome_apply_lang();
  chrome_haptic(MOSAICO_HAPTIC_TICK);
}

/* A language pill's tap: 1 English, 0 Chinese, -1 toggle. */
void runtime_language_event(int32_t arg) {
  ch_language_select(arg < 0 ? !R.lang_en : arg != 0);
}

/* Runtime owns HUD lifetime; the surface owns the drawing's details. */
void chrome_hud_follow(bool vol, uint16_t level, uint32_t now) {
  chrome_toast_dismiss();
  mosaico_ui_hud_show(vol ? MOSAICO_UI_HUD_VOLUME : MOSAICO_UI_HUD_BRIGHTNESS,
                      vol ? runtime_effective_volume() : R.st.bri, R.lang_en,
                      runtime_accent());
  mosaico_ui_hud_follow(level);
  R.hud_hide_ms = 0;             /* Stays up while dragging. */
  (void)now;
}

void chrome_hud_show(bool vol, uint32_t now) {
  chrome_hud_follow(vol, (vol ? runtime_effective_volume() : R.st.bri) * 100, now);
}

/* The simulator's dim layer follows the brightness, not the HUD. */

/* The status bar: the runtime samples the platform (at most every 500 ms)
 * and decides when the bar covers the screen; the bar draws behind the UI
 * seam. */

static struct {
  bool built;
  uint32_t last_sample_ms, name_hide_ms;
  bool sampled, external_power;
} s_status;

__attribute__((weak)) void mosaico_hw_chrome_status(mosaico_chrome_status_t *out) {
  if (!out) return;
  memset(out, 0, sizeof *out);
  out->battery_percent = out->hour = out->minute = -1;
}

/* The bar is built last, above every other surface; refreshes draw it from
 * here on. */
void chrome_status_build(void) {
  memset(&s_status,0,sizeof s_status);
  s_status.built = true;
  mosaico_ui_status_transparent(R.status_bar_transparent);
}

void mosaico_rt_set_status_bar_transparent(bool transparent) {
  R.status_bar_transparent = transparent;
  if (s_status.built) mosaico_ui_status_transparent(transparent);
}

void mosaico_rt_set_status_bar_visible(bool visible) {
  const bool hidden = !visible;
  if (R.status_bar_hidden == hidden) return;
  R.status_bar_hidden = hidden;
  chrome_status_refresh(runtime_now());
}

void chrome_status_refresh(uint32_t now) {
  if (!s_status.built) return;
  chrome_panel_tick(now);
  if (s_status.name_hide_ms && mosaico_deadline_reached(now,s_status.name_hide_ms)) {
    mosaico_ui_status_name_hide();
    s_status.name_hide_ms = 0;
  }
  const bool covered = R.st.off || R.st.boot_stage || chrome_guide_visible() ||
      runtime_voice_activation_visible();
  const bool panel_detail = R.st.panel_open && chrome_panel_is_detail();
  /* Product scenes may reclaim the top 48 px, but system detail pages still
   * show status information and the main pull-down sheet keeps its clean top. */
  const bool status_visible = !covered &&
      ((!R.st.panel_open && !R.panel_motion_settle_ms && !R.status_bar_hidden) || panel_detail);
  mosaico_ui_status_show(status_visible);
  mosaico_ui_homebar_cover(covered, mosaico_deadline_pending(now, R.homebar_hide_ms));
  mosaico_ui_status_update(NULL, status_visible);
  /* Plug/unplug is independent of the percentage and bypasses the slower
   * status sampling gate. The badge shares the root's coverage rules. */
  const bool external_power = runtime_external_power_present();
  if (s_status.sampled && now - s_status.last_sample_ms < 500 &&
      external_power == s_status.external_power) return;
  s_status.sampled = true; s_status.last_sample_ms = now;
  mosaico_chrome_status_t value = {.battery_percent=-1,.hour=-1,.minute=-1};
  mosaico_hw_chrome_status(&value);
  const bool clock_known = value.hour >= 0 && value.hour < 24 &&
      value.minute >= 0 && value.minute < 60;
  if (value.battery_percent < -1 || value.battery_percent > 100) value.battery_percent = -1;
  const mosaico_ui_status_t sample = {
    .hour = (int8_t)(clock_known ? value.hour : -1),
    .minute = (int8_t)(clock_known ? value.minute : -1),
    .wifi_online = value.wifi_online, .wifi_connecting = value.wifi_connecting,
    .ai_ready = value.ai_ready, .ai_connecting = value.ai_connecting,
    .battery_pct = (int8_t)value.battery_percent,
    .external_power = external_power,
    .accent = runtime_accent(),
  };
  s_status.external_power = external_power;
  mosaico_ui_status_update(&sample, status_visible);
  if (R.st.panel_open && chrome_panel_is_detail()) chrome_panel_refresh();
}

void chrome_mode_hint(uint8_t mode, uint32_t now) {
  if (!R.ad || mode >= R.ad->mode_count) return;
  mosaico_ui_dots_show(mode, R.ad->mode_count, runtime_accent());
  R.dots_hide_ms = mosaico_deadline_after(now,MOSAICO_SPEC_HINT_FADEOUT_MS);
  if (s_status.built) {
    const mosaico_mode_t *entry = &R.ad->modes[mode];
    const char *name = R.lang_en ? entry->en : entry->zh;
    mosaico_ui_status_name_show(name ? name : "");
    s_status.name_hide_ms = mosaico_deadline_after(now,MOSAICO_SPEC_STATUS_NAME_MS);
  }
}
