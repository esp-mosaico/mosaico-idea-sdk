/* Owns: the session access point's product API and its snapshot.
 * Tested by: network_owner (sim/test_network_owner.c), the firmware builds
 * and a session on hardware; board_product_sim_services tests the API's
 * host twin (sim/mosaico_board_product_sim.c). */
/**
 * board_session_ap.c -- the session access point products open and close.
 *
 * The product API (mosaico_board_network_session_ap_open(), _snapshot() and
 * _close()) and the snapshot it reads: the session's handle, state, error,
 * SSID, passphrase and client count, behind one spinlock. Product tasks call
 * the API; the network owner's event loop switches the radio and drives the
 * snapshot through the functions below. The radio switch itself
 * (start_session_ap(), stop_session_ap() and the station restore) stays in
 * board_network.c, which arbitrates the one radio between the station, the
 * setup portal and a session.
 */
#include "board_internal.h"
#include "board_network_internal.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_random.h"

#define SESSION_AP_PASSWORD_ALPHABET \
    "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789"
#define SESSION_AP_PASSWORD_ALPHABET_SIZE 57u
#define SESSION_AP_EVENT_WAIT_TICKS pdMS_TO_TICKS(10)

static portMUX_TYPE s_session_lock = portMUX_INITIALIZER_UNLOCKED;
static mosaico_board_network_session_ap_snapshot_t s_session_snapshot;
static uint32_t s_next_session_generation;
static bool s_portal_session;
static bool s_superseded_close_consumed;

static bool session_ap_state_owns_radio(
        mosaico_board_network_session_ap_state_t state)
{
    return state == MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING ||
           state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY ||
           state == MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING;
}

static bool session_ap_state_blocks_open(
        mosaico_board_network_session_ap_state_t state)
{
    return state == MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING ||
           state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY;
}

bool board_session_ap_is_current(mosaico_board_network_session_ap_t session)
{
    bool current;
    portENTER_CRITICAL(&s_session_lock);
    current = session != MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID &&
              s_session_snapshot.generation == session;
    portEXIT_CRITICAL(&s_session_lock);
    return current;
}

bool board_session_ap_begin_stop(mosaico_board_network_session_ap_t session)
{
    bool current;
    portENTER_CRITICAL(&s_session_lock);
    current = session != MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID &&
              s_session_snapshot.generation == session;
    if (!current && session != MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID &&
        s_session_snapshot.state == MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING) {
        s_superseded_close_consumed = true;
    }
    portEXIT_CRITICAL(&s_session_lock);
    return current;
}

bool board_session_ap_owns_radio(void)
{
    bool active;
    portENTER_CRITICAL(&s_session_lock);
    active = session_ap_state_owns_radio(s_session_snapshot.state);
    portEXIT_CRITICAL(&s_session_lock);
    return active;
}

bool board_session_ap_is_portal(void)
{
    portENTER_CRITICAL(&s_session_lock);
    const bool portal = s_portal_session &&
        session_ap_state_owns_radio(s_session_snapshot.state);
    portEXIT_CRITICAL(&s_session_lock);
    return portal;
}

void board_session_ap_set_state(
        mosaico_board_network_session_ap_t session,
        mosaico_board_network_session_ap_state_t state,
        mosaico_board_network_session_ap_error_t error,
        bool clear_passphrase)
{
    portENTER_CRITICAL(&s_session_lock);
    if (s_session_snapshot.generation == session) {
        s_session_snapshot.state = state;
        s_session_snapshot.error = error;
        if (state != MOSAICO_BOARD_NETWORK_SESSION_AP_READY) {
            s_session_snapshot.client_count = 0;
        }
        if (clear_passphrase) {
            secure_zero(s_session_snapshot.passphrase,
                        sizeof(s_session_snapshot.passphrase));
        }
    }
    portEXIT_CRITICAL(&s_session_lock);
}

void board_session_ap_set_ready(void)
{
    portENTER_CRITICAL(&s_session_lock);
    if (s_session_snapshot.state ==
        MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING) {
        s_session_snapshot.state = MOSAICO_BOARD_NETWORK_SESSION_AP_READY;
        s_session_snapshot.error = MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_NONE;
    }
    portEXIT_CRITICAL(&s_session_lock);
}

void board_session_ap_set_client_count(uint8_t client_count)
{
    portENTER_CRITICAL(&s_session_lock);
    if (s_session_snapshot.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY) {
        s_session_snapshot.client_count =
            client_count > MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS
                ? MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS
                : client_count;
    }
    portEXIT_CRITICAL(&s_session_lock);
}

