#pragma once
#include "mosaico_board_automation.h"

/* Bind once before board start. The product owns the lamp driver or hub.
 * Return true only when the product accepted the command. */
bool product_automation_init(bool (*queue_lamp)(uint16_t percent, void *context), void *context);

/* Call from a device event task on the closed-to-open edge. */
bool product_door_opened(void);
