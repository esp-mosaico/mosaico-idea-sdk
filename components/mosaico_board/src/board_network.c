/**
 * board_network.c -- the Wi-Fi owner: the station, provisioning and the radio.
 *
 * The default ESP event loop owns every Wi-Fi/provisioning transition. Public
 * entry points only publish state or enqueue an event, so UI and HTTP tasks do
 * not race the Wi-Fi driver. ESP-IDF Wi-Fi flash storage is the single source
 * of truth for credentials; the framework's provisioned flag is committed
 * only after the station receives an IPv4 address.
 *
 * This file keeps init and shutdown, the event handlers, the provisioning
 * phases (pre-scan, setup SoftAP, credential verification, success and
 * cleanup) with their watchdog and cleanup task, the radio side of a station
 * credential change and of a session AP, and the station page's server. The
 * published network state (board_network_state.c), the power policy
 * (board_network_power.c), the station change's phases
 * (board_station_change.c), the setup portal's HTTP side (board_prov_http.c)
 * and codec (board_prov_codec.c), the scan cache (board_prov_scan.c) and the
 * session-AP API (board_session_ap.c) share only what
 * board_network_internal.h declares.
 */
#include "board_internal.h"
#include "board_network_internal.h"
#include "board_network_lease.h"
#include "board_prov_codec.h"
#include "board_prov_portal.h"
#include "board_station_change.h"

#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/portmacro.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_idf_version.h"
#include "esp_netif_ip_addr.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#ifdef ESP_PLATFORM
#include "nvs.h"
#include "nvs_flash.h"
#endif
#include "dhcpserver/dhcpserver.h"
#include "dhcpserver/dhcpserver_options.h"
#include "lwip/inet.h"

#include "board_prov_dns.h"

static const char *TAG = "board_network";

#define PROV_AP_MAX_CLIENTS 1
#define PROV_AP_CHANNEL     11
#define PROV_WATCHDOG_PERIOD_US (250 * 1000)
#define PROV_ACK_HOLD_US (250 * 1000)
#define PROV_DISCONNECT_TIMEOUT_US (3 * 1000 * 1000)
#define PROV_CONNECT_RETRY_DELAY_US (3 * 1000 * 1000)
#define PROV_CONNECT_TIMEOUT_US (20 * 1000 * 1000)
#define PROV_SUCCESS_MAX_HOLD_US (90 * 1000 * 1000)
#define PROV_SUCCESS_OBSERVED_HOLD_US (1500 * 1000)
#define PROV_PRESCAN_TIMEOUT_US (8 * 1000 * 1000)
#define PROV_CLEANUP_TASK_STACK 4096
#define PROV_CLEANUP_TASK_PRIORITY 3
#define PROV_CLEANUP_TASK_CORE 0
#define PROV_CLEANUP_SHUTDOWN_WAIT_MS 10000
#define PROV_CLEANUP_REAP_WAIT_MS 100
#define STATION_RECONNECT_INITIAL_US (1000 * 1000)
#define STATION_RECONNECT_MAX_US (30 * 1000 * 1000)
#define STATION_REASSOCIATE_REASON_BYTES 48

#ifdef CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM
#if defined(CONFIG_ESP_WIFI_AMPDU_TX_ENABLED)
#define WIFI_AMPDU_TX_STATUS "on"
#else
#define WIFI_AMPDU_TX_STATUS "off"
#endif
#if defined(CONFIG_ESP_WIFI_AMPDU_RX_ENABLED)
#define WIFI_AMPDU_RX_STATUS "on"
#else
#define WIFI_AMPDU_RX_STATUS "off"
#endif
#define WIFI_STATIC_RX_BUFFER_NUM CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM
#define WIFI_DYNAMIC_RX_BUFFER_NUM CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM
#else
#if defined(CONFIG_WIFI_RMT_AMPDU_TX_ENABLED)
#define WIFI_AMPDU_TX_STATUS "on"
#else
#define WIFI_AMPDU_TX_STATUS "off"
#endif
#if defined(CONFIG_WIFI_RMT_AMPDU_RX_ENABLED)
#define WIFI_AMPDU_RX_STATUS "on"
#else
#define WIFI_AMPDU_RX_STATUS "off"
#endif
#define WIFI_STATIC_RX_BUFFER_NUM CONFIG_WIFI_RMT_STATIC_RX_BUFFER_NUM
#define WIFI_DYNAMIC_RX_BUFFER_NUM CONFIG_WIFI_RMT_DYNAMIC_RX_BUFFER_NUM
#endif

ESP_EVENT_DEFINE_BASE(BOARD_NETWORK_EVENTS);

typedef enum {
    PROV_PHASE_IDLE,
    PROV_PHASE_PRESCAN,
    PROV_PHASE_AP_STARTING,
    PROV_PHASE_WAIT_CONFIG,
    PROV_PHASE_ACK_HOLD,
    PROV_PHASE_WAIT_DISCONNECT,
    PROV_PHASE_APPLY_CONFIG,
    PROV_PHASE_CONNECTING,
    PROV_PHASE_RETRY_DISCONNECT,
    PROV_PHASE_SUCCESS,
    PROV_PHASE_FAILED,
    PROV_PHASE_CLEANUP,
} provision_phase_t;

typedef enum {
    PROV_PRESCAN_IDLE,
    PROV_PRESCAN_WAIT_STATION,
    PROV_PRESCAN_SCANNING,
} provision_prescan_state_t;

typedef enum {
    PROV_CLEANUP_CANCEL,
    PROV_CLEANUP_FAILED_CANCEL,
    PROV_CLEANUP_SUCCESS,
    PROV_CLEANUP_SHUTDOWN,
} provision_cleanup_reason_t;

typedef struct {
    provision_cleanup_reason_t reason;
    uint32_t generation;
    httpd_handle_t server;
    bool keep_server;           /* the station page keeps serving */
} provision_cleanup_job_t;

typedef struct {
    provision_cleanup_reason_t reason;
    uint32_t generation;
    httpd_handle_t server;
    esp_err_t http_result;
    esp_err_t mode_result;
} provision_cleanup_result_t;

typedef union {
    provision_cleanup_job_t job;
    TaskHandle_t completed_task;
} provision_cleanup_slot_t;

typedef enum {
    PORTAL_ERROR_INTERNAL,
    PORTAL_ERROR_TIMEOUT,
    PORTAL_ERROR_WIFI_REJECTED,
    PORTAL_ERROR_STORAGE,
    PORTAL_ERROR_BUSY,
} portal_error_t;

static portMUX_TYPE s_portal_lock = portMUX_INITIALIZER_UNLOCKED;

/* Wi-Fi transitions are event-loop owned. HTTP readers only access the portal
 * snapshots while holding s_portal_lock. */
static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
/* The board network module either owns the driver and both default netifs or
 * owns none of them. It never borrows default netifs from another subsystem. */
static bool s_sta_netif_owned;
static bool s_ap_netif_owned;
static bool s_wifi_owned;
static httpd_handle_t s_httpd;
static provision_phase_t s_prov_phase;
static provision_request_t s_pending_request;
static portal_status_t s_portal_status;
static bool s_pending_valid;
static provision_prescan_state_t s_prescan_state;
static bool s_credentials_validated;
static bool s_deferred_cancel;
static bool s_restart_after_cleanup;
static bool s_ap_ready;
static bool s_ap_client_connected;
static bool s_captive_configured;
static bool s_services_announced;
/* A setup-finish acknowledgement is sent by an HTTP worker, while all AP
 * teardown remains owned by the network event loop.  Keep the request sticky
 * so the periodic timer can retry if the event queue was temporarily full. */
static _Atomic bool s_finish_stop_pending;
static uint32_t s_next_prov_generation;
static uint32_t s_prov_generation;
static char s_ap_ssid[PROV_AP_SSID_BYTES];
/* Portal address in network byte order; the captive DNS binds and answers it. */
static uint32_t s_ap_ip_be;
/* mDNS hostname derived from the AP SSID suffix, e.g. "mosaico-a1b2". */
static char s_mdns_hostname[24];
static portMUX_TYPE s_mdns_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_session_restore_station;
static bool s_session_radio_active;
static bool s_session_radio_is_portal;
static mosaico_board_network_session_ap_t s_session_radio_generation;
static char s_session_ssid[MOSAICO_BOARD_NETWORK_SESSION_AP_SSID_MAX_BYTES + 1u];
static char s_session_empty_captive_uri[1];
/* ESP_NETIF_CAPTIVEPORTAL_URI retains this pointer for the DHCP lifetime. */
static char s_captive_uri[32];
static esp_event_handler_instance_t s_board_event_instance;
static esp_event_handler_instance_t s_wifi_event_instance;
static esp_event_handler_instance_t s_ip_event_instance;
static bool s_board_event_registered;
static bool s_wifi_event_registered;
static bool s_ip_event_registered;
static SemaphoreHandle_t s_event_lock;
static _Atomic bool s_shutting_down;
static _Atomic bool s_submit_pending;
static _Atomic bool s_accepting_credentials;
static _Atomic bool s_prov_watchdog_armed;
static _Atomic bool s_success_observed;
static int64_t s_prov_deadline_us;
static int64_t s_prov_action_due_us;
static uint8_t s_connect_attempts;
static esp_timer_handle_t s_prov_watchdog_timer;
static SemaphoreHandle_t s_cleanup_done;
static _Atomic bool s_cleanup_active;
static _Atomic bool s_cleanup_result_ready;
static provision_cleanup_slot_t s_cleanup_slot;
static provision_cleanup_result_t s_cleanup_result;
static uint32_t s_cleanup_generation;

/* A station credential change outside provisioning (the control centre's
 * password keyboard): board_station_change.c, driven from the event loop
 * through the operations defined with the event handlers below. The flag is
 * the public admission (one change at a time) and the timer's tick gate. */
static board_station_change_t s_station_change;
static _Atomic bool s_sta_change_active;

/* The event loop owns the retry deadline and delay. The timer only sees the
 * atomic admission flags, and at most one tick waits in the event queue. */
static int64_t s_station_reconnect_due_us;
static int64_t s_station_reconnect_delay_us;
static _Atomic bool s_station_reconnect_armed;
static _Atomic bool s_station_reconnect_tick_queued;
static _Atomic bool s_reassociate_pending;
/* A user-initiated station scan (on-device Wi-Fi picker / Settings): owned by
 * the default event loop so UI tasks never race the Wi-Fi driver, suspends
 * reconnects while offline, and retries past transient ESP_ERR_WIFI_STATE
 * while a dead station attempt drains. */
static _Atomic bool s_user_scan_queued;
static _Atomic bool s_user_scan_active;
static _Atomic bool s_user_scan_tick_queued;
static bool s_user_scan_after_cleanup;
static int64_t s_user_scan_deadline_us;
static int64_t s_user_scan_retry_due_us;
static board_wifi_profile_t s_remembered[BOARD_WIFI_REMEMBERED_MAX];
static size_t s_remembered_count;
static portMUX_TYPE s_remembered_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_attempted_mask;
static bool s_fallback_switched;
static uint8_t s_reconnect_failures;
static _Atomic uint32_t s_wifi_change_seq;
static _Atomic uint8_t s_wifi_change_status;
/* True once default nvs.net80211 rejects a flash write for lack of space;
 * Wi-Fi driver config runs in RAM while Vibe Mode's shared sysmeta remains
 * the durable credential store. */
static bool s_wifi_nvs_degraded;
static bool s_prov_use_ram;
static bool s_station_change_ram;

typedef struct {
    char reason[STATION_REASSOCIATE_REASON_BYTES];
} station_reassociate_request_t;


static void start_provisioning_ap(void);
static void continue_provision_prescan(void);
static void begin_provisioning(void);
static void finalize_provisioning_success(void);
static bool start_provision_cleanup(provision_cleanup_reason_t reason);
static void handle_provision_cleanup_done(void);
static void user_scan_clear(void);
static void handle_user_scan_request(void);
static void handle_user_scan_tick(void);
static void user_scan_continue(void);
static void user_scan_finish(void);
static void start_session_ap(mosaico_board_network_session_ap_t session);
static void stop_session_ap(mosaico_board_network_session_ap_t session,
                            mosaico_board_network_session_ap_state_t terminal_state,
                            mosaico_board_network_session_ap_error_t terminal_error);

static void portal_status_set(portal_state_t state, const char *detail)
{
    portENTER_CRITICAL(&s_portal_lock);
    s_portal_status.state = state;
    s_portal_status.generation++;
    if (s_portal_status.generation == 0) s_portal_status.generation++;
    strlcpy(s_portal_status.detail, detail ? detail : "",
            sizeof(s_portal_status.detail));
    portEXIT_CRITICAL(&s_portal_lock);
}

portal_status_t board_network_portal_status_snapshot(void)
{
    portal_status_t snapshot;
    portENTER_CRITICAL(&s_portal_lock);
    snapshot = s_portal_status;
    portEXIT_CRITICAL(&s_portal_lock);
    return snapshot;
}

static const char *portal_error_name(portal_error_t error)
{
    switch (error) {
    case PORTAL_ERROR_TIMEOUT: return "timeout";
    case PORTAL_ERROR_WIFI_REJECTED: return "wifi_rejected";
    case PORTAL_ERROR_STORAGE: return "storage_error";
    case PORTAL_ERROR_BUSY: return "busy";
    case PORTAL_ERROR_INTERNAL:
    default: return "internal_error";
    }
}

/* What the setup portal (board_prov_http.c) reads and signals of this
 * owner's state, from the httpd task. */
esp_netif_t *board_network_ap_netif(void)
{
    return s_ap_netif;
}

const char *board_network_ap_ssid(void)
{
    return s_ap_ssid;
}

const char *board_network_captive_uri(void)
{
    return s_captive_uri;
}

const char *board_network_mdns_hostname(void)
{
    return s_mdns_hostname;
}

bool mosaico_board_network_mdns_hostname(char *out, size_t capacity)
{
    if (out == NULL || capacity == 0) return false;
    out[0] = '\0';
    portENTER_CRITICAL(&s_mdns_lock);
    const size_t length = strlen(s_mdns_hostname);
    const bool available = length != 0 && length < capacity;
    if (available) memcpy(out, s_mdns_hostname, length + 1);
    portEXIT_CRITICAL(&s_mdns_lock);
    return available;
}

void board_network_portal_status_set(portal_state_t state, const char *detail)
{
    portal_status_set(state, detail);
}

bool board_network_accepting_credentials(void)
{
    return atomic_load_explicit(&s_accepting_credentials,
                                memory_order_acquire);
}

bool board_network_submit_pending_exchange(void)
{
    return atomic_exchange_explicit(&s_submit_pending, true,
                                    memory_order_acq_rel);
}

void board_network_submit_pending_clear(void)
{
    atomic_store_explicit(&s_submit_pending, false, memory_order_release);
}

void board_network_success_observed_set(void)
{
    atomic_store_explicit(&s_success_observed, true, memory_order_release);
}

void board_network_finish_stop_pending_set(void)
{
    atomic_store_explicit(&s_finish_stop_pending, true, memory_order_release);
}

static uint32_t next_provision_generation(void)
{
    s_next_prov_generation++;
    if (s_next_prov_generation == 0) s_next_prov_generation++;
    return s_next_prov_generation;
}

static void configure_dns_fallbacks(void)
{
    static const struct {
        esp_netif_dns_type_t type;
        const char *address;
    } servers[] = {
        { ESP_NETIF_DNS_BACKUP, "223.5.5.5" },
        { ESP_NETIF_DNS_FALLBACK, "1.1.1.1" },
    };

    for (size_t i = 0; i < sizeof(servers) / sizeof(servers[0]); i++) {
        esp_netif_dns_info_t dns = { .ip.type = ESP_IPADDR_TYPE_V4 };
        esp_err_t err = esp_netif_str_to_ip4(servers[i].address, &dns.ip.u_addr.ip4);
        if (err == ESP_OK) {
            err = esp_netif_set_dns_info(s_sta_netif, servers[i].type, &dns);
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "failed to configure %s DNS %s: %s",
                     servers[i].type == ESP_NETIF_DNS_BACKUP ? "backup" : "fallback",
                     servers[i].address, esp_err_to_name(err));
        }
    }
}

static void post_provisioning_identity(void)
{
    /* Keep one no-password Wi-Fi QR on screen for the complete setup flow.
     * iOS may take several seconds to present the captive portal after joining. */
    board_post_prov_step(0, s_ap_ssid);
}

/* Lowercase the AP SSID into an mDNS-safe hostname ("Mosaico-A1B2" ->
 * "mosaico-a1b2"); anything outside [a-z0-9-] becomes a hyphen. */
static void derive_mdns_hostname(void)
{
    portENTER_CRITICAL(&s_mdns_lock);
    size_t out = 0;
    for (size_t i = 0; s_ap_ssid[i] != '\0' &&
                       out + 1u < sizeof(s_mdns_hostname); i++) {
        char c = s_ap_ssid[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            c = '-';
        }
        s_mdns_hostname[out++] = c;
    }
    s_mdns_hostname[out] = '\0';
    if (s_mdns_hostname[0] == '\0') {
        strlcpy(s_mdns_hostname, "mosaico", sizeof(s_mdns_hostname));
    }
    portEXIT_CRITICAL(&s_mdns_lock);
}

static void public_state_set_online(bool online)
{
    if (online) {
        board_network_state_set(MOSAICO_BOARD_NETWORK_ONLINE, NULL, NULL, 0);
        return;
    }

    mosaico_board_network_state_t state;
    if (s_prov_phase == PROV_PHASE_FAILED) {
        state = MOSAICO_BOARD_NETWORK_FAILED;
    } else if (s_prov_phase == PROV_PHASE_ACK_HOLD ||
               s_prov_phase == PROV_PHASE_WAIT_DISCONNECT ||
               s_prov_phase == PROV_PHASE_APPLY_CONFIG ||
               s_prov_phase == PROV_PHASE_CONNECTING ||
               s_prov_phase == PROV_PHASE_RETRY_DISCONNECT ||
               s_prov_phase == PROV_PHASE_SUCCESS) {
        state = MOSAICO_BOARD_NETWORK_CONNECTING;
    } else if (s_prov_phase != PROV_PHASE_IDLE &&
               s_prov_phase != PROV_PHASE_CLEANUP) {
        state = MOSAICO_BOARD_NETWORK_PROVISIONING;
    } else {
        state = board_network_has_credentials()
                    ? MOSAICO_BOARD_NETWORK_CONNECTING
                    : MOSAICO_BOARD_NETWORK_OFFLINE;
    }
    board_network_state_set(state, NULL, NULL, 0);
}

