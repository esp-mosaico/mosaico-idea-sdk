// SPDX-License-Identifier: Apache-2.0
#ifndef ESP_PLATFORM
#define _POSIX_C_SOURCE 200809L
#endif

#include "mosaico_tz.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TZ_EPOCH_FLOOR UINT32_C(1577836800) /* 2020-01-01T00:00:00Z */

/* Classic alphabetic POSIX TZ rules (avoid angle-bracket names for newlib compatibility).
 * Index 0 MUST stay Asia/Shanghai so zero-initialized product stores default to CST-8. */
static const mosaico_tz_entry_t k_zones[] = {
    [0]  = {"Asia/Shanghai",                  "上海 / 北京",     "Beijing / Shanghai", "CST-8",                         480, false},
    [1]  = {"Pacific/Honolulu",               "檀香山",          "Honolulu",           "HST10",                        -600, false},
    [2]  = {"America/Anchorage",              "安克雷奇",        "Anchorage",          "AKST9AKDT,M3.2.0,M11.1.0",     -540, true},
    [3]  = {"America/Los_Angeles",            "洛杉矶",          "Los Angeles",        "PST8PDT,M3.2.0,M11.1.0",       -480, true},
    [4]  = {"America/Phoenix",                "凤凰城",          "Phoenix",            "MST7",                         -420, false},
    [5]  = {"America/Denver",                 "丹佛",            "Denver",             "MST7MDT,M3.2.0,M11.1.0",       -420, true},
    [6]  = {"America/Mexico_City",            "墨西哥城",        "Mexico City",        "CST6",                         -360, false},
    [7]  = {"America/Chicago",                "芝加哥",          "Chicago",            "CST6CDT,M3.2.0,M11.1.0",       -360, true},
    [8]  = {"America/Bogota",                 "波哥大",          "Bogota",             "COT5",                         -300, false},
    [9]  = {"America/New_York",               "纽约",            "New York",           "EST5EDT,M3.2.0,M11.1.0",       -300, true},
    [10] = {"America/Halifax",                "哈利法克斯",      "Halifax",            "AST4ADT,M3.2.0,M11.1.0",       -240, true},
    [11] = {"America/St_Johns",               "圣约翰斯",        "St. John's",         "NST3:30NDT,M3.2.0,M11.1.0",    -210, true},
    [12] = {"America/Sao_Paulo",              "圣保罗",          "Sao Paulo",          "BRT3",                         -180, false},
    [13] = {"America/Argentina/Buenos_Aires", "布宜诺斯艾利斯",  "Buenos Aires",       "ART3",                         -180, false},
    [14] = {"Etc/UTC",                        "协调世界时",      "UTC",                "UTC0",                            0, false},
    [15] = {"Europe/London",                  "伦敦",            "London",             "GMT0BST,M3.5.0/1,M10.5.0",        0, true},
    [16] = {"Europe/Paris",                   "巴黎",            "Paris",              "CET-1CEST,M3.5.0,M10.5.0/3",     60, true},
    [17] = {"Europe/Berlin",                  "柏林",            "Berlin",             "CET-1CEST,M3.5.0,M10.5.0/3",     60, true},
    [18] = {"Africa/Lagos",                   "拉各斯",          "Lagos",              "WAT-1",                          60, false},
    [19] = {"Europe/Athens",                  "雅典",            "Athens",             "EET-2EEST,M3.5.0/3,M10.5.0/4",  120, true},
    [20] = {"Africa/Johannesburg",            "约翰内斯堡",      "Johannesburg",       "SAST-2",                        120, false},
    [21] = {"Europe/Istanbul",                "伊斯坦布尔",      "Istanbul",           "TRT-3",                         180, false},
    [22] = {"Europe/Moscow",                  "莫斯科",          "Moscow",             "MSK-3",                         180, false},
    [23] = {"Asia/Riyadh",                    "利雅得",          "Riyadh",             "AST-3",                         180, false},
    [24] = {"Asia/Dubai",                     "迪拜",            "Dubai",              "GST-4",                         240, false},
    [25] = {"Asia/Karachi",                   "卡拉奇",          "Karachi",            "PKT-5",                         300, false},
    [26] = {"Asia/Kolkata",                   "加尔各答",        "Kolkata",            "IST-5:30",                      330, false},
    [27] = {"Asia/Kathmandu",                 "加德满都",        "Kathmandu",          "NPT-5:45",                      345, false},
    [28] = {"Asia/Dhaka",                     "达卡",            "Dhaka",              "BST-6",                         360, false},
    [29] = {"Asia/Yangon",                    "仰光",            "Yangon",             "MMT-6:30",                      390, false},
    [30] = {"Asia/Bangkok",                   "曼谷",            "Bangkok",            "ICT-7",                         420, false},
    [31] = {"Asia/Jakarta",                   "雅加达",          "Jakarta",            "WIB-7",                         420, false},
    [32] = {"Asia/Hong_Kong",                 "香港",            "Hong Kong",          "HKT-8",                         480, false},
    [33] = {"Asia/Taipei",                    "台北",            "Taipei",             "CST-8",                         480, false},
    [34] = {"Asia/Singapore",                 "新加坡",          "Singapore",          "SGT-8",                         480, false},
    [35] = {"Australia/Perth",                "珀斯",            "Perth",              "AWST-8",                        480, false},
    [36] = {"Asia/Tokyo",                     "东京",            "Tokyo",              "JST-9",                         540, false},
    [37] = {"Asia/Seoul",                     "首尔",            "Seoul",              "KST-9",                         540, false},
    [38] = {"Australia/Adelaide",             "阿德莱德",        "Adelaide",           "ACST-9:30ACDT,M10.1.0,M4.1.0/3",570, true},
    [39] = {"Australia/Brisbane",             "布里斯班",        "Brisbane",           "AEST-10",                       600, false},
    [40] = {"Australia/Sydney",               "悉尼",            "Sydney",             "AEST-10AEDT,M10.1.0,M4.1.0/3",  600, true},
    [41] = {"Pacific/Auckland",               "奥克兰",          "Auckland",           "NZST-12NZDT,M9.5.0,M4.1.0/3",   720, true},
};

