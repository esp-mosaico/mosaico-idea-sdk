/* The XiaoZhi Device-Id: the base MAC plus one, carrying, as the official
 * firmware reports it. The vendored esp_xiaozhi_board.c derives the same id
 * for the cloud requests; activation signs with this one. */
#include "mosaico_voice_identity.h"

#include <stddef.h>

#include "esp_mac.h"

void mosaico_voice_xiaozhi_mac_add_one(uint8_t mac[MOSAICO_XIAOZHI_MAC_SIZE])
{
    if (mac == NULL) {
        return;
    }
    for (size_t index = MOSAICO_XIAOZHI_MAC_SIZE; index > 0u; index--) {
        mac[index - 1u] = (uint8_t)(mac[index - 1u] + 1u);
        if (mac[index - 1u] != 0u) {
            break;
        }
    }
}

esp_err_t mosaico_voice_read_xiaozhi_mac(uint8_t mac[MOSAICO_XIAOZHI_MAC_SIZE])
{
    if (mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = esp_read_mac(mac, ESP_MAC_BASE);
    if (err == ESP_OK) {
        mosaico_voice_xiaozhi_mac_add_one(mac);
    }
    return err;
}
