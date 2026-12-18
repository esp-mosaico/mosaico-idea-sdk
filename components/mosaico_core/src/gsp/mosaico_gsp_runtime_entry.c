/* Owns: the runtime's GSP entry point: its tick timer, pointer observer and
 * event callback, and the key and remote-pointer queues.
 * Tested by: board_source_contracts; tools/gsp_runtime_run.py; the GSP
 * firmware build. */
/* The runtime on ESP-GSP: its entry point, shared by the device
 * (mosaico_board's GSP start-up) and the PC backend (sim/gsp).
 *
 * As Espressif's GSP apps do (esp-mosaico-vibe's hello_ui.c, the Recovery's
 * vibe_ui.c), one portable file connects the application to the UI: a GSP
 * timer runs the runtime's tick, the pointer observer hands it every touch
 * sample GSP is about to route, and the event callback hands the scene's
 * `call` actions to the seam. All three run on GSP's render task (the PC
 * bridge's calling thread), so the runtime keeps one thread. Keys stay C:
 * the board posts their edges from its own task into a small queue the tick
 * drains (board_pump_gsp.c runs the drain). Remote pointer samples
 * (ESP-Iris's pointer profile) take the same way on the device: queued by the
 * board, replayed one per tick. */
#include <stdatomic.h>
#include <string.h>

#define MOSAICO_GSP_FRAMEWORK_INPUT 1
#include "mosaico_gsp_ui.h"
#include "mosaico_runtime_internal.h"
#include "mosaico_ui_gsp.h"
#ifdef ESP_PLATFORM
#include "esp_gsp_debug.h"
#endif

enum {
  /* The runtime's tick: a requested service cadence of 10 ms. */
  TICK_MS = 10,
  KEY_QUEUE = 16,
  /* A remote gesture's samples (the pointer profile sends a whole stroke). */
  POINTER_QUEUE = 64,
};

static struct {
  esp_gsp_handle_t ui;
  void *timer;
  bool started;
  atomic_bool ready;
  atomic_bool failed;
  const char *failure_reason;
  mosaico_product_descriptor_t product;
  /* Key edges from the board's task: a single-producer ring. */
  uint8_t key[KEY_QUEUE];
  bool pressed[KEY_QUEUE];
  atomic_uint head, tail;
  /* Remote pointer samples from the board's RPC task: a single-producer
   * ring the tick replays one sample at a time. */
  int16_t pointer_x[POINTER_QUEUE], pointer_y[POINTER_QUEUE];
  bool pointer_down[POINTER_QUEUE];
  atomic_uint pointer_head, pointer_tail;
  atomic_int boot;   /* -1 none; 0 or 1: mosaico_rt_boot_begin(provisioned) */
  mosaico_gsp_board_pump_t pump_before, pump_after;
} s = {.boot = -1};

static void runtime_pointer(esp_gsp_handle_t ui, int32_t x, int32_t y, bool pressed, void *ctx);

/* One queued remote sample per tick, so a stroke keeps a finger's pace
 * (10 ms per sample) instead of arriving at once. The runtime gets it first,
 * as GSP's pointer observer hands a real touch over before GSP routes it; GSP
 * routes it from the injection. esp_gsp_inject_touch() does not call the
 * pointer observer, so the runtime would not see the sample otherwise, and
 * here it runs on the render task. */
static void replay_remote_pointer(void) {
#ifdef ESP_PLATFORM
  const unsigned tail = atomic_load_explicit(&s.pointer_tail, memory_order_relaxed);
  if (tail == atomic_load_explicit(&s.pointer_head, memory_order_acquire)) return;
  const unsigned slot = tail % POINTER_QUEUE;
  const int16_t x = s.pointer_x[slot], y = s.pointer_y[slot];
  const bool down = s.pointer_down[slot];
  atomic_store_explicit(&s.pointer_tail, tail + 1u, memory_order_release);
  runtime_pointer(s.ui, x, y, down, NULL);
  (void)esp_gsp_inject_touch(s.ui, x, y, down);
#endif
}