#define TZ_ZONE_COUNT (sizeof(k_zones) / sizeof(k_zones[0]))

/* West-to-east order for manual UI pickers (UTC-10 .. UTC+12). */
static const uint8_t k_display_order[] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
    14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25,
    26, 27, 28, 29, 30, 31, 0, 32, 33, 34, 35, 36, 37,
    38, 39, 40, 41
};

_Static_assert(sizeof(k_display_order) == TZ_ZONE_COUNT, "display order must cover all zones");

typedef struct {
    const char *iana;
    uint8_t idx;
} tz_alias_t;

static const tz_alias_t k_aliases[] = {
    {"Asia/Chongqing", 0}, {"Asia/Harbin", 0}, {"Asia/Urumqi", 0}, {"Asia/Macau", 32},
    {"Asia/Kuala_Lumpur", 34}, {"Asia/Manila", 34}, {"Asia/Brunei", 34}, {"Asia/Makassar", 34},
    {"Asia/Ho_Chi_Minh", 30}, {"Asia/Saigon", 30}, {"Asia/Phnom_Penh", 30}, {"Asia/Vientiane", 30},
    {"Asia/Calcutta", 26}, {"Asia/Colombo", 26}, {"Asia/Rangoon", 29},
    {"Asia/Almaty", 25}, {"Asia/Tashkent", 25},
    {"Asia/Muscat", 24}, {"Asia/Baku", 24}, {"Asia/Tbilisi", 24}, {"Asia/Yerevan", 24},
    {"Asia/Qatar", 23}, {"Asia/Kuwait", 23}, {"Asia/Bahrain", 23}, {"Asia/Baghdad", 23},
    {"Africa/Nairobi", 23}, {"Europe/Minsk", 22},
    {"Europe/Helsinki", 19}, {"Europe/Bucharest", 19}, {"Europe/Sofia", 19},
    {"Europe/Kyiv", 19}, {"Europe/Kiev", 19}, {"Europe/Tallinn", 19},
    {"Europe/Riga", 19}, {"Europe/Vilnius", 19},
    {"Europe/Rome", 17}, {"Europe/Madrid", 16}, {"Europe/Amsterdam", 17},
    {"Europe/Brussels", 16}, {"Europe/Zurich", 17}, {"Europe/Vienna", 17},
    {"Europe/Warsaw", 17}, {"Europe/Prague", 17}, {"Europe/Budapest", 17},
    {"Europe/Stockholm", 17}, {"Europe/Oslo", 17}, {"Europe/Copenhagen", 17},
    {"Europe/Belgrade", 17}, {"Europe/Zagreb", 17}, {"Europe/Luxembourg", 16},
    {"Europe/Dublin", 15}, {"Europe/Lisbon", 15},
    {"Etc/GMT", 14}, {"UTC", 14}, {"GMT", 14}, {"Atlantic/Reykjavik", 14},
    {"Africa/Accra", 14},
    {"America/Vancouver", 3}, {"America/Tijuana", 3}, {"America/Edmonton", 5},
    {"America/Winnipeg", 7}, {"America/Monterrey", 6}, {"America/Guatemala", 6},
    {"America/Costa_Rica", 6},
    {"America/Toronto", 9}, {"America/Detroit", 9}, {"America/Montreal", 9},
    {"America/Indiana/Indianapolis", 9},
    {"America/Lima", 8}, {"America/Panama", 8}, {"America/Guayaquil", 8},
    {"America/Jamaica", 8}, {"America/Cancun", 8},
    {"America/Moncton", 10}, {"America/Glace_Bay", 10},
    {"America/Buenos_Aires", 13}, {"America/Montevideo", 13},
    {"America/Fortaleza", 12}, {"America/Recife", 12},
    {"Australia/Melbourne", 40}, {"Australia/Canberra", 40}, {"Australia/Hobart", 40},
    {"Australia/Lindeman", 39}, {"Pacific/Guam", 39}, {"Pacific/Port_Moresby", 39},
    {"US/Pacific", 3}, {"US/Mountain", 5},
    {"US/Central", 7}, {"US/Eastern", 9}, {"US/Hawaii", 1}, {"US/Alaska", 2},
};

