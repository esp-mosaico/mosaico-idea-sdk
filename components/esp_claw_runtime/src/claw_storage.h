// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"

#define CLAW_STORAGE_BASE "/nand"
#define CLAW_STORAGE_DATA_DIR CLAW_STORAGE_BASE "/claw"

/** Mount the shared board NAND via BSP mosaico_nand_storage (never formats
 *  automatically), create the data directory and empty it when it does not
 *  belong to this NVS (claw_storage.c). Call once. */
esp_err_t claw_storage_start(void);

/** One-line NAND diagnosis from the latest start attempt. Empty work prints "none". */
const char *claw_storage_probe(void);
