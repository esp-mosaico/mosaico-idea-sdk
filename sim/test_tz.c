// SPDX-License-Identifier: Apache-2.0
#define _POSIX_C_SOURCE 200809L

#include "mosaico_tz.h"
#include "mosaico_tz_net.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t find_zone(const char *iana)
{
    for (unsigned i = 0u; i < mosaico_tz_count(); ++i) {
        const mosaico_tz_entry_t *e = mosaico_tz_get((uint8_t)i);
        if (e && strcmp(e->iana, iana) == 0) return (uint8_t)i;
    }
    assert(0 && "zone missing");
    return 0u;
}

static void test_catalog_and_display_order(void)
{
    unsigned n = mosaico_tz_count();
    assert(n >= 36u && n < 200u);

    const mosaico_tz_entry_t *z0 = mosaico_tz_get(0u);
    assert(z0 && strcmp(z0->iana, "Asia/Shanghai") == 0);
    assert(strcmp(z0->posix, "CST-8") == 0 && z0->std_off_min == 480 && !z0->has_dst);
    assert(mosaico_tz_get((uint8_t)n) == NULL);
    assert(mosaico_tz_get(MOSAICO_TZ_CUSTOM) == NULL);

    /* Display order must be a west-to-east bijection covering every catalog index. */
    uint8_t seen[256] = {0};
    int prev_off = -9999;
    for (unsigned p = 0u; p < n; ++p) {
        uint8_t idx = mosaico_tz_display_index(p);
        assert(idx < n && !seen[idx]);
        seen[idx] = 1u;
        const mosaico_tz_entry_t *e = mosaico_tz_get(idx);
        assert(e && e->iana && e->zh && e->en && e->posix);
        assert(e->std_off_min >= prev_off);
        prev_off = e->std_off_min;
    }
    assert(mosaico_tz_display_index(n) == 0u);
    assert(mosaico_tz_valid_offset_min(-720));
    assert(mosaico_tz_valid_offset_min(840));
    assert(!mosaico_tz_valid_offset_min(-721));
    assert(!mosaico_tz_valid_offset_min(841));
}

static void test_posix_dst_and_labels(void)
{
    char buf[64];

    /* Inverted POSIX sign checks for custom offsets. */
    const struct {
        int16_t off;
        const char *posix;
        const char *iso;
    } cases[] = {
        {0,    "UTC0",      "UTC+0"},
        {480,  "UTC-8",     "UTC+8"},
        {-300, "UTC+5",     "UTC-5"},
        {330,  "UTC-5:30",  "UTC+5:30"},
        {-210, "UTC+3:30",  "UTC-3:30"},
        {345,  "UTC-5:45",  "UTC+5:45"},
        {765,  "UTC-12:45", "UTC+12:45"},
        {-720, "UTC+12",    "UTC-12"},
        {840,  "UTC-14",    "UTC+14"},
    };
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        mosaico_tz_format_posix(MOSAICO_TZ_CUSTOM, cases[i].off, buf, sizeof(buf));
        assert(strcmp(buf, cases[i].posix) == 0);
        mosaico_tz_format_offset(cases[i].off, buf, sizeof(buf));
        assert(strcmp(buf, cases[i].iso) == 0);
    }

    /* Out-of-range custom offset falls back safely to index 0 (CST-8). */
    mosaico_tz_format_posix(MOSAICO_TZ_CUSTOM, 4095, buf, sizeof(buf));
    assert(strcmp(buf, "CST-8") == 0);
    assert(mosaico_tz_std_offset_min(MOSAICO_TZ_CUSTOM, 4095) == 480);

    /* 2026-12-17T02:00:00Z = 1797472800 (northern winter, southern summer). */
    const uint32_t dec_utc = 1797472800u;
    /* 2026-07-01T12:00:00Z = 1782907200 (northern summer, southern winter). */
    const uint32_t jul_utc = 1782907200u;

    const struct {
        const char *iana;
        uint32_t epoch;
        int exp_off;
    } wall[] = {
        {"Asia/Shanghai",    dec_utc,  480},
        {"America/New_York", dec_utc, -300},
        {"America/New_York", jul_utc, -240},
        {"Europe/London",    dec_utc,    0},
        {"Europe/London",    jul_utc,   60},
        {"Asia/Kolkata",     dec_utc,  330},
        {"Asia/Kathmandu",   dec_utc,  345},
        {"Australia/Sydney", dec_utc,  660},
        {"Australia/Sydney", jul_utc,  600},
        {"Pacific/Auckland", dec_utc,  780},
        {"Pacific/Honolulu", dec_utc, -600},
    };
    for (size_t i = 0u; i < sizeof(wall) / sizeof(wall[0]); ++i) {
        uint8_t idx = find_zone(wall[i].iana);
        (void)mosaico_tz_apply(idx, 0);
        uint32_t gen0 = mosaico_tz_generation();
        assert(!mosaico_tz_apply(idx, 0)); /* idempotent */
        assert(mosaico_tz_generation() == gen0);
        assert(mosaico_tz_current_offset_min(idx, 0, wall[i].epoch, 0u) == wall[i].exp_off);
    }

    assert(mosaico_tz_apply(MOSAICO_TZ_CUSTOM, -210));
    assert(mosaico_tz_offset_min_at((time_t)dec_utc) == -210);
    assert(mosaico_tz_apply(MOSAICO_TZ_CUSTOM, 330));
    assert(mosaico_tz_offset_min_at((time_t)dec_utc) == 330);
    /* 2026-12-17T02:00:00Z + 5:30 => 07:30 = 27000s */
    assert(mosaico_tz_local_day_sec(MOSAICO_TZ_CUSTOM, 330, dec_utc, 0u) == 27000u);

    mosaico_tz_short_label(MOSAICO_TZ_CUSTOM, 330, dec_utc, 0u, true, buf, sizeof(buf));
    assert(strstr(buf, "UTC+5:30") != NULL && strstr(buf, "Local (IP)") != NULL);
    mosaico_tz_city_label(find_zone("Asia/Tokyo"), false, buf, sizeof(buf));
    assert(strcmp(buf, "东京") == 0);

    (void)mosaico_tz_apply(0u, 0);
}

