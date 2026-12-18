/* Host tests for mosaico_touch.h: the product-facing hit tests, screen
 * areas, gesture predicates and the physical-key decoder. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "mosaico_touch.h"

static mosaico_product_gesture_event_t gesture(int16_t dx, int16_t dy,
                                               uint8_t outcome) {
  mosaico_product_gesture_event_t g;
  memset(&g, 0, sizeof g);
  g.start_x = 240; g.start_y = 240;
  g.end_x = (int16_t)(240 + dx); g.end_y = (int16_t)(240 + dy);
  g.delta_x = dx; g.delta_y = dy;
  const int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
  g.direction = (uint8_t)(ax > ay
      ? (dx < 0 ? MOSAICO_PRODUCT_GESTURE_LEFT : MOSAICO_PRODUCT_GESTURE_RIGHT)
      : (dy < 0 ? MOSAICO_PRODUCT_GESTURE_UP : MOSAICO_PRODUCT_GESTURE_DOWN));
  g.outcome = outcome;
  g.handled_by_system = outcome != MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT;
  return g;
}

static void test_rect_edges_are_half_open_and_padding_is_signed(void) {
  const mosaico_rect_t r = {100, 200, 60, 40};
  assert(mosaico_rect_contains(&r, 100, 200));
  assert(mosaico_rect_contains(&r, 159, 239));
  assert(!mosaico_rect_contains(&r, 160, 239));
  assert(!mosaico_rect_contains(&r, 159, 240));
  assert(!mosaico_rect_contains(&r, 99, 200));
  assert(mosaico_rect_contains_padded(&r, 90, 190, 10));
  assert(mosaico_rect_contains_padded(&r, 169, 249, 10));
  assert(!mosaico_rect_contains_padded(&r, 170, 249, 10));
  assert(!mosaico_rect_contains_padded(&r, 100, 200, -5));
  assert(mosaico_rect_contains_padded(&r, 105, 205, -5));
  const mosaico_rect_t empty = {10, 10, 0, 20};
  assert(!mosaico_rect_valid(&empty));
  assert(!mosaico_rect_contains(&empty, 10, 10));
  assert(!mosaico_rect_contains(NULL, 0, 0));
  assert(!mosaico_rect_contains_padded(NULL, 0, 0, 100));
}

static void test_small_targets_grow_to_the_spec_minimum_and_large_ones_do_not(void) {
  /* A 32 px chip: the visual stays 32 px, the target becomes 59 px centred. */
  const mosaico_rect_t chip = {200, 100, 32, 32};
  const mosaico_rect_t target = mosaico_rect_tap_target(&chip);
  assert(target.w == MOSAICO_SPEC_MIN_TAP_TARGET && target.h == MOSAICO_SPEC_MIN_TAP_TARGET);
  assert(target.x == 200 - 13 && target.y == 100 - 13);
  assert(mosaico_rect_hit(&chip, 187, 87));
  assert(mosaico_rect_hit(&chip, 245, 145));
  assert(!mosaico_rect_hit(&chip, 246, 145));
  assert(!mosaico_rect_hit(&chip, 186, 100));
  assert(!mosaico_rect_hit(&chip, 200, 86));
  assert(!mosaico_rect_contains(&chip, 190, 90));
  /* Only the short axis grows. */
  const mosaico_rect_t bar = {0, 300, 480, 20};
  const mosaico_rect_t bar_target = mosaico_rect_tap_target(&bar);
  assert(bar_target.x == 0 && bar_target.w == 480);
  assert(bar_target.h == MOSAICO_SPEC_MIN_TAP_TARGET && bar_target.y == 300 - 19);
  /* Already large: unchanged. */
  const mosaico_rect_t card = {40, 40, 200, 120};
  const mosaico_rect_t card_target = mosaico_rect_tap_target(&card);
  assert(memcmp(&card, &card_target, sizeof card) == 0);
  const mosaico_rect_t bad = mosaico_rect_tap_target(NULL);
  assert(!mosaico_rect_valid(&bad) && !mosaico_rect_hit(NULL, 0, 0));
}

