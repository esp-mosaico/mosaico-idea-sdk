# mosaico_tz

Reusable timezone catalog, POSIX TZ helper, pure-C IP geolocation JSON parser,
and PSRAM-backed asynchronous HTTPS auto-timezone / coarse-location worker for
ESP-Mosaico products.

## Components

- `mosaico_tz.h` (pure C, zero ESP-IDF dependencies):
  - 42 global cities (`Asia/Shanghai` at index `0` so zero-initialized product
    stores default to `CST-8`), 88 IANA aliases, and west-to-east UI display
    ordering.
  - Classic alphabetic POSIX TZ rules compatible with newlib `tzset()`, plus
    inverted-sign formatting for arbitrary custom UTC offsets (`-12:00..+14:00`).
  - Idempotent `setenv("TZ", ..., 1) + tzset()` application with a monotonic
    generation counter (`mosaico_tz_generation()`).
  - DST-aware offset and local day-second helpers plus bilingual (`zh`/`en`)
    city and short-label formatting.
  - Zero-allocation, depth-bounded JSON parser (`mosaico_tz_parse_json()`,
    `mosaico_tz_parse_geo()`) supporting `ipwho.is`, `api.ip.sb`,
    `get.geojs.io`, `api.ipapi.is`, and `ipinfo.io` with Null Island `(0, 0)`
    rejection.
- `mosaico_tz_net.h` (ESP-IDF & host POSIX):
  - Asynchronous keyless HTTPS lookup with four-endpoint fallback (including
    `api.ipapi.is` for mainland China egress).
  - On ESP32-S31, both the 4 KiB response job struct and the 8 KiB worker task
    stack are allocated in PSRAM (`MALLOC_CAP_SPIRAM`) for near-zero internal
    SRAM overhead.
  - Decoupled polling interface (`mosaico_tz_net_poll()`) with Wi-Fi link-up
    staggering (2 s), SSID-change cooldown (30 s), and exponential retry backoff
    (30 s / 60 s / 120 s). Products decide how to persist and apply results.

## Minimal usage

```c
#include "mosaico_tz.h"
#include "mosaico_tz_net.h"

mosaico_tz_apply(0, 0); /* Default CST-8 */
mosaico_tz_net_init();

/* In your periodic UI/service tick: */
mosaico_tz_net_result_t res;
if (mosaico_tz_net_poll(auto_tz_enabled, wifi_online, wifi_ssid, now_ms, &res)) {
    mosaico_tz_apply(res.idx, res.custom_min);
    /* Persist res.idx / res.custom_min in product storage. */
}
```
