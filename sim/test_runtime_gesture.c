#include <assert.h>
#include <stdio.h>
#include "../components/mosaico_core/src/mosaico_runtime_gesture.c"

static void reset(void) {
  memset(&R,0,sizeof R); memset(&E,0,sizeof E); memset(&s_gesture,0,sizeof s_gesture);
  adapter=(adapter_t){.mode_count=3};
  R.ad=&adapter;
  R.st.bri=100; R.st.vol=50;
}
static void touch(int x,int y,bool down,uint32_t now) { mosaico_rt_touch(x,y,down,now); }
/* GSP's page flow or drawer settling a stroke it owned, as the UI seam
 * reports it (MOSAICO_UI_EV_NAV_*). */
static void mode_committed(int direction,uint32_t now) {
  runtime_gesture_native_outcome(MOSAICO_UI_EV_NAV_MODE_COMMITTED,direction,now);
}
static void mode_rebounded(uint32_t now) {
  runtime_gesture_native_outcome(MOSAICO_UI_EV_NAV_MODE_REBOUNDED,0,now);
}
static void panel_released(bool open,uint32_t now) {
  runtime_gesture_native_outcome(MOSAICO_UI_EV_NAV_PANEL_RELEASED,open,now);
}

static void test_new_touch_cancels_pending_click_once_even_when_owned(void) {
  reset(); E.pending_click=true; E.controls=true; E.voice=true;
  touch(240,240,true,100); assert(!E.pending_click && E.pending_cancel==1);
  touch(240,200,true,150); touch(240,200,false,200);
  assert(E.pending_cancel==1 && E.voice_cancel==0 && E.voice);
  E.controls=false; E.activation=true; E.pending_click=true;
  touch(240,200,true,300); touch(240,210,true,350); touch(240,210,false,400);
  assert(!E.pending_click && E.pending_cancel==2);
}

static void test_voice_backdrop_tap_never_reaches_app(void) {
  reset(); E.voice=true;
  touch(240,100,true,100); touch(243,103,false,200);
  assert(E.voice && E.voice_cancel==0 && E.taps==0 && E.raw_down==0 && E.raw_up==0);
  reset(); E.reply=true;
  touch(240,100,true,100); touch(240,100,false,200);
  assert(E.reply && E.voice_cancel==0 && E.taps==0);
}

static void test_each_navigation_cancel_preserves_voice(void) {
  const int points[][4]={{350,150,290,150},{240,470,240,418},{240,18,240,70}};
  for (unsigned i=0;i<3;i++) {
    reset(); E.voice=true;
    touch(points[i][0],points[i][1],true,100);
    touch(points[i][2],points[i][3],true,200);
    assert(E.preview && E.voice && E.voice_cancel==0);
    touch(points[i][2],points[i][3],false,300);
    if (i==0) mode_rebounded(350);
    else if (i==2) panel_released(false,350);
    assert(E.voice && !E.preview && E.voice_cancel==0 && E.mode==0 && E.home==0 && !R.st.panel_open);
  }
}

static void test_each_navigation_ends_voice_only_on_confirmed_release(void) {
  const int points[][4]={{350,150,270,150},{240,470,240,417},{240,18,240,71}};
  for (unsigned i=0;i<3;i++) {
    reset(); E.voice=true;
    touch(points[i][0],points[i][1],true,100);
    touch(points[i][2],points[i][3],true,200);
    assert(E.preview && E.voice && E.voice_cancel==0);
    touch(points[i][2],points[i][3],false,300);
    if (i!=1) {
      /* A page swipe or a pull is GSP's: its release waits for GSP's outcome. */
      assert(E.preview && E.voice && E.voice_cancel==0);
      if (i==0) mode_committed(-1,350); else panel_released(true,350);
    }
    assert(!E.voice && !E.preview && E.voice_cancel==1);
    assert(i==0 ? E.mode==1 : i==1 ? E.home==1 : R.st.panel_open);
    assert(E.ticks==1 && E.clicks==0);   /* One detent only after confirmed navigation. */
  }
}

static void test_retreat_and_interrupt_restore_preview_without_cancel(void) {
  reset(); E.voice=true;
  touch(350,150,true,100); touch(250,150,true,200); touch(310,150,true,250);
  touch(310,150,false,300);
  mode_rebounded(350);                              /* GSP's page flow springs back. */
  assert(E.voice && E.voice_cancel==0 && !E.preview && E.mode==0);
  touch(350,150,true,400); touch(250,150,true,500);
  runtime_gesture_interrupt_for_key(550);
  assert(E.voice && !E.preview && E.voice_cancel==0);
  touch(250,150,false,600);
  assert(E.mode==0 && E.voice_cancel==0);
}

