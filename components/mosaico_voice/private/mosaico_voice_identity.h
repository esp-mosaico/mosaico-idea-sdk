#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_XIAOZHI_MAC_SIZE 6u

/** Add one to a network-order 48-bit MAC address, including carry. */
void mosaico_voice_xiaozhi_mac_add_one(uint8_t mac[MOSAICO_XIAOZHI_MAC_SIZE]);

/** Read the hardware base MAC and derive the XiaoZhi-only device identity. */
esp_err_t mosaico_voice_read_xiaozhi_mac(uint8_t mac[MOSAICO_XIAOZHI_MAC_SIZE]);

#ifdef __cplusplus
}
#endif
