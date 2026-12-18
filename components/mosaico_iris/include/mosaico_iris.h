#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register Mosaico services and start ESP-Iris.
 *
 * Call this after the board/display has started successfully. The operation
 * is thread-safe and idempotent.
 */
esp_err_t mosaico_iris_start(void);

/**
 * @brief Stop ESP-Iris and release the Mosaico service registrations.
 *
 * The operation is thread-safe and idempotent. Normal applications do not
 * need to call it during a restart. If teardown returns an error, callback
 * registrations remain valid and a later call can retry the stop safely.
 */
esp_err_t mosaico_iris_stop(void);

/**
 * @brief Arm the screen capture before the UI draws its first frame.
 *
 * The capture mirrors what GSP presents, and GSP repaints only what changes,
 * so the mirror must see the first full frame. Call it before the board
 * starts the UI; mosaico_iris_start() then registers the capture with
 * ESP-Iris. Idempotent.
 */
esp_err_t mosaico_iris_prepare_screen(void);

#ifdef __cplusplus
}
#endif