static char s_applied_posix[48];
static _Atomic uint32_t s_tz_gen;

bool mosaico_tz_valid_offset_min(int off_min)
{
    return off_min >= MOSAICO_TZ_MIN_OFFSET_MIN && off_min <= MOSAICO_TZ_MAX_OFFSET_MIN;
}

unsigned mosaico_tz_count(void)
{
    return (unsigned)TZ_ZONE_COUNT;
}

const mosaico_tz_entry_t *mosaico_tz_get(uint8_t idx)
{
    return (idx < TZ_ZONE_COUNT) ? &k_zones[idx] : NULL;
}

uint8_t mosaico_tz_display_index(unsigned pos)
{
    return (pos < TZ_ZONE_COUNT) ? k_display_order[pos] : 0u;
}

static uint8_t normalize_idx(uint8_t idx, int16_t custom_min)
{
    if (idx < TZ_ZONE_COUNT) return idx;
    if (idx == MOSAICO_TZ_CUSTOM && mosaico_tz_valid_offset_min((int)custom_min)) {
        return MOSAICO_TZ_CUSTOM;
    }
    return 0u;
}

void mosaico_tz_format_posix(uint8_t idx, int16_t custom_min, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    uint8_t norm = normalize_idx(idx, custom_min);
    if (norm < TZ_ZONE_COUNT) {
        snprintf(out, cap, "%s", k_zones[norm].posix);
        return;
    }
    /* POSIX TZ sign is inverted relative to ISO UTC offset (UTC+5:30 => UTC-5:30). */
    int off = (int)custom_min;
    if (off == 0) {
        snprintf(out, cap, "UTC0");
        return;
    }
    char sign = (off > 0) ? '-' : '+';
    int mag = (off < 0) ? -off : off;
    int hh = mag / 60;
    int mm = mag % 60;
    if (mm == 0) snprintf(out, cap, "UTC%c%d", sign, hh);
    else snprintf(out, cap, "UTC%c%d:%02d", sign, hh, mm);
}

