/* Exercise the real GSP entry, runtime initialization and product owner.
 * The UI and board hooks are inert; callbacks run on a separate render thread. */
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include "mosaico_gsp_ui.h"
#include "mosaico_runtime_internal.h"
#include "mosaico_ui_gsp.h"
#include "mosaico_scheduler_internal.h"

mosaico_runtime_state_t R;
static esp_gsp_timer_cb_t s_tick;
static esp_gsp_pointer_observer_cb_t s_pointer;
static esp_gsp_event_cb_t s_event;
static pthread_t s_render;
static uint32_t s_now = 100;
static unsigned s_starts, s_updates, s_events, s_frames, s_keys, s_pointers, s_ui_events;
static uint32_t s_product_state = 42;
static bool s_pumped;
static bool s_voice, s_pairing, s_guide, s_activation, s_panel_detail;
static unsigned s_scene_events;
static bool s_stage_watch;
static void on_render(void) { assert(pthread_equal(pthread_self(), s_render)); }
static void started(void *ctx) { on_render(); assert(ctx == &s_product_state); assert(*(uint32_t *)ctx == 42); s_starts++; }
static void updated(const mosaico_ctx_t *ctx) { (void)ctx; on_render(); assert(s_starts == 1); s_updates++; }
static void event_received(void *ctx, const mosaico_product_event_t *event) { (void)ctx; on_render(); assert(event->type == MOSAICO_PRODUCT_EVENT_NETWORK); s_events++; }
static bool scene_event(void *ctx, const mosaico_ctx_t *ui, const struct esp_gsp_event *event) {
  (void)ctx; (void)ui; on_render(); assert(event); ++s_scene_events; return true;
}
static void frame(void *ctx, const mosaico_ctx_t *ui, uint32_t now, uint32_t elapsed) { (void)ctx; (void)ui; (void)now; (void)elapsed; on_render(); s_frames++; }
static void pump_before(uint32_t now) {
  on_render(); assert(s_starts == 1 && s_updates >= 1);
  if (!s_pumped) { mosaico_product_event_t event; mosaico_product_event_init(&event, MOSAICO_PRODUCT_EVENT_NETWORK, now); assert(mosaico_rt_product_dispatch(&event)); s_pumped = true; }
}
static void *render(void *arg) {
  s_render = pthread_self(); s_tick(arg, NULL); s_now += 50; s_tick(arg, NULL);
  esp_gsp_event_t event = {0};
  /* A click release arms the GSP observation window without navigating. */
  s_stage_watch = true;
  assert(runtime_product_scene_event(&event));
  R.st.off = true; assert(!runtime_product_scene_event(&event)); R.st.off = false;
  R.st.boot_stage = 2; assert(!runtime_product_scene_event(&event)); R.st.boot_stage = 0;
  R.st.panel_open = true; assert(!runtime_product_scene_event(&event)); R.st.panel_open = false;
  R.panel_motion_settle_ms = 100; assert(!runtime_product_scene_event(&event)); R.panel_motion_settle_ms = 0;
  s_voice = true; assert(!runtime_product_scene_event(&event)); s_voice = false;
  s_pairing = true; assert(!runtime_product_scene_event(&event)); s_pairing = false;
  s_guide = true; assert(!runtime_product_scene_event(&event)); s_guide = false;
  s_activation = true; assert(!runtime_product_scene_event(&event)); s_activation = false;
  assert(runtime_product_scene_event(&event));
  /* Baseline-key products still own a modal's complete key cycle, even
   * while GSP is settling the click that opened it. System covers win. */
  assert(!product_can_own_lock_key());
  mosaico_rt_set_product_modal(true);
  assert(product_can_own_lock_key());
  s_guide = true; assert(!product_can_own_lock_key()); s_guide = false;
  s_voice = true; assert(!product_can_own_lock_key()); s_voice = false;
  s_pairing = true; assert(!product_can_own_lock_key()); s_pairing = false;
  R.st.off = true; assert(!product_can_own_lock_key()); R.st.off = false;
  mosaico_rt_set_product_modal(false);
  assert(!product_can_own_lock_key());
  assert(!runtime_product_panel_scene_event(&event));
  R.st.panel_open = true;
  assert(runtime_product_panel_scene_event(&event));
  s_panel_detail = true; assert(!runtime_product_panel_scene_event(&event)); s_panel_detail = false;
  R.panel_motion_settle_ms = 1; assert(!runtime_product_panel_scene_event(&event)); R.panel_motion_settle_ms = 0;
  s_guide = true; assert(!runtime_product_panel_scene_event(&event)); s_guide = false;
  R.st.panel_open = false;
  runtime_product_stop(); assert(!runtime_product_scene_event(&event));
  assert(s_scene_events == 3u);
  return NULL;
}