esp_err_t mosaico_board_network_connect_request(const char *ssid, const char *password)
{
    if (!ssid || !password) return ESP_ERR_INVALID_ARG;
    const size_t ssid_len = strnlen(ssid, PROV_SSID_MAX + 1u);
    const size_t password_len = strnlen(password, PROV_PASSWORD_MAX + 1u);
    if (ssid_len > PROV_SSID_MAX || password_len > PROV_PASSWORD_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!board_prov_ssid_is_valid(ssid, ssid_len) ||
        !board_prov_password_is_valid(password, password_len)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!board_network_ready() ||
        atomic_load_explicit(&s_shutting_down, memory_order_acquire)) {
        return ESP_ERR_INVALID_STATE;
    }

    provision_request_t request = {
        .ssid_len = (uint8_t)ssid_len, .password_len = (uint8_t)password_len,
    };
    memcpy(request.ssid, ssid, ssid_len);
    memcpy(request.password, password, password_len);
    esp_err_t err;
    if (board_network_accepting_credentials()) {
        /* The setup portal is waiting: the same admission as its form. */
        const portal_status_t status = board_network_portal_status_snapshot();
        if (status.state == PORTAL_STATE_CONNECTING ||
            status.state == PORTAL_STATE_SUCCESS ||
            board_network_submit_pending_exchange()) {
            secure_zero(&request, sizeof(request));
            return ESP_ERR_INVALID_STATE;
        }
        if (!board_network_accepting_credentials()) {
            board_network_submit_pending_clear();
            secure_zero(&request, sizeof(request));
            return ESP_ERR_INVALID_STATE;
        }
        portal_status_set(PORTAL_STATE_CONNECTING, NULL);
        err = esp_event_post(BOARD_NETWORK_EVENTS,
                             BOARD_NETWORK_EVENT_APPLY_CREDENTIALS,
                             &request, sizeof(request), 0);
        if (err != ESP_OK) {
            board_network_submit_pending_clear();
            portal_status_set(PORTAL_STATE_FAILED, "busy");
        }
    } else {
        /* Outside setup: a station change, one at a time. */
        if (atomic_exchange_explicit(&s_sta_change_active, true,
                                     memory_order_acq_rel)) {
            secure_zero(&request, sizeof(request));
            return ESP_ERR_INVALID_STATE;
        }
        err = esp_event_post(BOARD_NETWORK_EVENTS,
                             BOARD_NETWORK_EVENT_STATION_CHANGE,
                             &request, sizeof(request), 0);
        if (err != ESP_OK) {
            atomic_store_explicit(&s_sta_change_active, false,
                                  memory_order_release);
        }
    }
    secure_zero(&request, sizeof(request));
    return err == ESP_OK ? ESP_OK : ESP_ERR_INVALID_STATE;
}

size_t mosaico_board_network_scan_copy(mosaico_board_wifi_ap_t *out, size_t capacity)
{
    if (out == NULL || capacity == 0) return 0;
    const provision_scan_cache_t snapshot = board_prov_scan_snapshot();
    size_t written = 0;
    for (uint8_t i = 0; i < snapshot.count && written < capacity; i++) {
        const provision_ap_t *ap = &snapshot.aps[i];
        if (ap->ssid_len == 0 || ap->ssid_len > PROV_SSID_MAX) continue;
        memcpy(out[written].ssid, ap->ssid, ap->ssid_len);
        out[written].ssid[ap->ssid_len] = '\0';
        out[written].rssi = ap->rssi;
        out[written].secured = ap->authmode != WIFI_AUTH_OPEN;
        written++;
    }
    return written;
}

uint32_t mosaico_board_network_scan_generation(void)
{
    return board_prov_scan_generation();
}

esp_err_t mosaico_board_network_scan_request(void)
{
    if (!board_network_ready() || board_network_shutting_down()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (atomic_exchange_explicit(&s_user_scan_queued, true,
                                 memory_order_acq_rel)) {
        return ESP_OK;
    }
    const esp_err_t err = esp_event_post(
        BOARD_NETWORK_EVENTS, BOARD_NETWORK_EVENT_USER_SCAN_REQUEST,
        NULL, 0, 0);
    if (err != ESP_OK) {
        atomic_store_explicit(&s_user_scan_queued, false,
                              memory_order_release);
        ESP_LOGW(TAG, "User Wi-Fi scan request was not queued: %s",
                 esp_err_to_name(err));
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

/* What the session-AP API (board_session_ap.c) reads of this owner, from
 * product tasks. */
bool board_network_shutting_down(void)
{
    return atomic_load_explicit(&s_shutting_down, memory_order_acquire);
}

const char *board_network_session_ssid(void)
{
    return s_session_ssid;
}

void board_network_reassociate(const char *why)
{
    /* Last resort for a netif that reports "connected" while every new
     * socket times out. Observed in the field: the XiaoZhi transport
     * retried TLS every 26 s for minutes on end, each attempt timing out,
     * while a laptop on the same AP reached the same host in 170 ms — and a
     * reboot fixed it instantly. Dropping the association rebuilds the DHCP
     * lease, the DNS servers and the whole LWIP socket state, which is the
     * part a reboot was really fixing.
     *
     * The caller only submits a bounded request. The owner checks the radio's
     * current phase when it receives it, before disconnecting. */
    if (!board_network_ready() || board_network_shutting_down()) return;
    if (!board_network_has_credentials()) return;
    if (atomic_exchange_explicit(&s_reassociate_pending, true,
                                 memory_order_acq_rel)) return;
    station_reassociate_request_t request = {0};
    strlcpy(request.reason, why ? why : "requested", sizeof(request.reason));
    const esp_err_t err = esp_event_post(BOARD_NETWORK_EVENTS,
                                         BOARD_NETWORK_EVENT_REASSOCIATE,
                                         &request, sizeof(request), 0);
    if (err != ESP_OK) {
        atomic_store_explicit(&s_reassociate_pending, false,
                              memory_order_release);
        ESP_LOGW(TAG, "Wi-Fi re-association request was not queued: %s",
                 esp_err_to_name(err));
    }
}

static bool station_reconnect_allowed(void)
{
    return s_prov_phase == PROV_PHASE_IDLE && s_credentials_validated &&
           board_network_has_credentials() &&
           (!s_session_radio_active || s_session_radio_is_portal) &&
           (!board_session_ap_owns_radio() || board_session_ap_is_portal()) &&
           !atomic_load_explicit(&s_user_scan_active, memory_order_acquire) &&
           !atomic_load_explicit(&s_sta_change_active, memory_order_acquire) &&
           !atomic_load_explicit(&s_cleanup_active, memory_order_acquire);
}

static void station_reconnect_cancel(void)
{
    s_station_reconnect_due_us = 0;
    atomic_store_explicit(&s_station_reconnect_armed, false,
                          memory_order_release);
}

static void station_reconnect_reset(void)
{
    station_reconnect_cancel();
    s_station_reconnect_delay_us = STATION_RECONNECT_INITIAL_US;
    s_reconnect_failures = 0;
}

static int remembered_find(const char *ssid)
{
    if (ssid == NULL || ssid[0] == '\0') return -1;
    for (size_t i = 0; i < s_remembered_count && i < BOARD_WIFI_REMEMBERED_MAX; i++) {
        if (strcmp(s_remembered[i].ssid, ssid) == 0) return (int)i;
    }
    return -1;
}

bool board_network_is_remembered_ssid(const char *ssid)
{
    if (ssid == NULL || ssid[0] == '\0') return false;
    bool found = false;
    portENTER_CRITICAL(&s_remembered_lock);
    found = remembered_find(ssid) >= 0;
    portEXIT_CRITICAL(&s_remembered_lock);
    return found;
}

bool mosaico_board_network_is_remembered(const char *ssid)
{
    return board_network_is_remembered_ssid(ssid);
}

size_t mosaico_board_network_remembered_copy(char out_ssids[][33], size_t capacity)
{
    if (out_ssids == NULL || capacity == 0u) return 0u;
    size_t n = 0u;
    portENTER_CRITICAL(&s_remembered_lock);
    for (size_t i = 0u;
         i < s_remembered_count && i < BOARD_WIFI_REMEMBERED_MAX && n < capacity;
         i++) {
        strlcpy(out_ssids[n], s_remembered[i].ssid, 33u);
        n++;
    }
    portEXIT_CRITICAL(&s_remembered_lock);
    return n;
}

bool mosaico_board_network_change_snapshot(
    uint32_t *out_seq, mosaico_board_wifi_change_status_t *out_status)
{
    if (out_seq != NULL) {
        *out_seq = atomic_load_explicit(&s_wifi_change_seq, memory_order_acquire);
    }
    if (out_status != NULL) {
        *out_status = (mosaico_board_wifi_change_status_t)
            atomic_load_explicit(&s_wifi_change_status, memory_order_acquire);
    }
    return board_network_ready();
}

esp_err_t mosaico_board_network_forget_ssid(const char *ssid)
{
    if (!board_network_ready() ||
        atomic_load_explicit(&s_shutting_down, memory_order_acquire)) {
        return ESP_ERR_INVALID_STATE;
    }
    board_wifi_ssid_req_t req = {0};
    if (ssid != NULL && ssid[0] != '\0') {
        const size_t len = strnlen(ssid, PROV_SSID_MAX + 1u);
        if (len == 0u || len > PROV_SSID_MAX) return ESP_ERR_INVALID_SIZE;
        memcpy(req.ssid, ssid, len);
    }
    esp_err_t err = esp_event_post(BOARD_NETWORK_EVENTS,
                                   BOARD_NETWORK_EVENT_FORGET,
                                   &req, sizeof(req), 0);
    return err == ESP_OK ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t mosaico_board_network_forget(void)
{
    return mosaico_board_network_forget_ssid(NULL);
}

esp_err_t mosaico_board_network_promote_ssid(const char *ssid)
{
    if (!board_network_ready() ||
        atomic_load_explicit(&s_shutting_down, memory_order_acquire)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (ssid == NULL || ssid[0] == '\0') return ESP_ERR_INVALID_ARG;
    const size_t len = strnlen(ssid, PROV_SSID_MAX + 1u);
    if (len == 0u || len > PROV_SSID_MAX) return ESP_ERR_INVALID_SIZE;
    board_wifi_ssid_req_t req = {0};
    memcpy(req.ssid, ssid, len);
    esp_err_t err = esp_event_post(BOARD_NETWORK_EVENTS,
                                   BOARD_NETWORK_EVENT_PROMOTE_SSID,
                                   &req, sizeof(req), 0);
    return err == ESP_OK ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static void remembered_promote(const char *ssid, const char *password)
{
    if (ssid == NULL || ssid[0] == '\0') return;
    board_wifi_profile_t item = {0};
    strlcpy(item.ssid, ssid, sizeof(item.ssid));
    strlcpy(item.password, password ? password : "", sizeof(item.password));
    portENTER_CRITICAL(&s_remembered_lock);
    const int existing = remembered_find(ssid);
    const size_t last = existing >= 0
                            ? (size_t)existing
                            : (s_remembered_count < BOARD_WIFI_REMEMBERED_MAX
                                   ? s_remembered_count
                                   : BOARD_WIFI_REMEMBERED_MAX - 1u);
    for (size_t i = last; i > 0u; i--) {
        s_remembered[i] = s_remembered[i - 1u];
    }
    s_remembered[0] = item;
    if (existing < 0 && s_remembered_count < BOARD_WIFI_REMEMBERED_MAX) {
        s_remembered_count++;
    }
    portEXIT_CRITICAL(&s_remembered_lock);
}

static bool remembered_select_next(board_wifi_profile_t *out)
{
    if (out == NULL || s_remembered_count <= 1u) return false;
    const provision_scan_cache_t scan = board_prov_scan_snapshot();
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < s_remembered_count && i < BOARD_WIFI_REMEMBERED_MAX; i++) {
            if ((s_attempted_mask & (1u << i)) != 0u) continue;
            for (uint8_t j = 0; j < scan.count; j++) {
                const size_t len = scan.aps[j].ssid_len;
                if (len == strlen(s_remembered[i].ssid) &&
                    memcmp(scan.aps[j].ssid, s_remembered[i].ssid, len) == 0) {
                    s_attempted_mask |= (1u << i);
                    *out = s_remembered[i];
                    return true;
                }
            }
        }
        for (size_t i = 0; i < s_remembered_count && i < BOARD_WIFI_REMEMBERED_MAX; i++) {
            if ((s_attempted_mask & (1u << i)) == 0u) {
                s_attempted_mask |= (1u << i);
                *out = s_remembered[i];
                return true;
            }
        }
        /* All remembered networks were tried once; reset the mask (keeping the
         * currently configured SSID marked) so auto-switching cycles around. */
        s_attempted_mask = 0u;
        wifi_config_t current = {0};
        if (esp_wifi_get_config(WIFI_IF_STA, &current) == ESP_OK) {
            char cur_ssid[PROV_SSID_MAX + 1] = {0};
            memcpy(cur_ssid, current.sta.ssid,
                   strnlen((const char *)current.sta.ssid, PROV_SSID_MAX));
            const int cur_idx = remembered_find(cur_ssid);
            if (cur_idx >= 0) s_attempted_mask = (1u << (unsigned)cur_idx);
        }
        secure_zero(&current, sizeof(current));
    }
    return false;
}

static bool wifi_is_nvs_space_err(esp_err_t err)
{
    return err == ESP_ERR_NVS_NOT_ENOUGH_SPACE ||
           err == ESP_ERR_NVS_NO_FREE_PAGES;
}

static esp_err_t wifi_select_sta_storage(bool ram)
{
    return esp_wifi_set_storage((ram || s_wifi_nvs_degraded)
                                    ? WIFI_STORAGE_RAM
                                    : WIFI_STORAGE_FLASH);
}

static esp_err_t wifi_apply_sta_config(const wifi_config_t *cfg,
                                       bool persist_flash)
{
    wifi_config_t copy = *cfg;
    /* Always scan all channels and associate with the strongest BSSID so
     * multi-AP office/mesh SSIDs never latch onto a distant weak AP. */
    copy.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    copy.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    esp_err_t err = wifi_select_sta_storage(!persist_flash);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &copy);
    }
    if (persist_flash && !s_wifi_nvs_degraded && wifi_is_nvs_space_err(err)) {
        ESP_LOGW(TAG,
                 "Default Wi-Fi NVS full (%s); using RAM + Vibe shared sysmeta",
                 esp_err_to_name(err));
        s_wifi_nvs_degraded = true;
        err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
        if (err == ESP_OK) {
            /* Invalidate any partial RAM/PMK state left by the failed flash
             * write so libnet80211 recomputes the WPA2/WPA3 PMK cleanly. */
            wifi_config_t blank = {0};
            (void)esp_wifi_set_config(WIFI_IF_STA, &blank);
            copy = *cfg;
            err = esp_wifi_set_config(WIFI_IF_STA, &copy);
        }
    }
    secure_zero(&copy, sizeof(copy));
    return err;
}

static void wifi_restore_remembered_to_ram_if_needed(void)
{
    if (!s_wifi_nvs_degraded || s_remembered_count == 0u) return;
    wifi_config_t cur = {0};
    const bool have_cur = esp_wifi_get_config(WIFI_IF_STA, &cur) == ESP_OK &&
                          strnlen((const char *)cur.sta.ssid,
                                  sizeof(cur.sta.ssid)) > 0u;
    secure_zero(&cur, sizeof(cur));
    if (have_cur) return;

    wifi_config_t cfg = {0};
    memcpy(cfg.sta.ssid, s_remembered[0].ssid,
           strnlen(s_remembered[0].ssid, PROV_SSID_MAX));
    memcpy(cfg.sta.password, s_remembered[0].password,
           strnlen(s_remembered[0].password, PROV_PASSWORD_MAX));
    cfg.sta.failure_retry_cnt = 0;
    (void)wifi_apply_sta_config(&cfg, false);
    secure_zero(&cfg, sizeof(cfg));
}

static void station_try_auto_switch_profile(void)
{
    if (s_remembered_count <= 1u || s_reconnect_failures < 2u) return;
    board_wifi_profile_t fallback = {0};
    if (!remembered_select_next(&fallback)) return;

    wifi_config_t cfg = {0};
    memcpy(cfg.sta.ssid, fallback.ssid,
           strnlen(fallback.ssid, PROV_SSID_MAX));
    memcpy(cfg.sta.password, fallback.password,
           strnlen(fallback.password, PROV_PASSWORD_MAX));
    cfg.sta.failure_retry_cnt = 0;
    if (wifi_apply_sta_config(&cfg, true) == ESP_OK) {
        s_fallback_switched = true;
        s_reconnect_failures = 0;
        s_station_reconnect_delay_us = STATION_RECONNECT_INITIAL_US;
        board_network_state_set(MOSAICO_BOARD_NETWORK_CONNECTING,
                                fallback.ssid, NULL, 0);
        ESP_LOGI(TAG, "Auto-switching Wi-Fi to remembered network \"%s\"",
                 fallback.ssid);
    }
    secure_zero(&cfg, sizeof(cfg));
    secure_zero(&fallback, sizeof(fallback));
}

static void station_reconnect_schedule(void)
{
    if (!station_reconnect_allowed() ||
        atomic_load_explicit(&s_station_reconnect_armed,
                             memory_order_acquire)) return;
    s_station_reconnect_due_us = esp_timer_get_time() +
                                 s_station_reconnect_delay_us;
    ESP_LOGI(TAG, "Wi-Fi reconnect in %u ms",
             (unsigned)(s_station_reconnect_delay_us / 1000));
    if (s_station_reconnect_delay_us < STATION_RECONNECT_MAX_US) {
        s_station_reconnect_delay_us *= 2;
        if (s_station_reconnect_delay_us > STATION_RECONNECT_MAX_US) {
            s_station_reconnect_delay_us = STATION_RECONNECT_MAX_US;
        }
    }
    atomic_store_explicit(&s_station_reconnect_armed, true,
                          memory_order_release);
}

static void handle_station_reconnect_tick(void)
{
    atomic_store_explicit(&s_station_reconnect_tick_queued, false,
                          memory_order_release);
    if (!atomic_load_explicit(&s_station_reconnect_armed,
                              memory_order_acquire)) return;
    if (!station_reconnect_allowed() || board_network_is_online()) {
        station_reconnect_cancel();
        return;
    }
    if (esp_timer_get_time() < s_station_reconnect_due_us) return;
    station_reconnect_cancel();
    const esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi reconnect could not start: %s",
                 esp_err_to_name(err));
        station_reconnect_schedule();
    }
}

static void handle_station_reassociate(const station_reassociate_request_t *request)
{
    if (!station_reconnect_allowed() || !board_network_is_online()) return;
    ESP_LOGW(TAG, "Re-associating Wi-Fi: %s",
             request ? request->reason : "requested");
    const esp_err_t err = esp_wifi_disconnect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi re-association could not start: %s",
                 esp_err_to_name(err));
    }
}

static void provision_watchdog_disarm(void)
{
    s_prov_deadline_us = 0;
    atomic_store_explicit(&s_prov_watchdog_armed, false,
                          memory_order_release);
}

static void provision_watchdog_arm(int64_t timeout_us)
{
    s_prov_deadline_us = esp_timer_get_time() + timeout_us;
    atomic_store_explicit(&s_prov_watchdog_armed, true,
                          memory_order_release);
}

static void provision_watchdog_keepalive(void)
{
    s_prov_deadline_us = 0;
    atomic_store_explicit(&s_prov_watchdog_armed, true,
                          memory_order_release);
}