static void runtime_tick(esp_gsp_handle_t ui, void *ctx) {
  (void)ui;
  (void)ctx;
#ifdef MOSAICO_GSP_COMPOSED_PRODUCT
  bool reset_inputs = false;
#endif
  if (!atomic_load_explicit(&s.ready, memory_order_acquire)) {
    if (atomic_load_explicit(&s.failed, memory_order_acquire)) return;
    const char *reason = NULL;
    if (!runtime_init_product_checked(s.ui, &s.product, &reason)) {
      s.failure_reason = reason ? reason : "runtime initialization failed";
      atomic_store_explicit(&s.failed, true, memory_order_release);
      mosaico_ui_gsp_trace("runtime initialization failed: %s", reason ? reason : "unknown");
      return;
    }
    atomic_store_explicit(&s.ready, true, memory_order_release);
#ifdef MOSAICO_GSP_COMPOSED_PRODUCT
    reset_inputs = true;
#endif
  }
  const uint32_t now = mosaico_ui_clock_ms();
  const int boot = atomic_exchange(&s.boot, -1);
  if (boot >= 0) mosaico_rt_boot_begin(boot != 0, now);
  unsigned tail = atomic_load_explicit(&s.tail, memory_order_relaxed);
  const unsigned head = atomic_load_explicit(&s.head, memory_order_acquire);
  while (tail != head) {
    mosaico_ui_gsp_trace("key %u %s", (unsigned)s.key[tail % KEY_QUEUE],
                         s.pressed[tail % KEY_QUEUE] ? "down" : "up");
    mosaico_rt_key(s.key[tail % KEY_QUEUE], s.pressed[tail % KEY_QUEUE], now);
    tail++;
  }
  atomic_store_explicit(&s.tail, tail, memory_order_release);
  replay_remote_pointer();
  if (s.pump_before) s.pump_before(now);
  mosaico_ui_gsp_tick(now);
  mosaico_rt_tick(now);
#ifdef MOSAICO_GSP_COMPOSED_PRODUCT
  mosaico_ui_gsp_report(mosaico_gsp_product_sync_input(
      s.ui, runtime_product_scene_controls_enabled(),
      runtime_product_panel_controls_enabled(), reset_inputs), "product native input ownership");
#endif
  if (s.pump_after) s.pump_after(now);
}

static void runtime_pointer(esp_gsp_handle_t ui, int32_t x, int32_t y, bool pressed, void *ctx) {
  (void)ui;
  (void)ctx;
  if (!atomic_load_explicit(&s.ready, memory_order_acquire)) return;
  const uint32_t now = mosaico_ui_clock_ms();
  mosaico_ui_gsp_trace("pointer %d,%d %s", (int)x, (int)y, pressed ? "down" : "up");
  mosaico_ui_gsp_pointer(x, y, pressed, now);
  mosaico_rt_touch((int16_t)x, (int16_t)y, pressed, now);
}

static void runtime_event(esp_gsp_handle_t ui, const esp_gsp_event_t *event, void *ctx) {
  (void)ui;
  (void)ctx;
  if (!atomic_load_explicit(&s.ready, memory_order_acquire)) return;
#ifdef MOSAICO_GSP_COMPOSED_PRODUCT
  const bool own_event = mosaico_gsp_product_event(event);
  mosaico_ui_gsp_trace("product scene event: scene %u action %u member %u", (unsigned)event->scene_id,
                       (unsigned)event->action_id, own_event ? 1u : 0u);
  if (own_event) {
    const bool consumed = mosaico_gsp_product_panel_event(event)
        ? runtime_product_panel_scene_event(event) : runtime_product_scene_event(event);
    mosaico_ui_gsp_trace("product scene event: consumed %u", consumed ? 1u : 0u);
    return;
  }
#endif
  mosaico_ui_gsp_event(event);
}

bool mosaico_gsp_runtime_validate_product(
    const mosaico_product_descriptor_t *product, const char **reason) {
  if (!product) product = mosaico_gsp_placeholder_product();
  if (!mosaico_product_validate(product, reason)) return false;
  if (product->legacy_ui->mode_count != MOSAICO_UI_GSP_HOME_PAGES) {
    if (reason) *reason = "product mode count differs from the compiled Home scene";
    return false;
  }
  return true;
}

