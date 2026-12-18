// SPDX-License-Identifier: Apache-2.0
/**
 * Reusable timezone catalog, POSIX TZ application, DST-aware offset helpers,
 * and zero-allocation IP-geolocation JSON parsing for ESP-Mosaico products.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Special catalog index representing an unlisted UTC offset in minutes. */
#define MOSAICO_TZ_CUSTOM 0xFFu

/* Bounds for valid UTC offsets in minutes (-12:00 .. +14:00). */
#define MOSAICO_TZ_MIN_OFFSET_MIN (-720)
#define MOSAICO_TZ_MAX_OFFSET_MIN 840

typedef struct {
    const char *iana;
    const char *zh;
    const char *en;
    const char *posix;
    int16_t std_off_min;
    bool has_dst;
} mosaico_tz_entry_t;

typedef struct {
    bool valid;
    float lat;
    float lon;
    char city[32];
    char country[16];
} mosaico_geo_t;

/* Catalog access (index 0 is always Asia/Shanghai so zeroed configs default to CST-8). */
unsigned mosaico_tz_count(void);
const mosaico_tz_entry_t *mosaico_tz_get(uint8_t idx);
/* Maps UI picker row (0..count-1, sorted west-to-east) to stable catalog index. */
uint8_t mosaico_tz_display_index(unsigned pos);
bool mosaico_tz_valid_offset_min(int off_min);

/* Format POSIX TZ string (handles inverted POSIX sign for MOSAICO_TZ_CUSTOM). */
void mosaico_tz_format_posix(uint8_t idx, int16_t custom_min, char *out, size_t cap);

/* Apply POSIX TZ via setenv("TZ", ..., 1) + tzset(). Returns true on change. */
bool mosaico_tz_apply_posix(const char *posix);
bool mosaico_tz_apply(uint8_t idx, int16_t custom_min);
/* Monotonic counter incremented whenever mosaico_tz_apply*() changes active TZ. */
uint32_t mosaico_tz_generation(void);

/* Offset & display formatting helpers. */
int mosaico_tz_std_offset_min(uint8_t idx, int16_t custom_min);
int mosaico_tz_offset_min_at(time_t t);
int mosaico_tz_current_offset_min(uint8_t idx, int16_t custom_min,
                                  uint32_t epoch_s, uint32_t fallback_epoch_s);
uint32_t mosaico_tz_local_day_sec(uint8_t idx, int16_t custom_min,
                                  uint32_t epoch_s, uint32_t fallback_epoch_s);
void mosaico_tz_format_offset(int off_min, char *out, size_t cap);
void mosaico_tz_city_label(uint8_t idx, bool en, char *out, size_t cap);
void mosaico_tz_short_label(uint8_t idx, int16_t custom_min,
                            uint32_t epoch_s, uint32_t fallback_epoch_s,
                            bool en, char *out, size_t cap);

/* Pure-C JSON parser supporting ipwho.is, api.ip.sb, get.geojs.io, ipapi.is, ipinfo.io. */
bool mosaico_tz_parse_json(const char *json, char *out_iana, size_t iana_cap,
                           int *out_off_min, bool *has_off);

/* Parse approximate latitude/longitude/city/country from IP-geo JSON. */
bool mosaico_tz_parse_geo(const char *json, mosaico_geo_t *out);

/* Resolve IANA name (and/or UTC offset in minutes) into catalog index or MOSAICO_TZ_CUSTOM. */
bool mosaico_tz_resolve(const char *iana, bool has_off, int off_min,
                        uint8_t *out_idx, int16_t *out_custom_min);

#ifdef __cplusplus
}
#endif
