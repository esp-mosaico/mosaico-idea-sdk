/* Portable board ingress policy shared by physical and PC key producers. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define BOARD_KEY_BOOT_SETTLE_MS 1500u

typedef struct {
    bool settled;
} board_key_admission_t;

static inline bool board_key_admit(board_key_admission_t *gate, uint8_t key,
                                   uint8_t key_count, uint32_t uptime_ms)
{
    if (key >= key_count) return false;
    if (!gate->settled) {
        if (uptime_ms < BOARD_KEY_BOOT_SETTLE_MS) return false;
        /* Latch once, so uint32 uptime wrap cannot reopen the boot window. */
        gate->settled = true;
    }
    return true;
}
