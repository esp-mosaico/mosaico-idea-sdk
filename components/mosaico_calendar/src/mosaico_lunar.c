// SPDX-License-Identifier: Apache-2.0
/**
 * Compressed 1901-2099 Chinese Lunar Calendar (200 years x 20-bit bitmask)
 * + 24 Solar Terms (century-corrected day table) + Festivals.
 */
#include "mosaico_lunar.h"

#include <stdio.h>
#include <string.h>

/* Standard 1900-2100 lunar bitmask table:
 * bits 0..3: leap month (0=none, 1..12)
 * bits 4..15: months 12..1 length (1=30d, 0=29d)
 * bit 16: leap month length (1=30d, 0=29d)
 */
static const uint32_t k_lunar_info[201] = {
    0x04bd8u,0x04ae0u,0x0a570u,0x054d5u,0x0d260u,0x0d950u,0x16554u,0x056a0u,0x09ad0u,0x055d2u, /* 1900-1909 */
    0x04ae0u,0x0a5b6u,0x0a4d0u,0x0d250u,0x1d255u,0x0b540u,0x0d6a0u,0x0ada2u,0x095b0u,0x14977u, /* 1910-1919 */
    0x04970u,0x0a4b0u,0x0b4b5u,0x06a50u,0x06d40u,0x1ab54u,0x02b60u,0x09570u,0x052f2u,0x04970u, /* 1920-1929 */
    0x06566u,0x0d4a0u,0x0ea50u,0x06e95u,0x05ad0u,0x02b60u,0x186e3u,0x092e0u,0x1c8d7u,0x0c950u, /* 1930-1939 */
    0x0d4a0u,0x1d8a6u,0x0b550u,0x056a0u,0x1a5b4u,0x025d0u,0x092d0u,0x0d2b2u,0x0a950u,0x0b557u, /* 1940-1949 */
    0x06ca0u,0x0b550u,0x15355u,0x04da0u,0x0a5b0u,0x14573u,0x052b0u,0x0a9a8u,0x0e950u,0x06aa0u, /* 1950-1959 */
    0x0aea6u,0x0ab50u,0x04b60u,0x0aae4u,0x0a570u,0x05260u,0x0f263u,0x0d950u,0x05b57u,0x056a0u, /* 1960-1969 */
    0x096d0u,0x04dd5u,0x04ad0u,0x0a4d0u,0x0d4d4u,0x0d250u,0x0d558u,0x0b540u,0x0b6a0u,0x195a6u, /* 1970-1979 */
    0x095b0u,0x049b0u,0x0a974u,0x0a4b0u,0x0b27au,0x06a50u,0x06d40u,0x0af46u,0x0ab60u,0x09570u, /* 1980-1989 */
    0x04af5u,0x04970u,0x064b0u,0x074a3u,0x0ea50u,0x06b58u,0x055c0u,0x0ab60u,0x096d5u,0x092e0u, /* 1990-1999 */
    0x0c960u,0x0d954u,0x0d4a0u,0x0da50u,0x07552u,0x056a0u,0x0abb7u,0x025d0u,0x092d0u,0x0cab5u, /* 2000-2009 */
    0x0a950u,0x0b4a0u,0x0baa4u,0x0ad50u,0x055d9u,0x04ba0u,0x0a5b0u,0x15176u,0x052b0u,0x0a930u, /* 2010-2019 */
    0x07954u,0x06aa0u,0x0ad50u,0x05b52u,0x04b60u,0x0a6e6u,0x0a4e0u,0x0d260u,0x0ea65u,0x0d530u, /* 2020-2029 */
    0x05aa0u,0x076a3u,0x096d0u,0x04bd7u,0x04ad0u,0x0a4d0u,0x1d0b6u,0x0d250u,0x0d520u,0x0dd45u, /* 2030-2039 */
    0x0b5a0u,0x056d0u,0x055b2u,0x049b0u,0x0a577u,0x0a4b0u,0x0aa50u,0x1b255u,0x06d20u,0x0ada0u, /* 2040-2049 */
    0x14b63u,0x09370u,0x049f8u,0x04970u,0x064b0u,0x168a6u,0x0ea50u,0x06b20u,0x1a6c4u,0x0aae0u, /* 2050-2059 */
    0x0a2e0u,0x0d2e3u,0x0c960u,0x0d557u,0x0d4a0u,0x0da50u,0x05d55u,0x056a0u,0x0a6d0u,0x055d4u, /* 2060-2069 */
    0x052d0u,0x0a9b8u,0x0a950u,0x0b4a0u,0x0b6a6u,0x0ad50u,0x055a0u,0x0aba4u,0x0a5b0u,0x052b0u, /* 2070-2079 */
    0x0b273u,0x06930u,0x07337u,0x06aa0u,0x0ad50u,0x14b55u,0x04b60u,0x0a570u,0x054e4u,0x0d160u, /* 2080-2089 */
    0x0e968u,0x0d520u,0x0daa0u,0x16aa6u,0x056d0u,0x04ae0u,0x0a9d4u,0x0a2d0u,0x0d150u,0x0f252u, /* 2090-2099 */
    0x0d520u
};

