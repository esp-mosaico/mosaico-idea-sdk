// SPDX-License-Identifier: Apache-2.0
#include "mosaico_lunar.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_gregorian_helpers(void)
{
    assert(mosaico_is_leap_year(2000));
    assert(!mosaico_is_leap_year(1900));
    assert(mosaico_is_leap_year(2024));
    assert(!mosaico_is_leap_year(2026));
    assert(mosaico_days_in_month(2024, 2) == 29);
    assert(mosaico_days_in_month(2026, 2) == 28);
    assert(mosaico_days_in_month(2026, 4) == 30);
    assert(mosaico_days_in_month(2026, 12) == 31);

    /* 2026-12-18 is Friday (5), 1970-01-01 is Thursday (4). */
    assert(mosaico_weekday_of(1970, 1, 1) == 4);
    assert(mosaico_weekday_of(2026, 12, 18) == 5);
    assert(mosaico_days_between(2024, 2, 28, 2024, 3, 1) == 2);
    assert(mosaico_days_between(2026, 2, 28, 2026, 3, 1) == 1);
    assert(mosaico_days_between(2026, 1, 1, 2026, 1, 1) == 0);
}

static void test_lunar_dates_terms_and_festivals(void)
{
    mosaico_lunar_t lu;
    char buf[32];

    /* Bounds rejection */
    assert(!mosaico_lunar_from_gregorian(1900, 12, 31, &lu));
    assert(!mosaico_lunar_from_gregorian(2100, 1, 1, &lu));
    assert(!mosaico_lunar_from_gregorian(2026, 2, 29, &lu));
    assert(!mosaico_lunar_from_gregorian(2026, 13, 1, &lu));
    assert(!mosaico_lunar_from_gregorian(2026, 1, 1, NULL));

    /* 2026-02-17: Spring Festival (丙午马年 正月初一) */
    assert(mosaico_lunar_from_gregorian(2026, 2, 17, &lu));
    assert(lu.lunar_year == 2026 && lu.lunar_month == 1 && lu.lunar_day == 1 && !lu.is_leap);
    assert(lu.fest_zh && strcmp(lu.fest_zh, "春节") == 0);
    mosaico_lunar_format_short(&lu, buf, sizeof(buf));
    assert(strcmp(buf, "春节") == 0);
    mosaico_lunar_format_year_gz(lu.lunar_year, buf, sizeof(buf));
    assert(strcmp(buf, "丙午马年") == 0);

    /* 2026-02-16: Lunar New Year's Eve (乙巳蛇年 腊月廿九) */
    assert(mosaico_lunar_from_gregorian(2026, 2, 16, &lu));
    assert(lu.lunar_year == 2025 && lu.lunar_month == 12 && !lu.is_leap);
    assert(lu.fest_zh && strcmp(lu.fest_zh, "除夕") == 0);
    mosaico_lunar_format_year_gz(lu.lunar_year, buf, sizeof(buf));
    assert(strcmp(buf, "乙巳蛇年") == 0);

    /* 2025-07-25: Leap 6th month day 1 (闰六月) */
    assert(mosaico_lunar_from_gregorian(2025, 7, 25, &lu));
    assert(lu.lunar_year == 2025 && lu.lunar_month == 6 && lu.lunar_day == 1 && lu.is_leap);
    mosaico_lunar_format_short(&lu, buf, sizeof(buf));
    assert(strcmp(buf, "闰六月") == 0);

    /* 2026-01-05: Xiaohan historical correction */
    assert(mosaico_lunar_from_gregorian(2026, 1, 5, &lu));
    assert(lu.solar_term == 0 && lu.term_zh && strcmp(lu.term_zh, "小寒") == 0);
    mosaico_lunar_format_short(&lu, buf, sizeof(buf));
    assert(strcmp(buf, "小寒") == 0);

    /* 2026-09-25: Mid-Autumn Festival (八月十五) */
    assert(mosaico_lunar_from_gregorian(2026, 9, 25, &lu));
    assert(lu.lunar_month == 8 && lu.lunar_day == 15 && !lu.is_leap);
    assert(lu.fest_zh && strcmp(lu.fest_zh, "中秋") == 0);

    /* 2026-10-01: National Day */
    assert(mosaico_lunar_from_gregorian(2026, 10, 1, &lu));
    assert(lu.fest_zh && strcmp(lu.fest_zh, "国庆") == 0);

    /* Boundary years 1901 and 2099 succeed cleanly. */
    assert(mosaico_lunar_from_gregorian(1901, 1, 1, &lu));
    assert(mosaico_lunar_from_gregorian(2099, 12, 31, &lu));
}

int main(void)
{
    test_gregorian_helpers();
    test_lunar_dates_terms_and_festivals();
    printf("[PASS] mosaico_lunar\n");
    return 0;
}
