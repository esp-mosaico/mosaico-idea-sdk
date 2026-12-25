/* Owns: the provisioning scan cache and the scans that fill it.
 * Tested by: board_source_contracts; hardware. */
/**
 * board_prov_scan.c -- the provisioning scan cache and its radio scans.
 *
 * The portal lists the networks the last scan found. This file owns that
 * cache and the scans that fill it: the station pre-scan before any SoftAP
 * is up, a refresh the portal asks for, stopping a scan, and turning
 * SCAN_DONE into a sorted, de-duplicated list. It knows nothing of
 * provisioning phases: board_network.c decides when to scan and what a
 * finished scan means for the phase it is in. The Wi-Fi owner is the only
 * caller, from its event handlers, init and shutdown; the portal's HTTP task
 * reads board_prov_scan_snapshot() alone.
 */
#include "board_network_internal.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"

static const char *TAG = "board_network";

static portMUX_TYPE s_scan_tap_lock = portMUX_INITIALIZER_UNLOCKED;
static mosaico_board_wifi_scan_tap_t s_scan_tap;
static void *s_scan_tap_ctx;

void mosaico_board_wifi_scan_tap_set(
        const mosaico_board_wifi_scan_tap_t *tap,
        void *user_context)
{
    portENTER_CRITICAL(&s_scan_tap_lock);
    if (tap != NULL) {
        s_scan_tap = *tap;
        s_scan_tap_ctx = user_context;
    } else {
        memset(&s_scan_tap, 0, sizeof(s_scan_tap));
        s_scan_tap_ctx = NULL;
    }
    portEXIT_CRITICAL(&s_scan_tap_lock);
}

static void scan_tap_snapshot(mosaico_board_wifi_scan_tap_t *out, void **out_ctx)
{
    portENTER_CRITICAL(&s_scan_tap_lock);
    *out = s_scan_tap;
    *out_ctx = s_scan_tap_ctx;
    portEXIT_CRITICAL(&s_scan_tap_lock);
}

/* The scan cache is a ~580-byte PSRAM block copied whole by readers. Guard it
 * with a mutex, not a critical section: that would hold interrupts off for
 * the whole PSRAM copy. Every user runs in task context. */
static provision_scan_cache_t *s_scan_cache;
static StaticSemaphore_t s_scan_cache_lock_storage;
static SemaphoreHandle_t s_scan_cache_lock;
static _Atomic uint32_t s_scan_generation;
static bool s_scan_in_progress;
static bool s_scan_stop_pending;

static uint32_t scan_generation_bump(void)
{
    uint32_t next = atomic_load_explicit(&s_scan_generation,
                                         memory_order_relaxed) + 1u;
    if (next == 0u) next = 1u;
    atomic_store_explicit(&s_scan_generation, next, memory_order_release);
    return next;
}

uint32_t board_prov_scan_generation(void)
{
    return atomic_load_explicit(&s_scan_generation, memory_order_acquire);
}

void board_prov_scan_init(void)
{
    if (s_scan_cache_lock == NULL) {
        /* Static storage: creation cannot fail, and the lock is never freed,
         * so shutdown and a later init can always take it. */
        s_scan_cache_lock = xSemaphoreCreateMutexStatic(&s_scan_cache_lock_storage);
    }
}

bool board_prov_scan_in_progress(void)
{
    return s_scan_in_progress;
}

bool board_prov_scan_stop_pending(void)
{
    return s_scan_stop_pending;
}

void board_prov_scan_clear_stop_pending(void)
{
    s_scan_stop_pending = false;
}

static void scan_cache_lock(void)
{
    /* Created by board_network_init() before any producer or reader runs. */
    (void)xSemaphoreTake(s_scan_cache_lock, portMAX_DELAY);
}

static void scan_cache_unlock(void)
{
    (void)xSemaphoreGive(s_scan_cache_lock);
}

