// SPDX-License-Identifier: Apache-2.0
/**
 * Asynchronous HTTPS IP-to-timezone & coarse geolocation lookup worker.
 *
 * Uses a PSRAM-allocated job buffer and PSRAM task stack on ESP32-S31 so
 * persistent internal SRAM overhead stays near zero. Never touches NVS or
 * flash directly; callers poll mosaico_tz_net_poll() from their main loop to
 * apply and persist resolved timezones.
 */
#pragma once

#include "mosaico_tz.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MOSAICO_TZ_NET_IDLE = 0,
    MOSAICO_TZ_NET_BUSY,
    MOSAICO_TZ_NET_OK,
    MOSAICO_TZ_NET_ERR,
} mosaico_tz_net_state_t;

typedef struct {
    bool tz_ok;
    uint8_t idx;
    int16_t custom_min;
    bool geo_ok;
    mosaico_geo_t geo;
} mosaico_tz_net_result_t;

void mosaico_tz_net_init(void);
void mosaico_tz_net_set_user_agent(const char *user_agent);
/* Force offline mode (useful for deterministic host/unit tests). */
void mosaico_tz_net_set_offline(bool offline);
void mosaico_tz_net_stop(void);
void mosaico_tz_net_wait_idle(uint32_t timeout_ms);
/* Reset boot-level auto-detection latch (e.g. after factory reset). */
void mosaico_tz_net_reset_auto(void);
/* Trigger an immediate lookup (e.g. from Settings -> Time Zone). */
bool mosaico_tz_net_request_now(void);
/* Trigger an IP geolocation lookup if no coordinates are cached yet. */
bool mosaico_tz_net_request_geo(void);
/* Read the latest IP-resolved coarse coordinates/city (thread-safe). */
bool mosaico_tz_net_get_geo(mosaico_geo_t *out);
mosaico_tz_net_state_t mosaico_tz_net_state(void);

/* Poll from main UI / service loop.
 * Returns true when a completed lookup produced a timezone while auto_enabled
 * is true, populating *out_result (if non-NULL). Coarse geo coordinates are
 * cached internally regardless of auto_enabled. */
bool mosaico_tz_net_poll(bool auto_enabled, bool wifi_online,
                         const char *wifi_ssid, uint32_t now_ms,
                         mosaico_tz_net_result_t *out_result);

#ifdef __cplusplus
}
#endif
