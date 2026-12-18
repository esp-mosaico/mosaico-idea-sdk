#pragma once
#include <stdint.h>
typedef struct { uint32_t addr; } esp_ip4_addr_t;
typedef struct { uint32_t addr[4]; uint8_t zone; } esp_ip6_addr_t;
#define ESP_IPADDR_TYPE_V4 0
typedef struct {
    union { esp_ip6_addr_t ip6; esp_ip4_addr_t ip4; } u_addr;
    uint8_t type;
} esp_ip_addr_t;
#define IP2STR(ipaddr) ((uint8_t *)(ipaddr))[0], ((uint8_t *)(ipaddr))[1], \
                       ((uint8_t *)(ipaddr))[2], ((uint8_t *)(ipaddr))[3]
#define IPSTR "%d.%d.%d.%d"
