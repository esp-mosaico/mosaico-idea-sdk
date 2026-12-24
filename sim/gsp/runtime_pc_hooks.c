/* The board's hooks (mosaico_runtime.h) for the runtime in the PC backend:
 * nothing is persisted and nothing plays. Each call the runtime makes is
 * written to the driver's event log (runtime_driver.c), as the board would act
 * on it.
 *
 * The platform's status comes from a fixture. By default it is a finished
 * device with Wi-Fi and the AI service online, so a provisioned boot reaches
 * Home after the brand screen (tools/gsp_runtime_run.py). The timeline driver
 * can reset the fixture: no saved state, a clock pinned at 09:41, Wi-Fi online
 * only when provisioned, and unknown AI and battery state. Timeline commands
 * then change the fixture. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mosaico_runtime_hw.h"
#include "runtime_driver.h"

void mosaico_hw_set_backlight(uint8_t pct) { runtime_driver_log("hw backlight %u", pct); }
void mosaico_hw_set_volume(uint8_t pct) { runtime_driver_log("hw volume %u", pct); }
void mosaico_hw_ui_cue(mosaico_ui_cue_t cue) { runtime_driver_log("hw cue %d", (int)cue); }
void mosaico_hw_haptic(mosaico_haptic_t pattern) { runtime_driver_log("hw haptic %d", (int)pattern); }
void mosaico_hw_haptic_stop(void) {}
void mosaico_hw_prov_prompt(uint8_t step, bool lang_en) { (void)step; (void)lang_en; }
void mosaico_hw_spoken_prompt(mosaico_spoken_prompt_t prompt, bool lang_en) {
  (void)prompt;
  (void)lang_en;
}
void mosaico_hw_spoken_prompt_cancel(void) {}
void mosaico_hw_set_display_off(bool off) { runtime_driver_log("hw display %s", off ? "off" : "on"); }
bool mosaico_hw_voice_handsfree_start(void) {
  runtime_driver_log("hw hands-free voice requested");
  return false;
}
void mosaico_hw_mic_arm(void) {}
void mosaico_hw_mic_disarm(void) {}
bool mosaico_hw_mic_start(void) { return false; }
void mosaico_hw_mic_stop(void) {}
void mosaico_hw_voice_cancel(void) {}
void mosaico_hw_set_wake_allowed(bool allowed) { (void)allowed; }
void mosaico_hw_set_manual_voice_allowed(bool allowed) { (void)allowed; }
void mosaico_hw_set_voice_processing_allowed(bool allowed) { (void)allowed; }
void mosaico_hw_persist(const mosaico_state_t *s) { runtime_driver_log("hw persist mode %u", s->mode); }

static uint8_t s_schedule_store[MOSAICO_SCHEDULE_STORAGE_MAX_BYTES];
static size_t s_schedule_store_size;
int mosaico_hw_schedule_restore(void *data, size_t capacity, size_t *size)
{
  if (!data || !size || s_schedule_store_size > capacity) return -1;
  *size = s_schedule_store_size;
  if (!*size) return 0;
  memcpy(data, s_schedule_store, *size);
  return 1;
}
bool mosaico_hw_schedule_save(const void *data, size_t size)
{
  if (!data || !size || size > sizeof s_schedule_store) return false;
  memcpy(s_schedule_store, data, size);
  s_schedule_store_size = size;
  return true;
}
bool mosaico_hw_schedule_clock(int64_t *seconds)
{
  if (!seconds) return false;
  mosaico_chrome_status_t status;
  mosaico_hw_chrome_status(&status);
  if (status.hour < 0 || status.minute < 0) return false;
  static int last_hour = -1, last_minute = -1;
  static uint32_t anchor;
  static int64_t base;
  uint32_t now = mosaico_rt_now_ms();
  if (status.hour != last_hour || status.minute != last_minute) {
    last_hour = status.hour; last_minute = status.minute;
    base = mosaico_calendar_wall_minute(2026, 10, 30, status.hour, status.minute) * 60;
    anchor = now;
  }
  *seconds = base + (uint32_t)(now - anchor) / 1000u;
  return true;
}
mosaico_schedule_voice_result_t mosaico_hw_voice_prompt(const char *text)
{
  runtime_driver_log("hw scheduled voice %s", text ? text : "");
  return MOSAICO_SCHEDULE_VOICE_UNAVAILABLE; /* Native fixtures have no cloud connection. */
}
static struct {
  mosaico_chrome_status_t status;
  bool fresh;   /* no saved state: restore fails, as with no state file */
  char ssid[33];   /* the configured station network; empty: none */
  char station_page[40];   /* the product's page address; empty: none */
  bool claw_console;       /* the ESP-Claw management console runs */
} s_fixture = {
  .status = {.wifi_online = true, .ai_ready = true, .battery_percent = 80, .hour = 9, .minute = 41},
  .ssid = "Mosaico Home",
};