esp_gsp_err_t mosaico_gsp_runtime_start(esp_gsp_handle_t ui,
                                        const mosaico_product_descriptor_t *product,
                                        const char **reason) {
  if (reason) *reason = NULL;
  if (!ui) {
    if (reason) *reason = "no GSP UI";
    return ESP_GSP_ERR_INVALID_ARG;
  }
  if (s.started) {
    if (reason) *reason = "runtime is already initialized";
    return ESP_GSP_ERR_INVALID_STATE;
  }
  if (!product) product = mosaico_gsp_placeholder_product();
  if (!mosaico_gsp_runtime_validate_product(product, reason)) return ESP_GSP_ERR_INVALID_ARG;
  memset(&s.product, 0, sizeof s.product);
  const size_t size = product->struct_size < sizeof s.product
      ? product->struct_size : sizeof s.product;
  memcpy(&s.product, product, size);
  s.ui = ui;
  s.started = true;
  esp_gsp_err_t err = esp_gsp_on_event(ui, runtime_event, NULL);
  if (err == ESP_GSP_OK) err = esp_gsp_set_pointer_observer(ui, runtime_pointer, NULL);
  if (err == ESP_GSP_OK) {
    s.timer = esp_gsp_timer_create(ui, TICK_MS, runtime_tick, NULL);
    if (!s.timer) err = ESP_GSP_ERR_NO_MEM;
  }
  if (err != ESP_GSP_OK && reason) *reason = "GSP refused the runtime's callbacks or its timer";
  return err;
}

esp_gsp_err_t mosaico_gsp_runtime_start_prepared(esp_gsp_handle_t ui,
                                                 const mosaico_product_descriptor_t *product,
                                                 const char **reason) {
  const esp_gsp_err_t err = mosaico_gsp_runtime_start(ui, product, reason);
  if (err != ESP_GSP_OK) return err;
  const char *init_reason = NULL;
  if (!runtime_init_product_checked(s.ui, &s.product, &init_reason)) {
    s.failure_reason = init_reason ? init_reason : "runtime initialization failed";
    atomic_store_explicit(&s.failed, true, memory_order_release);
    mosaico_ui_gsp_trace("runtime initialization failed: %s", init_reason ? init_reason : "unknown");
    if (reason) *reason = s.failure_reason;
    return ESP_GSP_ERR_INVALID_STATE;
  }
  atomic_store_explicit(&s.ready, true, memory_order_release);
#ifdef MOSAICO_GSP_COMPOSED_PRODUCT
  mosaico_ui_gsp_report(mosaico_gsp_product_sync_input(
      s.ui, runtime_product_scene_controls_enabled(),
      runtime_product_panel_controls_enabled(), true), "product native input ownership");
#endif
  return ESP_GSP_OK;
}

bool mosaico_gsp_runtime_ready(const char **reason) {
  if (reason) *reason = NULL;
  if (atomic_load_explicit(&s.failed, memory_order_acquire)) {
    if (reason) *reason = s.failure_reason;
    return false;
  }
  return atomic_load_explicit(&s.ready, memory_order_acquire);
}

void mosaico_gsp_runtime_set_board_pump(mosaico_gsp_board_pump_t before,
                                        mosaico_gsp_board_pump_t after) {
  /* Before the start: the tick that calls them does not run yet. */
  if (s.started) return;
  s.pump_before = before;
  s.pump_after = after;
}

void mosaico_gsp_runtime_boot(bool provisioned) {
  atomic_store(&s.boot, provisioned ? 1 : 0);
}

bool mosaico_gsp_runtime_post_pointer(int16_t x, int16_t y, bool pressed) {
#ifdef ESP_PLATFORM
  if (!s.started) return false;
  const unsigned head = atomic_load_explicit(&s.pointer_head, memory_order_relaxed);
  const unsigned tail = atomic_load_explicit(&s.pointer_tail, memory_order_acquire);
  if (head - tail >= POINTER_QUEUE) return false;
  s.pointer_x[head % POINTER_QUEUE] = x;
  s.pointer_y[head % POINTER_QUEUE] = y;
  s.pointer_down[head % POINTER_QUEUE] = pressed;
  atomic_store_explicit(&s.pointer_head, head + 1u, memory_order_release);
  return true;
#else
  /* The PC backend feeds the simulator's pointer instead. */
  (void)x;
  (void)y;
  (void)pressed;
  return false;
#endif
}

bool mosaico_gsp_runtime_post_key(uint8_t key, bool pressed) {
  const unsigned head = atomic_load_explicit(&s.head, memory_order_relaxed);
  const unsigned tail = atomic_load_explicit(&s.tail, memory_order_acquire);
  if (head - tail >= KEY_QUEUE) return false;
  s.key[head % KEY_QUEUE] = key;
  s.pressed[head % KEY_QUEUE] = pressed;
  atomic_store_explicit(&s.head, head + 1u, memory_order_release);
  return true;
}

/* Product callbacks run on the same render thread that owns this handle. */
esp_gsp_handle_t mosaico_gsp_product_ui(void) {
  return s.started ? s.ui : NULL;
}
