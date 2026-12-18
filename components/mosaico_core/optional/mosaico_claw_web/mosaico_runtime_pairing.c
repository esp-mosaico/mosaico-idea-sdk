/* Owns: the pairing card's lifetime: shown for a web client's code until its
 * timeout, the device's Cancel, or the client's own hide.
 * Tested by: runtime_core_behavior (routing), board_source_contracts; the
 * GSP runtime run (tools/gsp_runtime_run.py, the `pairing` command). */
#include "mosaico_runtime_internal.h"

#if MOSAICO_WITH_CLAW_WEB
static struct {
  bool shown;
  uint32_t hide_ms;              /* the deadline; 0 while hidden */
} s_pairing;

bool runtime_pairing_visible(void) { return s_pairing.shown; }

static void pairing_end(void) {
  if (!s_pairing.shown) return;
  s_pairing.shown = false;
  s_pairing.hide_ms = 0;
  mosaico_ui_pairing_hide();
}

bool mosaico_rt_pairing_show(const char *code, uint32_t timeout_ms) {
  if ((!s_pairing.shown && mosaico_rt_setup_active()) || runtime_product_modal() ||
      voice_turn_in_flight() || !code || strlen(code) != 6 || timeout_ms == 0) return false;
  for (unsigned i = 0; i < 6; i++)
    if (code[i] < '0' || code[i] > '9') return false;
  const uint32_t now = runtime_now();
  /* The card owns the screen: wake it, and drop the sheet and any stroke
   * under it. */
  if (R.st.off) mosaico_rt_set_off(false);
  if (R.st.panel_open) chrome_panel_set(false, now);
  gesture_cancel_and_settle(now, false);
  R.last_activity_ms = now;
  s_pairing.shown = true;
  s_pairing.hide_ms = mosaico_deadline_after(now, timeout_ms);
  mosaico_ui_pairing_show(code, R.lang_en);
  return true;
}

void mosaico_rt_pairing_hide(void) { pairing_end(); }

void runtime_pairing_tick(uint32_t now) {
  if (!s_pairing.shown) return;
  /* Keep the screen on while a code is waiting to be typed. */
  R.last_activity_ms = now;
  if (mosaico_deadline_reached(now, s_pairing.hide_ms)) {
    pairing_end();
    mosaico_hw_pairing_cancelled();
  }
}

void runtime_pairing_event(mosaico_ui_event_t event) {
  if (event != MOSAICO_UI_EV_PAIRING_CANCEL || !s_pairing.shown) return;
  chrome_tap_feedback();
  pairing_end();
  mosaico_hw_pairing_cancelled();
}
#else
bool runtime_pairing_visible(void) { return false; }
bool mosaico_rt_pairing_show(const char *code, uint32_t timeout_ms) {
  (void)code; (void)timeout_ms;
  return false;
}
void mosaico_rt_pairing_hide(void) {}
#endif