static uint32_t next_session_generation(void)
{
    s_next_session_generation++;
    if (s_next_session_generation == 0) s_next_session_generation++;
    return s_next_session_generation;
}

static void generate_session_passphrase(char *out, size_t capacity)
{
    uint8_t random_bytes[MOSAICO_BOARD_NETWORK_SESSION_AP_PASSPHRASE_BYTES];
    esp_fill_random(random_bytes, sizeof(random_bytes));
    const char alphabet[] = SESSION_AP_PASSWORD_ALPHABET;
    for (size_t index = 0;
         index < MOSAICO_BOARD_NETWORK_SESSION_AP_PASSPHRASE_BYTES;
         index++) {
        out[index] = alphabet[random_bytes[index] %
                              SESSION_AP_PASSWORD_ALPHABET_SIZE];
    }
    out[MOSAICO_BOARD_NETWORK_SESSION_AP_PASSPHRASE_BYTES] = '\0';
    secure_zero(random_bytes, sizeof(random_bytes));
    (void)capacity;
}

static esp_err_t session_ap_open(
        mosaico_board_network_session_ap_t *out_session, bool portal)
{
    if (out_session == NULL) return ESP_ERR_INVALID_ARG;
    *out_session = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
    if (!board_network_ready() || board_network_shutting_down()) {
        return ESP_ERR_INVALID_STATE;
    }

    session_ap_request_t request = {0};
    mosaico_board_network_session_ap_snapshot_t saved_snapshot = {0};
    bool saved_portal = false;
    bool superseding_closing = false;
    char passphrase[MOSAICO_BOARD_NETWORK_SESSION_AP_PASSPHRASE_BYTES + 1u];
    generate_session_passphrase(passphrase, sizeof(passphrase));
    /* Randomize private session AP SSID suffix so phones never reuse cached
     * credentials or stale captive-network decisions across passphrase rotations. */
    const unsigned suffix = portal ? 0u : (esp_random() & 0xffffu);
    portENTER_CRITICAL(&s_session_lock);
    /* Re-check shutdown inside the lock: a shutdown that started after the
     * entry check has already run its preemption pass, so an OPENING snapshot
     * stamped now would never reach a terminal state or be zeroed. Allow
     * superseding a CLOSING session seamlessly on the same FIFO event queue. */
    if (board_network_shutting_down() ||
        session_ap_state_blocks_open(s_session_snapshot.state)) {
        portEXIT_CRITICAL(&s_session_lock);
        secure_zero(passphrase, sizeof(passphrase));
        return ESP_ERR_INVALID_STATE;
    }
    superseding_closing =
        s_session_snapshot.state == MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING;
    if (superseding_closing) {
        saved_snapshot = s_session_snapshot;
        saved_portal = s_portal_session;
    }
    s_superseded_close_consumed = false;
    memset(&s_session_snapshot, 0, sizeof(s_session_snapshot));
    s_portal_session = portal;
    request.session = next_session_generation();
    s_session_snapshot.state = MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING;
    s_session_snapshot.error = MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_NONE;
    s_session_snapshot.generation = request.session;
    s_session_snapshot.channel = MOSAICO_BOARD_NETWORK_SESSION_AP_CHANNEL;
    s_session_snapshot.max_clients = MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS;
    if (portal) {
        snprintf(s_session_snapshot.ssid, sizeof(s_session_snapshot.ssid),
                 "%.25s-Setup", board_network_ap_ssid());
    } else {
        snprintf(s_session_snapshot.ssid, sizeof(s_session_snapshot.ssid),
                 "%.26s-%04X", board_network_session_ssid(), suffix);
    }
    strlcpy(s_session_snapshot.ipv4, "192.168.4.1",
            sizeof(s_session_snapshot.ipv4));
    memcpy(s_session_snapshot.passphrase, passphrase, sizeof(passphrase));
    portEXIT_CRITICAL(&s_session_lock);
    secure_zero(passphrase, sizeof(passphrase));

    esp_err_t err = esp_event_post(
        BOARD_NETWORK_EVENTS, BOARD_NETWORK_EVENT_SESSION_AP_OPEN,
        &request, sizeof(request), SESSION_AP_EVENT_WAIT_TICKS);
    if (err != ESP_OK) {
        if (superseding_closing) {
            bool repost_close = false;
            portENTER_CRITICAL(&s_session_lock);
            if (s_session_snapshot.generation == request.session &&
                s_session_snapshot.state ==
                    MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING) {
                s_session_snapshot = saved_snapshot;
                s_portal_session = saved_portal;
                repost_close = s_superseded_close_consumed;
                s_superseded_close_consumed = false;
            }
            portEXIT_CRITICAL(&s_session_lock);
            if (repost_close) {
                session_ap_request_t close_request = {
                    .session = saved_snapshot.generation,
                };
                (void)esp_event_post(
                    BOARD_NETWORK_EVENTS,
                    BOARD_NETWORK_EVENT_SESSION_AP_CLOSE,
                    &close_request, sizeof(close_request),
                    SESSION_AP_EVENT_WAIT_TICKS);
            }
        } else {
            board_session_ap_set_state(request.session,
                                 MOSAICO_BOARD_NETWORK_SESSION_AP_FAILED,
                                 MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_BUSY,
                                 true);
        }
        secure_zero(&saved_snapshot, sizeof(saved_snapshot));
        return err;
    }
    secure_zero(&saved_snapshot, sizeof(saved_snapshot));
    *out_session = request.session;
    return ESP_OK;
}