static void test_ready_reply_clears_only_when_navigation_commits(void) {
  reset(); E.reply=true;
  touch(240,470,true,100); touch(240,418,true,200); touch(240,418,false,300);
  assert(E.reply && E.voice_cancel==0);
  touch(240,470,true,400); touch(240,417,true,500); touch(240,417,false,600);
  assert(!E.reply && E.voice_cancel==1 && E.home==1);
}

static void test_single_app_and_content_scroll_keep_voice(void) {
  reset(); E.voice=true; adapter.mode_count=1;
  touch(350,150,true,100); touch(250,150,true,200);
  assert(!E.preview);                               /* One page previews nothing. */
  touch(250,150,false,300);
  mode_rebounded(350);
  assert(E.voice && E.voice_cancel==0 && E.mode==0 && !E.preview);
  touch(240,400,true,400); touch(240,320,true,500); touch(240,320,false,600);
  assert(E.voice && E.home==0 && E.unconsumed==1);
}

static void test_product_voice_ui_keeps_its_own_touch_cycle(void) {
  reset(); E.voice=true; E.product_voice_ui=true;
  touch(240,150,true,100); touch(240,150,false,200);
  assert(E.raw_down==1 && E.raw_up==1 && E.taps==1 && E.voice_cancel==0);
}

static void test_endpoint_hud_and_feedback_are_bounded(void) {
  reset(); E.voice=true;
  touch(6,200,true,100); touch(6,160,true,200);
  assert(E.hud==1 && E.hud_value==100 && E.ticks==1 && E.brightness_writes==0);
  touch(6,140,true,250); assert(E.ticks==1);
  touch(6,190,true,300); assert(E.ticks==2 && R.st.bri==84);
  touch(6,130,true,350); assert(E.ticks==2 && R.st.bri==100);
  touch(6,130,false,400);
  assert(E.voice && E.voice_cancel==0 && !E.preview && R.hud_hide_ms>400);
  touch(6,200,true,500); touch(6,160,true,600);
  assert(E.ticks==3); touch(6,160,false,700);
}

static void test_volume_zero_and_brightness_min_keep_session(void) {
  reset(); E.voice=true; R.st.speaker_muted=true;
  touch(474,200,true,100); touch(474,240,true,200);
  assert(E.hud==1 && E.hud_volume && E.hud_value==0 && E.ticks==1 && E.volume_writes==0);
  touch(474,300,true,250); touch(474,300,false,300);
  assert(E.voice && E.voice_cancel==0 && E.ticks==1);
  R.st.bri=10;
  touch(6,200,true,400); touch(6,240,true,500);
  assert(E.hud_value==10 && E.ticks==2 && !E.hud_volume && E.brightness_writes==0);
  touch(6,240,false,600); assert(E.voice && E.voice_cancel==0);
}

/* GSP's page flow owns a page swipe: the runtime shows the dots and the
 * home bar and previews the navigation, but moves nothing, and learns how
 * the swipe ended from GSP. */
