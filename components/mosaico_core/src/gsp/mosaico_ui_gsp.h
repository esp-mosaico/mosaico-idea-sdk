/* The GSP implementation of the UI seam (private/mosaico_ui.h), M4c of the
 * GSP port (docs/GSP-UI-ARCHITECTURE.md). Only src/gsp/ and its hosts (the
 * device start-up, the PC backend and the chrome gate) include this.
 *
 * The surfaces are precompiled in the system scene (components/mosaico_core/
 * ui/); C drives them through the generated typed helpers of
 * mosaico_system_gsp.h, GSP's navigation calls and its own tweens. Nothing
 * here draws, and nothing steps a value from a timer. Every call runs on the
 * thread that owns the GSP handle (the device's GSP render task or the PC
 * backend's bridge thread).
 */
#pragma once

#include "mosaico_setup.h"
#include <stdbool.h>
#include <stdint.h>

#include "esp_gsp.h"
#include "mosaico_ui.h"

/* The position dots the scene holds: MOSAICO_SPEC_MAX_MODES
 * (mosaico_content_adapter.h; tools/gsp_chrome_gate.py checks that they
 * agree). */
#define MOSAICO_UI_GSP_DOT_COUNT 6u

/* The linker publishes the exact page count for the selected product. */
#ifdef MOSAICO_GSP_COMPOSED_PRODUCT
#include "mosaico_system_product.h"
#else
#define MOSAICO_GSP_COMPILED_HOME_PAGES 3u
#endif
#define MOSAICO_UI_GSP_HOME_PAGES MOSAICO_GSP_COMPILED_HOME_PAGES

/* The scene every surface writes to, from the last mosaico_ui_build(), or NULL
 * before it. The surfaces pass it to gspc's generated typed helpers. */
esp_gsp_handle_t mosaico_ui_gsp_handle(void);
/* Sets that handle. mosaico_ui_build() does; a gate that builds single
 * surfaces on the system scene, without the stage and the panel, does too. */
void mosaico_ui_gsp_bind(esp_gsp_handle_t ui);

/* After a pointer release GSP may still settle a page flow or a drawer it
 * dragged (80-220 ms, velocity adaptive); the stage and the panel watch for
 * the settled outcome this long. */
#define MOSAICO_UI_GSP_SETTLE_WATCH_MS 400u

/* The small chrome surfaces (mosaico_ui_gsp_chrome.c): the dots, the home
 * bar, the HUD, the toast, the wake-guard pill and the screen-off overlay. */
bool mosaico_ui_gsp_chrome_build(esp_gsp_handle_t ui, const mosaico_ui_init_t *init);
void mosaico_ui_gsp_chrome_tick(uint32_t now);
void mosaico_ui_gsp_chrome_apply_theme(mosaico_rgb_t accent);
void mosaico_ui_gsp_chrome_apply_language(bool lang_en);
void mosaico_ui_gsp_chrome_event(const esp_gsp_event_t *event);

/* S1, the Home page flow (mosaico_ui_gsp_stage.c). */
bool mosaico_ui_gsp_stage_build(esp_gsp_handle_t ui, uint8_t mode_count);
/* The GSP-side state of a pointer cycle: a press, or its release. */
void mosaico_ui_gsp_stage_pointer(bool pressed, uint32_t now);
/* Independent overlay owners must not clear each other's input coverage.
 * GSP still routes horizontal strokes through layers to the Home flow. */
typedef enum {
  MOSAICO_GSP_COVER_PANEL = 1u << 0,
  MOSAICO_GSP_COVER_BOOT = 1u << 1,
  MOSAICO_GSP_COVER_GUIDE = 1u << 2,
  MOSAICO_GSP_COVER_VOICE = 1u << 3,
  MOSAICO_GSP_COVER_ACTIVATION = 1u << 4,
  MOSAICO_GSP_COVER_PAIRING = 1u << 5,
} mosaico_ui_gsp_cover_t;
void mosaico_ui_gsp_stage_cover(mosaico_ui_gsp_cover_t owner, bool covered);

/* S8, the control centre: the drawer and the detail layer
 * (mosaico_ui_gsp_panel.c). */