esp_gsp_err_t esp_gsp_on_event(esp_gsp_handle_t ui, esp_gsp_event_cb_t callback, void *ctx) { (void)ui; (void)ctx; s_event = callback; return ESP_GSP_OK; }
esp_gsp_err_t esp_gsp_set_pointer_observer(esp_gsp_handle_t ui, esp_gsp_pointer_observer_cb_t callback, void *ctx) { (void)ui; (void)ctx; s_pointer = callback; return ESP_GSP_OK; }
void *esp_gsp_timer_create(esp_gsp_handle_t ui, uint32_t interval, esp_gsp_timer_cb_t callback, void *ctx) { (void)ui; (void)ctx; assert(interval == 10); s_tick = callback; return &s_tick; }
uint32_t mosaico_ui_clock_ms(void) { return s_now; }
uint32_t runtime_now(void) { return s_now; }
void runtime_core_init(uint32_t now) { (void)now; memset(&R, 0, sizeof R); }
mosaico_ctx_t ctx_now(void) { mosaico_ctx_t ctx = {0}; return ctx; }
void mosaico_rt_tick(uint32_t now) { on_render(); product_content_scheduler(now); }
void mosaico_rt_key(uint8_t key, bool pressed, uint32_t now) { (void)key; (void)pressed; (void)now; on_render(); assert(s_starts == 1); s_keys++; }
void mosaico_rt_boot_begin(bool provisioned, uint32_t now) { (void)provisioned; (void)now; on_render(); assert(s_starts == 1); }
void mosaico_rt_touch(int16_t x, int16_t y, bool pressed, uint32_t now) { (void)x; (void)y; (void)pressed; (void)now; s_pointers++; }
void mosaico_ui_gsp_pointer(int32_t x, int32_t y, bool pressed, uint32_t now) { (void)x; (void)y; (void)pressed; (void)now; }
void mosaico_ui_gsp_event(const esp_gsp_event_t *event) { (void)event; s_ui_events++; }
void mosaico_ui_gsp_tick(uint32_t now) { (void)now; }
void mosaico_ui_gsp_trace(const char *format, ...) { (void)format; }
void mosaico_hw_set_wake_allowed(bool value) { (void)value; }
void mosaico_hw_set_manual_voice_allowed(bool value) { (void)value; }
void mosaico_hw_set_voice_processing_allowed(bool value) { (void)value; }
void mosaico_hw_set_backlight(uint8_t value) { (void)value; }
void mosaico_hw_set_volume(uint8_t value) { (void)value; }
bool mosaico_hw_restore(mosaico_state_t *state) { (void)state; return false; }
uint8_t runtime_effective_volume(void) { return 50; }
uint8_t panel_opa_settled_pct(void) { return 100; }
uint8_t panel_opa_motion_pct(void) { return 100; }
void chrome_panel_model(mosaico_ui_panel_t *model) { memset(model, 0, sizeof *model); }
void chrome_panel_ready(void) {}
void chrome_panel_set(bool open, uint32_t now) { (void)now; R.st.panel_open = open; }
void mosaico_private_scheduler_init(uint32_t now) { (void)now; on_render(); }
void mosaico_private_scheduler_stop(void) { on_render(); }
void runtime_voice_init(void) {}
void runtime_voice_stop(void) {}
void runtime_keys_reset(void) {}
void chrome_guide_built(void) {}
void chrome_status_build(void) {}
void chrome_status_refresh(uint32_t now) { (void)now; }
bool mosaico_ui_build(void *ui, const mosaico_ui_init_t *init) { (void)ui; (void)init; on_render(); return true; }
void mosaico_ui_status_build(void) {}
void mosaico_ui_stage_capture(uint32_t now) { (void)now; }
bool mosaico_ui_stage_busy(void) { return s_stage_watch; }
bool mosaico_ui_stage_product_input_ready(void) { return true; }
bool runtime_gesture_active(void) { return false; }
bool runtime_gesture_scene_input_allowed(void) { return true; }
bool runtime_gesture_content_swipe_active(void) { return false; }
bool chrome_guide_visible(void) { return s_guide; }
bool chrome_panel_is_detail(void) { return s_panel_detail; }
bool runtime_panel_controls_live(void) { return R.st.panel_open && !R.panel_motion_settle_ms; }
bool runtime_voice_activation_visible(void) { return s_activation; }
bool runtime_voice_overlay_visible(void) { return s_voice; }
bool runtime_pairing_visible(void) { return s_pairing; }
void gesture_cancel_and_settle(uint32_t now, bool commit) { (void)now; (void)commit; }
void chrome_panel_refresh(void) {}
void mosaico_ui_stage_invalidate_page(uint32_t now) { (void)now; }
void mosaico_ui_stage_mark_dirty(uint32_t now, uint32_t delay) { (void)now; (void)delay; }
void mosaico_ui_stage_mark_stale(void) {}

