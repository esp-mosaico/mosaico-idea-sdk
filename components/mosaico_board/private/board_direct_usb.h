/* Private, serialized board-start service using the SoC native USB PHY. */
#pragma once
#include <stdbool.h>
#include "esp_err.h"
esp_err_t board_direct_usb_init(void);
void board_direct_usb_deinit(void);
bool board_direct_usb_is_initialized(void);
