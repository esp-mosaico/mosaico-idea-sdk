#include <assert.h>
#include <stdio.h>
#include "../components/mosaico_core/src/mosaico_runtime_keys.c"

static void reset(void) {
  memset(&R, 0, sizeof R);
  memset(&E, 0, sizeof E);
  runtime_keys_reset();
}

static void test_single_waits_450_ms(void) {
  reset();
  mosaico_rt_key(0, true, 100);
  mosaico_rt_key(0, false, 150);
  runtime_keys_tick(599);
  assert(E.sleeps == 0);
  runtime_keys_tick(600);
  assert(E.sleeps == 1);
  runtime_keys_tick(900);
  assert(E.sleeps == 1);
}

static void test_double_home_has_no_late_single(void) {
  reset(); R.st.mode = 2; R.st.style[0] = 3;
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  mosaico_rt_key(0, true, 300); mosaico_rt_key(0, false, 350);
  assert(E.home == 1 && R.st.mode == 0 && R.st.style[0] == 0);
  runtime_keys_tick(2000);
  assert(E.sleeps == 0 && E.home == 1);
}

static void test_hold_fires_once_at_550_ms(void) {
  reset();
  mosaico_rt_key(0, true, 100);
  runtime_keys_tick(649); assert(E.handsfree == 0);
  runtime_keys_tick(650); assert(E.handsfree == 1);
  runtime_keys_tick(1800); assert(E.handsfree == 1);
  mosaico_rt_key(0, false, 1900); runtime_keys_tick(3000);
  assert(E.sleeps == 0 && E.home == 0);
}

static void test_second_press_can_become_hold_without_old_click(void) {
  reset(); R.st.mode = 2;
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  mosaico_rt_key(0, true, 300);
  runtime_keys_tick(600);
  assert(E.home == 0 && E.sleeps == 0);
  runtime_keys_tick(850); assert(E.handsfree == 1);
  mosaico_rt_key(0, false, 900); runtime_keys_tick(3000);
  assert(E.home == 0 && E.sleeps == 0);
}

static void test_touch_cancel_removes_click_and_late_release(void) {
  reset();
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  runtime_keys_cancel_for_touch(200);
  runtime_keys_tick(800);
  assert(E.sleeps == 0);
  reset();
  mosaico_rt_key(0, true, 100);
  runtime_keys_cancel_for_touch(200);
  mosaico_rt_key(0, false, 800);
  runtime_keys_tick(3000);
  assert(E.home == 0 && E.sleeps == 0 && E.handsfree == 0);
  assert(E.raw_down == 1 && E.raw_up == 1);
}

static void test_reset_hold_cancelled_on_key_down(void) {
  reset(); R.reset_press_ms = 100;
  mosaico_rt_key(0, true, 2100);
  assert(R.reset_press_ms == 0 && E.reset_cancel == 1);
  mosaico_rt_key(0, false, 2150);
  runtime_keys_tick(5000);
  assert(E.reset_cancel == 1);
}

static void test_new_pointer_supersedes_pending_single_without_key_guard(void) {
  reset();
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  runtime_keys_cancel_pending_click();
  R.st.panel_open = E.panel = true;
  runtime_keys_tick(600);
  assert(E.panel && R.st.panel_open && E.sleeps == 0);
  /* The next actual key press still works immediately; no release guard was
   * armed by an unrelated pointer cycle. */
  mosaico_rt_key(0, true, 700); mosaico_rt_key(0, false, 750);
  runtime_keys_tick(1200);
  assert(!E.panel && !R.st.panel_open && E.sleeps == 0);
  assert(E.raw_down == 2 && E.raw_up == 2);
}