int main(void) {
  const mosaico_product_descriptor_t *placeholder = mosaico_gsp_placeholder_product();
  mosaico_content_adapter_t adapter = *placeholder->legacy_ui;
  adapter.content_update = updated;
  static const mosaico_product_ops_t ops = { .on_start = started, .on_event = event_received, .on_frame = frame, .on_scene_event = scene_event };
  mosaico_product_descriptor_t product = *placeholder;
  product.legacy_ui = &adapter; product.ops = &ops; product.context = &s_product_state;
  product.capabilities = MOSAICO_PRODUCT_CAP_EVENTS | MOSAICO_PRODUCT_CAP_FRAME | MOSAICO_PRODUCT_CAP_SCENE;
  product.policy.frame_interval_ms = 20;
  const char *reason = NULL;
  adapter.mode_count = 1;
  assert(mosaico_gsp_runtime_start(&R, &product, &reason) == ESP_GSP_ERR_INVALID_ARG);
  assert(reason && strstr(reason, "compiled Home scene") && !s_tick && s_starts == 0);
  adapter.mode_count = 3;
  product.abi_version = 99;
  assert(!mosaico_gsp_runtime_validate_product(&product, &reason));
  assert(reason && strstr(reason, "ABI"));
  product.abi_version = MOSAICO_PRODUCT_ABI_VERSION;
  mosaico_gsp_runtime_set_board_pump(pump_before, NULL);
  assert(mosaico_gsp_runtime_start(&R, &product, &reason) == ESP_GSP_OK);
  assert(!mosaico_gsp_runtime_ready(&reason) && reason == NULL);
  assert(s_starts == 0 && s_updates == 0);
  /* Registration never calls a product callback; early input is ignored. */
  s_pointer(&R, 10, 20, true, NULL); esp_gsp_event_t ui_event = {0}; s_event(&R, &ui_event, NULL);
  assert(s_pointers == 0 && s_ui_events == 0);
  assert(mosaico_gsp_runtime_post_key(1, true));
  mosaico_gsp_runtime_boot(true);
  pthread_t thread; assert(pthread_create(&thread, NULL, render, &R) == 0); assert(pthread_join(thread, NULL) == 0);
  assert(s_starts == 1 && s_updates >= 1 && s_events == 1 && s_frames == 2 && s_keys == 1);
  assert(mosaico_gsp_runtime_ready(&reason) && reason == NULL);
  assert(mosaico_gsp_runtime_start(&R, &product, &reason) == ESP_GSP_ERR_INVALID_STATE);
  puts("GSP runtime entry: descriptor validation and render-thread lifecycle PASS");
  return 0;
}