bool mosaico_tz_apply_posix(const char *posix)
{
    if (!posix || !posix[0]) return false;
    const char *cur = getenv("TZ");
    if (s_applied_posix[0] != '\0' && strcmp(s_applied_posix, posix) == 0 &&
        cur && strcmp(cur, posix) == 0) {
        return false;
    }
#ifdef _WIN32
    _putenv_s("TZ", posix);
    _tzset();
#else
    if (setenv("TZ", posix, 1) != 0) return false;
    tzset();
#endif
    snprintf(s_applied_posix, sizeof(s_applied_posix), "%s", posix);
    atomic_fetch_add_explicit(&s_tz_gen, 1u, memory_order_release);
    return true;
}

bool mosaico_tz_apply(uint8_t idx, int16_t custom_min)
{
    char posix[48];
    mosaico_tz_format_posix(idx, custom_min, posix, sizeof(posix));
    return mosaico_tz_apply_posix(posix);
}

uint32_t mosaico_tz_generation(void)
{
    return atomic_load_explicit(&s_tz_gen, memory_order_acquire);
}

int mosaico_tz_std_offset_min(uint8_t idx, int16_t custom_min)
{
    uint8_t norm = normalize_idx(idx, custom_min);
    if (norm < TZ_ZONE_COUNT) return (int)k_zones[norm].std_off_min;
    return (int)custom_min;
}

int mosaico_tz_offset_min_at(time_t t)
{
    struct tm lt, gt;
#ifdef _WIN32
    if (localtime_s(&lt, &t) != 0 || gmtime_s(&gt, &t) != 0) return 0;
#else
    if (!localtime_r(&t, &lt) || !gmtime_r(&t, &gt)) return 0;
#endif
    int diff = (lt.tm_hour - gt.tm_hour) * 60 + (lt.tm_min - gt.tm_min);
    int day_diff = lt.tm_yday - gt.tm_yday;
    if (lt.tm_year != gt.tm_year) {
        day_diff = (lt.tm_year > gt.tm_year) ? 1 : -1;
    }
    return diff + day_diff * 1440;
}

int mosaico_tz_current_offset_min(uint8_t idx, int16_t custom_min,
                                  uint32_t epoch_s, uint32_t fallback_epoch_s)
{
    uint8_t norm = normalize_idx(idx, custom_min);
    if (norm == MOSAICO_TZ_CUSTOM) return (int)custom_min;
    if (norm < TZ_ZONE_COUNT && !k_zones[norm].has_dst) return (int)k_zones[norm].std_off_min;

    time_t ref = 0;
    if (epoch_s >= TZ_EPOCH_FLOOR) {
        ref = (time_t)epoch_s;
    } else if (fallback_epoch_s >= TZ_EPOCH_FLOOR) {
        ref = (time_t)fallback_epoch_s;
    } else {
        time_t now = time(NULL);
        if (now >= (time_t)TZ_EPOCH_FLOOR) ref = now;
    }
    if (ref >= (time_t)TZ_EPOCH_FLOOR) {
        char wanted[48];
        mosaico_tz_format_posix(norm, custom_min, wanted, sizeof(wanted));
        const char *cur = getenv("TZ");
        if (cur && strcmp(cur, wanted) == 0) {
            int off = mosaico_tz_offset_min_at(ref);
            if (mosaico_tz_valid_offset_min(off)) return off;
        }
    }
    return mosaico_tz_std_offset_min(norm, custom_min);
}

uint32_t mosaico_tz_local_day_sec(uint8_t idx, int16_t custom_min,
                                  uint32_t epoch_s, uint32_t fallback_epoch_s)
{
    int64_t off_s = (int64_t)mosaico_tz_current_offset_min(
                        idx, custom_min, epoch_s, fallback_epoch_s) * 60LL;
    int64_t rem = ((int64_t)epoch_s + off_s) % 86400LL;
    if (rem < 0) rem += 86400LL;
    return (uint32_t)rem;
}

