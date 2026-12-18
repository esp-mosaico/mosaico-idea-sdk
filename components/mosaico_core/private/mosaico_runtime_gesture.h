/* Gesture classification and pointer-cycle ownership on the runtime's thread. */
#pragma once

#include "mosaico_runtime_namespace.h"
#include <stdbool.h>
#include <stdint.h>

#include "mosaico_ui.h"

void gesture_cancel_and_settle(uint32_t now, bool animate_content);
bool runtime_gesture_active(void);
/* Native product controls may receive press/long/click during a content tap,
 * but never while a system gesture owns the pointer or a native swipe settles. */
bool runtime_gesture_scene_input_allowed(void);
bool runtime_gesture_content_swipe_active(void);
bool runtime_gesture_swipe_active(void);
void runtime_gesture_interrupt_for_key(uint32_t now);
/* True while a finger is down or a touch sample is being dispatched, which
 * includes the release sample that delivers on_tap(). */
bool runtime_gesture_pointer_cycle(void);
void runtime_gesture_tick(uint32_t now);
/* GSP's outcome of a page swipe or a control-centre pull that its page flow
 * or drawer owned (MOSAICO_UI_EV_NAV_*). */
void runtime_gesture_native_outcome(mosaico_ui_event_t event, int32_t arg, uint32_t now);