static bool ensure_scan_cache(void)
{
    scan_cache_lock();
    const bool present = s_scan_cache != NULL;
    scan_cache_unlock();
    if (present) return true;
    provision_scan_cache_t *cache = heap_caps_calloc(
            1, sizeof(*cache), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (cache == NULL) {
        ESP_LOGW(TAG, "SoftAP scan cache allocation failed; manual SSID entry remains available");
        return false;
    }
    scan_cache_lock();
    if (s_scan_cache == NULL) {
        s_scan_cache = cache;
        cache = NULL;
    }
    scan_cache_unlock();
    free(cache);
    return true;
}

provision_scan_cache_t board_prov_scan_snapshot(void)
{
    provision_scan_cache_t snapshot = {0};
    scan_cache_lock();
    if (s_scan_cache != NULL) snapshot = *s_scan_cache;
    scan_cache_unlock();
    return snapshot;
}

void board_prov_scan_release(void)
{
    provision_scan_cache_t *cache;
    scan_cache_lock();
    cache = s_scan_cache;
    s_scan_cache = NULL;
    scan_cache_unlock();
    free(cache);
    s_scan_in_progress = false;
}

static void scan_cache_set_scanning(bool scanning)
{
    scan_cache_lock();
    if (s_scan_cache != NULL) s_scan_cache->scanning = scanning;
    scan_cache_unlock();
}

void board_prov_scan_request(void)
{
    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) != ESP_OK ||
        (mode != WIFI_MODE_STA && mode != WIFI_MODE_APSTA)) {
        /* Scanning requires a STA control block. AP-only provisioning relies
         * on the boot pre-scan cache and still permits manual SSID entry. */
        return;
    }
    if (!ensure_scan_cache() || s_scan_in_progress) return;

    s_scan_in_progress = true;
    scan_cache_set_scanning(true);
    wifi_scan_config_t config = {
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    esp_err_t err = esp_wifi_scan_start(&config, false);
    if (err != ESP_OK) {
        s_scan_in_progress = false;
        scan_cache_set_scanning(false);
        ESP_LOGW(TAG, "SoftAP Wi-Fi scan could not start: %s", esp_err_to_name(err));
    }
}

/* Scan the neighborhood while the radio is still a pure station, before any
 * SoftAP is up, and cache the result for the portal to present. In SoftAP+STA
 * mode a station scan repeatedly leaves the AP channel, which keeps the setup
 * SSID from settling in a phone's scan; pre-scanning here lets provisioning
 * serve a stable AP with no concurrent channel hopping. The SCAN_DONE handler
 * fills the same cache regardless of provisioning phase. */
esp_err_t board_prov_scan_start_station(void)
{
    if (!ensure_scan_cache()) return ESP_ERR_NO_MEM;
    if (s_scan_in_progress || s_scan_stop_pending) {
        return ESP_ERR_INVALID_STATE;
    }
    s_scan_in_progress = true;
    scan_cache_set_scanning(true);
    wifi_scan_config_t config = {
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    esp_err_t err = esp_wifi_scan_start(&config, false);
    if (err != ESP_OK) {
        s_scan_in_progress = false;
        scan_cache_set_scanning(false);
    }
    return err;
}

void board_prov_scan_prescan(void)
{
    esp_err_t err = board_prov_scan_start_station();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "STA pre-scan started for the provisioning network list");
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "STA pre-scan could not start: %s", esp_err_to_name(err));
    }
}

bool board_prov_scan_has_entries(void)
{
    bool has = false;
    scan_cache_lock();
    has = s_scan_cache != NULL && s_scan_cache->count > 0;
    scan_cache_unlock();
    return has;
}

void board_prov_scan_stop(void)
{
    if (!s_scan_in_progress) return;
    esp_err_t err = esp_wifi_scan_stop();
    if (err != ESP_OK && err != ESP_ERR_WIFI_STATE &&
        err != ESP_ERR_WIFI_NOT_STARTED) {
        ESP_LOGW(TAG, "SoftAP Wi-Fi scan stop failed: %s", esp_err_to_name(err));
    }
    /* Only a successful stop promises a matching SCAN_DONE to consume. An
     * error must not quarantine every later provisioning run waiting for an
     * event the driver will never publish. */
    s_scan_stop_pending = err == ESP_OK;
    if (!s_scan_stop_pending) (void)esp_wifi_clear_ap_list();
    s_scan_in_progress = false;
    scan_cache_set_scanning(false);
}

static void scan_cache_record_empty(void)
{
    scan_cache_lock();
    const uint32_t gen = scan_generation_bump();
    if (s_scan_cache != NULL) {
        s_scan_cache->count = 0;
        s_scan_cache->last_scan_us = esp_timer_get_time();
        s_scan_cache->generation = gen;
    }
    scan_cache_unlock();
}

static uint8_t scan_ssid_fold_ascii(uint8_t value)
{
    if (value >= (uint8_t)'A' && value <= (uint8_t)'Z') {
        return (uint8_t)(value + ((uint8_t)'a' - (uint8_t)'A'));
    }
    return value;
}

