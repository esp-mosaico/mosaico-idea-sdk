#include <assert.h>
#include <stdio.h>
#include "mosaico_interaction.h"

static void test_native_origins(void) {
  assert(mosaico_interaction_zone(240, 47) == 'T');
  assert(mosaico_interaction_zone(240, 48) == 'C');
  assert(mosaico_interaction_zone(240, 455) == 'C');
  assert(mosaico_interaction_zone(240, 456) == 'B');
  assert(mosaico_interaction_zone(47, 200) == 'L');
  assert(mosaico_interaction_zone(48, 200) == 'C');
  assert(mosaico_interaction_zone(431, 200) == 'C');
  assert(mosaico_interaction_zone(432, 200) == 'R');
  assert(mosaico_interaction_zone(0, 0) == 'T');
  assert(mosaico_interaction_zone(479, 479) == 'B');
}

static void test_home_origin_and_release_axis(void) {
  assert(mosaico_interaction_classify(240, 455, 0, -80, false, false) == MOSAICO_DRAG_CONTENT);
  assert(mosaico_interaction_classify(240, 456, 0, -52, false, false) == MOSAICO_DRAG_HOME);
  assert(!mosaico_interaction_confirm(MOSAICO_DRAG_HOME, 0, -52));
  assert(mosaico_interaction_confirm(MOSAICO_DRAG_HOME, 0, -53));
  assert(!mosaico_interaction_confirm(MOSAICO_DRAG_HOME, 90, -53));
  assert(!mosaico_interaction_confirm(MOSAICO_DRAG_HOME, 0, 53));
  assert(mosaico_interaction_classify(240, 470, 80, -5, false, false) == MOSAICO_DRAG_REJECTED);
}

static void test_panel_and_modal_ownership(void) {
  assert(mosaico_interaction_classify(240, 30, 0, 80, false, false) == MOSAICO_DRAG_PANEL);
  assert(!mosaico_interaction_confirm(MOSAICO_DRAG_PANEL, 0, 52));
  assert(mosaico_interaction_confirm(MOSAICO_DRAG_PANEL, 0, 53));
  assert(!mosaico_interaction_confirm(MOSAICO_DRAG_PANEL, 80, 53));
  assert(mosaico_interaction_classify(240, 220, 0, -180, false, true) == MOSAICO_DRAG_CONTENT);
  assert(mosaico_interaction_classify(4, 220, 0, -80, false, true) == MOSAICO_DRAG_CONTENT);
  assert(mosaico_interaction_classify(240, 220, -80, 0, true, false) == MOSAICO_DRAG_CONTENT);
  assert(mosaico_interaction_classify(240, 470, 0, -53, true, true) == MOSAICO_DRAG_HOME);
}

static void test_app_commit_and_short_drag(void) {
  assert(mosaico_interaction_classify(240, 240, 19, 0, false, false) == MOSAICO_DRAG_PENDING);
  assert(mosaico_interaction_classify(240, 240, 20, 0, false, false) == MOSAICO_DRAG_MODE);
  assert(!mosaico_interaction_confirm(MOSAICO_DRAG_MODE, 79, 0));
  assert(mosaico_interaction_confirm(MOSAICO_DRAG_MODE, 80, 0));
  assert(mosaico_interaction_confirm(MOSAICO_DRAG_MODE, -80, 0));
  assert(!mosaico_interaction_confirm(MOSAICO_DRAG_MODE, 80, 100));
  assert(mosaico_interaction_classify(240, 47, 100, 0, false, false) == MOSAICO_DRAG_REJECTED);
}

static void test_one_threshold_per_cycle(void) {
  bool cued = false;
  assert(!mosaico_interaction_threshold(&cued, false));
  assert(mosaico_interaction_threshold(&cued, true));
  assert(!mosaico_interaction_threshold(&cued, false));
  assert(!mosaico_interaction_threshold(&cued, true));
  assert(!mosaico_interaction_threshold(&cued, true));
  cued = false;
  assert(mosaico_interaction_threshold(&cued, true));
}

static void test_detents_do_not_repeat_in_one_band(void) {
  mosaico_interaction_detent_t context;
  bool crossed;
  mosaico_interaction_detent_init(&context, 21);
  for (int value = 22; value < 30; ++value) {
    assert(mosaico_interaction_detent(&context, value, 0, true, &crossed) == value);
    assert(!crossed);
  }
  assert(mosaico_interaction_detent(&context, 30, 0, true, &crossed) == 30 && crossed);
  assert(mosaico_interaction_detent(&context, 39, 0, true, &crossed) == 39 && !crossed);
  assert(mosaico_interaction_detent(&context, 29, 0, true, &crossed) == 29 && crossed);
}

