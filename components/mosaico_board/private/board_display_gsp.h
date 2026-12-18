#pragma once

#include "esp_err.h"
#include "esp_gsp_esp_lcd.h"

/* Bring up the CO5300 panel and the touch controller and describe them to
 * ESP-GSP's ESP-LCD glue: the present target (byte order, TE), touch, and the
 * render alignment of the panel's window rule. Touch is optional: without it
 * the configuration has none. */
esp_err_t board_display_gsp_config(esp_gsp_esp_lcd_config_t *out);

#include <stdbool.h>

/* Stop or restart the panel's emission (the runtime's screen-off). */
void board_display_set_blank(bool blank);
