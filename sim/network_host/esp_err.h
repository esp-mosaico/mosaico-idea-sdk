/* Host stand-ins for the ESP-IDF headers board_network.c includes; the fake
 * radio, event loop, timer and tasks are sim/test_network_owner.c. */
#pragma once
#include <stdint.h>
typedef int32_t esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_TIMEOUT 0x107
#define ESP_ERR_NVS_NOT_ENOUGH_SPACE 0x1105
#define ESP_ERR_NVS_NO_FREE_PAGES 0x110d
#define ESP_ERR_WIFI_NOT_INIT 0x3001
#define ESP_ERR_WIFI_NOT_STARTED 0x3002
#define ESP_ERR_WIFI_NOT_CONNECT 0x300f
#define ESP_ERR_WIFI_STATE 0x3014
#define ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED 0x5003
#define ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED 0x5004

static inline const char *esp_err_to_name(esp_err_t code) { (void)code; return "error"; }
