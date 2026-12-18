/* Owns: the network state the Wi-Fi owner publishes (init progress, stored
 * credentials, the station's state, SSID, address and RSSI) and the snapshot
 * every other task reads. Only the owner (board_network.c) writes it; a
 * change reaches the voice owner and the products as it happens.
 * Tested by: network_owner (sim/test_network_owner.c), board_source_contracts. */
#include "board_internal.h"
#include "board_network_internal.h"

#include <string.h>

#include "freertos/FreeRTOS.h"

static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static board_network_init_t s_init_state;
static bool s_has_credentials;
static bool s_online;
static mosaico_board_network_state_t s_network_state = MOSAICO_BOARD_NETWORK_OFFLINE;
static char s_network_ssid[PROV_SSID_MAX + 1];
static char s_network_ipv4[16];
static int8_t s_network_rssi;

board_network_init_t board_network_state_claim_init(void)
{
    portENTER_CRITICAL(&s_state_lock);
    const board_network_init_t previous = s_init_state;
    if (previous == BOARD_NETWORK_INIT_NONE) s_init_state = BOARD_NETWORK_INIT_IN_PROGRESS;
    portEXIT_CRITICAL(&s_state_lock);
    return previous;
}

void board_network_state_set_init(board_network_init_t state)
{
    portENTER_CRITICAL(&s_state_lock);
    s_init_state = state;
    portEXIT_CRITICAL(&s_state_lock);
}

bool board_network_ready(void)
{
    bool ready;
    portENTER_CRITICAL(&s_state_lock);
    ready = s_init_state == BOARD_NETWORK_INIT_READY;
    portEXIT_CRITICAL(&s_state_lock);
    return ready;
}

void board_network_state_set_credentials(bool present)
{
    portENTER_CRITICAL(&s_state_lock);
    s_has_credentials = present;
    portEXIT_CRITICAL(&s_state_lock);
}

static void post_network_product_event(void)
{
    mosaico_board_network_snapshot_t snapshot;
    if (!mosaico_board_network_snapshot(&snapshot)) return;

    mosaico_product_event_t event;
    mosaico_product_event_init(
            &event, MOSAICO_PRODUCT_EVENT_NETWORK, board_ui_clock_ms());
    if (mosaico_product_event_set_payload(&event, &snapshot,
                                        sizeof(snapshot))) {
        (void)mosaico_board_post_product_event(&event);
    }
}

void board_network_state_set(mosaico_board_network_state_t state,
                             const char *ssid, const char *ipv4, int8_t rssi)
{
    bool changed = false;
    bool online_changed;
    const bool online = state == MOSAICO_BOARD_NETWORK_ONLINE;

    portENTER_CRITICAL(&s_state_lock);
    online_changed = s_online != online;
    if (s_network_state != state) {
        s_network_state = state;
        changed = true;
    }
    if (ssid != NULL && strncmp(s_network_ssid, ssid,
                                sizeof(s_network_ssid)) != 0) {
        strlcpy(s_network_ssid, ssid, sizeof(s_network_ssid));
        changed = true;
    }
    if (online) {
        const char *address = ipv4 ? ipv4 : "";
        if (strncmp(s_network_ipv4, address,
                    sizeof(s_network_ipv4)) != 0) {
            strlcpy(s_network_ipv4, address, sizeof(s_network_ipv4));
            changed = true;
        }
        if (s_network_rssi != rssi) {
            s_network_rssi = rssi;
            changed = true;
        }
    } else {
        if (s_network_ipv4[0] != '\0') {
            s_network_ipv4[0] = '\0';
            changed = true;
        }
        if (s_network_rssi != 0) {
            s_network_rssi = 0;
            changed = true;
        }
    }
    s_online = online;
    portEXIT_CRITICAL(&s_state_lock);

    if (online_changed) board_voice_network_changed(online);
    if (changed || online_changed) post_network_product_event();
}

bool board_network_has_credentials(void)
{
    bool present;
    portENTER_CRITICAL(&s_state_lock);
    present = s_has_credentials;
    portEXIT_CRITICAL(&s_state_lock);
    return present;
}

bool board_network_is_online(void)
{
    bool online;
    portENTER_CRITICAL(&s_state_lock);
    online = s_online;
    portEXIT_CRITICAL(&s_state_lock);
    return online;
}

bool mosaico_board_network_snapshot(mosaico_board_network_snapshot_t *out)
{
    if (out == NULL) return false;
    memset(out, 0, sizeof(*out));
    portENTER_CRITICAL(&s_state_lock);
    out->state = s_network_state;
    memcpy(out->ssid, s_network_ssid, sizeof(out->ssid));
    memcpy(out->ipv4, s_network_ipv4, sizeof(out->ipv4));
    out->rssi = s_network_rssi;
    portEXIT_CRITICAL(&s_state_lock);

    mosaico_board_clock_snapshot_t clock;
    if (mosaico_board_clock_snapshot(&clock)) {
        out->time_synchronized = clock.synchronized;
    }
    return true;
}