static void provision_watchdog_callback(void *arg)
{
    (void)arg;
    if (atomic_load_explicit(&s_shutting_down, memory_order_acquire)) return;

    board_network_power_retry_tick();

    if (atomic_load_explicit(&s_station_reconnect_armed,
                             memory_order_acquire) &&
        !atomic_exchange_explicit(&s_station_reconnect_tick_queued, true,
                                   memory_order_acq_rel)) {
        const esp_err_t err = esp_event_post(
            BOARD_NETWORK_EVENTS, BOARD_NETWORK_EVENT_STATION_RECONNECT_TICK,
            NULL, 0, 0);
        if (err != ESP_OK) {
            atomic_store_explicit(&s_station_reconnect_tick_queued, false,
                                  memory_order_release);
        }
    }

    if (atomic_load_explicit(&s_finish_stop_pending,
                             memory_order_acquire)) {
        (void)esp_event_post(BOARD_NETWORK_EVENTS,
                             BOARD_NETWORK_EVENT_STOP_PROVISIONING,
                             NULL, 0, 0);
    }

    if (atomic_load_explicit(&s_sta_change_active, memory_order_acquire)) {
        (void)esp_event_post(BOARD_NETWORK_EVENTS,
                             BOARD_NETWORK_EVENT_STATION_CHANGE_TICK,
                             NULL, 0, 0);
    }

    if (atomic_load_explicit(&s_user_scan_active, memory_order_acquire) &&
        !atomic_exchange_explicit(&s_user_scan_tick_queued, true,
                                   memory_order_acq_rel)) {
        const esp_err_t err = esp_event_post(
            BOARD_NETWORK_EVENTS, BOARD_NETWORK_EVENT_USER_SCAN_TICK,
            NULL, 0, 0);
        if (err != ESP_OK) {
            atomic_store_explicit(&s_user_scan_tick_queued, false,
                                  memory_order_release);
        }
    }

    if (!atomic_load_explicit(&s_prov_watchdog_armed,
                              memory_order_acquire)) return;
    /* The periodic token makes a full event queue self-healing: the next tick
     * retries instead of leaving provisioning in a permanent wait state. */
    (void)esp_event_post(BOARD_NETWORK_EVENTS,
                         BOARD_NETWORK_EVENT_PROVISION_WATCHDOG,
                         NULL, 0, 0);
}

static void pending_credentials_clear(void)
{
    secure_zero(&s_pending_request, sizeof(s_pending_request));
    s_pending_valid = false;
}

static bool cleanup_mode_restored(esp_err_t result)
{
    return result == ESP_OK || result == ESP_ERR_WIFI_NOT_INIT;
}

static void provision_cleanup_task(void *arg)
{
    (void)arg;
    provision_cleanup_job_t job = s_cleanup_slot.job;
    provision_cleanup_result_t result = {
        .reason = job.reason,
        .generation = job.generation,
        .server = job.server,
        .http_result = ESP_OK,
        .mode_result = ESP_OK,
    };

    /* After a successful setup a product with a station page keeps the
     * server: its setup routes stay AP-gated, its product routes answer the
     * joined network (station_web_ensure()). */
    if (job.server != NULL && !job.keep_server) {
        result.http_result = httpd_stop(job.server);
    }
    result.mode_result = esp_wifi_set_mode(WIFI_MODE_STA);

    s_cleanup_result = result;
    s_cleanup_slot.completed_task = xTaskGetCurrentTaskHandle();
    atomic_store_explicit(&s_cleanup_result_ready, true,
                          memory_order_release);
    if (s_cleanup_done != NULL) xSemaphoreGive(s_cleanup_done);
    if (!atomic_load_explicit(&s_shutting_down, memory_order_acquire)) {
        (void)esp_event_post(BOARD_NETWORK_EVENTS,
                             BOARD_NETWORK_EVENT_CLEANUP_DONE,
                             NULL, 0, 0);
    }
    /* The owner deletes this suspended task from another context. Self-delete
     * would make IDF allocate a temporary internal-RAM cleanup task and can
     * abort precisely when internal memory is under pressure. */
    vTaskSuspend(NULL);
    abort();
}

/* Must be called by the network owner while s_event_lock is held. */
static bool start_provision_cleanup(provision_cleanup_reason_t reason)
{
    if (s_cleanup_done == NULL ||
        atomic_load_explicit(&s_cleanup_active, memory_order_acquire) ||
        atomic_load_explicit(&s_cleanup_result_ready, memory_order_acquire)) {
        return false;
    }

    while (xSemaphoreTake(s_cleanup_done, 0) == pdTRUE) {
    }
    provision_phase_t previous_phase = s_prov_phase;
    httpd_handle_t server = s_httpd;
    const bool keep_server = reason == PROV_CLEANUP_SUCCESS && server != NULL &&
                             board_prov_http_station_home() != NULL;
    if (!keep_server) s_httpd = NULL;
    uint32_t generation = ++s_cleanup_generation;
    if (generation == 0) generation = ++s_cleanup_generation;
    s_cleanup_slot.job = (provision_cleanup_job_t) {
        .reason = reason,
        .generation = generation,
        .server = server,
        .keep_server = keep_server,
    };
    atomic_store_explicit(&s_cleanup_active, true, memory_order_release);
    s_prov_phase = PROV_PHASE_CLEANUP;

    TaskHandle_t task = NULL;
    if (xTaskCreatePinnedToCoreWithCaps(
                provision_cleanup_task, "mosaico_provend",
                PROV_CLEANUP_TASK_STACK, NULL, PROV_CLEANUP_TASK_PRIORITY,
                &task, PROV_CLEANUP_TASK_CORE,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        atomic_store_explicit(&s_cleanup_active, false, memory_order_release);
        s_httpd = server;
        s_prov_phase = previous_phase;
        ESP_LOGE(TAG, "Provisioning cleanup task could not be created");
        return false;
    }

    s_prov_action_due_us = 0;
    if (!atomic_load_explicit(&s_shutting_down, memory_order_acquire)) {
        provision_watchdog_keepalive();
    }
    return true;
}

static bool take_provision_cleanup_result(provision_cleanup_result_t *result,
                                          TickType_t wait_ticks)
{
    if (s_cleanup_done == NULL ||
        xSemaphoreTake(s_cleanup_done, wait_ticks) != pdTRUE) {
        return false;
    }
    if (!atomic_load_explicit(&s_cleanup_result_ready,
                              memory_order_acquire)) {
        ESP_LOGE(TAG, "Provisioning cleanup completed without a result");
        return false;
    }
    provision_cleanup_result_t snapshot = s_cleanup_result;
    TaskHandle_t completed_task = s_cleanup_slot.completed_task;
    bool generation_matches = snapshot.generation == s_cleanup_generation;
    TickType_t reap_started = xTaskGetTickCount();
    while (completed_task != NULL &&
            eTaskGetState(completed_task) != eSuspended &&
            (xTaskGetTickCount() - reap_started) <
                    pdMS_TO_TICKS(PROV_CLEANUP_REAP_WAIT_MS)) {
        vTaskDelay(1);
    }
    if (completed_task == NULL ||
            eTaskGetState(completed_task) != eSuspended) {
        /* Preserve the completion token/result for the watchdog or shutdown
         * retry. Deleting before the worker parks can free its live PSRAM
         * stack while it is still returning from esp_event_post(). */
        xSemaphoreGive(s_cleanup_done);
        ESP_LOGW(TAG, "Provisioning cleanup task has not suspended yet");
        return false;
    }
    if (!atomic_exchange_explicit(&s_cleanup_result_ready, false,
                                  memory_order_acq_rel)) {
        xSemaphoreGive(s_cleanup_done);
        return false;
    }
    s_cleanup_slot.completed_task = NULL;
    vTaskDeleteWithCaps(completed_task);
    atomic_store_explicit(&s_cleanup_active, false, memory_order_release);
    if (!generation_matches) {
        ESP_LOGE(TAG, "Provisioning cleanup generation mismatch");
        return false;
    }
    if (result != NULL) *result = snapshot;
    return true;
}

/* The product's station page (portal station_home): the HTTP server runs
 * whenever the station has an address and no setup or session AP holds the
 * radio. It is the setup server itself, so setup reuses it; a cancelled or
 * failed setup stops it with the SoftAP, and this starts it again. Once
 * started it serves until shutdown: stopping can block on a slow client,
 * and its routes check the Host of every request. Owner event loop only. */
static void station_web_ensure(void)
{
    const char *home = board_prov_http_station_home();
    if (home == NULL || s_httpd != NULL || s_prov_phase != PROV_PHASE_IDLE ||
        s_session_radio_active || board_session_ap_owns_radio() ||
        atomic_load_explicit(&s_cleanup_active, memory_order_acquire) ||
        atomic_load_explicit(&s_shutting_down, memory_order_acquire)) {
        return;
    }
    mosaico_board_network_snapshot_t network;
    if (!mosaico_board_network_snapshot(&network) ||
        network.state != MOSAICO_BOARD_NETWORK_ONLINE) {
        return;
    }
    if (board_prov_http_start(&s_httpd)) {
        ESP_LOGI(TAG, "Station page at http://%s%s (http://%s.local%s)",
                 network.ipv4, home, s_mdns_hostname, home);
    }
}

static void handle_provision_cleanup_done(void)
{
    provision_cleanup_result_t result;
    if (!take_provision_cleanup_result(&result, 0)) return;
    bool http_stopped = result.http_result == ESP_OK;
    bool mode_restored = cleanup_mode_restored(result.mode_result);
    if (!http_stopped && s_httpd == NULL) s_httpd = result.server;

    if (!http_stopped || !mode_restored) {
        s_restart_after_cleanup = false;
        ESP_LOGW(TAG, "Provisioning cleanup failed: http=%s mode=%s",
                 esp_err_to_name(result.http_result),
                 esp_err_to_name(result.mode_result));
        if (result.reason == PROV_CLEANUP_SUCCESS) {
            s_prov_phase = PROV_PHASE_SUCCESS;
            provision_watchdog_arm(1000 * 1000);
        } else {
            provision_watchdog_disarm();
            s_prov_phase = PROV_PHASE_FAILED;
            portal_status_set(PORTAL_STATE_FAILED, "internal_error");
            board_post_prov_step(4, "portal stop failed");
            if (http_stopped) board_prov_scan_release();
        }
        return;
    }

    provision_watchdog_disarm();
    atomic_store_explicit(&s_submit_pending, false, memory_order_release);
    atomic_store_explicit(&s_accepting_credentials, false,
                          memory_order_release);
    atomic_store_explicit(&s_success_observed, false, memory_order_release);
    s_prov_action_due_us = 0;
    s_connect_attempts = 0;
    s_prov_phase = PROV_PHASE_IDLE;
    s_prescan_state = PROV_PRESCAN_IDLE;
    s_deferred_cancel = false;
    s_services_announced = false;
    s_ap_client_connected = false;
    board_prov_scan_release();

    if (!board_network_is_online()) {
        public_state_set_online(false);
    }

    bool restart_requested = s_restart_after_cleanup;
    bool scan_requested = s_user_scan_after_cleanup;
    s_restart_after_cleanup = false;
    s_user_scan_after_cleanup = false;
    if (restart_requested) {
        ESP_LOGI(TAG, "Restarting provisioning requested during cleanup");
        begin_provisioning();
    } else if (scan_requested) {
        ESP_LOGI(TAG, "Running Wi-Fi scan requested during cleanup");
        handle_user_scan_request();
    } else if ((result.reason == PROV_CLEANUP_CANCEL ||
                result.reason == PROV_CLEANUP_SUCCESS) &&
               s_credentials_validated && board_network_has_credentials() &&
               !board_network_is_online()) {
        wifi_restore_remembered_to_ram_if_needed();
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Stored Wi-Fi reconnect after setup cleanup failed: %s",
                     esp_err_to_name(err));
        }
    }
    ESP_LOGI(TAG, "Provisioning cleanup completed (%d)", (int)result.reason);
    station_web_ensure();
}

static void provision_fail(portal_error_t error, const char *detail)
{
    atomic_store_explicit(&s_submit_pending, false, memory_order_release);
    s_restart_after_cleanup = false;
    bool close_after_failure = s_deferred_cancel;
    s_deferred_cancel = false;
    provision_watchdog_disarm();
    atomic_store_explicit(&s_success_observed, false, memory_order_release);
    s_prov_action_due_us = 0;
    s_connect_attempts = 0;
    pending_credentials_clear();
    s_prov_phase = PROV_PHASE_FAILED;
    s_prescan_state = PROV_PRESCAN_IDLE;
    portal_status_set(PORTAL_STATE_FAILED, portal_error_name(error));
    /* A DISCONNECTED callback runs on the default event loop. Do not change
     * mode and immediately stop Wi-Fi from that callback: the driver's mode
     * transition can still be draining and the second operation may block
     * the event loop. Close admission now and rebuild the channel-11 AP from
     * the next watchdog event instead. */
    atomic_store_explicit(&s_accepting_credentials, false,
                          memory_order_release);
    board_post_prov_step(4, detail);
    board_network_state_set(MOSAICO_BOARD_NETWORK_FAILED, NULL, NULL, 0);
    ESP_LOGE(TAG, "Provisioning failed: %s", detail ? detail : "unknown error");
    if (close_after_failure) {
        board_prov_scan_stop();
        if (!start_provision_cleanup(PROV_CLEANUP_FAILED_CANCEL)) {
            ESP_LOGW(TAG, "Deferred provisioning cleanup could not start");
        }
        return;
    }

    s_prov_action_due_us = esp_timer_get_time() +
                           PROV_WATCHDOG_PERIOD_US;
    provision_watchdog_keepalive();
    ESP_LOGI(TAG, "Provisioning AP recovery scheduled");
}

/* A setup request can arrive while stored credentials are still connecting.
 * ESP-IDF rejects scans in that state and automatic reconnect can starve every
 * later scan attempt. Entering PROV_PHASE_PRESCAN first suppresses the normal
 * reconnect branches; this routine then drains the station and retries only
 * from DISCONNECTED or the bounded watchdog. */
static void continue_provision_prescan(void)
{
    if (s_prov_phase != PROV_PHASE_PRESCAN) return;
    if (board_prov_scan_has_entries()) {
        s_prescan_state = PROV_PRESCAN_IDLE;
        start_provisioning_ap();
        return;
    }
    if (board_prov_scan_in_progress()) {
        s_prescan_state = PROV_PRESCAN_SCANNING;
        return;
    }
    if (board_prov_scan_stop_pending()) {
        s_prescan_state = PROV_PRESCAN_WAIT_STATION;
        s_prov_action_due_us = esp_timer_get_time() +
                               PROV_WATCHDOG_PERIOD_US;
        return;
    }

    wifi_mode_t mode = WIFI_MODE_NULL;
    esp_err_t err = esp_wifi_get_mode(&mode);
    if (err == ESP_OK && mode != WIFI_MODE_STA) {
        err = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not prepare STA pre-scan mode: %s",
                 esp_err_to_name(err));
        s_prescan_state = PROV_PRESCAN_IDLE;
        start_provisioning_ap();
        return;
    }

    err = board_prov_scan_start_station();
    if (err == ESP_OK) {
        s_prescan_state = PROV_PRESCAN_SCANNING;
        s_prov_action_due_us = 0;
        ESP_LOGI(TAG, "Provisioning STA pre-scan started");
        return;
    }
    if (err != ESP_ERR_WIFI_STATE && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Provisioning STA pre-scan start failed: %s",
                 esp_err_to_name(err));
        s_prescan_state = PROV_PRESCAN_IDLE;
        start_provisioning_ap();
        return;
    }

    s_prescan_state = PROV_PRESCAN_WAIT_STATION;
    s_prov_action_due_us = esp_timer_get_time() + PROV_WATCHDOG_PERIOD_US;
    esp_err_t disconnect_err = esp_wifi_disconnect();
    if (disconnect_err != ESP_OK &&
        disconnect_err != ESP_ERR_WIFI_NOT_CONNECT &&
        disconnect_err != ESP_FAIL) {
        ESP_LOGW(TAG, "STA pre-scan disconnect failed: %s",
                 esp_err_to_name(disconnect_err));
    }
}

static void finish_provision_prescan_event(void)
{
    if (s_prov_phase != PROV_PHASE_PRESCAN) return;
    s_prescan_state = PROV_PRESCAN_IDLE;
    start_provisioning_ap();
}

static void user_scan_clear(void)
{
    s_user_scan_deadline_us = 0;
    s_user_scan_retry_due_us = 0;
    s_user_scan_after_cleanup = false;
    atomic_store_explicit(&s_user_scan_active, false, memory_order_release);
    atomic_store_explicit(&s_user_scan_tick_queued, false, memory_order_release);
}

static void user_scan_finish(void)
{
    user_scan_clear();
    if (!board_network_is_online() && station_reconnect_allowed()) {
        station_reconnect_schedule();
    }
}

static void user_scan_continue(void)
{
    if (!atomic_load_explicit(&s_user_scan_active, memory_order_acquire)) return;
    if (s_prov_phase != PROV_PHASE_IDLE || s_session_radio_active ||
        board_session_ap_owns_radio() ||
        board_station_change_active(&s_station_change) ||
        atomic_load_explicit(&s_cleanup_active, memory_order_acquire)) {
        user_scan_clear();
        return;
    }
    if (board_prov_scan_in_progress()) {
        s_user_scan_retry_due_us = 0;
        return;
    }
    if (board_prov_scan_stop_pending()) {
        s_user_scan_retry_due_us = esp_timer_get_time() + PROV_WATCHDOG_PERIOD_US;
        return;
    }

    wifi_mode_t mode = WIFI_MODE_NULL;
    esp_err_t err = esp_wifi_get_mode(&mode);
    if (err == ESP_OK && mode != WIFI_MODE_STA && mode != WIFI_MODE_APSTA) {
        err = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not prepare STA mode for user Wi-Fi scan: %s",
                 esp_err_to_name(err));
        user_scan_finish();
        return;
    }

    err = board_prov_scan_start_station();
    if (err == ESP_OK) {
        s_user_scan_retry_due_us = 0;
        ESP_LOGI(TAG, "User Wi-Fi scan started");
        return;
    }
    if (err != ESP_ERR_WIFI_STATE && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "User Wi-Fi scan start failed: %s", esp_err_to_name(err));
        user_scan_finish();
        return;
    }

    s_user_scan_retry_due_us = esp_timer_get_time() + PROV_WATCHDOG_PERIOD_US;
    /* Never disconnect an already-online station just to scan; only drain a
     * failing/reconnecting offline attempt that blocks esp_wifi_scan_start(). */
    if (!board_network_is_online()) {
        esp_err_t disconnect_err = esp_wifi_disconnect();
        if (disconnect_err != ESP_OK &&
            disconnect_err != ESP_ERR_WIFI_NOT_CONNECT &&
            disconnect_err != ESP_FAIL) {
            ESP_LOGW(TAG, "User Wi-Fi scan disconnect failed: %s",
                     esp_err_to_name(disconnect_err));
        }
    }
}

