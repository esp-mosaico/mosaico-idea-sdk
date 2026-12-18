/* Owns: the ESP-IDF SNTP client and the thread-safe product clock snapshot.
 * Tested by: board_source_contracts (its source); SNTP on hardware. */
#include "board_internal.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"

static const char *TAG = "board_clock";
static const char *DEFAULT_TIMEZONE = "CST-8";
static const char *DEFAULT_SERVER = "ntp.aliyun.com";

static _Atomic bool s_initialized;
static _Atomic bool s_synchronized;
static char s_timezone[64];
static char s_server[64];

static void time_sync_callback(struct timeval *time_value)
{
    (void)time_value;
    atomic_store_explicit(&s_synchronized, true, memory_order_release);

    mosaico_product_event_t event;
    mosaico_product_event_init(&event, MOSAICO_PRODUCT_EVENT_TIME_SYNC,
                             board_ui_clock_ms());
    if (!mosaico_board_post_product_event(&event)) {
        ESP_LOGW(TAG, "time-sync product event was dropped");
    }
}

bool board_clock_init(const mosaico_board_clock_config_t *config)
{
    if (atomic_load_explicit(&s_initialized, memory_order_acquire)) return true;

    const char *timezone = config && config->timezone
                                ? config->timezone : DEFAULT_TIMEZONE;
    const char *server = config && config->server
                              ? config->server : DEFAULT_SERVER;
    if (strlcpy(s_timezone, timezone, sizeof(s_timezone)) >= sizeof(s_timezone) ||
        strlcpy(s_server, server, sizeof(s_server)) >= sizeof(s_server)) {
        ESP_LOGE(TAG, "clock configuration string is too long");
        return false;
    }

    if (setenv("TZ", s_timezone, 1) != 0) {
        ESP_LOGE(TAG, "failed to set timezone");
        return false;
    }
    tzset();

    /* esp_netif_sntp_init() starts the service. Publish the unsynchronized
     * baseline first so a fast callback cannot be overwritten after startup. */
    atomic_store_explicit(&s_synchronized, false, memory_order_release);
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG(s_server);
    sntp.sync_cb = time_sync_callback;
    esp_err_t error = esp_netif_sntp_init(&sntp);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "SNTP initialization failed: %s", esp_err_to_name(error));
        return false;
    }

    atomic_store_explicit(&s_initialized, true, memory_order_release);
    ESP_LOGI(TAG, "SNTP ready server=%s tz=%s", s_server, s_timezone);
    return true;
}

void board_clock_deinit(void)
{
    if (!atomic_exchange_explicit(&s_initialized, false,
                                  memory_order_acq_rel)) {
        return;
    }
    esp_netif_sntp_deinit();
    atomic_store_explicit(&s_synchronized, false, memory_order_release);
}

bool mosaico_board_clock_snapshot(mosaico_board_clock_snapshot_t *out)
{
    if (out == NULL ||
        !atomic_load_explicit(&s_initialized, memory_order_acquire)) {
        return false;
    }

    time_t now = time(NULL);
    struct tm local;
    if (localtime_r(&now, &local) == NULL) return false;

    out->synchronized = atomic_load_explicit(&s_synchronized,
                                             memory_order_acquire);
    out->unix_time = now;
    out->local_time = local;
    return true;
}
