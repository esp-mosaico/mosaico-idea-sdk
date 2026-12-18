// SPDX-License-Identifier: Apache-2.0
/**
 * Complete offline 1901-2099 Chinese Lunar Calendar, 24 Solar Terms,
 * Stem-Branch / Zodiac, Festival lookup, and exact Gregorian date math.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int lunar_year;
    int lunar_month;      /* 1..12 */
    int lunar_day;        /* 1..30 */
    bool is_leap;
    int solar_term;       /* -1 if none, else 0..23 */
    const char *term_zh;  /* NULL if none */
    const char *fest_zh;  /* NULL if none */
} mosaico_lunar_t;

bool mosaico_is_leap_year(int y);
int mosaico_days_in_month(int y, int m);
int32_t mosaico_gregorian_to_jdn(int y, int m, int d);
int mosaico_weekday_of(int y, int m, int d); /* 0=Sun..6=Sat */
int32_t mosaico_days_between(int y1, int m1, int d1, int y2, int m2, int d2);

bool mosaico_lunar_from_gregorian(int y, int m, int d, mosaico_lunar_t *out);
void mosaico_lunar_format_short(const mosaico_lunar_t *lu, char *out, size_t cap);
void mosaico_lunar_format_year_gz(int lunar_year, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