static int scan_ssid_compare(const provision_ap_t *left,
                             const provision_ap_t *right)
{
    size_t shared = left->ssid_len < right->ssid_len
                          ? left->ssid_len : right->ssid_len;

    /* SSIDs are byte-counted and may occupy all 32 bytes without a trailing
     * NUL. Fold ASCII only so UTF-8 multibyte sequences remain intact. */
    for (size_t i = 0; i < shared; i++) {
        uint8_t left_folded = scan_ssid_fold_ascii(left->ssid[i]);
        uint8_t right_folded = scan_ssid_fold_ascii(right->ssid[i]);
        if (left_folded != right_folded) {
            return left_folded < right_folded ? -1 : 1;
        }
    }
    if (left->ssid_len != right->ssid_len) {
        return left->ssid_len < right->ssid_len ? -1 : 1;
    }

    /* Case-only variants are distinct SSIDs. Use their original unsigned
     * bytes as a tie-breaker so their order does not depend on scan order. */
    int exact = memcmp(left->ssid, right->ssid, shared);
    return exact < 0 ? -1 : (exact > 0 ? 1 : 0);
}

static size_t scan_ssid_saved_rank(
        const uint8_t *ssid_bytes,
        size_t ssid_len,
        const char saved_ssids[MOSAICO_BOARD_WIFI_REMEMBERED_MAX][33],
        size_t saved_count)
{
    if (ssid_bytes == NULL || ssid_len == 0 || ssid_len > PROV_SSID_MAX) {
        return MOSAICO_BOARD_WIFI_REMEMBERED_MAX;
    }
    for (size_t i = 0; i < saved_count; i++) {
        if (strlen(saved_ssids[i]) == ssid_len &&
            memcmp(saved_ssids[i], ssid_bytes, ssid_len) == 0) {
            return i;
        }
    }
    return MOSAICO_BOARD_WIFI_REMEMBERED_MAX;
}

static void sort_scan_aps_vibe_order(
        provision_ap_t *aps,
        uint8_t count,
        const char saved_ssids[MOSAICO_BOARD_WIFI_REMEMBERED_MAX][33],
        size_t saved_count)
{
    size_t ranks[PROV_SCAN_LIMIT];
    for (uint8_t i = 0; i < count && i < PROV_SCAN_LIMIT; i++) {
        ranks[i] = scan_ssid_saved_rank(aps[i].ssid, aps[i].ssid_len,
                                        saved_ssids, saved_count);
    }
    for (uint8_t i = 1; i < count; i++) {
        provision_ap_t candidate = aps[i];
        size_t cand_rank = ranks[i];
        uint8_t position = i;
        while (position > 0) {
            size_t prev_rank = ranks[position - 1];
            int cmp = (prev_rank != cand_rank)
                          ? (cand_rank < prev_rank ? -1 : 1)
                          : scan_ssid_compare(&candidate, &aps[position - 1]);
            if (cmp >= 0) break;
            aps[position] = aps[position - 1];
            ranks[position] = ranks[position - 1];
            position--;
        }
        aps[position] = candidate;
        ranks[position] = cand_rank;
    }
}