void mosaico_tz_format_offset(int off_min, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (off_min == 0) {
        snprintf(out, cap, "UTC+0");
        return;
    }
    char sign = (off_min > 0) ? '+' : '-';
    int mag = (off_min < 0) ? -off_min : off_min;
    int hh = mag / 60;
    int mm = mag % 60;
    if (mm == 0) snprintf(out, cap, "UTC%c%d", sign, hh);
    else snprintf(out, cap, "UTC%c%d:%02d", sign, hh, mm);
}

void mosaico_tz_city_label(uint8_t idx, bool en, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (idx < TZ_ZONE_COUNT) {
        snprintf(out, cap, "%s", en ? k_zones[idx].en : k_zones[idx].zh);
        return;
    }
    snprintf(out, cap, "%s", en ? "Local (IP)" : "本地 (IP)");
}

void mosaico_tz_short_label(uint8_t idx, int16_t custom_min,
                            uint32_t epoch_s, uint32_t fallback_epoch_s,
                            bool en, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    uint8_t norm = normalize_idx(idx, custom_min);
    char off[16];
    char city[32];
    mosaico_tz_format_offset(
        mosaico_tz_current_offset_min(norm, custom_min, epoch_s, fallback_epoch_s),
        off, sizeof(off));
    mosaico_tz_city_label(norm, en, city, sizeof(city));
    snprintf(out, cap, "%s · %s", off, city);
}

/* --- Minimal zero-allocation JSON scanner (depth-bounded, unescapes \/) --- */

static const char *js_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    return p;
}

static const char *js_read_str(const char *p, char *out, size_t cap, bool *truncated)
{
    if (*p != '"') return NULL;
    ++p;
    size_t n = 0u;
    bool trunc = false;
    while (*p && *p != '"') {
        unsigned char ch = (unsigned char)*p++;
        if (ch < 0x20u) return NULL;
        if (ch == '\\') {
            char esc = *p++;
            if (!esc) return NULL;
            switch (esc) {
            case '"':  ch = '"'; break;
            case '\\': ch = '\\'; break;
            case '/':  ch = '/'; break;
            case 'b':  ch = '\b'; break;
            case 'f':  ch = '\f'; break;
            case 'n':  ch = '\n'; break;
            case 'r':  ch = '\r'; break;
            case 't':  ch = '\t'; break;
            case 'u':
                for (int i = 0; i < 4; ++i) {
                    if (!isxdigit((unsigned char)p[i])) return NULL;
                }
                p += 4;
                ch = '?';
                break;
            default: return NULL;
            }
        }
        if (out && cap > 0u) {
            if (n + 1u < cap) out[n++] = (char)ch;
            else trunc = true;
        }
    }
    if (*p != '"') return NULL;
    if (out && cap > 0u) out[n] = '\0';
    if (truncated) *truncated = trunc;
    return p + 1;
}

static const char *js_skip(const char *p, int depth)
{
    if (depth > 8) return NULL;
    p = js_ws(p);
    if (*p == '"') return js_read_str(p, NULL, 0u, NULL);
    if (*p == '{' || *p == '[') {
        char close = (*p == '{') ? '}' : ']';
        bool is_obj = (*p == '{');
        p = js_ws(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (is_obj) {
                p = js_read_str(js_ws(p), NULL, 0u, NULL);
                if (!p) return NULL;
                p = js_ws(p);
                if (*p != ':') return NULL;
                ++p;
            }
            p = js_skip(p, depth + 1);
            if (!p) return NULL;
            p = js_ws(p);
            if (*p == close) return p + 1;
            if (*p != ',') return NULL;
            ++p;
        }
    }
    if (strncmp(p, "true", 4) == 0) return p + 4;
    if (strncmp(p, "false", 5) == 0) return p + 5;
    if (strncmp(p, "null", 4) == 0) return p + 4;
    if (*p == '-' || isdigit((unsigned char)*p)) {
        if (*p == '-') ++p;
        if (!isdigit((unsigned char)*p)) return NULL;
        while (isdigit((unsigned char)*p)) ++p;
        if (*p == '.') {
            ++p;
            if (!isdigit((unsigned char)*p)) return NULL;
            while (isdigit((unsigned char)*p)) ++p;
        }
        if (*p == 'e' || *p == 'E') {
            ++p;
            if (*p == '+' || *p == '-') ++p;
            if (!isdigit((unsigned char)*p)) return NULL;
            while (isdigit((unsigned char)*p)) ++p;
        }
        return p;
    }
    return NULL;
}

