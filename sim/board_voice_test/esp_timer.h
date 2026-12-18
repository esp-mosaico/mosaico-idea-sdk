/* Host shim: the test owns the clock. */
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void);
