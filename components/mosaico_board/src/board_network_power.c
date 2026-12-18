/* Owns: the Wi-Fi power-save policy and the realtime requests behind it:
 * the voice owner's own request and the products' realtime leases. Realtime
 * traffic wants WIFI_PS_NONE; otherwise the station saves power
 * (WIFI_PS_MIN_MODEM). Requests arrive from any task; the policy is applied on
 * the Wi-Fi owner's event loop (BOARD_NETWORK_EVENT_POWER_POLICY_CHANGED), and
 * a failed application is retried by the owner's 250 ms watchdog.
 * Tested by: network_owner (sim/test_network_owner.c), board_source_contracts. */
#include "board_internal.h"
#include "board_network_internal.h"
#include "board_network_lease.h"

#include <stdatomic.h>

#include "freertos/FreeRTOS.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_wifi.h"

static const char *TAG = "board_network";

#define POWER_POLICY_EVENT_IDLE 0u
#define POWER_POLICY_EVENT_QUEUED 1u
#define POWER_POLICY_EVENT_RETRY 2u

_Static_assert(MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX ==
                   BOARD_NETWORK_REALTIME_LEASE_CAPACITY,
               "public and internal realtime lease capacities differ");

static portMUX_TYPE s_power_lock = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_realtime_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_power_save = WIFI_PS_MIN_MODEM;
static board_network_realtime_lease_manager_t s_realtime_leases;
static bool s_voice_realtime_requested;
static _Atomic bool s_realtime_requested;
static _Atomic uint8_t s_power_policy_event_pending;

static void realtime_requested_refresh_locked(void)
{
    const bool requested = s_voice_realtime_requested ||
                           board_network_realtime_lease_any(&s_realtime_leases);
    atomic_store_explicit(&s_realtime_requested, requested,
                          memory_order_release);
}

static void request_power_policy_apply(void)
{
#ifdef CONFIG_MOSAICO_WIFI_REALTIME_POWER_POLICY
    if (!board_network_ready() || board_network_shutting_down()) {
        return;
    }

    const bool requested = atomic_load_explicit(&s_realtime_requested,
                                                memory_order_acquire);
    uint8_t applied;
    portENTER_CRITICAL(&s_power_lock);
    applied = s_power_save;
    portEXIT_CRITICAL(&s_power_lock);
    const wifi_ps_type_t target = requested ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM;
    if (applied == (uint8_t)target) return;

    uint8_t expected = POWER_POLICY_EVENT_IDLE;
    if (!atomic_compare_exchange_strong_explicit(
            &s_power_policy_event_pending, &expected,
            POWER_POLICY_EVENT_QUEUED,
            memory_order_acq_rel, memory_order_acquire)) {
        return;
    }
    const esp_err_t err = esp_event_post(
        BOARD_NETWORK_EVENTS, BOARD_NETWORK_EVENT_POWER_POLICY_CHANGED,
        NULL, 0, 0);
    if (err != ESP_OK) {
        atomic_store_explicit(&s_power_policy_event_pending,
                              POWER_POLICY_EVENT_RETRY,
                              memory_order_release);
        /* The aggregate request remains authoritative. The existing 250 ms
         * network watchdog retries without allocating another timer/task. */
        ESP_LOGW(TAG, "Wi-Fi power-policy event was not queued: %s",
                 esp_err_to_name(err));
    }
#endif
}

esp_err_t board_network_power_apply(void)
{
#ifdef CONFIG_MOSAICO_WIFI_REALTIME_POWER_POLICY
    wifi_ps_type_t target = atomic_load_explicit(&s_realtime_requested,
                                                 memory_order_acquire)
                                    ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM;
    wifi_ps_type_t current = WIFI_PS_MIN_MODEM;
    esp_err_t err = esp_wifi_get_ps(&current);
    if (err == ESP_OK && current == target) {
        portENTER_CRITICAL(&s_power_lock);
        s_power_save = (uint8_t)target;
        portEXIT_CRITICAL(&s_power_lock);
        return ESP_OK;
    }
    err = esp_wifi_set_ps(target);
    if (err == ESP_OK) {
        portENTER_CRITICAL(&s_power_lock);
        s_power_save = (uint8_t)target;
        portEXIT_CRITICAL(&s_power_lock);
        ESP_LOGI(TAG, "Wi-Fi power policy=%s",
                 target == WIFI_PS_NONE ? "realtime" : "idle");
    } else {
        /* The owner's watchdog retries (board_network_power_retry_tick()). */
        atomic_store_explicit(&s_power_policy_event_pending,
                              POWER_POLICY_EVENT_RETRY,
                              memory_order_release);
    }
    return err;
#else
    return ESP_OK;
#endif
}

