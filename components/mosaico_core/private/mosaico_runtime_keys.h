/* Physical-key cycle owner. Called only on the runtime's thread. */
#pragma once

#include "mosaico_runtime_namespace.h"
#include <stdbool.h>
#include <stdint.h>

void runtime_keys_tick(uint32_t now);
void runtime_keys_reset(void);
bool runtime_keys_down(void);
/* A new pointer cycle supersedes only a delayed single click. */
void runtime_keys_cancel_pending_click(void);
void runtime_keys_cancel_for_touch(uint32_t now);