esp_err_t mosaico_board_network_session_ap_open(
        mosaico_board_network_session_ap_t *out_session)
{
    return session_ap_open(out_session, false);
}

esp_err_t mosaico_board_network_portal_ap_open(
        mosaico_board_network_session_ap_t *out_session)
{
    return session_ap_open(out_session, true);
}

esp_err_t mosaico_board_network_session_ap_snapshot(
        mosaico_board_network_session_ap_t session,
        mosaico_board_network_session_ap_snapshot_t *out)
{
    if (session == MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_session_lock);
    const bool current = s_session_snapshot.generation == session;
    if (current) *out = s_session_snapshot;
    portEXIT_CRITICAL(&s_session_lock);
    return current ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t mosaico_board_network_session_ap_close(
        mosaico_board_network_session_ap_t session)
{
    if (session == MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!board_network_ready() || board_network_shutting_down()) {
        return ESP_ERR_INVALID_STATE;
    }

    session_ap_request_t request = { .session = session };
    mosaico_board_network_session_ap_state_t previous;
    portENTER_CRITICAL(&s_session_lock);
    if (s_session_snapshot.generation != session) {
        portEXIT_CRITICAL(&s_session_lock);
        return ESP_ERR_NOT_FOUND;
    }
    previous = s_session_snapshot.state;
    if (previous == MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSED ||
        previous == MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING) {
        portEXIT_CRITICAL(&s_session_lock);
        return ESP_OK;
    }
    if (previous == MOSAICO_BOARD_NETWORK_SESSION_AP_PREEMPTED) {
        s_session_snapshot.state = MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSED;
        s_session_snapshot.error = MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_NONE;
        secure_zero(s_session_snapshot.passphrase,
                    sizeof(s_session_snapshot.passphrase));
        portEXIT_CRITICAL(&s_session_lock);
        return ESP_OK;
    }
    s_session_snapshot.state = MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING;
    s_session_snapshot.client_count = 0;
    portEXIT_CRITICAL(&s_session_lock);

    esp_err_t err = esp_event_post(
        BOARD_NETWORK_EVENTS, BOARD_NETWORK_EVENT_SESSION_AP_CLOSE,
        &request, sizeof(request), SESSION_AP_EVENT_WAIT_TICKS);
    if (err != ESP_OK) {
        portENTER_CRITICAL(&s_session_lock);
        if (s_session_snapshot.generation == session &&
            s_session_snapshot.state ==
                MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING) {
            s_session_snapshot.state = previous;
        }
        portEXIT_CRITICAL(&s_session_lock);
    }
    return err;
}

void board_session_ap_copy(mosaico_board_network_session_ap_snapshot_t *out)
{
    portENTER_CRITICAL(&s_session_lock);
    *out = s_session_snapshot;
    portEXIT_CRITICAL(&s_session_lock);
}

void board_session_ap_reset(void)
{
    portENTER_CRITICAL(&s_session_lock);
    memset(&s_session_snapshot, 0, sizeof(s_session_snapshot));
    s_session_snapshot.state = MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSED;
    s_portal_session = false;
    s_superseded_close_consumed = false;
    portEXIT_CRITICAL(&s_session_lock);
}

void board_session_ap_preempt_for_shutdown(void)
{
    portENTER_CRITICAL(&s_session_lock);
    s_superseded_close_consumed = false;
    if (session_ap_state_owns_radio(s_session_snapshot.state)) {
        s_session_snapshot.state = MOSAICO_BOARD_NETWORK_SESSION_AP_PREEMPTED;
        s_session_snapshot.error =
            MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_SHUTDOWN;
        s_session_snapshot.client_count = 0;
        secure_zero(s_session_snapshot.passphrase,
                    sizeof(s_session_snapshot.passphrase));
    }
    portEXIT_CRITICAL(&s_session_lock);
}