static const char *js_read_int(const char *p, long *out_val, bool *ok)
{
    *ok = false;
    p = js_ws(p);
    if (*p != '-' && !isdigit((unsigned char)*p)) return js_skip(p, 1);
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (!end || end == p) return NULL;
    if (*end == '.' || *end == 'e' || *end == 'E') return js_skip(p, 1);
    *out_val = v;
    *ok = true;
    return end;
}

static bool valid_iana_name(const char *s)
{
    if (!s) return false;
    size_t len = strlen(s);
    if (len < 3u || len > 47u) return false;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = isalnum(c) || c == '/' || c == '_' || c == '-' || c == '+';
        if (!ok) return false;
    }
    return true;
}

static bool store_offset_sec(long sec, int *out_off_min, bool *has_off)
{
    if (sec < (long)MOSAICO_TZ_MIN_OFFSET_MIN * 60L ||
        sec > (long)MOSAICO_TZ_MAX_OFFSET_MIN * 60L) {
        return false;
    }
    if ((sec % 60L) != 0L) return false;
    int min = (int)(sec / 60L);
    if (!mosaico_tz_valid_offset_min(min)) return false;
    *out_off_min = min;
    *has_off = true;
    return true;
}

static const char *parse_tz_object(const char *p, char *iana, size_t iana_cap,
                                   int *off_min, bool *has_off)
{
    p = js_ws(p);
    if (*p != '{') return NULL;
    p = js_ws(p + 1);
    if (*p == '}') return p + 1;
    for (;;) {
        char key[24];
        bool trunc = false;
        p = js_read_str(js_ws(p), key, sizeof(key), &trunc);
        if (!p) return NULL;
        p = js_ws(p);
        if (*p != ':') return NULL;
        p = js_ws(p + 1);
        if (!trunc && (strcmp(key, "id") == 0 || strcmp(key, "timezone") == 0) && *p == '"') {
            char val[48];
            bool vtrunc = false;
            p = js_read_str(p, val, sizeof(val), &vtrunc);
            if (!p) return NULL;
            if (!vtrunc && valid_iana_name(val) && iana && iana_cap > 0u) {
                snprintf(iana, iana_cap, "%s", val);
            }
        } else if (!trunc && strcmp(key, "offset") == 0) {
            long sec = 0;
            bool ok = false;
            p = js_read_int(p, &sec, &ok);
            if (!p) return NULL;
            if (ok) (void)store_offset_sec(sec, off_min, has_off);
        } else {
            p = js_skip(p, 2);
            if (!p) return NULL;
        }
        p = js_ws(p);
        if (*p == '}') return p + 1;
        if (*p != ',') return NULL;
        ++p;
    }
}