void runtime_pc_fixture_corpus(bool provisioned) {
  s_fixture.status = (mosaico_chrome_status_t){
      .wifi_online = provisioned, .battery_percent = -1, .hour = 9, .minute = 41};
  s_fixture.fresh = true;
  snprintf(s_fixture.ssid, sizeof s_fixture.ssid, "%s", provisioned ? "Mosaico Home" : "");
}

bool runtime_pc_fixture_ssid(const char *ssid) {
  if (!ssid || strlen(ssid) >= sizeof s_fixture.ssid) return false;
  snprintf(s_fixture.ssid, sizeof s_fixture.ssid, "%s", ssid);
  return true;
}

/* ai: 2 ready, 1 connecting, 0 not ready, -1 disabled, -2 ESP-Claw owns it. */
bool runtime_pc_fixture_status(int wifi, int ai) {
  if (wifi < 0 || wifi > 2 || ai < -2 || ai > 2) return false;
  s_fixture.status.wifi_online = wifi == 2;
  s_fixture.status.wifi_connecting = wifi == 1;
  s_fixture.status.ai_ready = ai == 2;
  s_fixture.status.ai_connecting = ai == 1;
  s_fixture.status.ai_disabled = ai < 0;
  s_fixture.status.ai_claw = ai == -2;
  return true;
}

bool runtime_pc_fixture_battery(int percent) {
  if (percent < -1 || percent > 100) return false;
  s_fixture.status.battery_percent = percent;
  return true;
}

bool runtime_pc_fixture_clock(int hour, int minute) {
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return false;
  s_fixture.status.hour = hour;
  s_fixture.status.minute = minute;
  return true;
}

/* A `voice` step: the AI service's status, as the reference's fixture set it. */
void runtime_pc_fixture_voice(mosaico_rt_voice_status_t status) {
  switch (status) {
  case MOSAICO_RT_VOICE_READY:
    s_fixture.status.ai_ready = true;
    s_fixture.status.ai_connecting = false;
    break;
  case MOSAICO_RT_VOICE_CONNECTING:
    s_fixture.status.ai_ready = false;
    s_fixture.status.ai_connecting = true;
    break;
  case MOSAICO_RT_VOICE_ACTIVATION:
  case MOSAICO_RT_VOICE_OFFLINE:
  case MOSAICO_RT_VOICE_ERROR:
    s_fixture.status.ai_ready = false;
    s_fixture.status.ai_connecting = false;
    break;
  default:
    break;
  }
}

/* A `prov` step: the Wi-Fi status of a provisioning step, as the reference's
 * fixture set it. */
void runtime_pc_fixture_prov(uint8_t step) {
  if (step > 4) return;
  s_fixture.status.wifi_online = step == 3;
  s_fixture.status.wifi_connecting = step == 2;
}

/* Fresh fixtures have no saved state. */
bool mosaico_hw_restore(mosaico_state_t *inout) {
  if (s_fixture.fresh) return false;
  inout->onboarded = true;
  const char *mode = getenv("MOSAICO_SIM_RESTORE_MODE");
  if (mode && mode[0] >= '0' && mode[0] <= '9' && !mode[1])
    inout->mode = (uint8_t)(mode[0] - '0');
  return true;
}
/* The reference's provisioning stub: the hotspot's QR at once, then the phone,
 * the joining and the success steps after 2.2, 1.6 and 1.9 s. A fixture
 * `prov` step pauses it, as it did there. */
static const uint32_t k_prov_step_ms[3] = {2200, 1600, 1900};
static struct {
  bool running;
  uint8_t step;
  uint64_t due;
} s_prov;

void mosaico_hw_prov_start(void) {
  runtime_driver_log("hw provisioning start");
  s_prov = (typeof(s_prov)){.running = true, .step = 0, .due = runtime_driver_now() + k_prov_step_ms[0]};
  runtime_pc_fixture_prov(0);
  mosaico_rt_prov_step(0, "Mosaico-3075");
}

void mosaico_hw_prov_stop(void) {
  runtime_driver_log("hw provisioning stop");
  s_prov.running = false;
  s_prov.step = 0;
  s_fixture.status.wifi_connecting = false;
}

void runtime_pc_prov_pause(void) { s_prov.running = false; }

static void wifi_change_tick(void);

void runtime_pc_tick(void) {
  wifi_change_tick();
  if (!s_prov.running || runtime_driver_now() < s_prov.due) return;
  s_prov.step++;
  runtime_pc_fixture_prov(s_prov.step);
  mosaico_rt_prov_step(s_prov.step, NULL);
  if (s_prov.step >= 3) s_prov.running = false;
  else s_prov.due = runtime_driver_now() + k_prov_step_ms[s_prov.step];
}
/* A station change: 1.5 s later it joins, unless the password starts with
 * "wrong", when the previous network is restored. The password is never
 * logged. */
static struct {
  bool pending, succeeds, save_fails;
  uint64_t due;
  char ssid[33];
} s_wifi_change;

void runtime_pc_fixture_fail_wifi_save(bool fail) {
  s_wifi_change.save_fails = fail;
}

