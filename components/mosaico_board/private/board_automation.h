#pragma once
#include "sdkconfig.h"
#if CONFIG_MOSAICO_AUTOMATIONS
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
struct esp_mcp_s;
esp_err_t board_automation_register(struct esp_mcp_s *engine);
bool board_automation_init(void);
void board_automation_pump(bool powered);
void board_automation_sense(unsigned event);
int board_store_rules_restore(void *data, size_t capacity, size_t *size);
bool board_store_rules_save(const void *data, size_t size);
void board_automation_saved(bool ok);
#endif
