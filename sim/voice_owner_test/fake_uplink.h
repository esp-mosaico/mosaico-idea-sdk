/* voice_uplink_owner (test_voice_uplink.c): the owners' RTOS fake plus the
 * error codes the uplink returns. */
#pragma once
#include "fake_owners.h"
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FINISHED 0x10c
#define ESP_ERR_TIMEOUT 0x107