static void test_reserved_areas_follow_the_spec_origins(void) {
  const mosaico_rect_t tap = mosaico_touch_tap_area();
  assert(tap.x == 0 && tap.y == 0 && tap.w == 480 && tap.h == 456);
  assert(mosaico_rect_contains(&tap, 240, 455));
  assert(!mosaico_rect_contains(&tap, 240, 456));
  assert(!mosaico_touch_in_home_strip(455) && mosaico_touch_in_home_strip(456));
  const mosaico_rect_t content = mosaico_touch_content_area();
  assert(content.x == 48 && content.y == 48 && content.w == 384 && content.h == 408);
  assert(mosaico_rect_contains(&content, 48, 48));
  assert(!mosaico_rect_contains(&content, 47, 200));
  assert(!mosaico_rect_contains(&content, 432, 200));
  assert(!mosaico_rect_contains(&content, 240, 47));
  assert(!mosaico_rect_contains(&content, 240, 456));
}

static void test_gesture_predicates_read_direction_travel_and_outcome(void) {
  mosaico_product_gesture_event_t g = gesture(-90, 5, MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED);
  assert(mosaico_gesture_swipe(&g, MOSAICO_PRODUCT_GESTURE_LEFT, 80));
  assert(mosaico_gesture_swipe(&g, MOSAICO_PRODUCT_GESTURE_LEFT, 90));
  assert(!mosaico_gesture_swipe(&g, MOSAICO_PRODUCT_GESTURE_LEFT, 91));
  assert(!mosaico_gesture_swipe(&g, MOSAICO_PRODUCT_GESTURE_RIGHT, 1));
  assert(!mosaico_gesture_swipe(&g, MOSAICO_PRODUCT_GESTURE_UP, 1));
  assert(mosaico_gesture_committed(&g) && !mosaico_gesture_rebounded(&g));
  g = gesture(-40, 0, MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  assert(!mosaico_gesture_committed(&g) && mosaico_gesture_rebounded(&g) && g.handled_by_system);
  g = gesture(0, 70, MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT);
  assert(mosaico_gesture_swipe(&g, MOSAICO_PRODUCT_GESTURE_DOWN, 70));
  assert(!mosaico_gesture_committed(&g) && !mosaico_gesture_rebounded(&g));
  assert(!mosaico_gesture_swipe(NULL, MOSAICO_PRODUCT_GESTURE_DOWN, 0));
  assert(!mosaico_gesture_committed(NULL) && !mosaico_gesture_rebounded(NULL));
}

static void test_style_step_wraps_and_ignores_system_gestures(void) {
  uint8_t next = 99;
  mosaico_product_gesture_event_t g = gesture(3, -40, MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT);
  assert(mosaico_gesture_style_step(&g, 3, 0, &next) && next == 1);
  assert(mosaico_gesture_style_step(&g, 3, 2, &next) && next == 0);
  g = gesture(3, 40, MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT);
  assert(mosaico_gesture_style_step(&g, 3, 0, &next) && next == 2);
  assert(mosaico_gesture_style_step(&g, 3, 1, &next) && next == 0);
  next = 99;
  g = gesture(3, 39, MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT);
  assert(!mosaico_gesture_style_step(&g, 3, 0, &next) && next == 99);
  g = gesture(3, -80, MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT);
  assert(!mosaico_gesture_style_step(&g, 1, 0, &next));           /* one style */
  assert(!mosaico_gesture_style_step(&g, 3, 3, &next));           /* out of range */
  g = gesture(3, -80, MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  assert(!mosaico_gesture_style_step(&g, 3, 0, &next));           /* system owned */
  g = gesture(-90, -10, MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT);
  assert(!mosaico_gesture_style_step(&g, 3, 0, &next));           /* horizontal */
  assert(next == 99);
  assert(!mosaico_gesture_style_step(NULL, 3, 0, &next));
  assert(!mosaico_gesture_style_step(&g, 3, 0, NULL));
}

static void test_key_detector_click_double_and_hold_use_spec_timing(void) {
  mosaico_key_detector_t d;
  mosaico_key_detector_init(&d, 0, 0);
  assert(d.hold_ms == MOSAICO_SPEC_KEY_HOLD_MS && d.double_ms == MOSAICO_SPEC_KEY_DBL_WINDOW_MS);
  /* Single click: nothing on release, reported once the window closes. */
  assert(mosaico_key_detector_edge(&d, true, 1000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_pressed(&d));
  assert(mosaico_key_detector_tick(&d, 1100) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 1120) == MOSAICO_KEY_NONE);
  assert(!mosaico_key_detector_pressed(&d));
  assert(mosaico_key_detector_tick(&d, 1120 + MOSAICO_SPEC_KEY_DBL_WINDOW_MS - 1) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 1120 + MOSAICO_SPEC_KEY_DBL_WINDOW_MS) == MOSAICO_KEY_CLICK);
  assert(mosaico_key_detector_tick(&d, 5000) == MOSAICO_KEY_NONE);
  /* Double click: the second release reports, the tick stays quiet. */
  assert(mosaico_key_detector_edge(&d, true, 2000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 2050) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, true, 2200) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 2260) == MOSAICO_KEY_DOUBLE_CLICK);
  assert(mosaico_key_detector_tick(&d, 9000) == MOSAICO_KEY_NONE);
  /* Hold: fires from the tick while down, once; the release is distinct and
   * a pending click from a previous press is dropped. */
  assert(mosaico_key_detector_edge(&d, true, 3000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 3050) == MOSAICO_KEY_NONE);   /* click pending */
  assert(mosaico_key_detector_edge(&d, true, 3100) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 3100 + MOSAICO_SPEC_KEY_HOLD_MS - 1) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 3100 + MOSAICO_SPEC_KEY_HOLD_MS) == MOSAICO_KEY_HOLD);
  assert(mosaico_key_detector_tick(&d, 3100 + MOSAICO_SPEC_KEY_HOLD_MS + 500) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 5000) == MOSAICO_KEY_HOLD_RELEASE);
  assert(mosaico_key_detector_tick(&d, 9000) == MOSAICO_KEY_NONE);
  /* A hold whose edges both land between two ticks is still a hold. */
  assert(mosaico_key_detector_edge(&d, true, 10000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 10000 + MOSAICO_SPEC_KEY_HOLD_MS) == MOSAICO_KEY_HOLD);
  /* Duplicate DOWN and unmatched UP are ignored. */
  assert(mosaico_key_detector_edge(&d, false, 11000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, true, 11000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, true, 11010) == MOSAICO_KEY_NONE);
  assert(d.down_ms == 11000);
  mosaico_key_detector_cancel(&d);
  assert(!mosaico_key_detector_pressed(&d));
  assert(mosaico_key_detector_edge(&d, false, 11100) == MOSAICO_KEY_NONE);
  /* Tick wrap: a deadline across the 32-bit boundary still fires. */
  mosaico_key_detector_init(&d, 0, 0);
  assert(mosaico_key_detector_edge(&d, true, 0xFFFFFF00u) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 0xFFFFFF80u) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 0xFFFFFF80u + 100) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 0xFFFFFF80u + MOSAICO_SPEC_KEY_DBL_WINDOW_MS) == MOSAICO_KEY_CLICK);
}