board_prov_scan_done_t board_prov_scan_done(const wifi_event_sta_scan_done_t *event)
{
    if (s_scan_stop_pending) {
        s_scan_stop_pending = false;
        (void)esp_wifi_clear_ap_list();
        return BOARD_PROV_SCAN_STOP_DRAINED;
    }
    bool requested = s_scan_in_progress;
    s_scan_in_progress = false;
    scan_cache_set_scanning(false);
    if (!requested || event == NULL || event->status != 0) {
        (void)esp_wifi_clear_ap_list();
        if (requested) {
            scan_cache_record_empty();
            return BOARD_PROV_SCAN_FINISHED;
        }
        return BOARD_PROV_SCAN_IGNORED;
    }

    uint16_t available = 0;
    esp_err_t err = esp_wifi_scan_get_ap_num(&available);
    if (err != ESP_OK || available == 0) {
        (void)esp_wifi_clear_ap_list();
        mosaico_board_wifi_scan_tap_t tap;
        void *tap_ctx = NULL;
        scan_tap_snapshot(&tap, &tap_ctx);
        if (tap.on_begin != NULL) tap.on_begin(0u, tap_ctx);
        if (tap.on_end != NULL) tap.on_end(tap_ctx);
        scan_cache_record_empty();
        return BOARD_PROV_SCAN_FINISHED;
    }

#define PROV_SCAN_RAW_MAX 64u

    uint16_t count = available > PROV_SCAN_RAW_MAX ? PROV_SCAN_RAW_MAX : available;
    wifi_ap_record_t *records = heap_caps_calloc(
            count, sizeof(*records), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (records == NULL) {
        (void)esp_wifi_clear_ap_list();
        ESP_LOGW(TAG, "SoftAP Wi-Fi scan result allocation failed");
        scan_cache_record_empty();
        return BOARD_PROV_SCAN_FINISHED;
    }
    err = esp_wifi_scan_get_ap_records(&count, records);
    if (err != ESP_OK) {
        (void)esp_wifi_clear_ap_list();
        free(records);
        ESP_LOGW(TAG, "SoftAP Wi-Fi scan results failed: %s", esp_err_to_name(err));
        scan_cache_record_empty();
        return BOARD_PROV_SCAN_FINISHED;
    }

    mosaico_board_wifi_scan_tap_t tap;
    void *tap_ctx = NULL;
    scan_tap_snapshot(&tap, &tap_ctx);
    if (tap.on_begin != NULL) {
        tap.on_begin(count, tap_ctx);
    }
    if (tap.on_item != NULL) {
        for (uint16_t i = 0; i < count; i++) {
            const size_t tap_len = strnlen((const char *)records[i].ssid, PROV_SSID_MAX);
            tap.on_item(records[i].ssid, tap_len, records[i].bssid,
                        records[i].rssi, records[i].primary,
                        records[i].authmode != WIFI_AUTH_OPEN, tap_ctx);
        }
    }
    if (tap.on_end != NULL) {
        tap.on_end(tap_ctx);
    }

    char saved_ssids[MOSAICO_BOARD_WIFI_REMEMBERED_MAX][33] = {{0}};
    const size_t saved_count = mosaico_board_network_remembered_copy(
            saved_ssids, MOSAICO_BOARD_WIFI_REMEMBERED_MAX);

    provision_ap_t filtered[PROV_SCAN_LIMIT] = {0};
    uint8_t filtered_count = 0;
    for (uint16_t i = 0; i < count; i++) {
        size_t ssid_len = strnlen((const char *)records[i].ssid, PROV_SSID_MAX);
        if (ssid_len == 0) continue;
        bool duplicate = false;
        for (uint8_t j = 0; j < filtered_count; j++) {
            if (filtered[j].ssid_len == ssid_len &&
                memcmp(filtered[j].ssid, records[i].ssid, ssid_len) == 0) {
                if (records[i].rssi > filtered[j].rssi) {
                    filtered[j].rssi = records[i].rssi;
                    filtered[j].authmode = (uint8_t)records[i].authmode;
                }
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;

        provision_ap_t *target = NULL;
        const bool cand_saved =
                scan_ssid_saved_rank(records[i].ssid, ssid_len,
                                     saved_ssids, saved_count) < saved_count;
        if (filtered_count < PROV_SCAN_LIMIT) {
            target = &filtered[filtered_count++];
        } else {
            /* Vibe Mode eviction protection: never evict a saved AP with an
             * unsaved one, and let any newly seen saved AP replace the weakest
             * unsaved entry. */
            uint8_t weakest = PROV_SCAN_LIMIT;
            for (uint8_t j = 0; j < filtered_count; j++) {
                if (scan_ssid_saved_rank(filtered[j].ssid, filtered[j].ssid_len,
                                         saved_ssids, saved_count) < saved_count) {
                    continue;
                }
                if (weakest == PROV_SCAN_LIMIT ||
                    filtered[j].rssi < filtered[weakest].rssi) {
                    weakest = j;
                }
            }
            if (weakest < filtered_count &&
                (cand_saved || records[i].rssi > filtered[weakest].rssi)) {
                target = &filtered[weakest];
            }
        }
        if (target != NULL) {
            memset(target, 0, sizeof(*target));
            target->ssid_len = (uint8_t)ssid_len;
            memcpy(target->ssid, records[i].ssid, ssid_len);
            target->rssi = records[i].rssi;
            target->authmode = (uint8_t)records[i].authmode;
        }
    }
    free(records);
    sort_scan_aps_vibe_order(filtered, filtered_count, saved_ssids, saved_count);

    scan_cache_lock();
    const uint32_t gen = scan_generation_bump();
    if (s_scan_cache != NULL) {
        memcpy(s_scan_cache->aps, filtered,
               filtered_count * sizeof(filtered[0]));
        s_scan_cache->count = filtered_count;
        s_scan_cache->last_scan_us = esp_timer_get_time();
        s_scan_cache->generation = gen;
    }
    scan_cache_unlock();
    ESP_LOGI(TAG, "SoftAP Wi-Fi scan cached %u of %u networks",
             (unsigned)filtered_count, (unsigned)available);
    return BOARD_PROV_SCAN_FINISHED;
}