static void test_json_geo_and_resolve(void)
{
    char iana[48];
    int off = 0;
    bool has_off = false;
    uint8_t idx = 0u;
    int16_t custom = 0;

    /* ipwho.is */
    assert(mosaico_tz_parse_json(
        "{ \"success\": true, \"timezone\": { \"id\": \"Asia/Singapore\", "
        "\"abbr\": \"+08\", \"is_dst\": false, \"offset\": 28800, \"utc\": \"+08:00\" } }",
        iana, sizeof(iana), &off, &has_off));
    assert(strcmp(iana, "Asia/Singapore") == 0 && has_off && off == 480);
    assert(mosaico_tz_resolve(iana, has_off, off, &idx, &custom) &&
           idx == find_zone("Asia/Singapore"));

    /* ipwho.is failure */
    assert(!mosaico_tz_parse_json("{\"success\":false,\"message\":\"limit\"}",
                                  iana, sizeof(iana), &off, &has_off));

    /* api.ip.sb/geoip with escaped slash and offset */
    assert(mosaico_tz_parse_json(
        "{\"continent_code\":\"AS\",\"offset\":28800,\"timezone\":\"Asia\\/Hong_Kong\"}",
        iana, sizeof(iana), &off, &has_off));
    assert(strcmp(iana, "Asia/Hong_Kong") == 0 && has_off && off == 480);

    /* get.geojs.io without offset */
    assert(mosaico_tz_parse_json(
        "{\"accuracy\":1000,\"tags\":[\"a\",{\"b\":2}],\"timezone\":\"America\\/Los_Angeles\"}",
        iana, sizeof(iana), &off, &has_off));
    assert(strcmp(iana, "America/Los_Angeles") == 0 && !has_off);
    assert(mosaico_tz_resolve(iana, has_off, off, &idx, &custom) &&
           idx == find_zone("America/Los_Angeles"));

    /* api.ipapi.is (flat & nested location.timezone variants) */
    assert(mosaico_tz_parse_json(
        "{\"ip\":\"1.2.3.4\",\"hostname\":null,\"is_bogon\":false,\"timezone\":\"Asia/Shanghai\"}",
        iana, sizeof(iana), &off, &has_off));
    assert(strcmp(iana, "Asia/Shanghai") == 0 && !has_off);
    assert(mosaico_tz_parse_json(
        "{\"ip\":\"1.2.3.4\",\"location\":{\"country\":\"France\",\"timezone\":\"Europe/Paris\"}}",
        iana, sizeof(iana), &off, &has_off));
    assert(strcmp(iana, "Europe/Paris") == 0 && !has_off);

    /* Aliases and unlisted IANA fallback to custom offset */
    assert(mosaico_tz_resolve("Asia/Chongqing", false, 0, &idx, &custom) && idx == 0u);
    assert(mosaico_tz_resolve("Europe/Rome", false, 0, &idx, &custom) &&
           idx == find_zone("Europe/Berlin"));
    assert(mosaico_tz_resolve("UTC", false, 0, &idx, &custom) && idx == find_zone("Etc/UTC"));

    assert(mosaico_tz_parse_json("{\"timezone\":{\"id\":\"Pacific/Chatham\",\"offset\":49500}}",
                                 iana, sizeof(iana), &off, &has_off));
    assert(has_off && off == 825);
    assert(mosaico_tz_resolve(iana, has_off, off, &idx, &custom) &&
           idx == MOSAICO_TZ_CUSTOM && custom == 825);
    assert(!mosaico_tz_resolve("Mars/Olympus", false, 0, &idx, &custom));

    /* Malformed / HTML / invalid offsets */
    assert(!mosaico_tz_parse_json(NULL, iana, sizeof(iana), &off, &has_off));
    assert(!mosaico_tz_parse_json("", iana, sizeof(iana), &off, &has_off));
    assert(!mosaico_tz_parse_json("{}", iana, sizeof(iana), &off, &has_off));
    assert(!mosaico_tz_parse_json("<!DOCTYPE html><title>Blocked</title>",
                                  iana, sizeof(iana), &off, &has_off));
    assert(!mosaico_tz_parse_json("{\"timezone\":null}", iana, sizeof(iana), &off, &has_off));
    assert(!mosaico_tz_parse_json("{\"timezone\":\"Asia/Shanghai\"", iana, sizeof(iana), &off, &has_off));
    assert(!mosaico_tz_parse_json("{\"offset\":99999}", iana, sizeof(iana), &off, &has_off));
    assert(!mosaico_tz_parse_json("{\"offset\":123}", iana, sizeof(iana), &off, &has_off));

    /* Geolocation parsing: numeric, stringified, nested location, Null Island rejection */
    mosaico_geo_t geo;
    assert(mosaico_tz_parse_geo(
        "{\"success\":true,\"latitude\":31.2304,\"longitude\":121.4737,"
        "\"city\":\"Shanghai\",\"country_code\":\"CN\"}", &geo));
    assert(geo.valid && fabsf(geo.lat - 31.2304f) < 0.001f &&
           fabsf(geo.lon - 121.4737f) < 0.001f &&
           strcmp(geo.city, "Shanghai") == 0 && strcmp(geo.country, "CN") == 0);

    assert(mosaico_tz_parse_geo(
        "{\"latitude\":\"35.6762\",\"longitude\":\"139.6503\",\"city\":\"Tokyo\",\"country\":\"JP\"}",
        &geo));
    assert(geo.valid && fabsf(geo.lat - 35.6762f) < 0.001f && strcmp(geo.city, "Tokyo") == 0);

    assert(mosaico_tz_parse_geo(
        "{\"location\":{\"latitude\":48.8566,\"longitude\":2.3522,\"city\":\"Paris\",\"country_code\":\"FR\"}}",
        &geo));
    assert(geo.valid && strcmp(geo.city, "Paris") == 0 && strcmp(geo.country, "FR") == 0);

    assert(!mosaico_tz_parse_geo("{\"latitude\":0,\"longitude\":0,\"city\":\"Nowhere\"}", &geo));
    assert(!mosaico_tz_parse_geo("{\"success\":false,\"latitude\":31.2,\"longitude\":121.5}", &geo));
    assert(!mosaico_tz_parse_geo("{\"latitude\":95.0,\"longitude\":12.0}", &geo));
    assert(!mosaico_tz_parse_geo("{\"latitude\":10.0,\"longitude\":-181.0}", &geo));
}