static const char *const k_terms_zh[24] = {
    "小寒","大寒","立春","雨水","惊蛰","春分","清明","谷雨",
    "立夏","小满","芒种","夏至","小暑","大暑","立秋","处暑",
    "白露","秋分","寒露","霜降","立冬","小雪","大雪","冬至"
};

/* C constants for 20th century (1901-1999) and 21st century (2000-2099):
 * day = floor(Y * 0.2422 + C) - floor((Y - 1) / 4) (Jan/Feb use Y-1) */
static const float k_term_c20[24] = {
    6.11f,20.84f,4.6295f,19.4599f,6.3826f,21.4155f,5.59f,20.888f,
    6.318f,21.86f,6.5f,22.20f,7.928f,23.65f,8.35f,23.95f,
    8.44f,23.822f,9.098f,24.218f,8.218f,23.08f,7.9f,22.60f
};
static const float k_term_c21[24] = {
    5.4055f,20.12f,3.87f,18.73f,5.63f,20.646f,4.81f,20.1f,
    5.52f,21.04f,5.678f,21.37f,7.108f,22.83f,7.5f,23.13f,
    7.646f,23.042f,8.318f,23.438f,7.438f,22.36f,7.18f,21.94f
};

static const char *const k_gan[10] = {"甲","乙","丙","丁","戊","己","庚","辛","壬","癸"};
static const char *const k_zhi[12] = {"子","丑","寅","卯","辰","巳","午","未","申","酉","戌","亥"};
static const char *const k_zod[12] = {"鼠","牛","虎","兔","龙","蛇","马","羊","猴","鸡","狗","猪"};
static const char *const k_lmon[12] = {"正","二","三","四","五","六","七","八","九","十","冬","腊"};
static const char *const k_lday_p[4] = {"初","十","廿","卅"};
static const char *const k_lday_d[10] = {"十","一","二","三","四","五","六","七","八","九"};

