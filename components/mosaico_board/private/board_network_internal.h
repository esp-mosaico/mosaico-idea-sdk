/**
 * What the Wi-Fi owner and the provisioning pieces share (not for products).
 *
 * board_network.c owns the Wi-Fi driver, both default netifs, the default
 * event loop's network handlers and every provisioning phase. Around it:
 *
 *   board_prov_http.c   the setup portal: the product's portal configuration,
 *                       the HTTP server, its routes and the product API
 *   board_prov_codec.c  the portal's pure form/JSON/UTF-8 codec
 *                       (board_prov_codec.h)
 *   board_prov_scan.c   the scan cache the portal lists and the radio scans
 *                       that fill it
 *   board_session_ap.c  the session-AP product API and the snapshot it reads
 *
 * Each piece keeps its state file-static. What one reads or changes of
 * another's goes through the functions below. HTTP handlers run on the
 * httpd task: they never touch Wi-Fi, and hand work to the owner by posting
 * BOARD_NETWORK_EVENTS.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_wifi_types.h"

#include "board_prov_codec.h"
#include "mosaico_board_product.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Events the owner handles on the default event loop. */
ESP_EVENT_DECLARE_BASE(BOARD_NETWORK_EVENTS);

typedef enum {
    BOARD_NETWORK_EVENT_START_PROVISIONING,
    BOARD_NETWORK_EVENT_STOP_PROVISIONING,
    BOARD_NETWORK_EVENT_APPLY_CREDENTIALS,
    BOARD_NETWORK_EVENT_SCAN_REQUEST,
    BOARD_NETWORK_EVENT_POWER_POLICY_CHANGED,
    BOARD_NETWORK_EVENT_PROVISION_WATCHDOG,
    BOARD_NETWORK_EVENT_CLEANUP_DONE,
    BOARD_NETWORK_EVENT_SESSION_AP_OPEN,
    BOARD_NETWORK_EVENT_SESSION_AP_CLOSE,
    /* Outside provisioning: try new station credentials, keeping the previous
     * ones in Wi-Fi flash until the station has an address (payload: a
     * provision_request_t). */
    BOARD_NETWORK_EVENT_STATION_CHANGE,
    BOARD_NETWORK_EVENT_STATION_CHANGE_TICK,
    BOARD_NETWORK_EVENT_REASSOCIATE,
    BOARD_NETWORK_EVENT_STATION_RECONNECT_TICK,
    BOARD_NETWORK_EVENT_USER_SCAN_REQUEST,
    BOARD_NETWORK_EVENT_USER_SCAN_TICK,
    BOARD_NETWORK_EVENT_FORGET,
    BOARD_NETWORK_EVENT_PROMOTE_SSID,
} board_network_event_id_t;

/* Payload for BOARD_NETWORK_EVENT_FORGET (empty = active SSID) and PROMOTE_SSID. */
typedef struct {
    char ssid[PROV_SSID_MAX + 1];
} board_wifi_ssid_req_t;

/* The APPLY_CREDENTIALS and STATION_CHANGE payload: validated credentials. */
typedef struct {
    uint8_t ssid_len;
    uint8_t password_len;
    uint8_t ssid[PROV_SSID_MAX];
    uint8_t password[PROV_PASSWORD_MAX];
} provision_request_t;

/* What the portal reports of the provisioning run. */
typedef enum {
    PORTAL_STATE_WAITING,
    PORTAL_STATE_CONNECTING,
    PORTAL_STATE_SUCCESS,
    PORTAL_STATE_FAILED,
} portal_state_t;

typedef struct {
    portal_state_t state;
    uint32_t generation;
    char detail[48];
} portal_status_t;

/* The networks a scan found, as the portal lists them. */
#define PROV_SCAN_LIMIT 16

typedef struct {
    uint8_t ssid_len;
    uint8_t ssid[PROV_SSID_MAX];
    int8_t rssi;
    uint8_t authmode;
} provision_ap_t;

typedef struct {
    provision_ap_t aps[PROV_SCAN_LIMIT];
    uint8_t count;
    bool scanning;
    uint32_t generation;
    int64_t last_scan_us;
} provision_scan_cache_t;