static void test_midpoint_pointer_hysteresis_and_keyboard(void) {
  mosaico_interaction_detent_t context;
  bool crossed;
  mosaico_interaction_detent_init(&context, 48);
  assert(mosaico_interaction_detent(&context, 49, 0, true, &crossed) == 50 && crossed);
  assert(mosaico_interaction_detent(&context, 48, 0, true, &crossed) == 50 && !crossed);
  assert(mosaico_interaction_detent(&context, 52, 0, true, &crossed) == 50 && !crossed);
  assert(mosaico_interaction_detent(&context, 53, 0, true, &crossed) == 53 && !context.snapped);
  assert(mosaico_interaction_detent(&context, 51, 0, false, &crossed) == 51);
  assert(!context.snapped);
}

static void test_edge_raw_can_escape_midpoint(void) {
  mosaico_interaction_detent_t context;
  bool crossed, saw_snap = false;
  int raw = 4800, shown = 48;
  mosaico_interaction_detent_init(&context, shown);
  for (int i = 0; i < 20; ++i) {
    raw = mosaico_interaction_edge_raw(raw, -1, 10);
    shown = mosaico_interaction_detent(&context, (raw + 50) / 100, 10, true, &crossed);
    if (context.snapped) saw_snap = true;
  }
  assert(saw_snap && raw == 5440 && shown == 54 && !context.snapped);
}

static void test_edge_limits_without_hidden_overscroll(void) {
  mosaico_interaction_detent_t context;
  bool crossed;
  mosaico_interaction_detent_init(&context, 12);
  assert(mosaico_interaction_detent(&context, -20, 10, true, &crossed) == 10);
  assert(mosaico_interaction_detent(&context, -20, 0, true, &crossed) == 0);
  assert(mosaico_interaction_detent(&context, 160, 0, true, &crossed) == 100);
  assert(mosaico_interaction_edge_raw(1000, 100, 10) == 1000);
  assert(mosaico_interaction_edge_raw(1000, -1, 10) == 1032);
  assert(mosaico_interaction_edge_raw(0, 100, 0) == 0);
  assert(mosaico_interaction_edge_raw(10000, -100, 0) == 10000);
  assert(mosaico_interaction_edge_raw(10000, 1, 0) == 9968);
}

static void test_wider_edge_start(void) {
  for (int x=12; x<48; x+=12) {
    assert(mosaico_interaction_classify(x,200,0,-11,false,false)==MOSAICO_DRAG_PENDING);
    assert(mosaico_interaction_classify(x,200,4,-12,false,false)==MOSAICO_DRAG_BRIGHTNESS);
    assert(mosaico_interaction_classify(479-x,200,4,12,false,false)==MOSAICO_DRAG_VOLUME);
    assert(mosaico_interaction_classify(x,200,24,3,false,false)==MOSAICO_DRAG_MODE);
    assert(mosaico_interaction_classify(479-x,200,-24,3,false,false)==MOSAICO_DRAG_MODE);
    assert(mosaico_interaction_classify(x,200,0,-12,false,true)==MOSAICO_DRAG_CONTENT);
  }
  assert(mosaico_interaction_classify(48,200,0,-12,false,false)==MOSAICO_DRAG_PENDING);
  assert(mosaico_interaction_classify(48,200,0,-24,false,false)==MOSAICO_DRAG_CONTENT);
  assert(mosaico_interaction_classify(24,30,0,12,false,false)==MOSAICO_DRAG_PENDING);
  assert(mosaico_interaction_classify(24,470,0,-12,false,false)==MOSAICO_DRAG_PENDING);
}

int main(void) {
  test_wider_edge_start();
  test_native_origins();
  test_home_origin_and_release_axis();
  test_panel_and_modal_ownership();
  test_app_commit_and_short_drag();
  test_one_threshold_per_cycle();
  test_detents_do_not_repeat_in_one_band();
  test_midpoint_pointer_hysteresis_and_keyboard();
  test_edge_raw_can_escape_midpoint();
  test_edge_limits_without_hidden_overscroll();
  puts("interaction policy: 10 behavioral tests passed");
  return 0;
}