bool mosaico_tz_parse_json(const char *json, char *out_iana, size_t iana_cap,
                           int *out_off_min, bool *has_off)
{
    if (out_iana && iana_cap > 0u) out_iana[0] = '\0';
    if (out_off_min) *out_off_min = 0;
    if (has_off) *has_off = false;
    if (!json) return false;

    const char *p = js_ws(json);
    if (*p != '{') return false;
    p = js_ws(p + 1);
    if (*p == '}') return false;

    char iana[48] = {0};
    int off_min = 0;
    bool got_off = false;
    bool saw_success_false = false;

    for (;;) {
        char key[24];
        bool trunc = false;
        p = js_read_str(js_ws(p), key, sizeof(key), &trunc);
        if (!p) return false;
        p = js_ws(p);
        if (*p != ':') return false;
        p = js_ws(p + 1);

        if (!trunc && strcmp(key, "success") == 0) {
            if (strncmp(p, "false", 5) == 0) {
                saw_success_false = true;
                p += 5;
            } else if (strncmp(p, "true", 4) == 0) {
                p += 4;
            } else {
                p = js_skip(p, 1);
            }
        } else if (!trunc && strcmp(key, "timezone") == 0) {
            if (*p == '"') {
                char val[48];
                bool vtrunc = false;
                p = js_read_str(p, val, sizeof(val), &vtrunc);
                if (p && !vtrunc && valid_iana_name(val)) {
                    snprintf(iana, sizeof(iana), "%s", val);
                }
            } else if (*p == '{') {
                p = parse_tz_object(p, iana, sizeof(iana), &off_min, &got_off);
            } else {
                p = js_skip(p, 1);
            }
        } else if (!trunc && strcmp(key, "location") == 0 && *p == '{') {
            p = parse_tz_object(p, iana, sizeof(iana), &off_min, &got_off);
        } else if (!trunc && strcmp(key, "offset") == 0) {
            long sec = 0;
            bool ok = false;
            p = js_read_int(p, &sec, &ok);
            if (p && ok && !got_off) (void)store_offset_sec(sec, &off_min, &got_off);
        } else {
            p = js_skip(p, 1);
        }
        if (!p) return false;
        p = js_ws(p);
        if (*p == '}') {
            ++p;
            break;
        }
        if (*p != ',') return false;
        ++p;
    }

    if (saw_success_false) return false;
    if (iana[0] == '\0' && !got_off) return false;
    if (out_iana && iana_cap > 0u) snprintf(out_iana, iana_cap, "%s", iana);
    if (out_off_min) *out_off_min = off_min;
    if (has_off) *has_off = got_off;
    return true;
}

static bool valid_coord(double lat, double lon)
{
    if (!(lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0)) return false;
    /* Reject (0, 0) Null Island sentinel returned by some unlocated IPs. */
    if (lat > -0.001 && lat < 0.001 && lon > -0.001 && lon < 0.001) return false;
    return true;
}

static const char *js_read_coord(const char *p, double *out_val, bool *ok)
{
    *ok = false;
    p = js_ws(p);
    if (*p == '"') {
        char buf[32];
        bool trunc = false;
        const char *next = js_read_str(p, buf, sizeof(buf), &trunc);
        if (!next) return NULL;
        if (!trunc && buf[0] != '\0') {
            char *end = NULL;
            double v = strtod(buf, &end);
            if (end && end != buf && *end == '\0' && (v >= -180.0 && v <= 180.0)) {
                *out_val = v;
                *ok = true;
            }
        }
        return next;
    }
    if (*p == '-' || isdigit((unsigned char)*p)) {
        char *end = NULL;
        double v = strtod(p, &end);
        if (!end || end == p) return NULL;
        if (v >= -180.0 && v <= 180.0) {
            *out_val = v;
            *ok = true;
        }
        return end;
    }
    return js_skip(p, 1);
}

static void geo_copy_clean(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u || !src) return;
    size_t n = 0u;
    for (size_t i = 0u; src[i] != '\0' && n + 1u < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c >= 0x20u && c != 0x7Fu) dst[n++] = (char)c;
    }
    while (n > 0u && dst[n - 1u] == ' ') --n;
    dst[n] = '\0';
}

typedef struct {
    double lat;
    double lon;
    bool has_lat;
    bool has_lon;
    bool saw_false;
    char city[32];
    char country[16];
} geo_acc_t;

