/* The runtime driver's event log (runtime_driver.c): one timestamped line per
 * thing the runtime saw or did, in the run's output directory. */
#pragma once

void runtime_driver_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* The platform status fixture (runtime_pc_hooks.c). */
#include <stdbool.h>
#include <stdint.h>

#include "mosaico_runtime_board.h"

void runtime_pc_fixture_corpus(bool provisioned);
bool runtime_pc_fixture_status(int wifi, int ai);
void runtime_pc_fixture_fail_wifi_save(bool fail);
bool runtime_pc_fixture_clock(int hour, int minute);
bool runtime_pc_fixture_battery(int percent);
bool runtime_pc_fixture_ssid(const char *ssid);
bool runtime_pc_fixture_station_page(const char *address);
bool runtime_pc_fixture_claw_console(bool running);
void runtime_pc_fixture_voice(mosaico_rt_voice_status_t status);
void runtime_pc_fixture_prov(uint8_t step);
void runtime_pc_prov_pause(void);
/* The PC board's own timers (the provisioning stub), from the driver's poll. */
void runtime_pc_tick(void);
/* The host clock the driver runs on, in ms. */
uint64_t runtime_driver_now(void);