mosaico_wifi_request_t mosaico_hw_network_connect_request(const char *ssid,
                                                          const char *password) {
  const size_t length = password ? strlen(password) : 0;
  if (!ssid || !ssid[0] || strlen(ssid) > 32 || !password ||
      (length != 0 && (length < 8 || length > 63)))
    return MOSAICO_WIFI_REQUEST_INVALID;
  if (s_wifi_change.pending || s_prov.running) return MOSAICO_WIFI_REQUEST_BUSY;
  runtime_driver_log("hw wifi change \"%s\" (%zu-byte password)", ssid, length);
  s_wifi_change.pending = true;
  s_wifi_change.succeeds = strncmp(password, "wrong", 5) != 0;
  s_wifi_change.due = runtime_driver_now() + 1500u;
  snprintf(s_wifi_change.ssid, sizeof s_wifi_change.ssid, "%s", ssid);
  s_fixture.status.wifi_online = false;
  s_fixture.status.wifi_connecting = true;
  return MOSAICO_WIFI_REQUEST_ACCEPTED;
}

bool runtime_pc_fixture_station_page(const char *address) {
  snprintf(s_fixture.station_page, sizeof s_fixture.station_page, "%s", address);
  return true;
}

bool mosaico_hw_network_station_page(char *out, size_t capacity) {
  if (!out || capacity == 0) return false;
  snprintf(out, capacity, "%s", s_fixture.status.wifi_online ? s_fixture.station_page : "");
  return out[0] != '\0';
}

bool runtime_pc_fixture_claw_console(bool running) {
  s_fixture.claw_console = running;
  return true;
}

bool mosaico_hw_claw_console(void) { return s_fixture.claw_console; }

/* What a station scan finds, strongest first. */
static const mosaico_wifi_ap_t k_scanned_networks[] = {
  {.ssid = "AWifi-2.4G", .secured = true},
  {.ssid = "BWifi-2.4G", .secured = true},
  {.ssid = "Guest-WiFi", .secured = false},
  {.ssid = "Office-5G", .secured = true},
  {.ssid = "TP-LINK_3F2A", .secured = true},
  {.ssid = "Cafe-Free", .secured = false},
};

size_t mosaico_hw_network_scan_copy(mosaico_wifi_ap_t *out, size_t capacity) {
  if (!out || capacity == 0) return 0;
  const size_t count = sizeof k_scanned_networks / sizeof k_scanned_networks[0];
  const size_t written = count < capacity ? count : capacity;
  for (size_t i = 0; i < written; i++) out[i] = k_scanned_networks[i];
  return written;
}

static uint32_t s_scan_generation = 1u;

void mosaico_hw_network_scan_request(void) {
  if (++s_scan_generation == 0u) s_scan_generation = 1u;
}

uint32_t mosaico_hw_network_scan_generation(void) {
  return s_scan_generation;
}

bool mosaico_hw_network_ssid(char *out, size_t capacity) {
  if (!out || capacity == 0) return false;
  snprintf(out, capacity, "%s", s_fixture.ssid);
  return out[0] != '\0';
}

static void wifi_change_tick(void) {
  if (!s_wifi_change.pending || runtime_driver_now() < s_wifi_change.due) return;
  s_wifi_change.pending = false;
  s_fixture.status.wifi_connecting = false;
  if (s_wifi_change.succeeds) {
    s_fixture.status.wifi_online = true;
    snprintf(s_fixture.ssid, sizeof s_fixture.ssid, "%s", s_wifi_change.ssid);
  } else {
    s_fixture.status.wifi_online = s_fixture.ssid[0] != '\0';
  }
  if (!s_wifi_change.succeeds) {
    runtime_driver_log("hw wifi change failed, restored");
    mosaico_rt_wifi_change_result(MOSAICO_WIFI_CHANGE_FAILED);
  } else if (s_wifi_change.save_fails) {
    runtime_driver_log("hw wifi change joined, unsaved");
    mosaico_rt_wifi_change_result(MOSAICO_WIFI_CHANGE_CONNECTED_UNSAVED);
  } else {
    runtime_driver_log("hw wifi change joined");
    mosaico_rt_wifi_change_result(MOSAICO_WIFI_CHANGE_CONNECTED);
  }
}

void mosaico_hw_pairing_cancelled(void) { runtime_driver_log("hw pairing cancelled"); }

void mosaico_hw_factory_reset(void) { runtime_driver_log("hw factory reset (ignored)"); }

void mosaico_hw_chrome_status(mosaico_chrome_status_t *out) {
  if (out) *out = s_fixture.status;
}

/* The PC backend acknowledges save requests in its isolated in-memory model.
 * Device persistence and restart recovery are verified by board_store tests. */
__attribute__((weak)) bool mosaico_board_product_state_save(void) {
  runtime_driver_log("product state save requested (PC fixture)");
  return true;
}

bool mosaico_hw_binding_retry(void) { return true; }
bool mosaico_hw_binding_code(char code[7]) { (void)code; return false; }