static void test_key_detector_features_can_be_disabled_or_retimed(void) {
  mosaico_key_detector_t d;
  /* No double-click window: the release itself is the click. */
  mosaico_key_detector_init(&d, 0, MOSAICO_KEY_DETECTOR_DISABLED);
  assert(d.double_ms == 0);
  assert(mosaico_key_detector_edge(&d, true, 100) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 150) == MOSAICO_KEY_CLICK);
  assert(mosaico_key_detector_edge(&d, true, 200) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 250) == MOSAICO_KEY_CLICK);
  /* No hold: a long press is a click on release. */
  mosaico_key_detector_init(&d, MOSAICO_KEY_DETECTOR_DISABLED, MOSAICO_KEY_DETECTOR_DISABLED);
  assert(d.hold_ms == 0);
  assert(mosaico_key_detector_edge(&d, true, 100) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 5000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 5000) == MOSAICO_KEY_CLICK);
  /* Product timings: an 800 ms hold and a 300 ms window. */
  mosaico_key_detector_init(&d, 800, 300);
  assert(mosaico_key_detector_edge(&d, true, 100) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 899) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 900) == MOSAICO_KEY_HOLD);
  assert(mosaico_key_detector_edge(&d, false, 1000) == MOSAICO_KEY_HOLD_RELEASE);
  assert(mosaico_key_detector_edge(&d, true, 2000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 2100) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 2399) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 2400) == MOSAICO_KEY_CLICK);
}

