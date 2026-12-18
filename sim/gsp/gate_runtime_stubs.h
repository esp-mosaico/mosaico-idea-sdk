/* The seam gates' stand-ins for the state side (gate_runtime_stubs.c). */
#pragma once

#include "mosaico_ui.h"

/* Called with every event a surface reports through runtime_ui_event(). */
typedef void (*gate_ui_event_hook_t)(mosaico_ui_event_t event, int32_t arg);
extern gate_ui_event_hook_t gate_ui_event_hook;
