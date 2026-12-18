/* Shared screen/navigation coordination for the runtime thread.
 * Product, input, voice and owner-local timing state live in their
 * owning translation units; their private headers expose operations only.
 * Public runtime contracts remain in include/mosaico_runtime.h. The state
 * holds no drawing: every surface draws behind the UI seam (mosaico_ui.h).
 */
#pragma once

#include "mosaico_setup.h"
#include "mosaico_runtime_namespace.h"

#include "mosaico_runtime.h"
#include "mosaico_runtime_board.h"
#include "mosaico_scheduler_internal.h"
#include "mosaico_runtime_hw.h"
#include "mosaico_runtime_gesture.h"
#include "mosaico_runtime_voice.h"
#include "mosaico_runtime_keys.h"
#include "mosaico_runtime_product.h"
#include "mosaico_text.h"
#include "mosaico_time.h"
#include "mosaico_ui.h"
#include <string.h>
#include <stdio.h>

/* ───────────────────────── Internal state ───────────────────────── */
/* Remaining screen, navigation and chrome coordination state. Do not add
 * owner-local temporary storage here. mosaico_rt_state() exposes only st;
 * the layout of this private aggregate is not a public ABI.
 */
typedef struct mosaico_runtime_state {
  const mosaico_content_adapter_t *ad;
  mosaico_state_t st;
  /* The HUD is built, so settings feedback can show it. */
  bool hud_ready;
  bool reset_holding;
  uint32_t reset_beat_ms;
  uint32_t panel_touch_ms;
  /* The sheet's settle deadline: a backstop for MOSAICO_UI_EV_PANEL_SETTLED. */
  uint32_t panel_motion_settle_ms;
  uint32_t hud_hide_ms, toast_hide_ms, dots_hide_ms, homebar_hide_ms;
  uint8_t theme;
  bool lang_en;
  /* What the guide and the boot overlay cover is state, not a read of their
   * drawing: the guide shows from mosaico_rt_show_guide() until its dismissal,
   * and the boot overlay covers from its show until its fade-out has ended
   * (MOSAICO_UI_EV_BOOT_HIDDEN). */
  bool guide_visible, boot_covering;
  /* Product scene choices for the status bar: its background shows the
   * content through, or the bar is hidden outside the panel's detail pages. */
  bool status_bar_transparent, status_bar_hidden;
  uint32_t reset_press_ms;
  uint32_t last_activity_ms, lock_hide_ms;
} mosaico_runtime_state_t;
extern mosaico_runtime_state_t R;
/* The theme accent at the UI seam, read field by field from the adapter
 * contract's RGB888 colour, so the conversion is exact both ways. */
static inline mosaico_rgb_t runtime_accent(void) {
  const mosaico_theme_t *theme = &R.ad->themes[R.theme];
  return ((mosaico_rgb_t)theme->acc.red << 16) |
         ((mosaico_rgb_t)theme->acc.green << 8) | theme->acc.blue;
}
/* A quick accidental tap only stops the instruction. A deliberate partial
 * hold also confirms that releasing the button successfully cancelled the
 * destructive action. */
#define RESET_CANCEL_CONFIRM_MIN_MS 500u
/* ── Physical keys: v2.3 lock-key semantics ──────────────────────────────
 * key0, the lock key: click = back one level (sleep at Home, wake when off),
 *                     double click = Home, hold = hands-free AI voice (it
 *                     keeps listening after release; a click interrupts).
 * key1, the action key (BOOT): no system meaning; raw edges go to the product.
 */
/* The lock key is key 0; only the action key needs a name. */
#define KEY_ACTION 1u