static void handle_user_scan_request(void)
{
    atomic_store_explicit(&s_user_scan_queued, false, memory_order_release);
    if (s_prov_phase == PROV_PHASE_CLEANUP) {
        s_user_scan_after_cleanup = true;
        return;
    }
    if (s_prov_phase != PROV_PHASE_IDLE || s_session_radio_active ||
        board_session_ap_owns_radio() ||
        board_station_change_active(&s_station_change)) {
        return;
    }
    station_reconnect_cancel();
    s_user_scan_deadline_us = esp_timer_get_time() + PROV_PRESCAN_TIMEOUT_US;
    s_user_scan_retry_due_us = 0;
    atomic_store_explicit(&s_user_scan_active, true, memory_order_release);
    user_scan_continue();
}

static void handle_user_scan_tick(void)
{
    atomic_store_explicit(&s_user_scan_tick_queued, false, memory_order_release);
    if (!atomic_load_explicit(&s_user_scan_active, memory_order_acquire)) return;
    const int64_t now = esp_timer_get_time();
    if (s_user_scan_deadline_us > 0 && now >= s_user_scan_deadline_us) {
        ESP_LOGW(TAG, "User Wi-Fi scan timed out");
        board_prov_scan_stop();
        user_scan_finish();
        return;
    }
    if (s_user_scan_retry_due_us > 0 && now >= s_user_scan_retry_due_us) {
        s_user_scan_retry_due_us = 0;
        user_scan_continue();
    }
}

/* board_prov_scan.c records what the scan found; the pre-scan moves on here:
 * a finished scan ends it, the SCAN_DONE a stop owed resumes a pre-scan that
 * waits for the station, and any other event leaves the phase alone. */
static void handle_provision_scan_done(const wifi_event_sta_scan_done_t *event)
{
    switch (board_prov_scan_done(event)) {
    case BOARD_PROV_SCAN_STOP_DRAINED:
        if (s_prov_phase == PROV_PHASE_PRESCAN &&
            s_prescan_state == PROV_PRESCAN_WAIT_STATION) {
            continue_provision_prescan();
        } else if (atomic_load_explicit(&s_user_scan_active,
                                        memory_order_acquire)) {
            user_scan_continue();
        }
        break;
    case BOARD_PROV_SCAN_FINISHED:
        finish_provision_prescan_event();
        if (atomic_load_explicit(&s_user_scan_active, memory_order_acquire)) {
            user_scan_finish();
        }
        break;
    case BOARD_PROV_SCAN_IGNORED:
    default:
        break;
    }
}

/* A refresh the portal asked for runs only while the setup AP is up and
 * waiting for credentials, or after a failed attempt. */
static void request_provision_scan(void)
{
    if (!s_ap_ready ||
        (s_prov_phase != PROV_PHASE_WAIT_CONFIG &&
         s_prov_phase != PROV_PHASE_FAILED)) {
        return;
    }
    board_prov_scan_request();
}

static bool configure_captive_portal(void)
{
    if (s_captive_configured) return true;

    esp_netif_ip_info_t ip_info;
    esp_err_t err = esp_netif_get_ip_info(s_ap_netif, &ip_info);
    if (err != ESP_OK) return false;
    snprintf(s_captive_uri, sizeof(s_captive_uri), "http://" IPSTR "/",
             IP2STR(&ip_info.ip));
    s_ap_ip_be = ip_info.ip.addr;   /* Network byte order for the DNS bind. */

    esp_netif_dhcp_status_t status;
    err = esp_netif_dhcps_get_status(s_ap_netif, &status);
    if (err != ESP_OK) return false;
    const bool was_started = status == ESP_NETIF_DHCP_STARTED;
    if (was_started) {
        err = esp_netif_dhcps_stop(s_ap_netif);
        if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) return false;
    }
    err = esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET,
                                 ESP_NETIF_CAPTIVEPORTAL_URI,
                                 s_captive_uri, strlen(s_captive_uri));
    if (err != ESP_OK) return false;
    /* Hand joined clients the device itself as their DNS resolver so every
     * captive-portal probe lookup reaches the hijack responder and the setup
     * sheet opens automatically. */
    esp_netif_dns_info_t ap_dns = { .ip.type = ESP_IPADDR_TYPE_V4 };
    ap_dns.ip.u_addr.ip4 = ip_info.ip;
    err = esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &ap_dns);
    if (err != ESP_OK) return false;
    dhcps_offer_t offer_dns = OFFER_DNS;
    err = esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET,
                                 ESP_NETIF_DOMAIN_NAME_SERVER,
                                 &offer_dns, sizeof(offer_dns));
    if (err != ESP_OK) return false;
    if (was_started) {
        err = esp_netif_dhcps_start(s_ap_netif);
        if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) return false;
    }
    s_captive_configured = true;
    return true;
}

static esp_err_t configure_session_ap_netif(bool enable_captive)
{
    esp_netif_dhcp_status_t status = ESP_NETIF_DHCP_INIT;
    esp_err_t err = esp_netif_dhcps_get_status(s_ap_netif, &status);
    if (err != ESP_OK) return err;
    const bool was_started = status == ESP_NETIF_DHCP_STARTED;
    /* INIT also needs an explicit stop before changing the IP. */
    if (status != ESP_NETIF_DHCP_STOPPED) {
        err = esp_netif_dhcps_stop(s_ap_netif);
        if (err != ESP_OK &&
            err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
            return err;
        }
    }

    esp_netif_ip_info_t ip_info = {0};
    err = esp_netif_str_to_ip4("192.168.4.1", &ip_info.ip);
    if (err == ESP_OK) {
        err = esp_netif_str_to_ip4("192.168.4.1", &ip_info.gw);
    }
    if (err == ESP_OK) {
        err = esp_netif_str_to_ip4("255.255.255.0", &ip_info.netmask);
    }
    if (err == ESP_OK) err = esp_netif_set_ip_info(s_ap_netif, &ip_info);

    if (enable_captive) {
        if (err == ESP_OK) {
            snprintf(s_captive_uri, sizeof(s_captive_uri), "http://" IPSTR "/",
                     IP2STR(&ip_info.ip));
            s_ap_ip_be = ip_info.ip.addr; /* Network byte order for DNS bind. */
            err = esp_netif_dhcps_option(
                s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI,
                s_captive_uri, strlen(s_captive_uri));
        }
        if (err == ESP_OK) {
            esp_netif_dns_info_t ap_dns = { .ip.type = ESP_IPADDR_TYPE_V4 };
            ap_dns.ip.u_addr.ip4 = ip_info.ip;
            err = esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &ap_dns);
        }
        if (err == ESP_OK) {
            dhcps_offer_t offer_dns = OFFER_DNS;
            err = esp_netif_dhcps_option(
                s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                &offer_dns, sizeof(offer_dns));
        }
    } else {
        /* Without captive portal, clear the URI and disable DNS offers. */
        if (err == ESP_OK) {
            err = esp_netif_dhcps_option(
                s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI,
                s_session_empty_captive_uri,
                sizeof(s_session_empty_captive_uri));
        }
        if (err == ESP_OK) {
            dhcps_offer_t offer_dns = 0;
            err = esp_netif_dhcps_option(
                s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                &offer_dns, sizeof(offer_dns));
        }
    }
    /* On an inactive AP, start restores INIT so AP_START enables DHCP. */
    if (was_started || err == ESP_OK) {
        esp_err_t start_err = esp_netif_dhcps_start(s_ap_netif);
        if (start_err != ESP_OK &&
            start_err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED &&
            err == ESP_OK) {
            err = start_err;
        }
    }
    if (err == ESP_OK) s_captive_configured = enable_captive;
    return err;
}

static void session_ap_ready(void)
{
    if (!board_session_ap_is_current(s_session_radio_generation)) return;
    if (!board_prov_dns_start(s_ap_ip_be))
        ESP_LOGW(TAG, "Session AP DNS unavailable; use the displayed IP");
    board_session_ap_set_ready();
}

static esp_err_t restore_station_after_session(void)
{
    if (s_session_radio_is_portal) {
        /* Removing only the AP preserves DHCP, TLS and the station link. */
        board_prov_dns_stop();
        s_captive_configured = false;
        esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) err = wifi_select_sta_storage(false);
        if (err == ESP_OK) {
            s_session_radio_active = false;
            s_session_radio_is_portal = false;
            s_session_radio_generation = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
            s_ap_ready = false;
            s_ap_client_connected = false;
            board_session_ap_set_client_count(0);
        }
        return err;
    }
    board_session_ap_set_client_count(0);
    board_prov_dns_stop();
    s_captive_configured = false;

    esp_err_t err = esp_wifi_stop();
    if (err == ESP_ERR_WIFI_NOT_STARTED) err = ESP_OK;
    if (err == ESP_OK) err = wifi_select_sta_storage(false);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) wifi_restore_remembered_to_ram_if_needed();
    if (err == ESP_OK) err = esp_wifi_start();
    if (err == ESP_OK) {
        /* Session ownership of the radio ends only with a restored station;
         * on failure the flag stays set so a retried close or provisioning
         * preemption runs this restore again instead of stranding offline. */
        s_session_radio_active = false;
        s_session_radio_is_portal = false;
        s_session_radio_generation = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
        s_ap_ready = false;
        s_ap_client_connected = false;
        board_network_state_set(
            s_session_restore_station
                ? MOSAICO_BOARD_NETWORK_CONNECTING
                : MOSAICO_BOARD_NETWORK_OFFLINE,
            NULL, NULL, 0);
        board_mdns_start(s_mdns_hostname, "Mosaico");
    }
    return err;
}

static void stop_session_ap(
        mosaico_board_network_session_ap_t session,
        mosaico_board_network_session_ap_state_t terminal_state,
        mosaico_board_network_session_ap_error_t terminal_error)
{
    if (!board_session_ap_begin_stop(session)) return;

    esp_err_t err = ESP_OK;
    if (s_session_radio_active) {
        err = restore_station_after_session();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Session AP station restore failed: %s",
                 esp_err_to_name(err));
        board_session_ap_set_state(session,
                             MOSAICO_BOARD_NETWORK_SESSION_AP_FAILED,
                             MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_DRIVER,
                             true);
    } else {
        board_session_ap_set_state(session, terminal_state, terminal_error, true);
        s_session_restore_station = false;
        station_web_ensure();
    }
}

static void start_session_ap(mosaico_board_network_session_ap_t session)
{
    mosaico_board_network_session_ap_snapshot_t snapshot;
    if (mosaico_board_network_session_ap_snapshot(session, &snapshot) !=
            ESP_OK ||
        snapshot.state != MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING) {
        return;
    }
    const bool want_portal = board_session_ap_is_portal();
    if (s_prov_phase != PROV_PHASE_IDLE ||
        board_station_change_active(&s_station_change) ||
        atomic_load_explicit(&s_cleanup_active, memory_order_acquire)) {
        board_session_ap_set_state(session,
                             MOSAICO_BOARD_NETWORK_SESSION_AP_FAILED,
                             MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_BUSY,
                             true);
        secure_zero(&snapshot, sizeof(snapshot));
        return;
    }

    wifi_config_t ap_config = {0};
    const size_t ssid_len = strnlen(snapshot.ssid, sizeof(snapshot.ssid));
    const size_t password_len = strnlen(snapshot.passphrase,
                                         sizeof(snapshot.passphrase));
    memcpy(ap_config.ap.ssid, snapshot.ssid, ssid_len);
    memcpy(ap_config.ap.password, snapshot.passphrase, password_len);
    ap_config.ap.ssid_len = ssid_len;
    ap_config.ap.channel = MOSAICO_BOARD_NETWORK_SESSION_AP_CHANNEL;
    ap_config.ap.max_connection = MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS;
    ap_config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap_config.ap.pmf_cfg.capable = true;
    ap_config.ap.pmf_cfg.required = false;

    if (want_portal) {
        /* If superseding a CLOSING non-portal AP-only session, restore the
         * station first so APSTA brings up the portal alongside STA. */
        if (s_session_radio_active && !s_session_radio_is_portal) {
            esp_err_t restore_err = restore_station_after_session();
            if (restore_err != ESP_OK) {
                ESP_LOGE(TAG, "Configuration AP handoff station restore failed: %s",
                         esp_err_to_name(restore_err));
                board_session_ap_set_state(session,
                                     MOSAICO_BOARD_NETWORK_SESSION_AP_FAILED,
                                     MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_DRIVER,
                                     true);
                secure_zero(&ap_config, sizeof(ap_config));
                secure_zero(&snapshot, sizeof(snapshot));
                return;
            }
            s_session_restore_station = false;
        }
        const bool ap_was_ready = s_ap_ready;
        s_ap_ready = false;
        s_ap_client_connected = false;
        user_scan_clear();
        board_prov_scan_stop();
        esp_err_t err = configure_session_ap_netif(true);
        if (err == ESP_OK) err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
        if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap_config);
        if (err == ESP_OK && s_httpd == NULL && !board_prov_http_start(&s_httpd))
            err = ESP_FAIL;
        s_session_radio_active = true;
        s_session_radio_is_portal = true;
        s_session_radio_generation = session;
        if (err == ESP_OK) {
            if (ap_was_ready) {
                s_ap_ready = true;
                session_ap_ready();
            }
            ESP_LOGI(TAG, "Configuration AP %s opening alongside STA", snapshot.ssid);
        } else {
            ESP_LOGE(TAG, "Configuration AP start failed: %s", esp_err_to_name(err));
            (void)restore_station_after_session();
            board_session_ap_set_state(session,
                                 MOSAICO_BOARD_NETWORK_SESSION_AP_FAILED,
                                 MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_DRIVER, true);
            station_web_ensure();
        }
        secure_zero(&ap_config, sizeof(ap_config));
        secure_zero(&snapshot, sizeof(snapshot));
        return;
    }

    /* Preserve restore-station intent across CLOSING -> immediate open()
     * handoffs where s_session_radio_active is already true. */
    const bool want_restore =
        s_credentials_validated && board_network_has_credentials();
    s_session_restore_station =
        s_session_radio_active ? (s_session_restore_station || want_restore)
                               : want_restore;
    station_reconnect_cancel();
    user_scan_clear();
    board_network_state_set(MOSAICO_BOARD_NETWORK_OFFLINE, NULL, NULL, 0);
    board_prov_scan_stop();
    board_prov_dns_stop();
    board_mdns_stop();
    s_ap_ready = false;
    s_ap_client_connected = false;

    /* Free port 80 before the product starts its own Session AP HTTP server. */
    esp_err_t err = ESP_OK;
    if (s_httpd != NULL) {
        err = httpd_stop(s_httpd);
        if (err == ESP_OK) {
            s_httpd = NULL;
        } else {
            ESP_LOGE(TAG, "Station HTTP server stop failed before Session AP: %s",
                     esp_err_to_name(err));
        }
    }
    if (err == ESP_OK) err = configure_session_ap_netif(true);
    if (err == ESP_OK) {
        err = esp_wifi_stop();
        if (err == ESP_ERR_WIFI_NOT_STARTED) err = ESP_OK;
    }
    if (err == ESP_OK) err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap_config);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err == ESP_OK) {
        s_session_radio_active = true;
        s_session_radio_is_portal = false;
        s_session_radio_generation = session;
        ESP_LOGI(TAG, "Session AP %s opening at 192.168.4.1",
                 snapshot.ssid);
    } else {
        ESP_LOGE(TAG, "Session AP start failed: %s", esp_err_to_name(err));
        s_session_radio_active = true;
        s_session_radio_is_portal = false;
        s_session_radio_generation = session;
        (void)restore_station_after_session();
        board_session_ap_set_state(session,
                             MOSAICO_BOARD_NETWORK_SESSION_AP_FAILED,
                             MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_DRIVER,
                             true);
        if (!s_session_radio_active) {
            s_session_restore_station = false;
        }
        station_web_ensure();
    }
    secure_zero(&ap_config, sizeof(ap_config));
    secure_zero(&snapshot, sizeof(snapshot));
}

static void provisioning_services_ready(void)
{
    if (s_prov_phase == PROV_PHASE_IDLE ||
        s_prov_phase == PROV_PHASE_CLEANUP) {
        return;
    }
    if (!configure_captive_portal()) {
        provision_fail(PORTAL_ERROR_INTERNAL, "DHCP portal failed");
        return;
    }
    if (!board_prov_http_start(&s_httpd)) {
        provision_fail(PORTAL_ERROR_INTERNAL, "HTTP portal failed");
        return;
    }
    /* Best-effort: without the hijack the portal still works at its IP/QR, it
     * just will not auto-pop on the phone. Do not fail provisioning for it. */
    board_prov_dns_start(s_ap_ip_be);

    /* AP mode can restart while esp_wifi_set_config() applies the generated
     * credentials. DHCP is handled by the default netif handler; do not
     * repost UI state or rebuild the portal for the same provisioning run. */
    if (s_services_announced) return;

    if (s_prov_phase == PROV_PHASE_AP_STARTING ||
        s_prov_phase == PROV_PHASE_FAILED) {
        s_prov_phase = PROV_PHASE_WAIT_CONFIG;
    }
    portal_status_set(PORTAL_STATE_WAITING, NULL);
    atomic_store_explicit(&s_accepting_credentials, true,
                          memory_order_release);
    post_provisioning_identity();
    if (s_prov_phase == PROV_PHASE_ACK_HOLD ||
        s_prov_phase == PROV_PHASE_CONNECTING ||
        s_prov_phase == PROV_PHASE_RETRY_DISCONNECT ||
        s_prov_phase == PROV_PHASE_WAIT_DISCONNECT ||
        s_prov_phase == PROV_PHASE_APPLY_CONFIG) {
        board_post_prov_step(2, NULL);
    } else if (s_ap_client_connected) {
        board_post_prov_step(1, NULL);
    }
    ESP_LOGI(TAG, "Provisioning AP %s ready at %s", s_ap_ssid, s_captive_uri);
    s_services_announced = true;
    /* AP-only provisioning never channel-hops for a live scan. Use the
     * station-mode boot pre-scan cache when present; the portal keeps manual
     * SSID entry available when a provisioned device has no cached results. */
}