mosaico_board_network_realtime_lease_t
mosaico_board_network_realtime_lease_acquire(void)
{
    mosaico_board_network_realtime_lease_t lease;
    portENTER_CRITICAL(&s_realtime_lock);
    lease = board_network_realtime_lease_allocate(&s_realtime_leases);
    realtime_requested_refresh_locked();
    portEXIT_CRITICAL(&s_realtime_lock);

    if (lease == MOSAICO_BOARD_NETWORK_REALTIME_LEASE_INVALID) {
        ESP_LOGW(TAG, "Realtime network lease unavailable");
        return lease;
    }
    request_power_policy_apply();
    return lease;
}

bool mosaico_board_network_realtime_lease_release(
        mosaico_board_network_realtime_lease_t lease)
{
    bool released;
    portENTER_CRITICAL(&s_realtime_lock);
    released = board_network_realtime_lease_free(&s_realtime_leases, lease);
    if (released) realtime_requested_refresh_locked();
    portEXIT_CRITICAL(&s_realtime_lock);

    if (!released) {
        ESP_LOGW(TAG, "Rejected invalid or stale realtime network lease");
        return false;
    }
    request_power_policy_apply();
    return true;
}

void board_network_set_realtime(bool enabled)
{
    /* Voice owns this private source. Product traffic uses independent public
     * leases so one subsystem can never disable another subsystem's request. */
    if (enabled && board_network_shutting_down()) {
        return;
    }
    portENTER_CRITICAL(&s_realtime_lock);
    s_voice_realtime_requested = enabled;
    realtime_requested_refresh_locked();
    portEXIT_CRITICAL(&s_realtime_lock);
    request_power_policy_apply();
}

void board_network_power_event(void)
{
    atomic_store_explicit(&s_power_policy_event_pending,
                          POWER_POLICY_EVENT_IDLE,
                          memory_order_release);
    const esp_err_t err = board_network_power_apply();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi power policy update failed: %s",
                 esp_err_to_name(err));
    }
}

void board_network_power_retry_tick(void)
{
    uint8_t retry = POWER_POLICY_EVENT_RETRY;
    if (atomic_compare_exchange_strong_explicit(
            &s_power_policy_event_pending, &retry,
            POWER_POLICY_EVENT_QUEUED,
            memory_order_acq_rel, memory_order_acquire)) {
        esp_err_t err = esp_event_post(
            BOARD_NETWORK_EVENTS, BOARD_NETWORK_EVENT_POWER_POLICY_CHANGED,
            NULL, 0, 0);
        if (err != ESP_OK) {
            atomic_store_explicit(&s_power_policy_event_pending,
                                  POWER_POLICY_EVENT_RETRY,
                                  memory_order_release);
        }
    }
}

void board_network_power_reset(void)
{
    atomic_store_explicit(&s_power_policy_event_pending,
                          POWER_POLICY_EVENT_IDLE,
                          memory_order_release);
}

void board_network_power_start(void)
{
    portENTER_CRITICAL(&s_realtime_lock);
    board_network_realtime_lease_start(&s_realtime_leases);
    realtime_requested_refresh_locked();
    portEXIT_CRITICAL(&s_realtime_lock);
    request_power_policy_apply();
}

void board_network_power_stop(void)
{
    portENTER_CRITICAL(&s_realtime_lock);
    board_network_realtime_lease_stop(&s_realtime_leases);
    s_voice_realtime_requested = false;
    realtime_requested_refresh_locked();
    portEXIT_CRITICAL(&s_realtime_lock);
    board_network_power_reset();
}