bool mosaico_ui_gsp_panel_build(esp_gsp_handle_t ui, const mosaico_ui_init_t *init);
/* One pointer sample: the drawer's settle watch and the factory-reset hold. */
void mosaico_ui_gsp_panel_pointer(int32_t x, int32_t y, bool pressed, uint32_t now);
void mosaico_ui_gsp_panel_apply_language(bool lang_en);
/* A panel control's `call` (fragments/panel.json), decoded. */
void mosaico_ui_gsp_panel_event(const esp_gsp_event_t *event);
#ifndef ESP_PLATFORM
/* The PC backend's bridge cannot read the keyboard's text back: the driver
 * types it here and submits, as the keyboard's OK would. */
void mosaico_ui_gsp_panel_sim_wifi_submit(const char *password);
/* Type without submitting (the dots follow). */
void mosaico_ui_gsp_panel_sim_wifi_type(const char *password);
#endif
/* The panel's own deadlines, at the GSP tick (the drawer's settle), and the
 * factory-reset hold's heartbeat. */
void mosaico_ui_gsp_panel_ui_tick(uint32_t now);

/* S11 and S12, the voice card and the activation page
 * (mosaico_ui_gsp_voice.c). */
bool mosaico_ui_gsp_activation_build(esp_gsp_handle_t ui, bool lang_en);
bool mosaico_ui_gsp_voice_build(esp_gsp_handle_t ui, bool lang_en);
void mosaico_ui_gsp_voice_apply_language(bool lang_en);
/* The End, expand and Later buttons' calls (fragments/voice.json,
 * activation.json), decoded. */
void mosaico_ui_gsp_voice_event(const esp_gsp_event_t *event);
/* Optional Wi-Fi setup and help overlays. */
bool mosaico_ui_gsp_boot_build(esp_gsp_handle_t ui, const mosaico_ui_init_t *init);
void mosaico_ui_gsp_boot_tick(uint32_t now);
void mosaico_ui_gsp_boot_event(const esp_gsp_event_t *event);
void mosaico_ui_gsp_boot_pointer(int32_t x, int32_t y, bool pressed);
bool mosaico_ui_gsp_guide_build(esp_gsp_handle_t ui, const mosaico_ui_init_t *init);
bool mosaico_ui_gsp_boot_safe_inset(uint8_t inset_px);
bool mosaico_ui_gsp_guide_safe_inset(uint8_t inset_px);
bool mosaico_ui_gsp_panel_safe_inset(uint8_t inset_px);
void mosaico_ui_gsp_guide_event(const esp_gsp_event_t *event);

/* The GSP UI's own tick, before the runtime's (mosaico_gsp_runtime_entry.c):
 * fades ending in a hide, and the settle watches. */
void mosaico_ui_gsp_tick(uint32_t now);
/* One GSP event (esp_gsp_on_event), routed to the surface that declared it. */
void mosaico_ui_gsp_event(const esp_gsp_event_t *event);
/* One pointer sample GSP is about to route (its pointer observer). */
void mosaico_ui_gsp_pointer(int32_t x, int32_t y, bool pressed, uint32_t now);

/* The accent as the RGB565 value GSP colours take, truncated per channel as
 * LVGL's lv_color_hex() does (O4). */
static inline uint32_t mosaico_ui_gsp_rgb565(mosaico_rgb_t rgb) {
  return ((rgb >> 8) & 0xF800u) | ((rgb >> 5) & 0x07E0u) | ((rgb >> 3) & 0x001Fu);
}

/* A failed GSP call: the helper or the call, and GSP's error. Logged and
 * never fatal (the scene and the header come from one build). */
void mosaico_ui_gsp_report(esp_gsp_err_t err, const char *what);

/* A host's trace of what reaches the runtime from GSP (the pointer samples,
 * the key edges, the scene's calls and the seam's navigation events): the PC
 * backend's event log. None on the device. */
typedef void (*mosaico_ui_gsp_trace_t)(const char *line);
void mosaico_ui_gsp_set_trace(mosaico_ui_gsp_trace_t trace);
void mosaico_ui_gsp_trace(const char *format, ...) __attribute__((format(printf, 1, 2)));