static void test_page_swipe_belongs_to_gsps_page_flow(void) {
  reset(); E.voice=true;
  touch(300,200,true,100);
  touch(240,200,true,150);
  assert(E.dots==1 && E.preview && E.last_dx==0);
  touch(345,200,true,200);
  assert(E.last_dx==0 && E.dots==1);
  touch(345,200,false,250);
  assert(E.mode==0 && E.preview && E.notifies==0);    /* Waiting for GSP. */
  mode_rebounded(300);
  assert(E.mode==0 && E.voice && !E.preview);
  assert(E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  touch(300,200,true,400); touch(200,200,true,450); touch(200,200,false,500);
  mode_committed(-1,550);
  assert(E.mode==1 &&
         E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED);
  assert(E.ticks==1 && E.clicks==0);   /* Rebound is silent; the committed page ticks once. */
}

/* Mixed-axis strokes must never translate a live GSP page twice. */
static void test_gsp_page_stays_live_during_gestures(void) {
  reset();
  /* Clearly horizontal, then vertical: content scrolling owns this cycle. */
  touch(240,240,true,100); touch(248,240,true,120); touch(248,290,true,140);
  assert(E.last_dx==0);
  touch(248,290,false,160);
  /* Left edge band: the same shape becomes a brightness adjustment. */
  reset(); R.st.bri=50;
  touch(20,240,true,200); touch(28,240,true,220); touch(28,290,true,240);
  assert(E.brightness_writes>0);
  touch(28,290,false,260);
  /* A tap with minor movement never reaches the lock. */
  reset();
  touch(240,240,true,300); touch(248,240,true,320); touch(248,240,false,340);
  assert(E.taps==1);
  /* GSP owns page motion. */
  reset();
  touch(300,240,true,400); touch(240,240,true,420);
  assert(E.last_dx==0 && E.dots==1);
  /* Home stays on the live GSP page until commit. */
  reset();
  touch(240,470,true,500); touch(240,440,true,520);
  assert(E.last_dx == 0);
}

/* GSP settles a released stroke within 220 ms. One whose outcome never
 * arrives rebounded: the tick ends it at NATIVE_OUTCOME_MS, so neither the
 * preview nor the product's notification is left pending. An outcome that
 * arrives later still applies: the state follows what is on screen. */
static void test_a_stroke_gsp_never_settles_rebounds_at_the_deadline(void) {
  reset(); E.voice=true;
  touch(300,200,true,100); touch(200,200,true,150); touch(200,200,false,200);
  runtime_gesture_tick(200+NATIVE_OUTCOME_MS-1);
  assert(E.preview && E.notifies==0);
  runtime_gesture_tick(200+NATIVE_OUTCOME_MS);
  assert(!E.preview && E.mode==0 && E.voice &&
         E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  mode_committed(-1,800);
  assert(E.mode==1);
  reset();
  touch(240,18,true,100); touch(240,90,true,150); touch(240,90,false,200);
  assert(E.panel_pulls==1);
  runtime_gesture_tick(200+NATIVE_OUTCOME_MS);
  assert(!R.st.panel_open && E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
}

static void test_wide_edges_trigger_early_and_keep_axis_ownership(void) {
  reset(); R.st.bri=50;
  touch(36,200,true,100); touch(40,189,true,120);
  assert(E.hud==0);
  touch(40,188,true,140);
  assert(E.hud>=1 && !E.hud_volume && E.brightness_writes>0);
  touch(160,150,true,160);
  assert(E.brightness_writes>0 && E.mode==0);
  touch(160,150,false,180);
  reset();
  touch(444,200,true,200); touch(440,188,true,220);
  assert(E.hud>=1 && E.hud_volume && E.volume_writes>0);
  touch(440,188,false,240);
  reset();
  touch(36,200,true,300); touch(140,204,true,320);
  assert(E.hud==0 && E.dots==1);                    /* A page swipe, GSP's. */
  touch(140,204,false,340);
  mode_committed(1,400);
  assert(E.mode==1 && E.hud==0);
}

/* Every release tells the product what the runtime did with the drag. The
 * rebounded case is the one a product cannot infer: a press that moved past
 * the axis lock but not past the commit threshold changes nothing on screen
 * and never reaches on_tap, so the outcome is its only delivery. */
static void test_every_release_reports_its_outcome(void) {
  /* Page swipe: GSP's page flow commits or rebounds it, and its outcome is
   * the release's notification. */
  reset();
  touch(300,200,true,100); touch(200,200,true,200); touch(200,200,false,300);
  assert(E.notifies==0);
  mode_committed(-1,350);
  assert(E.mode==1 && E.notifies==1 && E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED);
  touch(300,200,true,400); touch(260,200,true,500); touch(260,200,false,600);
  mode_rebounded(650);
  assert(E.mode==1 && E.notifies==2 && E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  /* A single-page product never commits, so its page drags always rebound. */
  reset(); adapter.mode_count=1;
  touch(300,200,true,100); touch(150,200,true,200); touch(150,200,false,300);
  mode_rebounded(350);
  assert(E.mode==0 && E.notifies==1 && E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  /* Home: committed past 53 px up, rebounded below. */
  reset();
  touch(240,470,true,100); touch(240,417,true,200); touch(240,417,false,300);
  assert(E.home==1 && E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED);
  touch(240,470,true,400); touch(240,440,true,500); touch(240,440,false,600);
  assert(E.home==1 && E.notifies==2 &&
         E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  /* Control centre: GSP's drawer opens or falls back. */
  reset();
  touch(240,18,true,100); touch(240,50,true,200); touch(240,50,false,300);
  panel_released(false,350);
  assert(!R.st.panel_open && E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED);
  touch(240,18,true,400); touch(240,71,true,500); touch(240,71,false,600);
  panel_released(true,650);
  assert(R.st.panel_open && E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED);
  /* Edge bands adjust; a vertical drag in the content area is the product's. */
  reset(); R.st.bri=50;
  touch(20,240,true,100); touch(24,200,true,200); touch(24,200,false,300);
  assert(E.brightness_writes>0 && E.consumed==1 &&
         E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_ADJUSTED);
  touch(240,400,true,400); touch(240,320,true,500); touch(240,320,false,600);
  assert(E.unconsumed==1 && E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT);
}

static void test_edge_follow_is_continuous_across_midpoint(void) {
  reset(); R.st.vol=45;
  touch(464,280,true,100); touch(464,268,true,200);
  assert(R.st.vol==49 && E.hud_level==4884);
  touch(464,265,true,220);
  assert(R.st.vol==50 && E.hud_level==4980);
  touch(464,261,true,240);
  assert(R.st.vol==51 && E.hud_level==5108);
  touch(464,258,true,260);
  assert(R.st.vol==52 && E.hud_level==5204);
  /* A small reversal takes effect immediately, without midpoint stickiness. */
  touch(464,261,true,280);
  assert(R.st.vol==51 && E.hud_level==5108);
  unsigned writes=E.volume_writes;
  touch(464,260,true,300);
  assert(R.st.vol==51 && E.hud_level==5140 && E.volume_writes==writes);
  touch(464,260,false,320);
  assert(!R.st.speaker_muted && E.voice_cancel==0);
}

static void test_edge_sampling_density_does_not_change_adjustment(void) {
  reset(); R.st.vol=45;
  touch(464,280,true,100); touch(464,249,true,200);
  uint16_t sparse=E.hud_level;
  uint8_t value=R.st.vol;
  reset(); R.st.vol=45;
  touch(464,280,true,100);
  for (int y=279;y>=249;y--) touch(464,y,true,100+(280-y)*5);
  assert(E.hud_level==sparse && R.st.vol==value && value==55);
}

/* A voice event can raise the guide or the activation card while a system
 * gesture owns the finger. The gesture ends as a cancel, releasing its HUD,
 * snapshot, panel drag and preview, and the overlay only gets the next press. */
static void test_overlay_raised_mid_gesture_ends_it_cleanly(void) {
  reset(); R.st.bri=50;
  touch(20,240,true,100); touch(24,200,true,200);
  assert(E.brightness_writes>0 && R.hud_hide_ms==0);
  const unsigned offered=E.guide_calls;           /* The press was offered once. */
  E.guide=true;
  touch(24,180,true,300);
  assert(R.hud_hide_ms>300 && E.guide_calls==offered);
  assert(E.last_outcome==MOSAICO_PRODUCT_GESTURE_OUTCOME_ADJUSTED);
  const unsigned writes=E.brightness_writes;
  touch(24,100,true,400);
  assert(E.brightness_writes==writes && E.guide_calls==offered);
  touch(24,100,false,500);
  assert(E.raw_down==1 && E.raw_up==1 && E.guide_calls==offered);
  touch(240,240,true,600);                          /* A new press: the guide's. */
  assert(E.guide_calls==offered+1 && E.raw_down==1);
  touch(240,240,false,700);

  /* A page swipe is GSP's page flow, which reports the stroke's end itself:
   * the runtime drops its preview and leaves the rest of the contact dead. */
  reset();
  touch(300,200,true,100); touch(240,200,true,150);
  assert(E.dots==1 && E.preview);
  const unsigned activation_offered=E.activation_calls;
  E.activation=true;
  touch(230,200,true,200);
  assert(!E.preview && E.activation_calls==activation_offered);
  touch(160,200,true,250); touch(160,200,false,300);
  assert(E.mode==0 && E.taps==0 && E.notifies==0);  /* Nothing commits under it. */

  reset();
  touch(240,18,true,100); touch(240,60,true,200);
  assert(E.panel_pulls==1 && E.preview);
  E.guide=true;
  touch(240,90,true,300);
  assert(!E.preview && !R.st.panel_open);
  touch(240,120,false,400);
  assert(!R.st.panel_open);

  /* Released between two samples: the pending tap is not delivered under
   * the overlay either. */
  reset();
  touch(240,240,true,100);
  const unsigned tap_offered=E.guide_calls;
  E.guide=true;
  touch(240,240,false,200);
  assert(E.taps==0 && E.raw_up==1 && E.guide_calls==tap_offered);
}

static void test_edge_adjustments_report_their_values(void) {
  reset(); R.st.bri=50;
  touch(20,240,true,100); touch(24,200,true,200);
  assert(E.value_events>0 && E.value_type==MOSAICO_PRODUCT_EVENT_BRIGHTNESS);
  assert(E.value==R.st.bri && E.value_previous!=E.value);
  touch(24,200,false,300);
  reset(); R.st.vol=45;
  touch(464,280,true,100); touch(464,249,true,200);
  assert(E.value_type==MOSAICO_PRODUCT_EVENT_VOLUME && E.value==55 && R.st.vol==55);
  touch(464,249,false,300);
}

/* A touch wakes the screen even when it went dark under the guide or the
 * activation card: the overlay must not take the waking press. */
static void test_touch_wakes_before_any_overlay(void) {
  reset(); R.st.off=true; E.guide=true;
  const unsigned offered=E.guide_calls;
  touch(240,240,true,100);
  assert(!R.st.off && E.guide_calls==offered);
  touch(260,240,true,150); touch(260,240,false,200);
  assert(E.guide_calls==offered && E.taps==0);      /* The waking contact is swallowed. */
  touch(240,240,true,300);                          /* The next press is the guide's. */
  assert(E.guide_calls==offered+1);
  touch(240,240,false,350);
}

/* A navigation from outside the touch (the lock key's delayed click, a
 * product event) settles under a finger that stays down: the rest of that
 * contact is dead, not a second press. */
static void test_outside_settle_keeps_the_finger_dead(void) {
  reset();
  touch(240,240,true,100); touch(243,240,true,150);
  assert(E.raw_down==1);
  gesture_cancel_and_settle(200,false);             /* e.g. mosaico_rt_go_home() */
  touch(246,240,true,250);
  assert(E.raw_down==1);
  touch(246,240,false,300);
  assert(E.taps==0 && E.raw_up==1);
  touch(240,240,true,400); touch(240,240,false,450);  /* A fresh tap works again. */
  assert(E.taps==1 && E.raw_down==2);
}

static void test_pointer_query_tracks_clamped_samples_under_overlays(void) {
  reset();
  int16_t x = -1, y = -1;
  assert(!mosaico_rt_pointer_sample(&x, &y));
  E.activation = true;
  touch(-100, 999, true, 100);
  assert(mosaico_rt_pointer_sample(&x, &y) && x == 0 && y == 479);
  touch(123, 234, true, 120);
  assert(mosaico_rt_pointer_sample(&x, &y) && x == 123 && y == 234);
  touch(124, 235, false, 140);
  assert(!mosaico_rt_pointer_sample(&x, &y) && x == 124 && y == 235);
  assert(!mosaico_rt_pointer_sample(NULL, NULL));
  assert(E.taps == 0);
}

int main(void) {
  test_pointer_query_tracks_clamped_samples_under_overlays();
  test_edge_follow_is_continuous_across_midpoint();
  test_edge_sampling_density_does_not_change_adjustment();
  test_every_release_reports_its_outcome();
  test_wide_edges_trigger_early_and_keep_axis_ownership();
  test_page_swipe_belongs_to_gsps_page_flow();
  test_a_stroke_gsp_never_settles_rebounds_at_the_deadline();
  test_gsp_page_stays_live_during_gestures();
  test_new_touch_cancels_pending_click_once_even_when_owned();
  test_voice_backdrop_tap_never_reaches_app();
  test_each_navigation_cancel_preserves_voice();
  test_each_navigation_ends_voice_only_on_confirmed_release();
  test_retreat_and_interrupt_restore_preview_without_cancel();
  test_ready_reply_clears_only_when_navigation_commits();
  test_single_app_and_content_scroll_keep_voice();
  test_product_voice_ui_keeps_its_own_touch_cycle();
  test_endpoint_hud_and_feedback_are_bounded();
  test_volume_zero_and_brightness_min_keep_session();
  test_overlay_raised_mid_gesture_ends_it_cleanly();
  test_edge_adjustments_report_their_values();
  test_touch_wakes_before_any_overlay();
  test_outside_settle_keeps_the_finger_dead();
  puts("runtime gesture: 22 behavioral tests passed");
  return 0;
}