static void start_provisioning_ap(void)
{
    /* Product setup deliberately uses an open SoftAP so camera-based joining
     * never needs a password prompt. The AP remains local and single-client. */
    wifi_config_t ap_config = {0};
    const size_t ap_ssid_len = strlen(s_ap_ssid);
    memcpy(ap_config.ap.ssid, s_ap_ssid, ap_ssid_len);
    ap_config.ap.ssid_len = ap_ssid_len;
    ap_config.ap.channel = PROV_AP_CHANNEL;
    ap_config.ap.max_connection = PROV_AP_MAX_CLIENTS;
    ap_config.ap.authmode = WIFI_AUTH_OPEN;

    s_prescan_state = PROV_PRESCAN_IDLE;
    s_prov_action_due_us = 0;
    provision_watchdog_disarm();
    s_prov_phase = PROV_PHASE_AP_STARTING;
    portal_status_set(PORTAL_STATE_WAITING, NULL);
    s_services_announced = false;
    /* Do not let readiness from the previous AP lifetime make the restarted
     * portal visible before the new AP_START event. */
    s_ap_ready = false;
    s_ap_client_connected = false;
    board_prov_scan_stop();
    /* Match the IDF SoftAP startup contract: select and configure AP while
     * Wi-Fi is stopped, then start it. Reconfiguring a running ESP32-S31 radio
     * can publish AP_START before the first usable beacon is configured. */
    esp_err_t err = esp_wifi_stop();
    if (err == ESP_ERR_WIFI_NOT_STARTED) err = ESP_OK;
    if (err == ESP_OK) err = wifi_select_sta_storage(false);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_AP, &ap_config);
        if (!s_wifi_nvs_degraded && wifi_is_nvs_space_err(err)) {
            ESP_LOGW(TAG,
                     "Default Wi-Fi NVS full on SoftAP (%s); using RAM + Vibe shared sysmeta",
                     esp_err_to_name(err));
            s_wifi_nvs_degraded = true;
            err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
            if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap_config);
        }
    }
    if (err == ESP_OK) err = esp_wifi_start();
    if (err != ESP_OK) {
        provision_fail(PORTAL_ERROR_INTERNAL, "SoftAP start failed");
        return;
    }
    if (s_ap_ready) provisioning_services_ready();
}

static void begin_provisioning(void)
{
    if (s_prov_phase == PROV_PHASE_SUCCESS) {
        board_post_prov_step(3, NULL);
        return;
    }
    if (s_prov_phase == PROV_PHASE_ACK_HOLD ||
        s_prov_phase == PROV_PHASE_CONNECTING ||
        s_prov_phase == PROV_PHASE_RETRY_DISCONNECT ||
        s_prov_phase == PROV_PHASE_WAIT_DISCONNECT ||
        s_prov_phase == PROV_PHASE_APPLY_CONFIG) {
        board_post_prov_step(2, NULL);
        return;
    }
    if (s_prov_phase == PROV_PHASE_CLEANUP) {
        s_restart_after_cleanup = true;
        ESP_LOGI(TAG, "Provisioning start deferred until cleanup completes");
        return;
    }
    s_restart_after_cleanup = false;
    s_deferred_cancel = false;
    user_scan_clear();
    station_reconnect_cancel();
    /* AP-only setup intentionally suspends any current STA association. Keep
     * the public state authoritative even if the driver emits no disconnect
     * event while changing modes. */
    board_network_state_set(MOSAICO_BOARD_NETWORK_PROVISIONING,
                            NULL, NULL, 0);
    atomic_store_explicit(&s_submit_pending, false, memory_order_release);
    atomic_store_explicit(&s_accepting_credentials, false,
                          memory_order_release);
    if (s_prov_phase == PROV_PHASE_PRESCAN ||
        s_prov_phase == PROV_PHASE_AP_STARTING) {
        post_provisioning_identity();
        return;
    }
    if (s_httpd && s_ap_ready) {
        s_prov_phase = PROV_PHASE_WAIT_CONFIG;
        atomic_store_explicit(&s_accepting_credentials, true,
                              memory_order_release);
        post_provisioning_identity();
        if (s_ap_client_connected) board_post_prov_step(1, NULL);
        return;
    }

    /* Always give an empty portal cache one bounded pure-STA scan, including
     * the stored-credential fallback path. The phase change happens before
     * the scan/disconnect attempt so STA_DISCONNECTED cannot auto-reconnect
     * and starve esp_wifi_scan_start() with ESP_ERR_WIFI_STATE. */
    if (!board_prov_scan_has_entries()) {
        s_prov_phase = PROV_PHASE_PRESCAN;
        s_prescan_state = board_prov_scan_in_progress()
                              ? PROV_PRESCAN_SCANNING
                              : PROV_PRESCAN_WAIT_STATION;
        s_prov_action_due_us = 0;
        provision_watchdog_arm(PROV_PRESCAN_TIMEOUT_US);
        portal_status_set(PORTAL_STATE_WAITING, NULL);
        continue_provision_prescan();
        return;
    }

    start_provisioning_ap();
}

static void cancel_provisioning(void)
{
    if (s_prov_phase == PROV_PHASE_IDLE) return;
    if (s_prov_phase == PROV_PHASE_SUCCESS) {
        ESP_LOGI(TAG, "Provisioning success feedback remains visible until its hold expires");
        return;
    }
    if (s_prov_phase == PROV_PHASE_CLEANUP) {
        s_restart_after_cleanup = false;
        return;
    }
    /* Close admission first.  An HTTP task that already claimed the request
     * will either publish credentials after its response is sent or publish a
     * stop event if that send fails. */
    atomic_store_explicit(&s_accepting_credentials, false,
                          memory_order_release);
    if (atomic_load_explicit(&s_submit_pending, memory_order_acquire)) {
        s_deferred_cancel = true;
        ESP_LOGI(TAG, "Provisioning portal will close after the active submission");
        return;
    }
    if (s_prov_phase == PROV_PHASE_ACK_HOLD ||
        s_prov_phase == PROV_PHASE_WAIT_DISCONNECT ||
        s_prov_phase == PROV_PHASE_APPLY_CONFIG ||
        s_prov_phase == PROV_PHASE_CONNECTING ||
        s_prov_phase == PROV_PHASE_RETRY_DISCONNECT) {
        s_deferred_cancel = true;
        ESP_LOGI(TAG, "Provisioning portal will close after credential verification");
        return;
    }

    provision_watchdog_disarm();
    atomic_store_explicit(&s_submit_pending, false, memory_order_release);
    pending_credentials_clear();
    s_prov_action_due_us = 0;
    s_connect_attempts = 0;
    s_prescan_state = PROV_PRESCAN_IDLE;
    board_prov_scan_stop();
    if (!start_provision_cleanup(PROV_CLEANUP_CANCEL)) {
        s_prov_phase = PROV_PHASE_FAILED;
        portal_status_set(PORTAL_STATE_FAILED, "internal_error");
        board_post_prov_step(4, "portal stop failed");
        ESP_LOGW(TAG, "Provisioning cancellation cleanup could not start");
    }
}

static void schedule_provision_connect_retry(uint16_t reason,
                                             const char *failure_detail)
{
    int64_t now = esp_timer_get_time();
    if (s_connect_attempts >= 2) {
        char detail[40];
        if (failure_detail != NULL) {
            strlcpy(detail, failure_detail, sizeof(detail));
        } else {
            snprintf(detail, sizeof(detail), "Wi-Fi failed (%u)",
                     (unsigned)reason);
        }
        provision_fail(PORTAL_ERROR_WIFI_REJECTED, detail);
        return;
    }
    if (s_prov_action_due_us > 0) return;

    s_prov_action_due_us = now + PROV_CONNECT_RETRY_DELAY_US;
    /* Give the second attempt its complete connection window instead of
     * charging it for time spent draining the previous association. */
    provision_watchdog_arm(PROV_CONNECT_RETRY_DELAY_US +
                           PROV_CONNECT_TIMEOUT_US);
    ESP_LOGW(TAG, "Wi-Fi attempt %u failed (reason=%u); retrying once in 3 seconds",
             (unsigned)s_connect_attempts, (unsigned)reason);
}

static void finish_retry_disconnect(uint16_t reason)
{
    s_prov_phase = PROV_PHASE_CONNECTING;
    s_prov_action_due_us = 0;
    schedule_provision_connect_retry(reason, NULL);
}

static void request_retry_disconnect(void)
{
    wifi_ap_record_t associated_ap = {0};
    if (esp_wifi_sta_get_ap_info(&associated_ap) == ESP_ERR_WIFI_NOT_CONNECT) {
        finish_retry_disconnect(0);
        return;
    }
    esp_err_t err = esp_wifi_disconnect();
    if (err == ESP_OK) {
        /* An idle STA can acknowledge disconnect without emitting a
         * DISCONNECTED event. Keep a bounded fallback probe armed; the real
         * event changes phase and cancels it before it fires. */
        s_prov_action_due_us = esp_timer_get_time() +
                               PROV_WATCHDOG_PERIOD_US;
        return;
    }
    if (err == ESP_ERR_WIFI_NOT_CONNECT) {
        finish_retry_disconnect(0);
        return;
    }
    if (err == ESP_FAIL) {
        s_prov_action_due_us = esp_timer_get_time() +
                               PROV_WATCHDOG_PERIOD_US;
        return;
    }
    provision_fail(PORTAL_ERROR_WIFI_REJECTED,
                   "Wi-Fi retry preparation failed");
}

static void apply_pending_credentials(void)
{
    if (!s_pending_valid) {
        provision_fail(PORTAL_ERROR_INTERNAL, "Missing credentials");
        return;
    }

    wifi_config_t config = {0};
    memcpy(config.sta.ssid, s_pending_request.ssid,
           s_pending_request.ssid_len);
    memcpy(config.sta.password, s_pending_request.password,
           s_pending_request.password_len);
    /* Retries are owned by this state machine. A driver-level retry here can
     * overlap its timer and produce duplicate connect requests. */
    config.sta.failure_retry_cnt = 0;
    char pending_ssid[PROV_SSID_MAX + 1] = {0};
    memcpy(pending_ssid, s_pending_request.ssid,
           s_pending_request.ssid_len);
    wifi_mode_t mode = WIFI_MODE_NULL;
    esp_err_t err = wifi_select_sta_storage(s_prov_use_ram);
    if (err == ESP_OK) err = esp_wifi_get_mode(&mode);
    if (err == ESP_OK && mode != WIFI_MODE_STA) {
        /* The HTTP response has already drained during ACK_HOLD. Switch to a
         * pure station before joining the submitted network: ESP32-S31 has one
         * radio, and moving a live SoftAP to a different station channel can
         * make authentication time out. Failure recovery recreates the AP. */
        err = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (err == ESP_OK) {
        err = wifi_apply_sta_config(&config, !s_prov_use_ram);
    }
    secure_zero(&config, sizeof(config));
    if ((err == ESP_ERR_WIFI_STATE || err == ESP_ERR_WIFI_NOT_STARTED) &&
        s_prov_phase == PROV_PHASE_APPLY_CONFIG) {
        /* The mode change or DISCONNECTED event can precede the remote radio's
         * STA_START readiness by one slice. Retry configuration only. */
        s_prov_action_due_us = esp_timer_get_time() +
                               PROV_WATCHDOG_PERIOD_US;
        return;
    }
    if (err != ESP_OK) {
        provision_fail(PORTAL_ERROR_WIFI_REJECTED, "Wi-Fi config rejected");
        return;
    }
    pending_credentials_clear();

    /* From this point flash contains new credentials, but they are not yet
     * provisioned. Only GOT_IP below may set this flag back to true. */
    board_network_state_set_credentials(true);
    board_network_state_set(MOSAICO_BOARD_NETWORK_CONNECTING,
                            pending_ssid, NULL, 0);
    s_prov_phase = PROV_PHASE_CONNECTING;
    s_prov_action_due_us = 0;
    s_connect_attempts = 1;
    provision_watchdog_arm(PROV_CONNECT_TIMEOUT_US);
    board_post_prov_step(2, NULL);
    err = esp_wifi_connect();
    if (err == ESP_ERR_WIFI_STATE || err == ESP_ERR_WIFI_NOT_STARTED) {
        /* STA is still starting after AP->STA transition; retry attempt 1 on
         * STA_START or the next watchdog tick without burning an attempt. */
        s_connect_attempts = 0;
        s_prov_action_due_us = esp_timer_get_time() + PROV_WATCHDOG_PERIOD_US;
    } else if (err != ESP_OK) {
        schedule_provision_connect_retry(0, "Wi-Fi connect failed");
    }
}

static void apply_after_station_disconnect(void)
{
    s_prov_phase = PROV_PHASE_APPLY_CONFIG;
    s_prov_action_due_us = 0;
    provision_watchdog_arm(PROV_DISCONNECT_TIMEOUT_US);
    apply_pending_credentials();
}

static void request_station_disconnect(void)
{
    wifi_mode_t mode = WIFI_MODE_NULL;
    esp_err_t err = esp_wifi_get_mode(&mode);
    if (err != ESP_OK) {
        provision_fail(PORTAL_ERROR_INTERNAL, "Wi-Fi mode query failed");
        return;
    }
    if (mode == WIFI_MODE_AP) {
        /* The discovery stage deliberately has no STA control block, so
         * there is no old association to drain before applying credentials. */
        apply_after_station_disconnect();
        return;
    }

    wifi_ap_record_t associated_ap = {0};
    if (esp_wifi_sta_get_ap_info(&associated_ap) == ESP_ERR_WIFI_NOT_CONNECT) {
        apply_after_station_disconnect();
        return;
    }
    err = esp_wifi_disconnect();
    if (err == ESP_OK) {
        /* ESP-IDF may return success for an already-idle STA without posting
         * DISCONNECTED. Recheck shortly so provisioning cannot remain stuck
         * in WAIT_DISCONNECT until its hard deadline. */
        s_prov_action_due_us = esp_timer_get_time() +
                               PROV_WATCHDOG_PERIOD_US;
        return;
    }
    if (err == ESP_ERR_WIFI_NOT_CONNECT) {
        apply_after_station_disconnect();
        return;
    }
    if (err == ESP_FAIL) {
        /* The station can reject disconnect briefly while changing state.
         * Retry disconnect itself; never install or connect new credentials
         * while the old association may still be active. */
        s_prov_action_due_us = esp_timer_get_time() +
                               PROV_WATCHDOG_PERIOD_US;
        return;
    }
    provision_fail(PORTAL_ERROR_INTERNAL, "Wi-Fi disconnect failed");
}

static void begin_pending_connection(void)
{
    /* Invalid credentials must never survive a reboot as a completed setup.
     * Clear the local provisioned marker before touching Wi-Fi flash; if local
     * NVS is full/unavailable, stage candidate credentials in RAM only and
     * persist to Vibe shared sysmeta after GOT_IP verifies them. */
    s_prov_use_ram = s_wifi_nvs_degraded;
    if (!s_prov_use_ram && !board_store_set_provisioned(false)) {
        ESP_LOGW(TAG,
                 "Local NVS unavailable for provisioning marker; staging credentials in RAM");
        s_prov_use_ram = true;
    }
    s_credentials_validated = false;
    board_post_prov_step(2, NULL);
    s_prov_phase = PROV_PHASE_WAIT_DISCONNECT;
    s_prov_action_due_us = 0;
    provision_watchdog_arm(PROV_DISCONNECT_TIMEOUT_US);
    request_station_disconnect();
}

static void handle_credentials(const provision_request_t *request)
{
    if (!request) {
        atomic_store_explicit(&s_submit_pending, false, memory_order_release);
        provision_fail(PORTAL_ERROR_BUSY, "Portal is not ready");
        return;
    }
    /* The HTTP handler validates the SSID before posting, but this runs on
     * the system event task: re-check the length before it sizes a copy. */
    if (request->ssid_len == 0 || request->ssid_len > PROV_SSID_MAX) {
        ESP_LOGE(TAG, "Rejecting provisioning request with SSID length %u",
                 (unsigned)request->ssid_len);
        atomic_store_explicit(&s_submit_pending, false, memory_order_release);
        return;
    }
    if (s_prov_phase != PROV_PHASE_WAIT_CONFIG &&
        s_prov_phase != PROV_PHASE_FAILED) {
        ESP_LOGW(TAG, "Ignoring stale provisioning credentials in phase %d",
                 (int)s_prov_phase);
        atomic_store_explicit(&s_submit_pending, false, memory_order_release);
        return;
    }

    atomic_store_explicit(&s_accepting_credentials, false,
                          memory_order_release);
    atomic_store_explicit(&s_submit_pending, false, memory_order_release);
    board_prov_scan_stop();
    portal_status_set(PORTAL_STATE_CONNECTING, NULL);
    atomic_store_explicit(&s_success_observed, false, memory_order_release);
    pending_credentials_clear();
    s_prov_generation = next_provision_generation();
    s_pending_request = *request;
    s_pending_valid = true;
    s_connect_attempts = 0;
    s_prov_phase = PROV_PHASE_ACK_HOLD;
    char requested_ssid[PROV_SSID_MAX + 1] = {0};
    memcpy(requested_ssid, request->ssid, request->ssid_len);
    board_network_state_set(MOSAICO_BOARD_NETWORK_CONNECTING,
                            requested_ssid, NULL, 0);
    provision_watchdog_keepalive();
    s_prov_action_due_us = esp_timer_get_time() + PROV_ACK_HOLD_US;
}

static bool station_read_current(board_station_credentials_t *out);

static bool station_sync_shared_wifi(void)
{
    bool saved = false;
    board_station_credentials_t current = {0};
    if (station_read_current(&current) && current.ssid[0] != '\0') {
        remembered_promote(current.ssid, current.password);
        s_attempted_mask = 1u;
        s_reconnect_failures = 0;
        saved = board_store_write_shared_wifi(current.ssid, current.password);
    }
    secure_zero(&current, sizeof(current));
    return saved;
}

static esp_err_t station_reconcile_shared_wifi(wifi_config_t *stored)
{
    esp_err_t err = ESP_OK;
    memset(s_remembered, 0, sizeof(s_remembered));
    s_remembered_count = board_store_read_shared_wifi_profiles(s_remembered);
    s_attempted_mask = s_remembered_count > 0u ? 1u : 0u;
    s_reconnect_failures = 0;

    if (s_remembered_count > 0u) {
        const char *shared_ssid = s_remembered[0].ssid;
        const char *shared_password = s_remembered[0].password;
        const size_t shared_ssid_len = strnlen(shared_ssid, PROV_SSID_MAX);
        const size_t shared_pass_len = strnlen(shared_password, PROV_PASSWORD_MAX);
        const size_t cur_ssid_len = strnlen((const char *)stored->sta.ssid,
                                            sizeof(stored->sta.ssid));
        const size_t cur_pass_len = strnlen((const char *)stored->sta.password,
                                            sizeof(stored->sta.password));
        const bool same_config =
            cur_ssid_len == shared_ssid_len &&
            cur_pass_len == shared_pass_len &&
            memcmp(stored->sta.ssid, shared_ssid, shared_ssid_len) == 0 &&
            memcmp(stored->sta.password, shared_password, shared_pass_len) == 0;
        if (!same_config || s_wifi_nvs_degraded) {
            memset(stored, 0, sizeof(*stored));
            memcpy(stored->sta.ssid, shared_ssid, shared_ssid_len);
            memcpy(stored->sta.password, shared_password, shared_pass_len);
            stored->sta.failure_retry_cnt = 0;
            if (s_wifi_nvs_degraded) {
                wifi_config_t blank = {0};
                (void)esp_wifi_set_storage(WIFI_STORAGE_RAM);
                (void)esp_wifi_set_config(WIFI_IF_STA, &blank);
            }
            err = wifi_apply_sta_config(stored, true);
        }
        if (err == ESP_OK && !board_store_get_provisioned()) {
            (void)board_store_set_provisioned(true);
        }
    } else if (board_store_get_provisioned() &&
               strnlen((const char *)stored->sta.ssid, sizeof(stored->sta.ssid)) > 0) {
        if (board_store_shared_wifi_was_synced()) {
            memset(stored, 0, sizeof(*stored));
            (void)wifi_apply_sta_config(stored, true);
            (void)board_store_set_provisioned(false);
        } else {
            (void)station_sync_shared_wifi();
        }
    }
    return err;
}

static void complete_provisioning(void)
{
    const bool shared_saved = station_sync_shared_wifi();
    if (s_prov_use_ram && !s_wifi_nvs_degraded) {
        wifi_config_t current = {0};
        if (esp_wifi_get_config(WIFI_IF_STA, &current) == ESP_OK &&
            strnlen((const char *)current.sta.ssid, sizeof(current.sta.ssid)) > 0u) {
            (void)wifi_apply_sta_config(&current, true);
        }
        secure_zero(&current, sizeof(current));
    }
    const bool local_saved = board_store_set_provisioned(true);
    if (!local_saved && !shared_saved) {
        provision_fail(PORTAL_ERROR_STORAGE, "Could not persist Wi-Fi success state");
        return;
    }
    if (!local_saved) {
        ESP_LOGW(TAG,
                 "Local NVS unavailable; verified Wi-Fi persisted to Vibe shared sysmeta");
    }
    s_prov_use_ram = false;
    s_credentials_validated = true;
    s_prov_action_due_us = 0;
    s_connect_attempts = 0;
    pending_credentials_clear();
    s_prov_phase = PROV_PHASE_SUCCESS;
    s_deferred_cancel = false;
    atomic_store_explicit(&s_success_observed, false, memory_order_release);
    portal_status_set(PORTAL_STATE_SUCCESS, NULL);
    board_post_prov_step(3, NULL);
    ESP_LOGI(TAG, "Provisioning completed after station received an IP address");
    provision_watchdog_arm(PROV_SUCCESS_MAX_HOLD_US);
}

static void finalize_provisioning_success(void)
{
    board_prov_scan_stop();
    if (!start_provision_cleanup(PROV_CLEANUP_SUCCESS)) {
        ESP_LOGW(TAG, "Successful provisioning cleanup will retry");
        s_prov_phase = PROV_PHASE_SUCCESS;
        provision_watchdog_arm(1000 * 1000);
    }
}

/* ── The radio under the station change (board_station_change.h) ── */
static bool station_read_current(board_station_credentials_t *out)
{
    wifi_config_t config = {0};
    memset(out, 0, sizeof(*out));
    if (esp_wifi_get_config(WIFI_IF_STA, &config) != ESP_OK) return false;
    memcpy(out->ssid, config.sta.ssid,
           strnlen((const char *)config.sta.ssid, BOARD_STATION_SSID_MAX));
    memcpy(out->password, config.sta.password,
           strnlen((const char *)config.sta.password, BOARD_STATION_PASSWORD_MAX));
    secure_zero(&config, sizeof(config));
    return true;
}

static bool station_use_ram_storage(bool ram)
{
    s_station_change_ram = ram;
    const esp_err_t err = wifi_select_sta_storage(ram);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi %s storage could not be selected: %s",
                 ram ? "RAM" : "flash", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

static board_station_disconnect_t station_disconnect(void)
{
    const esp_err_t err = esp_wifi_disconnect();
    if (err == ESP_ERR_WIFI_NOT_CONNECT) return BOARD_STATION_DISCONNECT_IDLE;
    /* ESP_FAIL: the station is changing state; the tick checks again. */
    if (err == ESP_OK || err == ESP_FAIL) return BOARD_STATION_DISCONNECT_PENDING;
    ESP_LOGW(TAG, "Wi-Fi change disconnect: %s", esp_err_to_name(err));
    return BOARD_STATION_DISCONNECT_FAILED;
}

static bool station_idle(void)
{
    wifi_ap_record_t associated = {0};
    return esp_wifi_sta_get_ap_info(&associated) == ESP_ERR_WIFI_NOT_CONNECT;
}

static board_station_apply_t station_apply(const board_station_credentials_t *credentials)
{
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, credentials->ssid,
           strnlen(credentials->ssid, BOARD_STATION_SSID_MAX));
    memcpy(config.sta.password, credentials->password,
           strnlen(credentials->password, BOARD_STATION_PASSWORD_MAX));
    /* The station change retries once itself, as provisioning does. */
    config.sta.failure_retry_cnt = 0;
    const bool want_persist = !s_station_change_ram;
    const esp_err_t err = wifi_apply_sta_config(&config, want_persist);
    secure_zero(&config, sizeof(config));
    if (err == ESP_ERR_WIFI_STATE) return BOARD_STATION_APPLY_BUSY;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi configuration rejected: %s", esp_err_to_name(err));
        return BOARD_STATION_APPLY_FAILED;
    }
    if (want_persist && s_wifi_nvs_degraded && board_network_is_online()) {
        if (!board_store_write_shared_wifi(credentials->ssid, credentials->password)) {
            ESP_LOGE(TAG, "Wi-Fi persistence failed in both local NVS and Vibe sysmeta");
            return BOARD_STATION_APPLY_FAILED;
        }
        remembered_promote(credentials->ssid, credentials->password);
    }
    return BOARD_STATION_APPLY_OK;
}

