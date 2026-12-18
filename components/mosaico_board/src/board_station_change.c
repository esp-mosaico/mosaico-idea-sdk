/* Owns: the station credential change's phases, deadlines and the
 * credentials it holds (board_station_change.h). No ESP-IDF call: the Wi-Fi
 * owner supplies the radio through board_station_ops_t.
 * Tested by: station_change (sim/test_station_change.c). */
#include "board_station_change.h"

#include <string.h>

static void secure_clear(void *memory, size_t size)
{
    volatile uint8_t *cursor = (volatile uint8_t *)memory;
    while (size-- > 0) *cursor++ = 0;
}

void board_station_change_forget(board_station_change_t *change)
{
    const board_station_ops_t *ops = change->ops;
    secure_clear(change, sizeof(*change));
    change->ops = ops;
    change->phase = BOARD_STATION_CHANGE_IDLE;
}

void board_station_change_init(board_station_change_t *change,
                               const board_station_ops_t *ops)
{
    change->ops = ops;
    board_station_change_forget(change);
}

bool board_station_change_active(const board_station_change_t *change)
{
    return change->phase != BOARD_STATION_CHANGE_IDLE;
}

static void end(board_station_change_t *change,
                mosaico_wifi_change_result_t result)
{
    const board_station_ops_t *ops = change->ops;
    board_station_change_forget(change);
    ops->report(result);
}

/* Put the previous configuration back and rejoin it. Flash still holds it:
 * the change ran from RAM storage, so a failed restore still boots into it. */
static void fail(board_station_change_t *change)
{
    const board_station_ops_t *ops = change->ops;
    (void)ops->disconnect();
    (void)ops->use_ram_storage(false);
    if (change->previous_valid) (void)ops->apply(&change->previous);
    const bool rejoin = change->previous_valid && ops->previous_verified();
    ops->publish_previous(change->previous_valid ? change->previous.ssid : "",
                          rejoin);
    end(change, MOSAICO_WIFI_CHANGE_FAILED);
    if (rejoin) (void)ops->connect();
}

static void apply(board_station_change_t *change)
{
    const board_station_ops_t *ops = change->ops;
    switch (ops->apply(&change->request)) {
    case BOARD_STATION_APPLY_BUSY:
        return;                         /* the next tick retries */
    case BOARD_STATION_APPLY_FAILED:
        fail(change);
        return;
    case BOARD_STATION_APPLY_OK:
    default:
        break;
    }
    change->phase = BOARD_STATION_CHANGE_CONNECTING;
    change->attempts = 1;
    change->deadline_us = ops->now_us() + BOARD_STATION_CHANGE_CONNECT_TIMEOUT_US;
    if (!ops->connect()) fail(change);
}

void board_station_change_begin(board_station_change_t *change,
                                const board_station_credentials_t *request)
{
    const board_station_ops_t *ops = change->ops;
    if (board_station_change_active(change)) {
        ops->report(MOSAICO_WIFI_CHANGE_BUSY);
        return;
    }
    if (request == NULL || request->ssid[0] == '\0' ||
        !ops->read_current(&change->previous)) {
        board_station_change_forget(change);
        ops->report(MOSAICO_WIFI_CHANGE_FAILED);
        return;
    }
    change->previous_valid = change->previous.ssid[0] != '\0';
    change->request = *request;
    if (!ops->use_ram_storage(true)) {
        board_station_change_forget(change);
        ops->report(MOSAICO_WIFI_CHANGE_FAILED);
        return;
    }
    ops->publish_joining(change->request.ssid);
    change->phase = BOARD_STATION_CHANGE_WAIT_DISCONNECT;
    change->attempts = 0;
    change->deadline_us = ops->now_us() + BOARD_STATION_CHANGE_DISCONNECT_TIMEOUT_US;
    /* Always stop the station first: a configuration is refused while a
     * connection attempt is in flight. The DISCONNECTED event, or the next
     * tick when the station was idle and posts none, applies the change. */
    switch (ops->disconnect()) {
    case BOARD_STATION_DISCONNECT_IDLE:
        apply(change);
        break;
    case BOARD_STATION_DISCONNECT_FAILED:
        fail(change);
        break;
    case BOARD_STATION_DISCONNECT_PENDING:
    default:
        break;
    }
}

void board_station_change_disconnected(board_station_change_t *change,
                                       uint16_t reason)
{
    (void)reason;
    if (change->phase == BOARD_STATION_CHANGE_WAIT_DISCONNECT) {
        apply(change);
        return;
    }
    if (change->phase != BOARD_STATION_CHANGE_CONNECTING) return;
    /* One more attempt, as provisioning allows. */
    if (change->attempts < 2) {
        change->attempts++;
        if (change->ops->connect()) return;
    }
    fail(change);
}

void board_station_change_got_ip(board_station_change_t *change)
{
    if (change->phase != BOARD_STATION_CHANGE_CONNECTING) return;
    const board_station_ops_t *ops = change->ops;
    /* The same configuration again, now into Wi-Fi flash: the driver keeps
     * the association it already has. */
    const bool saved = ops->use_ram_storage(false) &&
                       ops->apply(&change->request) == BOARD_STATION_APPLY_OK;
    ops->mark_verified();
    end(change, saved ? MOSAICO_WIFI_CHANGE_CONNECTED
                      : MOSAICO_WIFI_CHANGE_CONNECTED_UNSAVED);
}

void board_station_change_tick(board_station_change_t *change)
{
    if (!board_station_change_active(change)) return;
    const board_station_ops_t *ops = change->ops;
    if (change->deadline_us > 0 && ops->now_us() >= change->deadline_us) {
        fail(change);
        return;
    }
    if (change->phase == BOARD_STATION_CHANGE_WAIT_DISCONNECT && ops->station_idle()) {
        apply(change);
    }
}

void board_station_change_abort(board_station_change_t *change, const char *why)
{
    (void)why;
    if (board_station_change_active(change)) fail(change);
}
