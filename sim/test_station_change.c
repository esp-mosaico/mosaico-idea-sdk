/* Behavior tests of the station credential change
 * (components/mosaico_board/src/board_station_change.c) against a fake radio
 * that models ESP-IDF's storage: a configuration set while storage is RAM
 * never reaches flash, and "flash" is what a reboot would join. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "board_station_change.h"

static struct {
  board_station_credentials_t active, flash;
  bool ram;
  board_station_disconnect_t disconnect_result;
  bool idle;
  int apply_busy;           /* applies that report BUSY first */
  bool connect_ok;
  bool previous_verified;
  int64_t now;
  unsigned applies, connects, verified;
  char joining[40], restored[40];
  bool rejoining;
  int reports;
  mosaico_wifi_change_result_t last;
} F;

static bool read_current(board_station_credentials_t *out) { *out = F.active; return true; }
static bool use_ram_storage(bool ram) { F.ram = ram; return true; }
static board_station_disconnect_t disconnect(void) { return F.disconnect_result; }
static bool station_idle(void) { return F.idle; }
static board_station_apply_t apply(const board_station_credentials_t *credentials) {
  if (F.apply_busy > 0) { F.apply_busy--; return BOARD_STATION_APPLY_BUSY; }
  F.applies++;
  F.active = *credentials;
  if (!F.ram) F.flash = *credentials;
  return BOARD_STATION_APPLY_OK;
}
static bool do_connect(void) { F.connects++; return F.connect_ok; }
static void publish_joining(const char *ssid) { snprintf(F.joining, sizeof F.joining, "%s", ssid); }
static void publish_previous(const char *ssid, bool reconnecting) {
  snprintf(F.restored, sizeof F.restored, "%s", ssid);
  F.rejoining = reconnecting;
}
static bool previous_verified(void) { return F.previous_verified; }
static void mark_verified(void) { F.verified++; }
static void report(mosaico_wifi_change_result_t result) { F.reports++; F.last = result; }
static int64_t now_us(void) { return F.now; }

static const board_station_ops_t OPS = {
  .read_current = read_current, .use_ram_storage = use_ram_storage,
  .disconnect = disconnect, .station_idle = station_idle, .apply = apply,
  .connect = do_connect, .publish_joining = publish_joining,
  .publish_previous = publish_previous, .previous_verified = previous_verified,
  .mark_verified = mark_verified, .report = report, .now_us = now_us,
};

static board_station_change_t C;

static board_station_credentials_t creds(const char *ssid, const char *password) {
  board_station_credentials_t c;
  memset(&c, 0, sizeof c);
  snprintf(c.ssid, sizeof c.ssid, "%s", ssid);
  snprintf(c.password, sizeof c.password, "%s", password);
  return c;
}

/* A device joined to "home" with a verified password. */
static void joined_device(void) {
  memset(&F, 0, sizeof F);
  F.active = F.flash = creds("home", "old-password");
  F.disconnect_result = BOARD_STATION_DISCONNECT_PENDING;
  F.connect_ok = true;
  F.previous_verified = true;
  F.now = 1000;
  board_station_change_init(&C, &OPS);
}

static bool flash_is(const char *ssid, const char *password) {
  return !strcmp(F.flash.ssid, ssid) && !strcmp(F.flash.password, password);
}

/* The new password joins: flash takes it only once the station has an
 * address. */
static void test_success_saves_only_after_an_address(void) {
  joined_device();
  const board_station_credentials_t next = creds("home", "new-password");
  board_station_change_begin(&C, &next);
  assert(!strcmp(F.joining, "home") && F.ram);
  board_station_change_disconnected(&C, 8);
  assert(F.connects == 1 && flash_is("home", "old-password"));
  board_station_change_got_ip(&C);
  assert(F.reports == 1 && F.last == MOSAICO_WIFI_CHANGE_CONNECTED);
  assert(flash_is("home", "new-password") && !F.ram && F.verified == 1);
  assert(!board_station_change_active(&C));
}

/* A wrong password gets one retry, then the previous network comes back. */
static void test_wrong_password_restores_the_previous_network(void) {
  joined_device();
  const board_station_credentials_t next = creds("home", "wrong-password");
  board_station_change_begin(&C, &next);
  board_station_change_disconnected(&C, 8);      /* the old association ends */
  board_station_change_disconnected(&C, 15);     /* handshake timeout */
  assert(F.connects == 2 && F.reports == 0);
  board_station_change_disconnected(&C, 15);
  assert(F.reports == 1 && F.last == MOSAICO_WIFI_CHANGE_FAILED);
  assert(!strcmp(F.active.password, "old-password") && !F.ram);
  assert(!strcmp(F.restored, "home") && F.rejoining && F.connects == 3);
  assert(flash_is("home", "old-password") && F.verified == 0);
}