static bool station_connect(void)
{
    const esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi connect could not start: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

static void station_publish_joining(const char *ssid)
{
    ESP_LOGI(TAG, "Wi-Fi change to \"%s\" started", ssid);
    board_network_state_set(MOSAICO_BOARD_NETWORK_CONNECTING, ssid, NULL, 0);
}

static void station_publish_previous(const char *ssid, bool reconnecting)
{
    ESP_LOGW(TAG, "Wi-Fi change failed; restoring the previous network");
    board_network_state_set(reconnecting ? MOSAICO_BOARD_NETWORK_CONNECTING
                                         : MOSAICO_BOARD_NETWORK_OFFLINE,
                            ssid, NULL, 0);
}

static bool station_previous_verified(void)
{
    return s_credentials_validated && board_network_has_credentials();
}

static void station_mark_verified(void)
{
    board_network_state_set_credentials(true);
    if (!board_store_set_provisioned(true)) {
        ESP_LOGW(TAG, "Wi-Fi change: provisioned marker was not committed");
    }
    station_sync_shared_wifi();
    s_credentials_validated = true;
    ESP_LOGI(TAG, "Wi-Fi change completed");
}

static void station_report(mosaico_wifi_change_result_t result)
{
    /* A BUSY answer to a second request leaves the running change admitted. */
    if (!board_station_change_active(&s_station_change)) {
        atomic_store_explicit(&s_sta_change_active, false, memory_order_release);
    }
    mosaico_board_wifi_change_status_t pub = MOSAICO_BOARD_WIFI_CHANGE_FAILED;
    switch (result) {
    case MOSAICO_WIFI_CHANGE_CONNECTED:
        pub = MOSAICO_BOARD_WIFI_CHANGE_CONNECTED;
        break;
    case MOSAICO_WIFI_CHANGE_CONNECTED_UNSAVED:
        pub = MOSAICO_BOARD_WIFI_CHANGE_CONNECTED_UNSAVED;
        break;
    case MOSAICO_WIFI_CHANGE_BUSY:
        pub = MOSAICO_BOARD_WIFI_CHANGE_BUSY;
        break;
    case MOSAICO_WIFI_CHANGE_FAILED:
    default:
        pub = MOSAICO_BOARD_WIFI_CHANGE_FAILED;
        break;
    }
    atomic_store_explicit(&s_wifi_change_status, (uint8_t)pub, memory_order_release);
    atomic_fetch_add_explicit(&s_wifi_change_seq, 1u, memory_order_acq_rel);
    board_post_wifi_change((uint8_t)result);
}

static void handle_network_forget(const board_wifi_ssid_req_t *req)
{
    if (s_prov_phase != PROV_PHASE_IDLE || s_session_radio_active ||
        board_session_ap_owns_radio() ||
        atomic_load_explicit(&s_cleanup_active, memory_order_acquire)) {
        return;
    }

    char active_ssid[PROV_SSID_MAX + 1] = {0};
    wifi_config_t cur = {0};
    if (esp_wifi_get_config(WIFI_IF_STA, &cur) == ESP_OK) {
        const size_t n = strnlen((const char *)cur.sta.ssid, PROV_SSID_MAX);
        memcpy(active_ssid, cur.sta.ssid, n);
    }
    secure_zero(&cur, sizeof(cur));

    char target[PROV_SSID_MAX + 1] = {0};
    if (req != NULL && req->ssid[0] != '\0') {
        strlcpy(target, req->ssid, sizeof(target));
    } else if (active_ssid[0] != '\0') {
        strlcpy(target, active_ssid, sizeof(target));
    } else {
        portENTER_CRITICAL(&s_remembered_lock);
        if (s_remembered_count > 0u) {
            strlcpy(target, s_remembered[0].ssid, sizeof(target));
        }
        portEXIT_CRITICAL(&s_remembered_lock);
    }

    const bool clear_all = (target[0] == '\0');
    const bool is_active =
        clear_all || (active_ssid[0] != '\0' && strcmp(active_ssid, target) == 0);

    portENTER_CRITICAL(&s_remembered_lock);
    if (clear_all) {
        secure_zero(s_remembered, sizeof(s_remembered));
        s_remembered_count = 0u;
    } else {
        const int idx = remembered_find(target);
        if (idx >= 0) {
            for (size_t i = (size_t)idx; i + 1u < s_remembered_count; i++) {
                s_remembered[i] = s_remembered[i + 1u];
            }
            secure_zero(&s_remembered[--s_remembered_count], sizeof(s_remembered[0]));
        }
    }
    const size_t remaining = s_remembered_count;
    portEXIT_CRITICAL(&s_remembered_lock);

    if (clear_all) {
        (void)board_store_clear_shared_wifi();
    } else {
        (void)board_store_remove_shared_wifi(target, is_active);
    }

    if (!is_active) {
        if (remaining == 0u && active_ssid[0] == '\0') {
            (void)board_store_set_provisioned(false);
            board_network_state_set_credentials(false);
        }
        ESP_LOGI(TAG, "Removed inactive saved Wi-Fi \"%s\" (%u remaining)",
                 target, (unsigned)remaining);
        return;
    }

    board_station_change_abort(&s_station_change, "forget");
    station_reconnect_reset();
    user_scan_clear();
    board_prov_scan_stop();
    s_credentials_validated = false;
    s_attempted_mask = 0u;
    s_fallback_switched = false;
    s_reconnect_failures = 0u;
    if (remaining == 0u) {
        (void)board_store_set_provisioned(false);
    }

    wifi_config_t blank = {0};
    (void)esp_wifi_disconnect();
    (void)wifi_apply_sta_config(&blank, true);
    /* Active STA config was explicitly cleared so station stays OFFLINE until
     * user picks another network or reboots (remaining saved networks stay in
     * s_remembered + sysmeta/wifi). */
    board_network_state_set_credentials(false);
    public_state_set_online(false);
    board_network_state_set(MOSAICO_BOARD_NETWORK_OFFLINE, "", NULL, 0);
    ESP_LOGI(TAG, "Forgot active Wi-Fi \"%s\" (%u other saved kept)",
             target, (unsigned)remaining);
}

static void handle_network_promote(const board_wifi_ssid_req_t *req)
{
    if (req == NULL || req->ssid[0] == '\0') return;
    bool found = false;
    portENTER_CRITICAL(&s_remembered_lock);
    const int idx = remembered_find(req->ssid);
    if (idx >= 0) {
        found = true;
        if (idx > 0) {
            board_wifi_profile_t chosen = s_remembered[idx];
            for (size_t i = (size_t)idx; i > 0u; i--) {
                s_remembered[i] = s_remembered[i - 1u];
            }
            s_remembered[0] = chosen;
        }
    }
    portEXIT_CRITICAL(&s_remembered_lock);
    if (found) {
        /* Keep s_attempted_mask aligned to the currently configured SSID's new
         * slot so any future disconnect tries the promoted #1 profile first. */
        wifi_config_t cur = {0};
        if (esp_wifi_get_config(WIFI_IF_STA, &cur) == ESP_OK) {
            char cur_ssid[PROV_SSID_MAX + 1] = {0};
            memcpy(cur_ssid, cur.sta.ssid,
                   strnlen((const char *)cur.sta.ssid, PROV_SSID_MAX));
            portENTER_CRITICAL(&s_remembered_lock);
            const int cur_idx = remembered_find(cur_ssid);
            portEXIT_CRITICAL(&s_remembered_lock);
            s_attempted_mask = cur_idx >= 0 ? (1u << (unsigned)cur_idx) : 0u;
        }
        secure_zero(&cur, sizeof(cur));
        (void)board_store_promote_shared_wifi(req->ssid);
        ESP_LOGI(TAG, "Promoted saved Wi-Fi \"%s\" to priority #1", req->ssid);
    }
}

static int64_t station_now_us(void)
{
    return esp_timer_get_time();
}

static const board_station_ops_t s_station_ops = {
    .read_current = station_read_current,
    .use_ram_storage = station_use_ram_storage,
    .disconnect = station_disconnect,
    .station_idle = station_idle,
    .apply = station_apply,
    .connect = station_connect,
    .publish_joining = station_publish_joining,
    .publish_previous = station_publish_previous,
    .previous_verified = station_previous_verified,
    .mark_verified = station_mark_verified,
    .report = station_report,
    .now_us = station_now_us,
};

/* A STATION_CHANGE event: only while nothing else holds the radio. */
static void station_change_request(const provision_request_t *request)
{
    if (s_station_change.ops == NULL) {
        board_station_change_init(&s_station_change, &s_station_ops);
    }
    if (request == NULL || request->ssid_len == 0 ||
        request->ssid_len > PROV_SSID_MAX ||
        request->password_len > PROV_PASSWORD_MAX) {
        station_report(MOSAICO_WIFI_CHANGE_FAILED);
        return;
    }
    if (s_prov_phase != PROV_PHASE_IDLE || s_session_radio_active ||
        board_session_ap_owns_radio() ||
        atomic_load_explicit(&s_cleanup_active, memory_order_acquire)) {
        station_report(MOSAICO_WIFI_CHANGE_BUSY);
        return;
    }
    board_station_credentials_t credentials = {0};
    memcpy(credentials.ssid, request->ssid, request->ssid_len);
    memcpy(credentials.password, request->password, request->password_len);
    if (credentials.password[0] == '\0') {
        portENTER_CRITICAL(&s_remembered_lock);
        const int saved_idx = remembered_find(credentials.ssid);
        if (saved_idx >= 0 && s_remembered[saved_idx].password[0] != '\0') {
            strlcpy(credentials.password, s_remembered[saved_idx].password,
                    sizeof(credentials.password));
        }
        portEXIT_CRITICAL(&s_remembered_lock);
    }
    s_fallback_switched = false;
    user_scan_clear();
    board_prov_scan_stop();
    station_reconnect_cancel();
    board_station_change_begin(&s_station_change, &credentials);
    secure_zero(&credentials, sizeof(credentials));
}

static void wifi_event_handler(int32_t event_id, void *event_data)
{
    switch (event_id) {
    case WIFI_EVENT_SCAN_DONE:
        handle_provision_scan_done((const wifi_event_sta_scan_done_t *)event_data);
        break;
    case WIFI_EVENT_STA_START:
        if (board_network_power_apply() != ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi power policy could not be restored");
        }
        if (s_prov_phase == PROV_PHASE_APPLY_CONFIG) {
            s_prov_action_due_us = 0;
            apply_pending_credentials();
        } else if (s_prov_phase == PROV_PHASE_CONNECTING &&
                   s_connect_attempts == 0 && s_prov_action_due_us > 0) {
            s_prov_action_due_us = 0;
            s_connect_attempts = 1;
            esp_err_t err = esp_wifi_connect();
            if (err == ESP_ERR_WIFI_STATE || err == ESP_ERR_WIFI_NOT_STARTED) {
                s_connect_attempts = 0;
                s_prov_action_due_us = esp_timer_get_time() + PROV_WATCHDOG_PERIOD_US;
            } else if (err != ESP_OK) {
                schedule_provision_connect_retry(0, "Wi-Fi connect failed");
            }
        } else if (station_reconnect_allowed() &&
            !atomic_load_explicit(&s_station_reconnect_armed,
                                  memory_order_acquire)) {
            wifi_restore_remembered_to_ram_if_needed();
            esp_err_t err = esp_wifi_connect();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Stored Wi-Fi connection could not start: %s",
                         esp_err_to_name(err));
                station_reconnect_schedule();
            }
        } else if (s_prov_phase == PROV_PHASE_IDLE &&
                   !board_network_has_credentials() &&
                   !board_prov_scan_has_entries()) {
            /* Unprovisioned: the station is idle here and ready to scan. Cache
             * the neighborhood now, before any SoftAP is up, so provisioning
             * can present a stable AP without a concurrent channel-hopping
             * scan. */
            board_prov_scan_prescan();
        }
        break;
    case WIFI_EVENT_STA_DISCONNECTED: {
        const wifi_event_sta_disconnected_t *event = event_data;
        public_state_set_online(false);
        if (s_session_radio_active && !s_session_radio_is_portal) {
            /* Session AP intentionally suspends STA; never race its AP-only
             * mode with the ordinary reconnect policy. */
        } else if (board_station_change_active(&s_station_change)) {
            board_station_change_disconnected(&s_station_change,
                                              event ? event->reason : 0);
        } else if (s_prov_phase == PROV_PHASE_PRESCAN) {
            s_prescan_state = PROV_PRESCAN_WAIT_STATION;
            s_prov_action_due_us = 0;
            continue_provision_prescan();
        } else if (atomic_load_explicit(&s_user_scan_active,
                                        memory_order_acquire)) {
            s_user_scan_retry_due_us = 0;
            user_scan_continue();
        } else if (s_prov_phase == PROV_PHASE_WAIT_DISCONNECT) {
            apply_after_station_disconnect();
        } else if (s_prov_phase == PROV_PHASE_APPLY_CONFIG) {
            apply_pending_credentials();
        } else if (s_prov_phase == PROV_PHASE_RETRY_DISCONNECT) {
            finish_retry_disconnect(event ? event->reason : 0);
        } else if (s_prov_phase == PROV_PHASE_CONNECTING) {
            schedule_provision_connect_retry(
                    event ? event->reason : 0, NULL);
        } else if (s_prov_phase == PROV_PHASE_SUCCESS &&
                   s_credentials_validated && board_network_has_credentials()) {
            /* Keep XiaoZhi activation alive while the success portal remains
             * open. A transient station drop must not wait for the 90-second
             * AP cleanup before attempting to restore the Internet route. */
            esp_err_t err = esp_wifi_connect();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Provisioning-success reconnect could not start: %s",
                         esp_err_to_name(err));
            }
        } else if (s_prov_phase == PROV_PHASE_IDLE &&
                   s_credentials_validated && board_network_has_credentials()) {
            s_reconnect_failures++;
            if (s_reconnect_failures <= 3u) {
                ESP_LOGW(TAG,
                         "Station disconnected: reason=%u failures=%u degraded=%u",
                         event ? (unsigned)event->reason : 0u,
                         (unsigned)s_reconnect_failures,
                         s_wifi_nvs_degraded ? 1u : 0u);
            }
            station_try_auto_switch_profile();
            station_reconnect_schedule();
        }
        break;
    }
    case WIFI_EVENT_AP_START:
        /* Setting APSTA mode and then applying the AP configuration can emit
         * duplicate START events without an intervening STOP. Reconfiguring
         * DHCP twice is noisy and needlessly churns network allocations. */
        if (!s_ap_ready) {
            s_ap_ready = true;
            if (s_session_radio_active) {
                session_ap_ready();
                ESP_LOGI(TAG, "Session AP ready at 192.168.4.1");
            } else {
                provisioning_services_ready();
            }
        }
        break;
    case WIFI_EVENT_AP_STOP:
        s_ap_ready = false;
        s_ap_client_connected = false;
        board_session_ap_set_client_count(0);
        board_prov_dns_stop();
        break;
    case WIFI_EVENT_AP_STACONNECTED: {
        const wifi_event_ap_staconnected_t *event = event_data;
        s_ap_client_connected = true;
        if (s_session_radio_active) {
            /* Session and configuration clients become ready only after DHCP
             * assigns an IPv4 lease, not on raw 802.11 association. */
            ESP_LOGI(TAG, "Session AP client joined%s",
                     event ? "" : " (details unavailable)");
        } else if (s_prov_phase == PROV_PHASE_WAIT_CONFIG) {
            board_post_prov_step(1, NULL);
            ESP_LOGI(TAG, "Provisioning client joined%s",
                     event ? "" : " (details unavailable)");
        }
        break;
    }
    case WIFI_EVENT_AP_STADISCONNECTED: {
        wifi_sta_list_t sta_list = {0};
        const esp_err_t list_err = esp_wifi_ap_get_sta_list(&sta_list);
        const int remaining = (list_err == ESP_OK && sta_list.num > 0)
                                  ? sta_list.num
                                  : 0;
        s_ap_client_connected = remaining > 0;
        if (s_session_radio_active) {
            if (remaining == 0) {
                board_session_ap_set_client_count(0);
            } else {
                mosaico_board_network_session_ap_snapshot_t snap;
                board_session_ap_copy(&snap);
                const uint8_t prev_clients = snap.client_count;
                secure_zero(&snap, sizeof(snap));
                if (prev_clients > 0) {
                    const uint8_t clamped =
                        remaining > (int)MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS
                            ? (uint8_t)MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS
                            : (uint8_t)remaining;
                    board_session_ap_set_client_count(clamped);
                }
            }
            ESP_LOGI(TAG, "Session AP client left (remaining=%d)", remaining);
        } else if (s_prov_phase == PROV_PHASE_WAIT_CONFIG) {
            if (!s_ap_client_connected) post_provisioning_identity();
            ESP_LOGI(TAG, "Provisioning client left");
        }
        break;
    }
    default:
        break;
    }
}

