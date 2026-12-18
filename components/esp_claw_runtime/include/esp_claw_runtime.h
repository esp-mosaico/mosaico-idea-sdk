#pragma once
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
/**
 * Start the ESP-Claw runtime on a task of its own (once): the NAND data
 * directory, the management server on port 8080 and, when Claw is the
 * selected provider (esp_claw_provider_get()), the agent. Call after
 * esp_claw_init() and mosaico_board_start_ex().
 */
esp_err_t esp_claw_runtime_start(void);
#ifdef __cplusplus
}
#endif