/* Cross-owner chrome and navigation operations. */
void runtime_language_event(int32_t arg);
void runtime_boot_event(mosaico_ui_event_t event, int32_t arg);
void runtime_guide_event(mosaico_ui_event_t event);
void chrome_guide_built(void);
void ch_language_select(bool lang_en);
void chrome_apply_lang(void);
void chrome_panel_model(mosaico_ui_panel_t *model);
void chrome_panel_ready(void);
void chrome_panel_tick(uint32_t now);
void runtime_panel_event(mosaico_ui_event_t event, int32_t arg);
void chrome_status_build(void);
void chrome_status_refresh(uint32_t now);
void chrome_mode_hint(uint8_t mode, uint32_t now);
void chrome_panel_refresh(void);
void chrome_panel_record_notification(const char *text);
bool chrome_panel_back(void);
bool chrome_panel_is_detail(void);
bool chrome_panel_adjustment_visible(bool volume);
void chrome_panel_home(void);
bool chrome_guide_touch(int16_t x, int16_t y, bool pressed, uint32_t now);
void chrome_guide_tick(uint32_t now);
bool chrome_guide_key(bool pressed, uint32_t now);
void chrome_boot_tick(uint32_t now);
void chrome_cue(mosaico_ui_cue_t cue);
void chrome_haptic(mosaico_haptic_t pattern);
void chrome_tap_feedback(void);
void chrome_dots_show(uint32_t now);
void chrome_guide_dismiss(void);
void chrome_homebar_show(uint32_t now);
void chrome_hud_show(bool vol, uint32_t now);
void chrome_hud_follow(bool vol, uint16_t level, uint32_t now);
void chrome_mode_transition_start(int dx, uint32_t now);
void chrome_panel_motion_finish_now(uint32_t now);
void chrome_panel_drag_begin(void);
void chrome_panel_set(bool open, uint32_t now);
void chrome_sound_btn_refresh(void);
void chrome_style_transition_start(uint8_t next_style, uint32_t now);
void chrome_toast_show(const char *txt, uint32_t now);
void chrome_toast_dismiss(void);
uint32_t clock_guard(uint32_t now);
mosaico_ctx_t ctx_for_mode(uint8_t mode);
mosaico_ctx_t ctx_now(void);
uint8_t panel_opa_motion_pct(void);
uint8_t panel_opa_settled_pct(void);
void persist_later(uint32_t now);
uint8_t runtime_effective_volume(void);
/* The style Home returns to (the product's navigation policy). */
uint8_t runtime_home_style(void);
void progressive_hint(uint32_t now);
void reset_progress_cancel(uint32_t held_ms);
void reset_progress_commit(void);
void mosaico_rt_go_home(void);
bool mosaico_rt_navigate(uint8_t mode, uint8_t style);
bool mosaico_rt_product_voice_toggle(void);
void mosaico_rt_prov_step(uint8_t step, const char *detail);
void mosaico_rt_refresh_voice_policy(void);
void mosaico_rt_set_off(bool off);
void mosaico_rt_set_ui_sounds(bool on);
void mosaico_rt_show_guide(void);
void mosaico_rt_touch(int16_t x, int16_t y, bool pressed, uint32_t now);
void mosaico_rt_touch_panel(void);
bool mosaico_rt_voice_cancel_for_interaction(void);

void runtime_core_init(uint32_t now);
/* The validated one-shot init on the UI's root (the GSP UI handle);
 * mosaico_gsp_runtime_start() calls it. */
bool runtime_init_product_checked(void *scr, const mosaico_product_descriptor_t *product,
                                  const char **reason);
uint32_t runtime_clock_now(void);
/* Read the runtime clock through clock_guard(). Code outside the pump entry
 * points uses this instead of mosaico_ui_clock_ms() so its stamps never run
 * ahead of the now the next tick sees. */
uint32_t runtime_now(void);
/* mosaico_rt_set_off() with the reason recorded before the POWER event. */
void runtime_set_off_reason(bool off, mosaico_off_reason_t reason);
/* Show the wake-guard pill until the wake suspension ends, above the chrome. */
void runtime_lock_pill_show(uint32_t now);
bool chrome_guide_visible(void);
/* The pairing card (mosaico_runtime_pairing.c). */
bool runtime_pairing_visible(void);
void runtime_pairing_tick(uint32_t now);
void runtime_pairing_event(mosaico_ui_event_t event);
/* Leave Wi-Fi setup opened from the panel, back to the panel; false when
 * setup was not opened from there. */
void runtime_wifi_setup_back(uint32_t now);
/* The on-device Wi-Fi setup: the scanned networks, then a password. A click
 * on the lock key closes the password page back to the list. A
 * station-change result finishes the attempt. */
void chrome_keyboard_setup(bool from_panel, bool password);
bool runtime_setup_from_panel(mosaico_setup_page_t page, bool password);
bool chrome_keyboard_wifi_result(mosaico_wifi_change_result_t result);
/* The runtime's cached power fact; never polls hardware from chrome. */
bool runtime_external_power_present(void);