static void ip_event_handler(int32_t event_id, void *event_data)
{
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 2, 0)
    if (event_id == IP_EVENT_ASSIGNED_IP_TO_CLIENT) {
        const ip_event_assigned_ip_to_client_t *event = event_data;
        if (event == NULL || event->esp_netif != s_ap_netif) return;
#else
    if (event_id == IP_EVENT_AP_STAIPASSIGNED) {
        if (event_data == NULL) return;
#endif
        if (s_session_radio_active && s_ap_client_connected &&
            board_session_ap_is_current(s_session_radio_generation)) {
            board_session_ap_set_client_count(1);
            ESP_LOGI(TAG, "%s AP client has an IPv4 lease",
                     s_session_radio_is_portal ? "Configuration" : "Session");
        }
        return;
    }
    if (event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = event_data;
        station_reconnect_reset();
        /* DHCP remains authoritative for the main resolver. ESP-IDF documents
         * FALLBACK as application-owned, so guest-network DNS outages do not
         * strand an already authenticated XiaoZhi session indefinitely. */
        configure_dns_fallbacks();
        char ipv4[16] = {0};
        if (event != NULL) {
            snprintf(ipv4, sizeof(ipv4), IPSTR,
                     IP2STR(&event->ip_info.ip));
        }
        char ssid[PROV_SSID_MAX + 1] = {0};
        int8_t rssi = 0;
        wifi_ap_record_t ap = {0};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            size_t ssid_len = strnlen((const char *)ap.ssid,
                                      sizeof(ap.ssid));
            if (ssid_len > PROV_SSID_MAX) ssid_len = PROV_SSID_MAX;
            memcpy(ssid, ap.ssid, ssid_len);
            rssi = ap.rssi;
        }
        board_network_state_set(MOSAICO_BOARD_NETWORK_ONLINE,
                                ssid[0] ? ssid : NULL, ipv4, rssi);
        if (event) {
            ESP_LOGW(TAG, "Station online at " IPSTR " ch=%u rssi=%d bssid=%02x:%02x:%02x:%02x:%02x:%02x",
                     IP2STR(&event->ip_info.ip), (unsigned)ap.primary, (int)rssi,
                     ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5]);
        }
        board_station_change_got_ip(&s_station_change);
        if (s_prov_phase == PROV_PHASE_CONNECTING) {
            complete_provisioning();
        } else if (s_fallback_switched && ssid[0] != '\0' && remembered_find(ssid) > 0) {
            /* Only promote when an auto-switch fallback succeeded; never undo a
             * user's explicit priority promote on a routine DHCP lease renewal. */
            s_fallback_switched = false;
            station_sync_shared_wifi();
        } else {
            s_fallback_switched = false;
            portENTER_CRITICAL(&s_remembered_lock);
            const int cur_idx = ssid[0] != '\0' ? remembered_find(ssid) : 0;
            portEXIT_CRITICAL(&s_remembered_lock);
            s_attempted_mask = cur_idx >= 0 ? (1u << (unsigned)cur_idx) : 1u;
        }
        station_web_ensure();
    } else if (event_id == IP_EVENT_STA_LOST_IP) {
        public_state_set_online(false);
    }
}

static void handle_provision_watchdog(void)
{
    if (!atomic_load_explicit(&s_prov_watchdog_armed,
                              memory_order_acquire)) {
        return;
    }

    if (s_prov_phase == PROV_PHASE_CLEANUP) {
        if (atomic_load_explicit(&s_cleanup_result_ready,
                                 memory_order_acquire)) {
            handle_provision_cleanup_done();
        }
        return;
    }

    int64_t now = esp_timer_get_time();
    if (s_prov_phase == PROV_PHASE_PRESCAN) {
        if (s_prov_deadline_us > 0 && now >= s_prov_deadline_us) {
            ESP_LOGW(TAG, "Provisioning STA pre-scan timed out; starting AP with manual SSID fallback");
            s_prescan_state = PROV_PRESCAN_IDLE;
            s_prov_action_due_us = 0;
            board_prov_scan_stop();
            start_provisioning_ap();
        } else if (s_prescan_state == PROV_PRESCAN_WAIT_STATION &&
                   s_prov_action_due_us > 0 &&
                   now >= s_prov_action_due_us) {
            s_prov_action_due_us = 0;
            continue_provision_prescan();
        }
        return;
    }
    if (s_prov_phase == PROV_PHASE_SUCCESS) {
        if (atomic_load_explicit(&s_success_observed,
                                 memory_order_acquire)) {
            if (s_prov_action_due_us == 0) {
                s_prov_action_due_us = now +
                                       PROV_SUCCESS_OBSERVED_HOLD_US;
            } else if (now >= s_prov_action_due_us) {
                finalize_provisioning_success();
            }
            return;
        }
        if (s_prov_deadline_us > 0 && now >= s_prov_deadline_us) {
            finalize_provisioning_success();
        }
        return;
    }

    if (s_prov_phase == PROV_PHASE_FAILED) {
        if (s_prov_action_due_us == 0 || now < s_prov_action_due_us) return;
        s_prov_action_due_us = 0;
        /* Always give an empty portal cache one bounded pure-STA scan,
         * including the stored-credential fallback path. Enter PRESCAN before
         * touching STA so disconnect events cannot restart normal retries. */
        if (!board_prov_scan_has_entries()) {
            s_prov_phase = PROV_PHASE_PRESCAN;
            s_prescan_state = board_prov_scan_in_progress()
                                  ? PROV_PRESCAN_SCANNING
                                  : PROV_PRESCAN_WAIT_STATION;
            provision_watchdog_arm(PROV_PRESCAN_TIMEOUT_US);
            portal_status_set(PORTAL_STATE_WAITING, NULL);
            continue_provision_prescan();
        } else {
            start_provisioning_ap();
        }
        return;
    }

    if (s_prov_deadline_us > 0 && now >= s_prov_deadline_us) {
        if (s_prov_phase == PROV_PHASE_CONNECTING &&
            s_connect_attempts < 2) {
            /* A silent first attempt receives the same single retry as an
             * explicit DISCONNECTED event. Do not use a fixed drain delay:
             * attempt two is scheduled only after disconnect is confirmed. */
            s_prov_phase = PROV_PHASE_RETRY_DISCONNECT;
            s_prov_action_due_us = 0;
            provision_watchdog_arm(PROV_DISCONNECT_TIMEOUT_US);
            ESP_LOGW(TAG, "Wi-Fi attempt %u timed out; retrying once",
                     (unsigned)s_connect_attempts);
            request_retry_disconnect();
            return;
        }
        provision_fail(PORTAL_ERROR_TIMEOUT,
                       (s_prov_phase == PROV_PHASE_WAIT_DISCONNECT ||
                        s_prov_phase == PROV_PHASE_APPLY_CONFIG ||
                        s_prov_phase == PROV_PHASE_RETRY_DISCONNECT)
                           ? "Wi-Fi transition timed out"
                           : "Wi-Fi connection timed out");
        return;
    }

    if (s_prov_phase == PROV_PHASE_ACK_HOLD) {
        if (s_prov_action_due_us > 0 && now >= s_prov_action_due_us) {
            s_prov_action_due_us = 0;
            begin_pending_connection();
        }
        return;
    }

    if (s_prov_phase == PROV_PHASE_WAIT_DISCONNECT) {
        if (s_prov_action_due_us > 0 && now >= s_prov_action_due_us) {
            s_prov_action_due_us = 0;
            request_station_disconnect();
        }
        return;
    }

    if (s_prov_phase == PROV_PHASE_APPLY_CONFIG) {
        if (s_prov_action_due_us > 0 && now >= s_prov_action_due_us) {
            s_prov_action_due_us = 0;
            apply_pending_credentials();
        }
        return;
    }

    if (s_prov_phase == PROV_PHASE_RETRY_DISCONNECT) {
        if (s_prov_action_due_us > 0 && now >= s_prov_action_due_us) {
            s_prov_action_due_us = 0;
            request_retry_disconnect();
        }
        return;
    }

    if (s_prov_phase == PROV_PHASE_CONNECTING) {
        if (s_prov_action_due_us > 0 && now >= s_prov_action_due_us) {
            s_prov_action_due_us = 0;
            s_connect_attempts++;
            esp_err_t err = esp_wifi_connect();
            if (err == ESP_ERR_WIFI_STATE || err == ESP_ERR_WIFI_NOT_STARTED) {
                /* A disconnect or AP->STA mode change can race STA readiness.
                 * Retry the same application-level attempt without extending
                 * its already complete timeout window. */
                s_connect_attempts--;
                s_prov_action_due_us = now + PROV_WATCHDOG_PERIOD_US;
            } else if (err != ESP_OK) {
                provision_fail(PORTAL_ERROR_WIFI_REJECTED,
                               "Wi-Fi retry failed");
            } else {
                provision_watchdog_arm(PROV_CONNECT_TIMEOUT_US);
                ESP_LOGI(TAG, "Wi-Fi provisioning retry started");
            }
        }
        return;
    }

    if (s_prov_phase != PROV_PHASE_ACK_HOLD &&
        s_prov_phase != PROV_PHASE_WAIT_DISCONNECT &&
        s_prov_phase != PROV_PHASE_APPLY_CONFIG &&
        s_prov_phase != PROV_PHASE_CONNECTING &&
        s_prov_phase != PROV_PHASE_RETRY_DISCONNECT &&
        s_prov_phase != PROV_PHASE_CLEANUP) {
        provision_watchdog_disarm();
        return;
    }
}

static void network_event_handler(void *arg, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    (void)arg;
    if (s_event_lock == NULL || xSemaphoreTake(s_event_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (!atomic_load_explicit(&s_shutting_down, memory_order_acquire)) {
        if (event_base == BOARD_NETWORK_EVENTS) {
            if (event_id == BOARD_NETWORK_EVENT_START_PROVISIONING) {
                board_station_change_abort(&s_station_change, "setup started");
                if (board_session_ap_owns_radio()) {
                    mosaico_board_network_session_ap_snapshot_t session;
                    board_session_ap_copy(&session);
                    const uint32_t generation = session.generation;
                    /* The snapshot carries the session's passphrase. */
                    secure_zero(&session, sizeof(session));
                    stop_session_ap(
                        generation,
                        MOSAICO_BOARD_NETWORK_SESSION_AP_PREEMPTED,
                        MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_BUSY);
                }
                if (s_session_radio_active) {
                    /* A failed station restore keeps session ownership so a
                     * later attempt can still recover the radio. Provisioning
                     * is that attempt: retry the restore here, because not
                     * every begin_provisioning() path reconfigures the radio
                     * (cleanup deferral and prescan both return early).
                     * Ownership must end either way — while it is set, AP
                     * events route to the defunct session instead of the
                     * portal — and storage must be back on FLASH or the
                     * credentials provisioning is about to accept would never
                     * reach NVS. */
                    if (restore_station_after_session() != ESP_OK) {
                        esp_err_t storage_err =
                            wifi_select_sta_storage(false);
                        if (storage_err != ESP_OK) {
                            ESP_LOGE(TAG,
                                     "Session AP storage restore failed: %s",
                                     esp_err_to_name(storage_err));
                        }
                        s_session_radio_active = false;
                        s_session_radio_is_portal = false;
                        s_session_radio_generation =
                            MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
                    }
                    s_session_restore_station = false;
                }
                begin_provisioning();
            } else if (event_id == BOARD_NETWORK_EVENT_STOP_PROVISIONING) {
                atomic_store_explicit(&s_finish_stop_pending, false,
                                      memory_order_release);
                cancel_provisioning();
            } else if (event_id == BOARD_NETWORK_EVENT_APPLY_CREDENTIALS) {
                handle_credentials((const provision_request_t *)event_data);
            } else if (event_id == BOARD_NETWORK_EVENT_STATION_CHANGE) {
                station_change_request((const provision_request_t *)event_data);
            } else if (event_id == BOARD_NETWORK_EVENT_STATION_CHANGE_TICK) {
                board_station_change_tick(&s_station_change);
            } else if (event_id == BOARD_NETWORK_EVENT_REASSOCIATE) {
                handle_station_reassociate(
                    (const station_reassociate_request_t *)event_data);
                atomic_store_explicit(&s_reassociate_pending, false,
                                      memory_order_release);
            } else if (event_id == BOARD_NETWORK_EVENT_STATION_RECONNECT_TICK) {
                handle_station_reconnect_tick();
            } else if (event_id == BOARD_NETWORK_EVENT_USER_SCAN_REQUEST) {
                handle_user_scan_request();
            } else if (event_id == BOARD_NETWORK_EVENT_USER_SCAN_TICK) {
                handle_user_scan_tick();
            } else if (event_id == BOARD_NETWORK_EVENT_FORGET) {
                handle_network_forget((const board_wifi_ssid_req_t *)event_data);
            } else if (event_id == BOARD_NETWORK_EVENT_PROMOTE_SSID) {
                handle_network_promote((const board_wifi_ssid_req_t *)event_data);
            } else if (event_id == BOARD_NETWORK_EVENT_SCAN_REQUEST) {
                request_provision_scan();
            } else if (event_id == BOARD_NETWORK_EVENT_POWER_POLICY_CHANGED) {
                board_network_power_event();
            } else if (event_id == BOARD_NETWORK_EVENT_PROVISION_WATCHDOG) {
                handle_provision_watchdog();
            } else if (event_id == BOARD_NETWORK_EVENT_CLEANUP_DONE) {
                handle_provision_cleanup_done();
            } else if (event_id == BOARD_NETWORK_EVENT_SESSION_AP_OPEN) {
                const session_ap_request_t *request = event_data;
                if (request != NULL) start_session_ap(request->session);
            } else if (event_id == BOARD_NETWORK_EVENT_SESSION_AP_CLOSE) {
                const session_ap_request_t *request = event_data;
                if (request != NULL) {
                    stop_session_ap(
                        request->session,
                        MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSED,
                        MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_NONE);
                }
            }
        } else if (event_base == WIFI_EVENT) {
            wifi_event_handler(event_id, event_data);
        } else if (event_base == IP_EVENT) {
            ip_event_handler(event_id, event_data);
        }
    }
    xSemaphoreGive(s_event_lock);
}

static bool register_event_handlers(void)
{
    esp_err_t err = esp_event_handler_instance_register(
        BOARD_NETWORK_EVENTS, ESP_EVENT_ANY_ID, network_event_handler, NULL,
        &s_board_event_instance);
    if (err == ESP_OK) s_board_event_registered = true;
    if (err == ESP_OK) {
        err = esp_event_handler_instance_register(
            WIFI_EVENT, ESP_EVENT_ANY_ID, network_event_handler, NULL,
            &s_wifi_event_instance);
        if (err == ESP_OK) s_wifi_event_registered = true;
    }
    if (err == ESP_OK) {
        err = esp_event_handler_instance_register(
            IP_EVENT, ESP_EVENT_ANY_ID, network_event_handler, NULL,
            &s_ip_event_instance);
        if (err == ESP_OK) s_ip_event_registered = true;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Network event registration failed: %s", esp_err_to_name(err));
        if (s_ip_event_registered) {
            esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID,
                                                  s_ip_event_instance);
            s_ip_event_registered = false;
        }
        if (s_wifi_event_registered) {
            esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  s_wifi_event_instance);
            s_wifi_event_registered = false;
        }
        if (s_board_event_registered) {
            esp_event_handler_instance_unregister(BOARD_NETWORK_EVENTS,
                                                  ESP_EVENT_ANY_ID,
                                                  s_board_event_instance);
            s_board_event_registered = false;
        }
        return false;
    }
    return true;
}

