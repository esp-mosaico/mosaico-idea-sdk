/* Product lifetime and dispatch. All calls run on the runtime's thread. */
#pragma once

#include "mosaico_runtime_namespace.h"
#include "mosaico_runtime.h"

void runtime_product_init(const mosaico_product_descriptor_t *product);
void runtime_product_start(uint32_t now);
void runtime_product_stop(void);
bool runtime_product_modal(void);
/* The started product has on_event, so it receives raw key edges. */
bool runtime_product_receives_events(void);
bool runtime_product_owns_voice_ui(void);
bool runtime_product_supports_voice(void);
bool runtime_product_tap(const mosaico_ctx_t *ctx, int16_t x, int16_t y);
bool runtime_product_scene_controls_enabled(void);
bool runtime_product_scene_event(const void *event);
bool runtime_product_panel_controls_enabled(void);
bool runtime_product_panel_scene_event(const void *event);
void runtime_product_voice(const mosaico_product_voice_event_t *voice);

bool product_can_own_lock_key(void);
void product_content_scheduler(uint32_t now);
bool product_content_visible(void);
void product_emit(mosaico_product_event_type_t type, const void *payload, size_t payload_size, uint32_t now);
void product_emit_activity(mosaico_product_activity_source_t source, int16_t x, int16_t y, bool pressed, uint32_t now);
void product_emit_navigation(mosaico_product_event_type_t type, uint8_t previous_mode, uint8_t previous_style, uint32_t now);
void product_emit_value(mosaico_product_event_type_t type, uint8_t previous_value, uint8_t value, uint32_t now);
/* outcome CONTENT delivers a product gesture for consumption; every other
 * outcome is a system-gesture notification gated by receive_system_gestures. */
bool product_gesture_notify(int16_t start_x, int16_t start_y, int16_t end_x, int16_t end_y,
                            mosaico_product_gesture_outcome_t outcome);
bool product_idle_sleep_enabled(void);
bool product_idle_sleep_ignores_external_power(void);
uint32_t product_idle_sleep_ms(void);
bool product_idle_sleep_user_configurable(void);
uint8_t product_idle_sleep_current_option(void);
bool product_keys_are_exclusive(void);
bool product_keys_start_voice_on_press(void);
bool product_nav_toast_hidden(void);
uint8_t product_default_style(uint8_t mode);
bool product_owns_style_navigation(uint8_t mode);
bool product_bounded_navigation(void);
bool product_voice_allowed(mosaico_product_voice_source_t source);
