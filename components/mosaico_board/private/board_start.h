#pragma once

/* The UI's part of the board start-up.
 *
 * board_start.c starts the board's services in one order and calls the UI's
 * start-up (board_start_gsp.c) at the four points below. A step that fails undoes its own
 * part and returns false; the shared start-up then stops the services it
 * started. */

#include <stdbool.h>

#include "mosaico_board_product.h"

/* After power and the indicator, before Wi-Fi: the display. GSP brings its
 * display up with its UI, in board_backend_start_ui(). */
bool board_backend_start_display(void);

/* After the NVS worker, Wi-Fi and the clock, before the keys, audio, the IMU
 * and voice: the runtime on the UI, its boot routing begun with has_network,
 * and the UI pump registered. */
bool board_backend_start_ui(const mosaico_board_config_t *config, bool has_network);

/* After every service has started: the UI's development extras. */
void board_backend_started(void);

/* A later step failed: stop what board_backend_start_display() started. */
void board_backend_stop_display(void);