/* The SESSION_AP_OPEN and SESSION_AP_CLOSE payload. */
typedef struct {
    mosaico_board_network_session_ap_t session;
} session_ap_request_t;

/* The setup SoftAP's SSID ("<prefix>-XXXX"), NUL included. */
#define PROV_AP_SSID_BYTES 16

static inline void secure_zero(void *memory, size_t size)
{
    volatile uint8_t *cursor = (volatile uint8_t *)memory;
    while (size-- > 0) {
        *cursor++ = 0;
    }
}

/* ── The Wi-Fi owner (board_network.c), for the portal ──────────────────
 * The setup netif and its addresses, fixed while the portal runs. */
esp_netif_t *board_network_ap_netif(void);
const char *board_network_ap_ssid(void);        /* PROV_AP_SSID_BYTES */
const char *board_network_captive_uri(void);    /* "http://<AP address>/" */
/* The mDNS hostname ("mosaico-a1b2", without ".local"), fixed by init. */
const char *board_network_mdns_hostname(void);

/* The status the portal reports; the owner sets it on every phase change. */
portal_status_t board_network_portal_status_snapshot(void);
void board_network_portal_status_set(portal_state_t state, const char *detail);

/* Credential admission. The owner accepts credentials while it waits for
 * them and closes admission before it acts on a submission or cancels. An
 * HTTP task claims a submission before answering it (the exchange returns
 * whether one was already pending) and clears its claim only when the
 * submission never reaches the owner. */
bool board_network_accepting_credentials(void);
bool board_network_submit_pending_exchange(void);
void board_network_submit_pending_clear(void);
/* A browser has seen the success state: the owner may close the portal
 * after its short hold instead of the long one. */
void board_network_success_observed_set(void);
/* The portal asked to close setup; the owner's watchdog reposts the stop
 * until the event loop has taken it. */
void board_network_finish_stop_pending_set(void);

/* ── The published network state (board_network_state.c) ───────────────
 * Written only by the Wi-Fi owner; read from any task (board_network_ready(),
 * board_network_has_credentials(), board_network_is_online() and
 * mosaico_board_network_snapshot()). claim_init moves NONE to IN_PROGRESS and
 * returns the state it found; set tells the voice owner about an online
 * change and posts MOSAICO_PRODUCT_EVENT_NETWORK when anything changed. */
typedef enum {
    BOARD_NETWORK_INIT_NONE,
    BOARD_NETWORK_INIT_IN_PROGRESS,
    BOARD_NETWORK_INIT_READY,
    BOARD_NETWORK_INIT_FAILED,
} board_network_init_t;
board_network_init_t board_network_state_claim_init(void);
void board_network_state_set_init(board_network_init_t state);
void board_network_state_set_credentials(bool present);
void board_network_state_set(mosaico_board_network_state_t state,
                             const char *ssid, const char *ipv4, int8_t rssi);
/* board_network_init() has completed (any task). */
bool board_network_ready(void);

/* ── The Wi-Fi owner (board_network.c), for the session-AP API ──────────
 * From any task: board_network_shutdown() has begun; the session SSID
 * ("MosaicoCam-XXXX"), fixed by init. */
bool board_network_shutting_down(void);
const char *board_network_session_ssid(void);

/* ── The power policy (board_network_power.c), for the Wi-Fi owner ──────
 * apply: set the policy the realtime requests call for (event loop; a
 * failure is retried from the watchdog). event: POWER_POLICY_CHANGED.
 * retry_tick: the watchdog's retry. start/stop: open and close the leases
 * with the owner; reset: forget a pending retry (init). */
esp_err_t board_network_power_apply(void);
void board_network_power_event(void);
void board_network_power_retry_tick(void);
void board_network_power_start(void);
void board_network_power_stop(void);
void board_network_power_reset(void);

/* ── The setup portal (board_prov_http.c) ───────────────────────────────
 * The product's portal configuration, validated; false leaves the previous
 * one. board_prov_http_reset() restores the defaults (shutdown). */
bool board_prov_http_configure(const mosaico_board_portal_config_t *portal);
void board_prov_http_reset(void);
/* The configured SoftAP SSID prefix ("Mosaico" by default). */
const char *board_prov_http_ap_prefix(void);
/* Start the portal's HTTP server into *server, the handle the owner keeps
 * and stops from its cleanup task. True at once while one is running. */