static void test_pointer_does_not_disarm_a_held_key(void) {
  reset();
  mosaico_rt_key(0, true, 100);
  runtime_keys_cancel_pending_click();
  runtime_keys_tick(649); assert(E.handsfree == 0 && runtime_keys_down());
  runtime_keys_tick(650); assert(E.handsfree == 1 && runtime_keys_down());
  mosaico_rt_key(0, false, 700); runtime_keys_tick(2000);
  assert(E.handsfree == 1 && E.sleeps == 0 && E.home == 0);
  assert(E.raw_down == 1 && E.raw_up == 1);
}

static void test_touch_between_clicks_starts_fresh_double_window(void) {
  reset(); R.st.mode = 2;
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  runtime_keys_cancel_pending_click();
  mosaico_rt_key(0, true, 300); mosaico_rt_key(0, false, 350);
  assert(E.home == 0);
  mosaico_rt_key(0, true, 450); mosaico_rt_key(0, false, 500);
  assert(E.home == 1);
  runtime_keys_tick(2000);
  assert(E.home == 1 && E.sleeps == 0);
}

static void test_panel_detail_single_closes(void) {
  reset(); E.panel = true; R.st.panel_open = true; E.panel_detail = true;
  assert(mosaico_rt_back() == MOSAICO_RT_BACK_OVERLAY);
  assert(!E.panel && !R.st.panel_open && E.sleeps == 0);
}

static void test_main_panel_single_closes_without_sleep(void) {
  reset(); E.panel = true; R.st.panel_open = true;
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  runtime_keys_tick(600);
  assert(!E.panel && !R.st.panel_open && E.sleeps == 0 && E.home == 0);
}

static void test_product_owned_style_skips_generic_back_step(void) {
  reset();
  R.st.mode = 1;
  R.st.style[1] = 1;
  E.owns_style[1] = true;
  assert(mosaico_rt_back() == MOSAICO_RT_BACK_MODE);
  assert(E.style == 0 && E.home == 1);

  reset();
  R.st.mode = 1;
  R.st.style[1] = 1;
  E.default_style[1] = 1;
  assert(mosaico_rt_back() == MOSAICO_RT_BACK_MODE);
  assert(E.style == 0 && E.home == 1);
}

static void test_wake_is_consumed_and_guide_owns_hold(void) {
  reset(); R.st.off = true;
  mosaico_rt_key(0, true, 100); runtime_keys_tick(1000);
  mosaico_rt_key(0, false, 1100); runtime_keys_tick(2000);
  assert(E.wakes == 1 && E.sleeps == 0 && E.handsfree == 0);
  reset(); E.guide_key = true;
  mosaico_rt_key(0, true, 100); runtime_keys_tick(1000);
  mosaico_rt_key(0, false, 1100); runtime_keys_tick(2000);
  assert(E.handsfree == 0 && E.raw_down == 0 && E.home == 0 && E.sleeps == 0);
}

static void test_product_and_action_key_keep_ownership(void) {
  reset(); E.product_owned = true; E.exclusive = true;
  mosaico_rt_key(0, true, 100); runtime_keys_tick(1000);
  mosaico_rt_key(0, false, 1100); runtime_keys_tick(2000);
  assert(E.raw_down == 1 && E.raw_up == 1 && E.handsfree == 0 && E.home == 0 && E.sleeps == 0);
  reset();
  mosaico_rt_key(1, true, 100); runtime_keys_tick(1000);
  mosaico_rt_key(1, false, 1100); runtime_keys_tick(2000);
  assert(E.raw_down == 1 && E.raw_up == 1 && E.handsfree == 0 && E.home == 0 && E.sleeps == 0);
}

/* A second press after the double-click window, before any tick settled the
 * first click, starts a new cycle: the first click was a single. */
static void test_late_second_press_settles_the_first_click_as_single(void) {
  reset(); R.st.mode = 2;
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  mosaico_rt_key(0, true, 610);                     /* No tick since 150. */
  assert(E.home == 1 && R.st.mode == 0);            /* The single went back. */
  mosaico_rt_key(0, false, 660);
  assert(E.home == 1 && E.sleeps == 0);             /* Not a double click. */
  runtime_keys_tick(1200);
  assert(E.sleeps == 1);                            /* A new single at Home. */
}

