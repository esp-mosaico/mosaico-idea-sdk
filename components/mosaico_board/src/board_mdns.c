/* Owns: the mDNS responder (<hostname>.local and its HTTP service).
 * Tested by: board_source_contracts (its source); hardware. */
/**
 * mDNS responder for local discovery.
 *
 * Advertises the device as <hostname>.local with an HTTP service so the setup
 * portal and, after provisioning, the device itself can be reached by name on
 * either the SoftAP or the joined home network without knowing its IP. mDNS
 * tracks every active netif, so one responder covers both interfaces.
 */
#include "board_internal.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "mdns.h"

static const char *TAG = "board_mdns";

static _Atomic bool s_started;

bool board_mdns_start(const char *hostname, const char *instance)
{
    if (hostname == NULL || hostname[0] == '\0') return false;
    if (atomic_load_explicit(&s_started, memory_order_acquire)) return true;

    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return false;
    }
    if ((err = mdns_hostname_set(hostname)) != ESP_OK) {
        ESP_LOGW(TAG, "mDNS hostname set failed: %s", esp_err_to_name(err));
        mdns_free();
        return false;
    }
    if (instance != NULL && instance[0] != '\0') {
        mdns_instance_name_set(instance);
    }
    /* One HTTP service so a discovery client lands directly on the portal. */
    mdns_txt_item_t txt[] = { { "path", "/" } };
    err = mdns_service_add(instance, "_http", "_tcp", 80,
                           txt, sizeof(txt) / sizeof(txt[0]));
    if (err != ESP_OK && err != ESP_ERR_INVALID_ARG) {
        ESP_LOGW(TAG, "mDNS HTTP service add failed: %s", esp_err_to_name(err));
    }
    atomic_store_explicit(&s_started, true, memory_order_release);
    ESP_LOGI(TAG, "mDNS responder ready: %s.local", hostname);
    return true;
}

void board_mdns_stop(void)
{
    if (!atomic_exchange_explicit(&s_started, false, memory_order_acq_rel)) {
        return;
    }
    mdns_free();
}