static void test_net_offline_lifecycle(void)
{
    mosaico_tz_net_set_offline(true);
    mosaico_tz_net_set_user_agent("Test-App/1.0'\"`");
    mosaico_tz_net_init();
    assert(mosaico_tz_net_state() == MOSAICO_TZ_NET_IDLE);

    mosaico_geo_t geo;
    assert(!mosaico_tz_net_get_geo(&geo));

    assert(!mosaico_tz_net_request_now());
    assert(mosaico_tz_net_state() == MOSAICO_TZ_NET_ERR);

    mosaico_tz_net_result_t res;
    assert(!mosaico_tz_net_poll(true, true, "OfficeWiFi", 1000u, &res));
    assert(!res.tz_ok);

    mosaico_tz_net_reset_auto();
    assert(mosaico_tz_net_state() == MOSAICO_TZ_NET_IDLE);
    mosaico_tz_net_wait_idle(50u);
    assert(mosaico_tz_net_state() == MOSAICO_TZ_NET_IDLE);
    mosaico_tz_net_set_offline(false);
}

int main(void)
{
    test_catalog_and_display_order();
    test_posix_dst_and_labels();
    test_json_geo_and_resolve();
    test_net_offline_lifecycle();
    printf("[PASS] mosaico_tz\n");
    return 0;
}