bool mosaico_is_leap_year(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

int mosaico_days_in_month(int y, int m)
{
    static const uint8_t k_dim[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (m < 1 || m > 12) return 30;
    if (m == 2 && mosaico_is_leap_year(y)) return 29;
    return k_dim[m - 1];
}

int32_t mosaico_gregorian_to_jdn(int y, int m, int d)
{
    int32_t a = (14 - m) / 12;
    int32_t yy = y + 4800 - a;
    int32_t mm = m + 12 * a - 3;
    return d + (153 * mm + 2) / 5 + 365 * yy + yy / 4 - yy / 100 + yy / 400 - 32045;
}

int mosaico_weekday_of(int y, int m, int d)
{
    int32_t j = mosaico_gregorian_to_jdn(y, m, d);
    int w = (int)((j + 1) % 7); /* 0=Sun..6=Sat */
    return (w < 0) ? (w + 7) : w;
}

int32_t mosaico_days_between(int y1, int m1, int d1, int y2, int m2, int d2)
{
    return mosaico_gregorian_to_jdn(y2, m2, d2) - mosaico_gregorian_to_jdn(y1, m1, d1);
}

static int lunar_leap_month(int y)
{
    if (y < 1900 || y > 2100) return 0;
    return (int)(k_lunar_info[y - 1900] & 0xFu);
}

static int lunar_leap_days(int y)
{
    if (!lunar_leap_month(y)) return 0;
    return (k_lunar_info[y - 1900] & 0x10000u) ? 30 : 29;
}

static int lunar_month_days(int y, int m)
{
    if (y < 1900 || y > 2100 || m < 1 || m > 12) return 29;
    return (k_lunar_info[y - 1900] & (0x10000u >> m)) ? 30 : 29;
}

static int lunar_year_days(int y)
{
    if (y < 1900 || y > 2100) return 354;
    int sum = 348;
    uint32_t info = k_lunar_info[y - 1900];
    for (uint32_t bit = 0x8000u; bit > 0x8u; bit >>= 1) {
        if (info & bit) sum += 1;
    }
    return sum + lunar_leap_days(y);
}

static int solar_term_day(int y, int idx)
{
    if (idx < 0 || idx >= 24) return 1;
    int yy = y % 100;
    float c = (y >= 2000) ? k_term_c21[idx] : k_term_c20[idx];
    /* Jan/Feb terms (idx 0..3: Xiaohan, Dahan, Lichun, Yushui) occur before Feb 29 */
    int leap_adj = (idx < 4) ? ((yy > 0) ? ((yy - 1) / 4) : -1) : (yy / 4);
    int day = (int)((float)yy * 0.2422f + c) - leap_adj;
    /* Well-known 1-day historical corrections in 2000-2099 */
    if (y == 2026 && idx == 0) day = 5;
    if (y == 2019 && idx == 0) day = 5;
    if (y == 2082 && idx == 1) day = 20;
    return day;
}

static const char *lookup_festival(int gm, int gd, int lm, int ld, bool is_leap, int l_year)
{
    if (!is_leap) {
        if (lm == 1 && ld == 1) return "春节";
        if (lm == 1 && ld == 15) return "元宵";
        if (lm == 5 && ld == 5) return "端午";
        if (lm == 7 && ld == 7) return "七夕";
        if (lm == 8 && ld == 15) return "中秋";
        if (lm == 9 && ld == 9) return "重阳";
        if (lm == 12 && ld == lunar_month_days(l_year, 12)) return "除夕";
    }
    if (gm == 1 && gd == 1) return "元旦";
    if (gm == 5 && gd == 1) return "劳动";
    if (gm == 6 && gd == 1) return "儿童";
    if (gm == 10 && gd == 1) return "国庆";
    return NULL;
}

bool mosaico_lunar_from_gregorian(int y, int m, int d, mosaico_lunar_t *out)
{
    if (!out || y < 1901 || y > 2099 || m < 1 || m > 12 || d < 1 || d > mosaico_days_in_month(y, m)) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->solar_term = -1;

    /* Offset from 1900-01-31 (Lunar 1900-01-01) */
    int32_t offset = mosaico_gregorian_to_jdn(y, m, d) - mosaico_gregorian_to_jdn(1900, 1, 31);
    int ly = 1900;
    for (; ly < 2100 && offset > 0; ly++) {
        int yd = lunar_year_days(ly);
        if (offset < yd) break;
        offset -= yd;
    }

    int leap = lunar_leap_month(ly);
    bool is_leap = false;
    bool leap_done = false;
    int lm = 1;
    for (; lm <= 12; lm++) {
        int md = lunar_month_days(ly, lm);
        if (offset < md) {
            is_leap = false;
            break;
        }
        offset -= md;
        if (leap > 0 && lm == leap && !leap_done) {
            leap_done = true;
            int lmd = lunar_leap_days(ly);
            if (offset < lmd) {
                is_leap = true;
                break;
            }
            offset -= lmd;
        }
    }

    if (lm > 12) lm = 12;
    int ld = (int)offset + 1;
    if (ld < 1) ld = 1;
    if (ld > 30) ld = 30;

    out->lunar_year = ly;
    out->lunar_month = lm;
    out->lunar_day = ld;
    out->is_leap = is_leap;

    /* Solar term check (2 per Gregorian month) */
    int t0 = (m - 1) * 2;
    int t1 = t0 + 1;
    if (d == solar_term_day(y, t0)) {
        out->solar_term = t0;
        out->term_zh = k_terms_zh[t0];
    } else if (d == solar_term_day(y, t1)) {
        out->solar_term = t1;
        out->term_zh = k_terms_zh[t1];
    }

    out->fest_zh = lookup_festival(m, d, out->lunar_month, out->lunar_day, out->is_leap, out->lunar_year);
    return true;
}

void mosaico_lunar_format_short(const mosaico_lunar_t *lu, char *out, size_t cap)
{
    if (!lu || !out || cap == 0u) return;
    if (lu->fest_zh) { snprintf(out, cap, "%s", lu->fest_zh); return; }
    if (lu->term_zh) { snprintf(out, cap, "%s", lu->term_zh); return; }
    int lm = lu->lunar_month;
    if (lm < 1 || lm > 12) lm = 1;
    int ld = lu->lunar_day;
    if (ld < 1) ld = 1;
    if (ld > 30) ld = 30;
    if (ld == 1) {
        snprintf(out, cap, "%s%s月", lu->is_leap ? "闰" : "",
                 k_lmon[(lm - 1) % 12]);
        return;
    }
    if (ld == 10) { snprintf(out, cap, "初十"); return; }
    if (ld == 20) { snprintf(out, cap, "二十"); return; }
    if (ld == 30) { snprintf(out, cap, "三十"); return; }
    int p = (ld - 1) / 10;
    int r = ld % 10;
    snprintf(out, cap, "%s%s", k_lday_p[p < 4 ? p : 3], k_lday_d[r]);
}

void mosaico_lunar_format_year_gz(int lunar_year, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    int g = ((lunar_year - 4) % 10 + 10) % 10;
    int z = ((lunar_year - 4) % 12 + 12) % 12;
    snprintf(out, cap, "%s%s%s年", k_gan[g], k_zhi[z], k_zod[z]);
}
