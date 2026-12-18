/* Voice capture and chrome owner. Called only on the runtime's thread. */
#pragma once

#include "mosaico_runtime_namespace.h"
#include "mosaico_runtime.h"
#include "mosaico_ui.h"

#define MOSAICO_RUNTIME_VOICE_DETAIL_CAPACITY 192u
void runtime_voice_init(void);
void runtime_voice_event(mosaico_ui_event_t event);
void runtime_voice_stop(void);
void runtime_voice_tick(uint32_t now);
bool runtime_voice_controls_touch(int16_t x, int16_t y, bool pressed);
bool runtime_voice_overlay_visible(void);
void runtime_voice_navigation_preview(bool active);
bool runtime_voice_activation_touch(int16_t x, int16_t y, bool pressed);
bool runtime_voice_activation_visible(void);
bool runtime_voice_activation_available(void);
bool runtime_voice_activation_deferred(void);
void runtime_voice_activation_resume(void);
bool runtime_voice_activation_open(void);
void runtime_voice_reveal_after(uint32_t now, uint32_t delay_ms);
bool runtime_voice_touch_capturing(void);
void runtime_voice_clear_detail(void);
bool runtime_voice_interrupt_for_key(void);
void runtime_voice_key_begin(uint32_t now);
void runtime_voice_key_disarm(void);
bool runtime_voice_key_release(uint32_t now);

void ch_voice_activation_defer_action(void);
void chrome_voice_refresh(void);
bool voice_turn_in_flight(void);
void runtime_voice_handsfree_begin(uint32_t now);
