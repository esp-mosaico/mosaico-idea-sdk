/* Owns: the seam's lifecycle and shared services on GSP.
 * Tested by: the four surface gates' quick runs (ui_gsp_*_quick),
 * ui_seam_boundary; tools/gsp_runtime_run.py. */
/* The GSP implementation of the seam's lifecycle and shared services
 * (private/mosaico_ui.h): the build, fanned out to the surfaces on GSP so far,
 * the theme and the language, the runtime clock, and the routing of what GSP
 * reports (events, pointer samples) to the surface that owns it. The native
 * root is the GSP handle; its scene is the system scene, and every surface
 * passes it to gspc's generated typed helpers (docs/GSP-UI-ARCHITECTURE.md). */
#include "mosaico_ui_gsp.h"
#include "mosaico_runtime.h"

#include <stdarg.h>
#include <stdio.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#include "gsp_sim_bridge.h"
#endif

static esp_gsp_handle_t s_ui;

esp_gsp_handle_t mosaico_ui_gsp_handle(void) { return s_ui; }

void mosaico_ui_gsp_bind(esp_gsp_handle_t ui) { s_ui = ui; }

bool mosaico_rt_set_rounded_glass_layout(bool enabled) {
  const uint8_t inset_px = enabled ? 24u : 0u;
  const bool status = mosaico_rt_set_status_bar_safe_inset(inset_px);
  const bool panel = mosaico_ui_gsp_panel_safe_inset(inset_px);
#if MOSAICO_WITH_ONBOARDING_UI
  const bool guide = mosaico_ui_gsp_guide_safe_inset(inset_px);
#else
  const bool guide = true;
#endif
#if MOSAICO_WITH_WIFI_SETUP_UI
  const bool boot = mosaico_ui_gsp_boot_safe_inset(inset_px);
#else
  const bool boot = true;
#endif
  return status && panel && guide && boot;
}

void mosaico_ui_gsp_report(esp_gsp_err_t err, const char *what) {
  if (err == ESP_GSP_OK) return;
#ifdef ESP_PLATFORM
  ESP_LOGW("mosaico_ui_gsp", "%s failed (0x%x)", what, (unsigned)err);
#else
  fprintf(stderr, "mosaico_ui_gsp: %s failed (0x%x)\n", what, (unsigned)err);
#endif
}

static mosaico_ui_gsp_trace_t s_trace;

void mosaico_ui_gsp_set_trace(mosaico_ui_gsp_trace_t trace) { s_trace = trace; }

void mosaico_ui_gsp_trace(const char *format, ...) {
  if (!s_trace) return;
  char line[160];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof line, format, args);
  va_end(args);
  s_trace(line);
}

/* The runtime clock: the device's FreeRTOS tick (1 kHz), or the PC bridge's host
 * clock. GSP timers are paced by the same clock on each platform. */
uint32_t mosaico_ui_clock_ms(void) {
#ifdef ESP_PLATFORM
  return (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount());
#else
  return (uint32_t)gsp_sim_bridge_time_ms();
#endif
}

bool mosaico_ui_build(void *native_root, const mosaico_ui_init_t *init) {
  esp_gsp_handle_t ui = (esp_gsp_handle_t)native_root;
  if (!ui || !init) return false;
  mosaico_ui_gsp_bind(ui);
  const bool stage = mosaico_ui_gsp_stage_build(ui, init->mode_count);
  const bool panel = mosaico_ui_gsp_panel_build(ui, init);
  const bool chrome = mosaico_ui_gsp_chrome_build(ui, init);
  const bool voice = mosaico_ui_gsp_voice_build(ui, init->lang_en);
#if MOSAICO_WITH_ONBOARDING_UI
  const bool guide = mosaico_ui_gsp_guide_build(ui, init);
#else
  const bool guide = true;
#endif
#if MOSAICO_WITH_WIFI_SETUP_UI
  const bool boot = mosaico_ui_gsp_boot_build(ui, init);
#else
  const bool boot = true;
#endif
  if (!stage || !panel || !chrome || !voice || !guide || !boot)
    mosaico_ui_gsp_report(ESP_GSP_ERR_NOT_FOUND, "the system scene's surfaces");
  /* true: the HUD was built. */
  return chrome;
}

void mosaico_ui_apply_theme(mosaico_rgb_t accent) {
  mosaico_ui_gsp_chrome_apply_theme(accent);
}

void mosaico_ui_apply_language(bool lang_en) {
  mosaico_ui_gsp_chrome_apply_language(lang_en);
  mosaico_ui_gsp_voice_apply_language(lang_en);
  mosaico_ui_gsp_panel_apply_language(lang_en);
}

void mosaico_ui_gsp_tick(uint32_t now) {
  mosaico_ui_gsp_chrome_tick(now);
#if MOSAICO_WITH_WIFI_SETUP_UI
  mosaico_ui_gsp_boot_tick(now);
#endif
  mosaico_ui_gsp_panel_ui_tick(now);
}

void mosaico_ui_gsp_event(const esp_gsp_event_t *event) {
  if (!event) return;
  mosaico_ui_gsp_trace("gsp event type %d action %u arg %d", (int)event->type,
                       (unsigned)event->action_id, (int)(int32_t)event->arg);
  mosaico_ui_gsp_panel_event(event);
  mosaico_ui_gsp_voice_event(event);
#if MOSAICO_WITH_WIFI_SETUP_UI
  mosaico_ui_gsp_boot_event(event);
#endif
#if MOSAICO_WITH_ONBOARDING_UI
  mosaico_ui_gsp_guide_event(event);
#endif
  mosaico_ui_gsp_chrome_event(event);
}

void mosaico_ui_gsp_pointer(int32_t x, int32_t y, bool pressed, uint32_t now) {
  mosaico_ui_gsp_stage_pointer(pressed, now);
  mosaico_ui_gsp_panel_pointer(x, y, pressed, now);
#if MOSAICO_WITH_WIFI_SETUP_UI
  mosaico_ui_gsp_boot_pointer(x, y, pressed);
#endif
}