/* A reboot in the middle joins what flash holds: the previous network. */
static void test_reboot_mid_change_keeps_the_previous_network(void) {
  joined_device();
  const board_station_credentials_t next = creds("other", "whatever-1");
  board_station_change_begin(&C, &next);
  board_station_change_disconnected(&C, 8);
  assert(!strcmp(F.active.ssid, "other"));
  assert(flash_is("home", "old-password"));
}

/* No address within the connect window: restore. */
static void test_connect_timeout_restores(void) {
  joined_device();
  const board_station_credentials_t next = creds("home", "slow-password");
  board_station_change_begin(&C, &next);
  board_station_change_disconnected(&C, 8);
  F.now += BOARD_STATION_CHANGE_CONNECT_TIMEOUT_US - 1;
  board_station_change_tick(&C);
  assert(F.reports == 0);
  F.now += 1;
  board_station_change_tick(&C);
  assert(F.last == MOSAICO_WIFI_CHANGE_FAILED && flash_is("home", "old-password"));
}

/* An idle station applies at once; one that posts no DISCONNECTED is
 * applied by the tick; a driver still busy is retried by the tick. */
static void test_disconnect_paths(void) {
  joined_device();
  F.disconnect_result = BOARD_STATION_DISCONNECT_IDLE;
  board_station_credentials_t next = creds("home", "new-password");
  board_station_change_begin(&C, &next);
  assert(F.connects == 1);

  joined_device();
  next = creds("home", "new-password");
  board_station_change_begin(&C, &next);
  board_station_change_tick(&C);
  assert(F.connects == 0);
  F.idle = true;
  board_station_change_tick(&C);
  assert(F.connects == 1);

  joined_device();
  F.disconnect_result = BOARD_STATION_DISCONNECT_IDLE;
  F.apply_busy = 2;
  next = creds("home", "new-password");
  board_station_change_begin(&C, &next);
  F.idle = true;
  board_station_change_tick(&C);
  assert(F.connects == 0);
  board_station_change_tick(&C);
  assert(F.connects == 1 && board_station_change_active(&C));
}

/* A second request is BUSY and leaves the first running; provisioning
 * starting mid-change restores first. */
static void test_busy_and_abort(void) {
  joined_device();
  board_station_credentials_t next = creds("home", "new-password");
  board_station_change_begin(&C, &next);
  board_station_change_begin(&C, &next);
  assert(F.reports == 1 && F.last == MOSAICO_WIFI_CHANGE_BUSY);
  assert(board_station_change_active(&C));
  board_station_change_abort(&C, "setup started");
  assert(F.reports == 2 && F.last == MOSAICO_WIFI_CHANGE_FAILED);
  assert(!board_station_change_active(&C) && flash_is("home", "old-password"));
}

/* Without a verified previous network, a failure does not rejoin it. */
static void test_unverified_previous_is_not_rejoined(void) {
  joined_device();
  F.previous_verified = false;
  board_station_credentials_t next = creds("home", "new-password");
  F.connect_ok = false;
  board_station_change_begin(&C, &next);
  board_station_change_disconnected(&C, 8);
  assert(F.last == MOSAICO_WIFI_CHANGE_FAILED && !F.rejoining);
}

/* Events outside a change are ignored. */
static void test_idle_machine_ignores_events(void) {
  joined_device();
  board_station_change_got_ip(&C);
  board_station_change_disconnected(&C, 8);
  board_station_change_tick(&C);
  board_station_change_abort(&C, "setup started");
  assert(F.reports == 0 && F.applies == 0 && F.connects == 0);
}

int main(void) {
  test_success_saves_only_after_an_address();
  test_wrong_password_restores_the_previous_network();
  test_reboot_mid_change_keeps_the_previous_network();
  test_connect_timeout_restores();
  test_disconnect_paths();
  test_busy_and_abort();
  test_unverified_previous_is_not_rejoined();
  test_idle_machine_ignores_events();
  puts("station change: 8 behavioral tests passed");
  return 0;
}