bool board_network_init(const mosaico_board_portal_config_t *portal)
{
    const board_network_init_t previous = board_network_state_claim_init();
    if (previous == BOARD_NETWORK_INIT_READY) return true;
    if (previous != BOARD_NETWORK_INIT_NONE) return false;

    board_prov_scan_init();

    if (!board_prov_http_configure(portal)) {
        board_network_state_set_init(BOARD_NETWORK_INIT_FAILED);
        return false;
    }

    if (s_event_lock == NULL) {
        s_event_lock = xSemaphoreCreateMutex();
        if (s_event_lock == NULL) {
            board_network_state_set_init(BOARD_NETWORK_INIT_FAILED);
            return false;
        }
    }
    if (s_cleanup_done == NULL) {
        s_cleanup_done = xSemaphoreCreateBinary();
        if (s_cleanup_done == NULL) {
            board_network_state_set_init(BOARD_NETWORK_INIT_FAILED);
            return false;
        }
    }
    while (xSemaphoreTake(s_cleanup_done, 0) == pdTRUE) {
    }
    pending_credentials_clear();
    board_prov_scan_release();
    board_prov_scan_clear_stop_pending();
    s_prescan_state = PROV_PRESCAN_IDLE;
    s_restart_after_cleanup = false;
    s_prov_generation = 0;
    s_prov_action_due_us = 0;
    s_connect_attempts = 0;
    atomic_store_explicit(&s_cleanup_active, false, memory_order_release);
    atomic_store_explicit(&s_cleanup_result_ready, false,
                          memory_order_release);
    atomic_store_explicit(&s_success_observed, false, memory_order_release);
    atomic_store_explicit(&s_finish_stop_pending, false,
                          memory_order_release);
    station_reconnect_reset();
    atomic_store_explicit(&s_station_reconnect_tick_queued, false,
                          memory_order_release);
    atomic_store_explicit(&s_reassociate_pending, false, memory_order_release);
    atomic_store_explicit(&s_user_scan_queued, false, memory_order_release);
    user_scan_clear();
    provision_watchdog_disarm();
    atomic_store_explicit(&s_shutting_down, false, memory_order_release);
    atomic_store_explicit(&s_submit_pending, false, memory_order_release);
    atomic_store_explicit(&s_accepting_credentials, false,
                          memory_order_release);
    board_network_power_reset();
    board_session_ap_reset();
    s_session_restore_station = false;
    s_session_radio_active = false;
    s_session_radio_is_portal = false;
    s_session_radio_generation = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
    s_wifi_nvs_degraded = false;
    s_prov_use_ram = false;
    s_station_change_ram = false;
    atomic_store_explicit(&s_wifi_change_seq, 0u, memory_order_release);
    atomic_store_explicit(&s_wifi_change_status, MOSAICO_BOARD_WIFI_CHANGE_NONE,
                          memory_order_release);
    portENTER_CRITICAL(&s_remembered_lock);
    secure_zero(s_remembered, sizeof(s_remembered));
    s_remembered_count = 0;
    portEXIT_CRITICAL(&s_remembered_lock);
    s_fallback_switched = false;
    board_station_change_init(&s_station_change, &s_station_ops);
    atomic_store_explicit(&s_sta_change_active, false, memory_order_release);
    portal_status_set(PORTAL_STATE_WAITING, NULL);
    size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                                     MALLOC_CAP_8BIT);
    size_t psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM |
                                                  MALLOC_CAP_8BIT);

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) goto fail;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) goto fail;

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_config);
    if (err == ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "Wi-Fi driver is already initialized outside the board owner");
    }
    if (err != ESP_OK) goto fail;
    s_wifi_owned = true;

    s_sta_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    s_ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (s_sta_netif != NULL || s_ap_netif != NULL) {
        ESP_LOGE(TAG, "Default Wi-Fi netifs already exist outside the board owner");
        err = ESP_ERR_INVALID_STATE;
        goto fail;
    }
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_sta_netif_owned = s_sta_netif != NULL;
    s_ap_netif = esp_netif_create_default_wifi_ap();
    s_ap_netif_owned = s_ap_netif != NULL;
    if (!s_sta_netif || !s_ap_netif) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    if (!configure_captive_portal()) {
        err = ESP_FAIL;
        goto fail;
    }

    err = board_network_power_apply();
    if (err != ESP_OK) goto fail;
#ifdef ESP_PLATFORM
    {
        /* ESP-IDF NVS reserves one 126-entry page exclusively for GC. When
         * default `nvs` has no writable headroom, start Wi-Fi in RAM mode up
         * front so esp_wifi_set_config() never fails mid-write and corrupts
         * libnet80211's PMK cache; Vibe Mode's shared `sysmeta` remains durable. */
        nvs_stats_t nvs_st = {0};
        if (nvs_get_stats("nvs", &nvs_st) == ESP_OK && nvs_st.free_entries <= 140u) {
            ESP_LOGW(TAG,
                     "Default NVS low/full (%u/%u free=%u ns=%u); starting Wi-Fi in RAM + Vibe sysmeta mode",
                     (unsigned)nvs_st.used_entries, (unsigned)nvs_st.total_entries,
                     (unsigned)nvs_st.free_entries, (unsigned)nvs_st.namespace_count);
            s_wifi_nvs_degraded = true;
        }
    }
#endif
    err = wifi_select_sta_storage(false);
    if (err != ESP_OK) goto fail;
    if (!register_event_handlers()) {
        err = ESP_FAIL;
        goto fail;
    }
    const esp_timer_create_args_t watchdog_args = {
        .callback = provision_watchdog_callback,
        .name = "mosaico_prov",
        .skip_unhandled_events = true,
    };
    err = esp_timer_create(&watchdog_args, &s_prov_watchdog_timer);
    if (err != ESP_OK) goto fail;
    err = esp_timer_start_periodic(s_prov_watchdog_timer,
                                   PROV_WATCHDOG_PERIOD_US);
    if (err != ESP_OK) goto fail;
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (wifi_is_nvs_space_err(err)) {
        ESP_LOGW(TAG,
                 "Default Wi-Fi NVS full on mode set (%s); using RAM + Vibe shared sysmeta",
                 esp_err_to_name(err));
        s_wifi_nvs_degraded = true;
        err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
        if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (err != ESP_OK) goto fail;
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32S31
    /* Sustained streaming on some 802.11ax APs can hit S31 Wi-Fi ROM RX stalls;
     * cap STA to 11b/g/n HT for consistent low-jitter audio throughput. */
    esp_err_t proto_err = esp_wifi_set_protocol(
            WIFI_IF_STA,
            WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
    if (proto_err != ESP_OK) {
        ESP_LOGW(TAG, "STA HT protocol cap skipped: %s",
                 esp_err_to_name(proto_err));
    }
#endif

    wifi_config_t stored = {0};
    err = esp_wifi_get_config(WIFI_IF_STA, &stored);
    if (err != ESP_OK) goto fail;
    err = station_reconcile_shared_wifi(&stored);
    if (err != ESP_OK) goto fail;
    bool stored_credentials = strnlen((const char *)stored.sta.ssid,
                                      sizeof(stored.sta.ssid)) > 0;
    if (stored_credentials &&
        (stored.sta.scan_method != WIFI_ALL_CHANNEL_SCAN ||
         stored.sta.sort_method != WIFI_CONNECT_AP_BY_SIGNAL)) {
        (void)wifi_apply_sta_config(&stored, !s_wifi_nvs_degraded);
    }
    board_network_state_set_credentials(stored_credentials);
    s_credentials_validated = stored_credentials &&
                              (s_remembered_count > 0u ||
                               board_store_get_provisioned());
    char stored_ssid[PROV_SSID_MAX + 1] = {0};
    const size_t stored_ssid_len = strnlen((const char *)stored.sta.ssid,
                                           sizeof(stored.sta.ssid));
    memcpy(stored_ssid, stored.sta.ssid, stored_ssid_len);
    board_network_state_set(s_credentials_validated
                                ? MOSAICO_BOARD_NETWORK_CONNECTING
                                : MOSAICO_BOARD_NETWORK_OFFLINE,
                            stored_credentials ? stored_ssid : "", NULL, 0);
    secure_zero(&stored, sizeof(stored));

    uint8_t mac[6];
    err = esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    if (err == ESP_OK) {
        snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s-%02X%02X",
                 board_prov_http_ap_prefix(), mac[4], mac[5]);
        snprintf(s_session_ssid, sizeof(s_session_ssid),
                 "MosaicoCam-%02X%02X", mac[4], mac[5]);
    } else {
        snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s-0000",
                 board_prov_http_ap_prefix());
        strlcpy(s_session_ssid, "MosaicoCam-0000",
                sizeof(s_session_ssid));
    }
    err = esp_wifi_start();
    if (err != ESP_OK) goto fail;
    /* Advertise <hostname>.local for byte-name discovery on both the setup AP
     * and, once joined, the home network. Best-effort: a failure only loses
     * name resolution, not connectivity. */
    derive_mdns_hostname();
    board_mdns_start(s_mdns_hostname, "Mosaico");
    board_network_state_set_init(BOARD_NETWORK_INIT_READY);
    board_network_power_start();
    size_t internal_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                                    MALLOC_CAP_8BIT);
    size_t psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM |
                                                 MALLOC_CAP_8BIT);
    ESP_LOGI(TAG,
             "Wi-Fi ready; credentials=%s rx=%d/%d ampdu=%s/%s "
             "internal=%u(delta=%d) psram=%u(delta=%d)",
             board_network_has_credentials() ? "yes" : "no",
             WIFI_STATIC_RX_BUFFER_NUM,
             WIFI_DYNAMIC_RX_BUFFER_NUM,
             WIFI_AMPDU_TX_STATUS, WIFI_AMPDU_RX_STATUS,
             (unsigned)internal_after,
             (int)internal_before - (int)internal_after,
             (unsigned)psram_after, (int)psram_before - (int)psram_after);
    return true;

fail:
    ESP_LOGE(TAG, "Wi-Fi initialization failed: %s", esp_err_to_name(err));
    (void)board_network_shutdown();
    board_network_state_set_credentials(false);
    board_network_state_set(MOSAICO_BOARD_NETWORK_FAILED, "", NULL, 0);
    board_network_state_set_init(BOARD_NETWORK_INIT_FAILED);
    return false;
}

void board_prov_start(void)
{
    if (!board_network_ready()) {
        board_post_prov_step(4, "network not ready");
        return;
    }
    esp_err_t err = esp_event_post(BOARD_NETWORK_EVENTS,
                                   BOARD_NETWORK_EVENT_START_PROVISIONING,
                                   NULL, 0, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Provisioning start event was not queued: %s", esp_err_to_name(err));
        board_post_prov_step(4, "network busy");
    }
}

void board_prov_stop(void)
{
    if (!board_network_ready()) return;
    esp_err_t err = esp_event_post(BOARD_NETWORK_EVENTS,
                                   BOARD_NETWORK_EVENT_STOP_PROVISIONING,
                                   NULL, 0, pdMS_TO_TICKS(10));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Provisioning stop event was not queued: %s",
                 esp_err_to_name(err));
    }
}

bool board_network_shutdown(void)
{
    atomic_store_explicit(&s_shutting_down, true, memory_order_release);
    board_session_ap_preempt_for_shutdown();
    s_session_radio_active = false;
    s_session_radio_is_portal = false;
    s_session_radio_generation = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
    s_session_restore_station = false;
    board_network_power_stop();
    atomic_store_explicit(&s_prov_watchdog_armed, false, memory_order_release);
    bool ok = true;

    /* Stop the discovery/hijack services before tearing down Wi-Fi so their
     * sockets and responder do not outlive the netifs. Both are idempotent. */
    board_prov_dns_stop();
    board_mdns_stop();

    /* Quiesce timer producers and default-loop callbacks without holding the
     * owner mutex. Holding it while unregister waits for an in-flight callback
     * creates a lock inversion with the default event-loop mutex. */
    if (s_prov_watchdog_timer != NULL) {
        esp_err_t timer_err = esp_timer_stop(s_prov_watchdog_timer);
        if (timer_err != ESP_OK && timer_err != ESP_ERR_INVALID_STATE) {
            ok = false;
        }
        timer_err = esp_timer_delete(s_prov_watchdog_timer);
        if (timer_err != ESP_OK) ok = false;
        s_prov_watchdog_timer = NULL;
    }

    if (s_ip_event_registered) {
        ok = esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID,
                                                   s_ip_event_instance) == ESP_OK && ok;
        s_ip_event_registered = false;
    }
    if (s_wifi_event_registered) {
        ok = esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                   s_wifi_event_instance) == ESP_OK && ok;
        s_wifi_event_registered = false;
    }
    if (s_board_event_registered) {
        ok = esp_event_handler_instance_unregister(BOARD_NETWORK_EVENTS,
                                                   ESP_EVENT_ANY_ID,
                                                   s_board_event_instance) == ESP_OK && ok;
        s_board_event_registered = false;
    }

    bool locked = s_event_lock == NULL ||
                  xSemaphoreTake(s_event_lock, portMAX_DELAY) == pdTRUE;
    if (!locked) return false;
    board_prov_scan_stop();
    board_prov_dns_stop();
    board_session_ap_preempt_for_shutdown();
    s_session_radio_active = false;
    s_session_radio_is_portal = false;
    s_session_radio_generation = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
    s_session_restore_station = false;

    provision_cleanup_result_t cleanup_result = {0};
    bool have_cleanup_result = false;

    /* A normal cancel/success cleanup may already be blocked in httpd_stop().
     * Join and reap it without the owner mutex so the wait is finite and no
     * callback is prevented from finishing. */
    if (atomic_load_explicit(&s_cleanup_active, memory_order_acquire)) {
        if (s_event_lock != NULL) xSemaphoreGive(s_event_lock);
        have_cleanup_result = take_provision_cleanup_result(
                &cleanup_result,
                pdMS_TO_TICKS(PROV_CLEANUP_SHUTDOWN_WAIT_MS));
        if (!have_cleanup_result) {
            ESP_LOGE(TAG, "Timed out waiting for provisioning cleanup during shutdown");
            return false;
        }
        locked = s_event_lock == NULL ||
                 xSemaphoreTake(s_event_lock, portMAX_DELAY) == pdTRUE;
        if (!locked) return false;
    }

    if (!have_cleanup_result) {
        have_cleanup_result = take_provision_cleanup_result(&cleanup_result, 0);
    }
    if (have_cleanup_result &&
        cleanup_result.http_result != ESP_OK) {
        s_httpd = cleanup_result.server;
        ESP_LOGW(TAG, "Retrying HTTP portal stop during shutdown: %s",
                 esp_err_to_name(cleanup_result.http_result));
    }

    /* Even shutdown uses the PSRAM-stack worker so a slow HTTP client cannot
     * block while the owner lock is held. */
    if (s_httpd != NULL) {
        if (!start_provision_cleanup(PROV_CLEANUP_SHUTDOWN)) {
            ESP_LOGE(TAG, "Could not start HTTP portal shutdown worker");
            if (s_event_lock != NULL) xSemaphoreGive(s_event_lock);
            return false;
        }
        if (s_event_lock != NULL) xSemaphoreGive(s_event_lock);
        bool have_result = take_provision_cleanup_result(
                &cleanup_result,
                pdMS_TO_TICKS(PROV_CLEANUP_SHUTDOWN_WAIT_MS));
        if (!have_result) {
            ESP_LOGE(TAG, "Timed out stopping HTTP portal during shutdown");
            return false;
        }
        locked = s_event_lock == NULL ||
                 xSemaphoreTake(s_event_lock, portMAX_DELAY) == pdTRUE;
        if (!locked) return false;
        if (cleanup_result.http_result != ESP_OK) {
            s_httpd = cleanup_result.server;
            ESP_LOGE(TAG, "HTTP portal did not stop cleanly during shutdown");
            if (s_event_lock != NULL) xSemaphoreGive(s_event_lock);
            return false;
        }
    }

    board_network_state_set(MOSAICO_BOARD_NETWORK_OFFLINE, "", NULL, 0);
    bool wifi_released = !s_wifi_owned;
    if (s_wifi_owned) {
        esp_err_t err = esp_wifi_stop();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT) {
            ESP_LOGE(TAG, "Wi-Fi stop failed: %s", esp_err_to_name(err));
            ok = false;
        }
        err = esp_wifi_deinit();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT) {
            ESP_LOGE(TAG, "Wi-Fi deinit failed: %s", esp_err_to_name(err));
            ok = false;
        } else {
            s_wifi_owned = false;
            wifi_released = true;
        }
    }
    if (wifi_released) {
        if (s_sta_netif_owned && s_sta_netif != NULL) {
            esp_netif_destroy_default_wifi(s_sta_netif);
        }
        s_sta_netif = NULL;
        s_sta_netif_owned = false;
        if (s_ap_netif_owned && s_ap_netif != NULL) {
            esp_netif_destroy_default_wifi(s_ap_netif);
        }
        s_ap_netif = NULL;
        s_ap_netif_owned = false;
    }
    s_ap_ready = false;
    s_ap_client_connected = false;
    s_credentials_validated = false;
    s_wifi_nvs_degraded = false;
    s_prov_use_ram = false;
    s_station_change_ram = false;
    atomic_store_explicit(&s_wifi_change_seq, 0u, memory_order_release);
    atomic_store_explicit(&s_wifi_change_status, MOSAICO_BOARD_WIFI_CHANGE_NONE,
                          memory_order_release);
    portENTER_CRITICAL(&s_remembered_lock);
    secure_zero(s_remembered, sizeof(s_remembered));
    s_remembered_count = 0;
    portEXIT_CRITICAL(&s_remembered_lock);
    s_fallback_switched = false;
    s_deferred_cancel = false;
    s_captive_configured = false;
    s_ap_ip_be = 0;
    s_services_announced = false;
    s_prov_action_due_us = 0;
    s_connect_attempts = 0;
    board_prov_scan_clear_stop_pending();
    s_prescan_state = PROV_PRESCAN_IDLE;
    s_restart_after_cleanup = false;
    atomic_store_explicit(&s_submit_pending, false, memory_order_release);
    atomic_store_explicit(&s_accepting_credentials, false,
                          memory_order_release);
    atomic_store_explicit(&s_cleanup_active, false, memory_order_release);
    atomic_store_explicit(&s_cleanup_result_ready, false,
                          memory_order_release);
    atomic_store_explicit(&s_success_observed, false, memory_order_release);
    atomic_store_explicit(&s_finish_stop_pending, false,
                          memory_order_release);
    station_reconnect_reset();
    atomic_store_explicit(&s_station_reconnect_tick_queued, false,
                          memory_order_release);
    atomic_store_explicit(&s_reassociate_pending, false, memory_order_release);
    atomic_store_explicit(&s_user_scan_queued, false, memory_order_release);
    user_scan_clear();
    provision_watchdog_disarm();
    pending_credentials_clear();
    board_station_change_init(&s_station_change, &s_station_ops);
    atomic_store_explicit(&s_sta_change_active, false, memory_order_release);
    board_prov_scan_release();
    board_prov_http_reset();
    s_prov_phase = PROV_PHASE_IDLE;
    board_network_state_set_init(wifi_released ? BOARD_NETWORK_INIT_NONE
                                               : BOARD_NETWORK_INIT_FAILED);
    if (s_event_lock != NULL) {
        xSemaphoreGive(s_event_lock);
    }
    return ok;
}