bool board_prov_http_start(httpd_handle_t *server);
/* The product page on the joined network (portal station_home), or NULL when
 * the product routes answer only during setup. Fixed between configure and
 * reset, which happen with the owner stopped. */
const char *board_prov_http_station_home(void);

/* ── The scan cache (board_prov_scan.c) ─────────────────────────────────
 * The Wi-Fi owner calls these from its event handlers, init and shutdown;
 * the portal's HTTP task only takes snapshots. board_prov_scan_init() creates
 * the cache lock once, before any other call. */
void board_prov_scan_init(void);
/* The last scan's networks, copied whole (any task). */
provision_scan_cache_t board_prov_scan_snapshot(void);
uint32_t board_prov_scan_generation(void);
bool board_prov_scan_has_entries(void);
/* Free the cache; a scan in flight is forgotten, a pending stop is not. */
void board_prov_scan_release(void);
bool board_prov_scan_in_progress(void);
/* A successful stop still owes one SCAN_DONE, which must be consumed before
 * the next scan starts. Cleared when the driver can no longer deliver it. */
bool board_prov_scan_stop_pending(void);
void board_prov_scan_clear_stop_pending(void);
/* A refresh for the portal list: only with a STA control block, never over a
 * scan in flight. */
void board_prov_scan_request(void);
/* A station scan while no SoftAP is up (the pre-scan): ESP_ERR_NO_MEM without
 * a cache, ESP_ERR_INVALID_STATE while a scan or its stop is pending, else
 * what esp_wifi_scan_start() returns. */
esp_err_t board_prov_scan_start_station(void);
/* The pre-scan of an unprovisioned station, as soon as it has started. */
void board_prov_scan_prescan(void);
/* Stop a scan in flight, if any (see board_prov_scan_stop_pending()). */
void board_prov_scan_stop(void);

/* What a SCAN_DONE event meant, for the owner's provisioning phase. */
typedef enum {
    BOARD_PROV_SCAN_IGNORED,       /* nobody was waiting for this scan */
    BOARD_PROV_SCAN_STOP_DRAINED,  /* the event a successful stop owed */
    BOARD_PROV_SCAN_FINISHED,      /* a requested scan ended; the cache has its
                                    * result, or an empty list on failure */
} board_prov_scan_done_t;

board_prov_scan_done_t board_prov_scan_done(const wifi_event_sta_scan_done_t *event);

/* ── The session AP's snapshot (board_session_ap.c) ─────────────────────
 * The owner's event loop drives it while it switches the radio; each call
 * takes the snapshot's lock. A call naming a session changes it only while
 * it is still the current one. */
bool board_session_ap_is_current(mosaico_board_network_session_ap_t session);
/* Check whether `session` is still current at the start of stop_session_ap().
 * When false during a superseding OPEN, records that the old session's CLOSE
 * event was consumed so a failed open() rollback can re-post it. */
bool board_session_ap_begin_stop(mosaico_board_network_session_ap_t session);
/* An opening, ready or closing session holds the radio. */
bool board_session_ap_owns_radio(void);

/* True only for the current configuration AP, including its close transition. */
bool board_session_ap_is_portal(void);
/* The whole snapshot, copied under the lock. */
void board_session_ap_copy(mosaico_board_network_session_ap_snapshot_t *out);
/* Any state but READY also zeroes the client count; clear_passphrase
 * scrubs the passphrase. */
void board_session_ap_set_state(
        mosaico_board_network_session_ap_t session,
        mosaico_board_network_session_ap_state_t state,
        mosaico_board_network_session_ap_error_t error,
        bool clear_passphrase);
/* OPENING becomes READY when the SoftAP has started. */
void board_session_ap_set_ready(void);
/* Counted only while READY, capped at the session's client limit. */
void board_session_ap_set_client_count(uint8_t client_count);
/* A CLOSED, empty snapshot (board_network_init()). */
void board_session_ap_reset(void);
/* A session holding the radio becomes PREEMPTED with a SHUTDOWN error and
 * its passphrase scrubbed (board_network_shutdown(), which has already
 * refused new sessions). */
void board_session_ap_preempt_for_shutdown(void);

#ifdef __cplusplus
}
#endif
