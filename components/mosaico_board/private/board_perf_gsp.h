#pragma once

#include <stdint.h>

#include "esp_gsp.h"
#include "sdkconfig.h"

#if CONFIG_MOSAICO_BOARD_DEV_AUTO_SWIPE_PERF_TEST
/* The automatic gesture performance suite on GSP (board_perf_gsp.c): the UI it
 * drives, then one step per pump, on GSP's render task. */
void board_perf_gsp_attach(esp_gsp_handle_t ui);
void board_perf_gsp_tick(uint32_t now);
#endif
