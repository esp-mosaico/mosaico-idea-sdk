/**
 * A station credential change outside provisioning, as a pure state machine
 * (board_station_change.c). The Wi-Fi owner (board_network.c) drives it from
 * its event loop and supplies the radio through the operations below;
 * sim/test_station_change.c drives it with fakes.
 *
 * The new configuration runs from RAM storage, so Wi-Fi flash keeps the
 * previous one until the station has an address: a wrong password, a timeout
 * or a reboot in between leaves the working network. Success writes the new
 * configuration to flash; failure restores the previous one and rejoins it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "mosaico_runtime_board.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_STATION_SSID_MAX 32u
#define BOARD_STATION_PASSWORD_MAX 64u
#define BOARD_STATION_CHANGE_DISCONNECT_TIMEOUT_US (3 * 1000 * 1000)
#define BOARD_STATION_CHANGE_CONNECT_TIMEOUT_US (20 * 1000 * 1000)

typedef struct {
    char ssid[BOARD_STATION_SSID_MAX + 1u];
    char password[BOARD_STATION_PASSWORD_MAX + 1u];
} board_station_credentials_t;

typedef enum {
    BOARD_STATION_DISCONNECT_PENDING,   /* a DISCONNECTED event will follow */
    BOARD_STATION_DISCONNECT_IDLE,      /* the station was not connected */
    BOARD_STATION_DISCONNECT_FAILED,
} board_station_disconnect_t;

typedef enum {
    BOARD_STATION_APPLY_OK,
    BOARD_STATION_APPLY_BUSY,           /* still leaving the old network: retry */
    BOARD_STATION_APPLY_FAILED,
} board_station_apply_t;

/* What the machine asks of the radio and the rest of the board. Every call
 * comes from the Wi-Fi owner's event loop. */
typedef struct {
    /* The station configuration now in use; false when it cannot be read. */
    bool (*read_current)(board_station_credentials_t *out);
    /* RAM storage keeps a configuration out of Wi-Fi flash. */
    bool (*use_ram_storage)(bool ram);
    board_station_disconnect_t (*disconnect)(void);
    bool (*station_idle)(void);
    /* Install a configuration (the owner retries a connect itself). */
    board_station_apply_t (*apply)(const board_station_credentials_t *credentials);
    bool (*connect)(void);
    /* Public network state: joining ssid, or back to the previous one. */
    void (*publish_joining)(const char *ssid);
    void (*publish_previous)(const char *ssid, bool reconnecting);
    /* The previous network had been verified (so it is rejoined). */
    bool (*previous_verified)(void);
    /* Success: the new configuration is verified and provisioned. */
    void (*mark_verified)(void);
    void (*report)(mosaico_wifi_change_result_t result);
    int64_t (*now_us)(void);
} board_station_ops_t;

typedef enum {
    BOARD_STATION_CHANGE_IDLE,
    BOARD_STATION_CHANGE_WAIT_DISCONNECT,
    BOARD_STATION_CHANGE_CONNECTING,
} board_station_change_phase_t;

typedef struct {
    const board_station_ops_t *ops;
    board_station_change_phase_t phase;
    board_station_credentials_t request;
    board_station_credentials_t previous;
    bool previous_valid;
    int64_t deadline_us;
    uint8_t attempts;
} board_station_change_t;

void board_station_change_init(board_station_change_t *change,
                               const board_station_ops_t *ops);
bool board_station_change_active(const board_station_change_t *change);
/* Start a change. The caller has checked that no provisioning or session AP
 * holds the radio; a change already running reports BUSY. */
void board_station_change_begin(board_station_change_t *change,
                                const board_station_credentials_t *request);
void board_station_change_disconnected(board_station_change_t *change,
                                       uint16_t reason);
void board_station_change_got_ip(board_station_change_t *change);
/* The periodic tick: deadlines, and the disconnect that posts no event. */
void board_station_change_tick(board_station_change_t *change);
/* Something else needs the radio (provisioning): restore now. */
void board_station_change_abort(board_station_change_t *change, const char *why);
/* Forget everything without touching the radio (init, shutdown). */
void board_station_change_forget(board_station_change_t *change);

#ifdef __cplusplus
}
#endif