static void test_key_detector_delayed_ticks_preserve_click_and_hold_boundaries(void) {
  mosaico_key_detector_t d;
  /* A new press at or after expiry reports the old click even if no frame
   * ran in between, and remains down as a separate press. Include wrap. */
  const uint32_t starts[] = {1000u, UINT32_MAX - 100u};
  for (unsigned i = 0; i < sizeof starts / sizeof starts[0]; i++) {
    for (uint32_t delay = 0; delay < 2; delay++) {
      mosaico_key_detector_init(&d, 800, 300);
      const uint32_t start = starts[i];
      assert(mosaico_key_detector_edge(&d, true, start) == MOSAICO_KEY_NONE);
      assert(mosaico_key_detector_edge(&d, false, start + 50u) == MOSAICO_KEY_NONE);
      assert(mosaico_key_detector_edge(&d, true, start + 350u + delay) == MOSAICO_KEY_CLICK);
      assert(mosaico_key_detector_pressed(&d));
      assert(mosaico_key_detector_edge(&d, false, start + 400u + delay) == MOSAICO_KEY_NONE);
      assert(mosaico_key_detector_tick(&d, start + 700u + delay) == MOSAICO_KEY_CLICK);
      assert(mosaico_key_detector_tick(&d, start + 800u + delay) == MOSAICO_KEY_NONE);
    }
  }
  /* A second press inside the window can finish after it and still double. */
  mosaico_key_detector_init(&d, 800, 300);
  assert(mosaico_key_detector_edge(&d, true, 1000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 1050) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, true, 1349) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_tick(&d, 1350) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 1400) == MOSAICO_KEY_DOUBLE_CLICK);
  /* A hold recognized only on release consumes the previous pending click,
   * exactly as a hold recognized by tick does. */
  assert(mosaico_key_detector_edge(&d, true, 2000) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 2050) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, true, 2100) == MOSAICO_KEY_NONE);
  assert(mosaico_key_detector_edge(&d, false, 2900) == MOSAICO_KEY_HOLD);
  assert(mosaico_key_detector_tick(&d, 3000) == MOSAICO_KEY_NONE);
}

static void test_activity_payload_routes_only_the_requested_key(void) {
  mosaico_key_detector_t d;
  mosaico_key_detector_init(&d, 0, MOSAICO_KEY_DETECTOR_DISABLED);
  mosaico_product_activity_payload_t a = {
    .x = 1, .y = -1, .source = MOSAICO_PRODUCT_ACTIVITY_KEY, .pressed = 1,
  };
  mosaico_key_action_t action = MOSAICO_KEY_HOLD;
  assert(mosaico_key_detector_activity(&d, &a, 1, 100, &action) && action == MOSAICO_KEY_NONE);
  a.pressed = 0;
  assert(mosaico_key_detector_activity(&d, &a, 1, 150, &action) && action == MOSAICO_KEY_CLICK);
  /* The lock key and touch activity leave the detector alone. */
  a.x = 0; a.pressed = 1;
  assert(!mosaico_key_detector_activity(&d, &a, 1, 200, &action));
  assert(!mosaico_key_detector_pressed(&d));
  a.x = 1; a.source = MOSAICO_PRODUCT_ACTIVITY_TOUCH;
  assert(!mosaico_key_detector_activity(&d, &a, 1, 200, &action));
  assert(!mosaico_key_detector_pressed(&d));
  assert(!mosaico_key_detector_activity(&d, NULL, 1, 200, &action));
  a.source = MOSAICO_PRODUCT_ACTIVITY_KEY;
  assert(mosaico_key_detector_activity(&d, &a, 1, 300, NULL));
  assert(mosaico_key_detector_pressed(&d));
}

int main(void) {
  test_rect_edges_are_half_open_and_padding_is_signed();
  test_small_targets_grow_to_the_spec_minimum_and_large_ones_do_not();
  test_reserved_areas_follow_the_spec_origins();
  test_gesture_predicates_read_direction_travel_and_outcome();
  test_style_step_wraps_and_ignores_system_gestures();
  test_key_detector_click_double_and_hold_use_spec_timing();
  test_key_detector_features_can_be_disabled_or_retimed();
  test_key_detector_delayed_ticks_preserve_click_and_hold_boundaries();
  test_activity_payload_routes_only_the_requested_key();
  puts("touch helpers: 9 tests passed");
  return 0;
}