static const char *parse_geo_fields(const char *p, geo_acc_t *acc, int depth)
{
    p = js_ws(p);
    if (*p != '{' || depth > 2) return NULL;
    p = js_ws(p + 1);
    if (*p == '}') return p + 1;
    for (;;) {
        char key[24];
        bool trunc = false;
        p = js_read_str(js_ws(p), key, sizeof(key), &trunc);
        if (!p) return NULL;
        p = js_ws(p);
        if (*p != ':') return NULL;
        p = js_ws(p + 1);

        if (!trunc && depth == 0 && strcmp(key, "success") == 0) {
            if (strncmp(p, "false", 5) == 0) { acc->saw_false = true; p += 5; }
            else if (strncmp(p, "true", 4) == 0) { p += 4; }
            else { p = js_skip(p, depth + 1); }
        } else if (!trunc && (strcmp(key, "latitude") == 0 || strcmp(key, "lat") == 0)) {
            double v = 0.0;
            bool ok = false;
            p = js_read_coord(p, &v, &ok);
            if (p && ok && !acc->has_lat) { acc->lat = v; acc->has_lat = true; }
        } else if (!trunc && (strcmp(key, "longitude") == 0 || strcmp(key, "lon") == 0)) {
            double v = 0.0;
            bool ok = false;
            p = js_read_coord(p, &v, &ok);
            if (p && ok && !acc->has_lon) { acc->lon = v; acc->has_lon = true; }
        } else if (!trunc && strcmp(key, "city") == 0 && *p == '"') {
            char val[48];
            p = js_read_str(p, val, sizeof(val), NULL);
            if (p && val[0] != '\0' && acc->city[0] == '\0') {
                geo_copy_clean(acc->city, sizeof(acc->city), val);
            }
        } else if (!trunc && strcmp(key, "country_code") == 0 && *p == '"') {
            char val[24];
            p = js_read_str(p, val, sizeof(val), NULL);
            if (p && val[0] != '\0') {
                geo_copy_clean(acc->country, sizeof(acc->country), val);
            }
        } else if (!trunc && strcmp(key, "country") == 0 && *p == '"') {
            char val[24];
            p = js_read_str(p, val, sizeof(val), NULL);
            if (p && val[0] != '\0' && acc->country[0] == '\0') {
                geo_copy_clean(acc->country, sizeof(acc->country), val);
            }
        } else if (!trunc && depth == 0 && strcmp(key, "location") == 0 && *p == '{') {
            p = parse_geo_fields(p, acc, depth + 1);
        } else {
            p = js_skip(p, depth + 1);
        }
        if (!p) return NULL;
        p = js_ws(p);
        if (*p == '}') return p + 1;
        if (*p != ',') return NULL;
        ++p;
    }
}

bool mosaico_tz_parse_geo(const char *json, mosaico_geo_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!json) return false;
    geo_acc_t acc;
    memset(&acc, 0, sizeof(acc));
    if (!parse_geo_fields(json, &acc, 0)) return false;
    if (acc.saw_false || !acc.has_lat || !acc.has_lon) return false;
    if (!valid_coord(acc.lat, acc.lon)) return false;
    out->valid = true;
    out->lat = (float)acc.lat;
    out->lon = (float)acc.lon;
    snprintf(out->city, sizeof(out->city), "%s", acc.city);
    snprintf(out->country, sizeof(out->country), "%s", acc.country);
    return true;
}

bool mosaico_tz_resolve(const char *iana, bool has_off, int off_min,
                        uint8_t *out_idx, int16_t *out_custom_min)
{
    if (!out_idx || !out_custom_min) return false;
    *out_idx = 0u;
    *out_custom_min = 0;

    if (iana && iana[0] != '\0') {
        for (unsigned i = 0u; i < TZ_ZONE_COUNT; ++i) {
            if (strcmp(k_zones[i].iana, iana) == 0) {
                *out_idx = (uint8_t)i;
                return true;
            }
        }
        for (size_t i = 0u; i < sizeof(k_aliases) / sizeof(k_aliases[0]); ++i) {
            if (strcmp(k_aliases[i].iana, iana) == 0) {
                *out_idx = k_aliases[i].idx;
                return true;
            }
        }
    }
    if (has_off && mosaico_tz_valid_offset_min(off_min)) {
        *out_idx = MOSAICO_TZ_CUSTOM;
        *out_custom_min = (int16_t)off_min;
        return true;
    }
    return false;
}