/* A release in the same pump that crossed the hold deadline still holds. */
static void test_hold_released_before_any_tick_is_still_a_hold(void) {
  reset();
  mosaico_rt_key(0, true, 100);
  mosaico_rt_key(0, false, 660);                    /* Held 560 ms, no tick. */
  assert(E.handsfree == 1);
  runtime_keys_tick(2000);
  assert(E.sleeps == 0 && E.home == 0 && E.handsfree == 1);
}

/* A click backs out of Wi-Fi setup without opening the microphone. */
static void test_press_to_talk_click_dismisses_wifi_setup(void) {
  reset(); E.press_voice = true; R.st.boot_stage = 2;
  mosaico_rt_key(0, true, 100);
  assert(E.key_voice == 0);
  mosaico_rt_key(0, false, 150);
  assert(R.st.boot_stage == 0);
  /* Press-to-talk resumes when setup closes. */
  mosaico_rt_key(0, true, 1000);
  assert(E.key_voice == 1);
  mosaico_rt_key(0, false, 1100); runtime_keys_tick(3000);
  assert(E.sleeps == 0 && E.home == 0);
}

/* Back unwinds in stacking order: the activation card above the guide. */
static void test_back_leaves_the_activation_card_before_the_guide(void) {
  reset(); E.guide = true; E.activation = true;
  assert(mosaico_rt_back() == MOSAICO_RT_BACK_OVERLAY);
  assert(!E.activation && E.guide);
  assert(mosaico_rt_back() == MOSAICO_RT_BACK_OVERLAY);
  assert(!E.guide);
}

/* A modal whose product cannot hear keys does not swallow the lock key. */
static void test_modal_without_events_keeps_the_lock_key(void) {
  reset(); E.modal = true;
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  runtime_keys_tick(600);
  assert(E.sleeps == 1 && R.st.off_reason == MOSAICO_OFF_REASON_LOCK_KEY);
  reset(); E.modal = true; E.product_events = true;
  assert(mosaico_rt_back() == MOSAICO_RT_BACK_PRODUCT);
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  runtime_keys_tick(600);
  assert(E.sleeps == 0);
}

/* A click returns to the panel that opened setup. */
static void test_click_leaves_panel_setup_back_to_the_panel(void) {
  reset(); R.st.boot_stage = 2; E.setup_from_panel = true;
  mosaico_rt_key(0, true, 100); mosaico_rt_key(0, false, 150);
  assert(R.st.boot_stage == 0 && E.panel && R.st.panel_open);
  runtime_keys_tick(1000);
  assert(E.sleeps == 0 && E.home == 0 && E.panel);
}

int main(void) {
  test_single_waits_450_ms();
  test_double_home_has_no_late_single();
  test_hold_fires_once_at_550_ms();
  test_second_press_can_become_hold_without_old_click();
  test_touch_cancel_removes_click_and_late_release();
  test_reset_hold_cancelled_on_key_down();
  test_new_pointer_supersedes_pending_single_without_key_guard();
  test_pointer_does_not_disarm_a_held_key();
  test_touch_between_clicks_starts_fresh_double_window();
  test_panel_detail_single_closes();
  test_main_panel_single_closes_without_sleep();
  test_product_owned_style_skips_generic_back_step();
  test_wake_is_consumed_and_guide_owns_hold();
  test_product_and_action_key_keep_ownership();
  test_late_second_press_settles_the_first_click_as_single();
  test_hold_released_before_any_tick_is_still_a_hold();
  test_press_to_talk_click_dismisses_wifi_setup();
  test_back_leaves_the_activation_card_before_the_guide();
  test_modal_without_events_keeps_the_lock_key();
  test_click_leaves_panel_setup_back_to_the_panel();
  puts("runtime keys: 20 behavioral tests passed");
  return 0;
}
