/* The runtime on GSP in the PC backend (tools/gsp_runtime_run.py): the
 * device's GSP entry point (mosaico_gsp_runtime_start()) on the system scene
 * in the pinned simulator, driven by a script of pointer samples and key
 * edges, with every settled or moving frame the script asks for captured.
 *
 * Usage: mosaico_gsp_runtime --endpoint tcp://127.0.0.1:PORT --api SOCKET
 *            <script> <output-dir>
 *
 * The simulator runs wall-clock paced (tools/gsp_runtime_run.py starts it at
 * 100 frames per second, the device's 10 ms active tick); the runtime's tick
 * is a GSP timer on the host clock, its touch input GSP's pointer observer,
 * exactly as on the device. The driver only feeds input and waits, polling
 * the bridge all the while so that the timer, the observer and the events
 * run. Pointer samples go through the simulator's API channel (feed_pointer),
 * so GSP routes them first and the runtime sees them through its observer;
 * key edges go through mosaico_gsp_runtime_post_key(), as the board posts
 * them.
 *
 * Commands, one per line (# comments):
 *   boot <0|1>                     begin the boot flow (provisioned or not);
 *                                  0 also clears the default online station
 *   wait <ms>                      let the UI run
 *   down|move|up <x> <y>           one pointer sample
 *   swipe <x0> <y0> <x1> <y1> <steps> <ms>
 *                                  press, move in steps every ms, release
 *   key <0|1> <0|1>                one key edge (key, pressed)
 *   click <key>                    a 60 ms press of a key
 *   capture <name>                 fence the render and save <name>.rgb565
 *   expect_visible <hex-key> <0|1> assert a native component's own visibility
 *   expect_drawer <hex-key> <0|1> assert the native drawer's settled open state
 *   film <name> <every>            from now on, capture <name>_NNN every
 *                                  `every` ms whatever runs, for a contact
 *                                  sheet of the motion
 *   cut                            stop filming
 *   mark <text>                    a line in the event log
 *   status <wifi> <ai>             the status fixture (0 off, 1 connecting, 2 on;
 *                                  ai -1 disabled, -2 ESP-Claw owns it)
 *   battery <pct> [power]          the battery fixture, and external power
 *   power <0|1>                    external power
 *   charging <0|1> <pct>           the charge trend (mosaico_rt_set_charging())
 *   home                           dismiss overlays and return to Home
 *   setup <page> <accepted>        open Wi-Fi (1), XiaoZhi (2) or Help (4)
 *   expect_setup <0|1>             check overlay ownership
 *   setup_back                     dismiss the top setup page
 *   guide                          open Help
 *   pairing <6 digits> <ms>        show the pairing card; pairing_hide ends it
 *   wifi_ssid <ssid|->             the configured station network ("-": none)
 *   station_page <address|->       the product's page on that network ("-": none)
 *   claw_console <0|1>             the ESP-Claw management console runs
 *   product_event                  deliver a network event to --test-product
 *   wifi_type <password>           type on the open Wi-Fi keyboard (no OK)
 *   wifi_submit <password>         type a password on the open Wi-Fi keyboard
 *                                  and press its OK; a password starting with
 *                                  "wrong" fails and restores the network
 *   wifi_save_fail <0|1>            simulate a failed save after a successful join
 *
 * The output directory gets events.log (what the runtime saw: pointer
 * samples, key edges, the scene's calls, the seam's navigation events, the
 * board hooks it called and every change of its state) and frames.json.
 *
 * With --timeline, the driver reads "<ms> <command>" lines and runs each step
 * at the given millisecond on the host clock. Commands include
 * t480 <x> <y> <d|m|u>, k <id> <d|u>,
 * status <wifi> <ai>, battery <pct> [charging], power <0|1>, voice <state>
 * [detail], prov <step>, nav <mode> <style>, guide, o, sounds <0|1>, and
 * provisioned, boot, capture, record and end. The host clock cannot be
 * stepped. A capture may publish a quiescent frame only within its timeline
 * deadline and runtime phase; otherwise its initial fenced frame is retained
 * and marked unsettled. A record films on the host clock, for review only. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "gsp_sim_bridge.h"
#include "mosaico_gsp_ui.h"
#include "mosaico_runtime.h"
#include "mosaico_runtime_hw.h"
#include "mosaico_ui_gsp.h"
#include "runtime_driver.h"
#ifdef MOSAICO_PRODUCT_DESCRIPTOR_GETTER
#include "mosaico_board_product_sim.h"
#endif
#include "runtime_capture_policy.h"
#include "board_key_admission.h"
#ifdef MOSAICO_PRODUCT_DESCRIPTOR_GETTER
#include MOSAICO_PRODUCT_ADAPTER_HEADER
#include "mosaico_board_product_sim.h"
#include "mosaico_board_product.h"
#endif

enum { LINE = 1024 };

static int s_api = -1;
static unsigned s_api_id;
static esp_gsp_handle_t s_ui;
static const char *s_out;
static FILE *s_log, *s_frames;
static bool s_frames_first = true;
static uint64_t s_t0;
static bool s_test_product;

/* A descriptor fixture exercises the same callback path as a device product,
 * while retaining the system scene's three compiled placeholder pages. */
static void test_product_start(void *context) {
  (void)context;
  runtime_driver_log("test product: on_start");
}

static void test_product_event(void *context, const mosaico_product_event_t *event) {
  (void)context;
  runtime_driver_log("test product: on_event %u", (unsigned)event->type);
}

static bool test_product_tap(void *context, const mosaico_ctx_t *ctx,
                              int16_t x, int16_t y) {
  (void)context; (void)ctx; (void)x; (void)y;
  runtime_driver_log("test product: on_tap");
  mosaico_rt_toast("Product callback");
  return true;
}

static void test_product_frame(void *context, const mosaico_ctx_t *ctx,
                                uint32_t now, uint32_t elapsed) {
  (void)context; (void)ctx; (void)now; (void)elapsed;
  runtime_driver_log("test product: on_frame");
}

static const mosaico_product_descriptor_t *runtime_driver_product(void) {
  if (!s_test_product) {
#ifdef MOSAICO_PRODUCT_DESCRIPTOR_GETTER
    return MOSAICO_PRODUCT_DESCRIPTOR_GETTER();
#else
    return NULL;
#endif
  }
  static const mosaico_product_ops_t ops = {
    .on_start = test_product_start, .on_event = test_product_event,
    .on_tap = test_product_tap, .on_frame = test_product_frame,
  };
  static mosaico_product_descriptor_t product;
  product = *mosaico_gsp_placeholder_product();
  product.ops = &ops;
  product.capabilities = MOSAICO_PRODUCT_CAP_EVENTS | MOSAICO_PRODUCT_CAP_TAP |
                         MOSAICO_PRODUCT_CAP_FRAME;
  product.policy.frame_interval_ms = 100;
  return &product;
}

static unsigned long elapsed_ms(void) { return (unsigned long)(gsp_sim_bridge_time_ms() - s_t0); }

/* The PC board ingress uses the device's boot-window policy, then the GSP
 * queue as its cross-thread transport instead of the board's RTOS queue. */
static bool runtime_driver_post_board_key(uint8_t key, bool pressed) {
  static board_key_admission_t gate;
  if (key >= 2u) return false;
  if (!board_key_admit(&gate, key, 2u, (uint32_t)elapsed_ms())) {
    runtime_driver_log("board key ignored in boot settle window: %u", (unsigned)key);
    return true;
  }
  return mosaico_gsp_runtime_post_key(key, pressed);
}

uint64_t runtime_driver_now(void) { return gsp_sim_bridge_time_ms(); }

void runtime_driver_log(const char *format, ...) {
  char line[256];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof line, format, args);
  va_end(args);
  if (s_log) {
    fprintf(s_log, "%7lu %s\n", elapsed_ms(), line);
    /* The interactive preview uses this marker to know that the runtime is
     * ready before it hands the browser URL to the user. */
    fflush(s_log);
  }
}

static void trace(const char *line) { runtime_driver_log("%s", line); }

/* ─────────── the simulator's API channel ─────────── */
static bool write_all(int fd, const char *p, size_t n) {
  while (n) {
    const ssize_t w = write(fd, p, n);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) return false;
    p += w;
    n -= (size_t)w;
  }
  return true;
}

static char *read_message(void) {
  char head[256];
  size_t h = 0;
  while (h < sizeof head - 1) {
    if (read(s_api, head + h, 1) != 1) return NULL;
    h++;
    if (h >= 4 && !memcmp(head + h - 4, "\r\n\r\n", 4)) break;
  }
  head[h] = 0;
  const char *length = strstr(head, "Content-Length:");
  if (!length) return NULL;
  const size_t size = strtoul(length + 15, NULL, 10);
  char *body = malloc(size + 1);
  for (size_t got = 0; body && got < size;) {
    const ssize_t r = read(s_api, body + got, size - got);
    if (r <= 0) {
      free(body);
      return NULL;
    }
    got += (size_t)r;
  }
  if (body) body[size] = 0;
  return body;
}

/* A call on the API channel; notifications are skipped. */
static bool api_call(const char *method, const char *params) {
  char body[PATH_MAX + 256], head[64];
  const unsigned id = ++s_api_id;
  const int n = snprintf(body, sizeof body, "{\"jsonrpc\":\"2.0\",\"id\":%u,\"method\":\"%s\",\"params\":%s}",
                         id, method, params);
  const int m = snprintf(head, sizeof head, "Content-Length: %d\r\n\r\n", n);
  if (n <= 0 || (size_t)n >= sizeof body || !write_all(s_api, head, (size_t)m) ||
      !write_all(s_api, body, (size_t)n))
    return false;
  char key[32];
  snprintf(key, sizeof key, "\"id\":%u", id);
  for (;;) {
    char *reply = read_message();
    if (!reply) return false;
    const bool mine = strstr(reply, key) != NULL;
    const bool failed = mine && strstr(reply, "\"error\"") != NULL;
    if (failed) fprintf(stderr, "runtime_driver: %s: %s\n", method, reply);
    free(reply);
    if (mine) return !failed;
  }
}

static bool api_open(const char *path) {
  struct sockaddr_un address = {.sun_family = AF_UNIX};
  if (strlen(path) >= sizeof address.sun_path) return false;
  strcpy(address.sun_path, path);
  s_api = socket(AF_UNIX, SOCK_STREAM, 0);
  return s_api >= 0 && connect(s_api, (struct sockaddr *)&address, sizeof address) == 0;
}

/* ─────────── running the UI ─────────── */
/* The runtime's state as the log last recorded it. */
static mosaico_state_t s_seen;
static bool s_seen_valid;

static void log_state_changes(void) {
  const mosaico_state_t *st = mosaico_rt_state();
  if (s_seen_valid && st->mode == s_seen.mode && st->panel_open == s_seen.panel_open &&
      st->boot_stage == s_seen.boot_stage && st->off == s_seen.off && st->bri == s_seen.bri &&
      st->style[st->mode] == s_seen.style[st->mode])
    return;
  runtime_driver_log("state: mode %u style %u, panel %s, boot stage %u, screen %s, brightness %u",
                     st->mode, st->style[st->mode], st->panel_open ? "open" : "closed",
                     st->boot_stage, st->off ? "off" : "on", st->bri);
  s_seen = *st;
  s_seen_valid = true;
}

static struct {
  bool active, capturing;
  char name[160];
  uint32_t every, index, shot, limit;   /* limit 0: until cut */
  uint64_t start;
} s_film;

static bool capture(const char *name);

static bool poll_once(void) {
  if (gsp_sim_bridge_poll(s_ui, 2) != ESP_GSP_OK) return false;
  runtime_pc_tick();
  log_state_changes();
  if (s_film.active && !s_film.capturing &&
      gsp_sim_bridge_time_ms() >= s_film.start + (uint64_t)s_film.index * s_film.every) {
    char name[200];
    snprintf(name, sizeof name, "%s_%03u", s_film.name, (unsigned)s_film.shot++);
    s_film.capturing = true;
    const bool ok = capture(name);
    s_film.capturing = false;
    /* The next slot after this capture: a slow capture skips slots rather
     * than catching up back to back. */
    s_film.index = (uint32_t)((gsp_sim_bridge_time_ms() - s_film.start) / s_film.every) + 1u;
    if (s_film.limit && s_film.shot >= s_film.limit) s_film.active = false;
    return ok;
  }
  return true;
}

/* Let the UI run for ms of host time. */
static bool run_for(uint32_t ms) {
  const uint64_t until = gsp_sim_bridge_time_ms() + ms;
  do {
    if (!poll_once()) return false;
  } while (gsp_sim_bridge_time_ms() < until);
  return true;
}

static bool pointer(int x, int y, bool pressed) {
  char params[96];
  snprintf(params, sizeof params, "{\"x\":%d,\"y\":%d,\"pressed\":%s}", x, y, pressed ? "true" : "false");
  return api_call("feed_pointer", params) && poll_once();
}

static bool capture_fenced(const char *name) {
  if (!poll_once() || esp_gsp_flush(s_ui, 5000) != ESP_GSP_OK) return false;
  char path[PATH_MAX], params[PATH_MAX + 64];
  snprintf(path, sizeof path, "%s/%s.rgb565", s_out, name);
  snprintf(params, sizeof params, "{\"path\":\"%s\",\"format\":\"raw\"}", path);
  if (!api_call("screenshot", params)) return false;
  fprintf(s_frames, "%s\n {\"name\": \"%s\", \"t_ms\": %lu}", s_frames_first ? "" : ",", name,
          elapsed_ms());
  s_frames_first = false;
  runtime_driver_log("capture %s", name);
  return poll_once();
}

static bool capture(const char *name) {
  /* A screenshot's activation fence must not recursively record film frames.
   * Film scheduling resumes when the caller returns to its normal poll. */
  const bool was_capturing = s_film.capturing;
  s_film.capturing = true;
  const bool ok = capture_fenced(name);
  s_film.capturing = was_capturing;
  return ok;
}

static bool voice_step(const char *cmd);

/* Change the simulated board clock through the platform seam, like NTP. */
static bool clock_step(int hour, int minute) {
  if (!runtime_pc_fixture_clock(hour, minute)) return false;
#ifdef MOSAICO_PRODUCT_DESCRIPTOR_GETTER
  mosaico_board_clock_snapshot_t clock;
  if (mosaico_board_clock_snapshot(&clock)) {
    int old_minutes = clock.local_time.tm_hour * 60 + clock.local_time.tm_min;
    clock.unix_time += (hour * 60 + minute - old_minutes) * 60 - clock.local_time.tm_sec;
    clock.local_time.tm_hour = hour;
    clock.local_time.tm_min = minute;
    clock.local_time.tm_sec = 0;
    mosaico_board_sim_set_clock(&clock, true);
  }
#endif
  return true;
}

static bool execute(char *line) {
  int a, b, c, d, e, f;
  unsigned component_key;
  char word[200];
  if (sscanf(line, "expect_drawer %x %d", &component_key, &a) == 2 &&
      (a == 0 || a == 1)) {
    bool open = false;
    const esp_gsp_err_t err = esp_gsp_drawer_is_open(
        s_ui, (gsp_component_key_t)component_key, &open);
    runtime_driver_log("drawer 0x%08x open %u expected %u result %d",
                       component_key, open ? 1u : 0u, (unsigned)a, (int)err);
    return err == ESP_GSP_OK && open == (a != 0);
  }
  if (sscanf(line, "expect_visible %x %d", &component_key, &a) == 2 &&
      (a == 0 || a == 1)) {
    bool visible = false;
    const esp_gsp_err_t err = esp_gsp_component_get_visible(
        s_ui, (gsp_component_key_t)component_key, &visible);
    runtime_driver_log("component 0x%08x visible %u expected %u result %d",
                       component_key, visible ? 1u : 0u, (unsigned)a, (int)err);
    return err == ESP_GSP_OK && visible == (a != 0);
  }
  if (!strcmp(line, "product_event")) {
    if (!s_test_product && !runtime_driver_product()) return false;
    mosaico_product_event_t event;
    mosaico_product_event_init(&event, MOSAICO_PRODUCT_EVENT_NETWORK,
                               mosaico_ui_clock_ms());
    return mosaico_rt_product_dispatch(&event);
  }
  if (sscanf(line, "sense %d", &a) == 1 && a >= MOSAICO_SENSE_SHAKE &&
      a <= MOSAICO_SENSE_PICKUP) {
    mosaico_rt_sense((mosaico_sense_evt_t)a);
    return poll_once();
  }
  if (!strcmp(line, "home")) {
    mosaico_rt_set_off(false);
    for (unsigned i = 0; i < 8; ++i) {
      if (mosaico_rt_back() == MOSAICO_RT_BACK_NONE) break;
      if (!run_for(300)) return false;
    }
    mosaico_rt_go_home();
    return run_for(500);
  }
  if (sscanf(line, "boot %d", &a) == 1) {
    /* The interactive fixture starts online. An unprovisioned boot must not
     * inherit that, or the brand timeout skips the keyboard and goes home. */
    if (a == 0) {
      (void)runtime_pc_fixture_status(0, 0);
      (void)runtime_pc_fixture_ssid("");
    }
    mosaico_gsp_runtime_boot(a != 0);
    runtime_driver_log("script: boot (provisioned %d)", a);
    return poll_once();
  }
  if (sscanf(line, "wait %d", &a) == 1 && a >= 0) return run_for((uint32_t)a);
  if (sscanf(line, "down %d %d", &a, &b) == 2) return pointer(a, b, true);
  if (sscanf(line, "move %d %d", &a, &b) == 2) return pointer(a, b, true);
  if (sscanf(line, "up %d %d", &a, &b) == 2) return pointer(a, b, false);
  if (sscanf(line, "swipe %d %d %d %d %d %d", &a, &b, &c, &d, &e, &f) == 6 && e > 0) {
    runtime_driver_log("script: swipe %d,%d -> %d,%d in %d steps of %d ms", a, b, c, d, e, f);
    for (int i = 0; i <= e; i++) {
      if (!pointer(a + (c - a) * i / e, b + (d - b) * i / e, true) || !run_for((uint32_t)f))
        return false;
    }
    return pointer(c, d, false);
  }
  if (sscanf(line, "key %d %d", &a, &b) == 2) {
    runtime_driver_log("script: key %d %s", a, b ? "down" : "up");
    return runtime_driver_post_board_key((uint8_t)a, b != 0) && poll_once();
  }
  if (sscanf(line, "click %d", &a) == 1) {
    runtime_driver_log("script: click key %d", a);
    return runtime_driver_post_board_key((uint8_t)a, true) && run_for(60) &&
           runtime_driver_post_board_key((uint8_t)a, false) && poll_once();
  }
  /* Keep the interactive PC console on the same fixture seams as the
   * parity timeline. These commands update the real chrome immediately. */
#ifdef MOSAICO_PRODUCT_DESCRIPTOR_GETTER
  if (sscanf(line, "ap_clients %d", &a) == 1 && a >= 0 && a <= 1) {
    mosaico_board_sim_set_session_ap_client_count((uint8_t)a);
    runtime_driver_log("script: AP clients %d", a);
    return poll_once();
  }
#endif
  if (sscanf(line, "status %d %d", &a, &b) == 2)
    return runtime_pc_fixture_status(a, b) && poll_once();
  if (sscanf(line, "clock %d %d", &a, &b) == 2)
    return clock_step(a, b) && poll_once();
  if (sscanf(line, "battery %d %d", &a, &b) == 2)
    return runtime_pc_fixture_battery(a) && (mosaico_rt_set_external_power(b != 0), poll_once());
  if (sscanf(line, "battery %d", &a) == 1)
    return runtime_pc_fixture_battery(a) && poll_once();
  if (sscanf(line, "charging %d %d", &a, &b) == 2) {
    mosaico_rt_set_charging(a != 0, b);
    return poll_once();
  }
  /* The station's configured network ("-": none). */
  if (sscanf(line, "wifi_ssid %32s", word) == 1)
    return runtime_pc_fixture_ssid(strcmp(word, "-") ? word : "") && poll_once();
  if (sscanf(line, "claw_console %d", &a) == 1)
    return runtime_pc_fixture_claw_console(a != 0) && poll_once();
  if (sscanf(line, "station_page %39s", word) == 1)
    return runtime_pc_fixture_station_page(strcmp(word, "-") ? word : "") && poll_once();
  if (sscanf(line, "pairing %6s %d", word, &a) == 2 && a > 0)
    return mosaico_rt_pairing_show(word, (uint32_t)a) && poll_once();
  if (!strcmp(line, "pairing_hide")) {
    mosaico_rt_pairing_hide();
    return poll_once();
  }
  if (sscanf(line, "setup %d %d", &a, &b) == 2)
    return mosaico_rt_setup_open((mosaico_setup_page_t)a) == (b != 0) && poll_once();
  if (sscanf(line, "expect_setup %d", &a) == 1) return mosaico_rt_setup_active() == (a != 0);
  if (!strcmp(line, "setup_back")) return mosaico_rt_back() == MOSAICO_RT_BACK_OVERLAY && poll_once();
  if (!strcmp(line, "guide")) {
    mosaico_rt_show_guide();
    return poll_once();
  }
  if (sscanf(line, "sense %d", &a) == 1 && a >= MOSAICO_SENSE_SHAKE && a <= MOSAICO_SENSE_PICKUP) {
    mosaico_rt_sense((mosaico_sense_evt_t)a);
    runtime_driver_log("script: injected sense %d", a);
    return poll_once();
  }
  if (!strncmp(line, "voice ", 6)) return voice_step(line);
#if MOSAICO_WITH_WIFI_SETUP_UI
  if (!strncmp(line, "wifi_type ", 10)) {
    mosaico_ui_gsp_panel_sim_wifi_type(line + 10);
    return poll_once();
  }
  /* Type a password on the open Wi-Fi keyboard and press its OK. */
  if (!strncmp(line, "wifi_submit ", 12)) {
    mosaico_ui_gsp_panel_sim_wifi_submit(line + 12);
    return poll_once();
  }
#endif
  if (sscanf(line, "wifi_save_fail %d", &a) == 1 && (a == 0 || a == 1)) {
    runtime_pc_fixture_fail_wifi_save(a != 0);
    return true;
  }
  if (sscanf(line, "power %d", &a) == 1) {
    mosaico_rt_set_external_power(a != 0);
    return poll_once();
  }
  if (sscanf(line, "capture %199s", word) == 1) return capture(word);
  if (sscanf(line, "film %150s %d", word, &a) == 2 && a > 0) {
    const int n = snprintf(s_film.name, sizeof s_film.name, "%s", word);
    if (n < 0 || (size_t)n >= sizeof s_film.name) return false;
    s_film.every = (uint32_t)a;
    s_film.index = 0;
    s_film.shot = 0;
    s_film.limit = 0;
    s_film.start = gsp_sim_bridge_time_ms();
    s_film.active = true;
    runtime_driver_log("script: film %s every %d ms", word, a);
    return poll_once();
  }
  if (!strcmp(line, "cut")) {
    s_film.active = false;
    return true;
  }
  if (!strncmp(line, "mark ", 5)) {
    runtime_driver_log("---- %s", line + 5);
    printf("[gsp-step] %s\n", line + 5);
    fflush(stdout);
    return true;
  }
  fprintf(stderr, "runtime_driver: invalid command: %s\n", line);
  return false;
}

/* ─────────── the corpus timeline ─────────── */
enum { MAX_STEPS = 16384, SETTLE_POLL_MS = 40, SETTLE_MAX_MS = 1600 };

typedef struct {
  uint32_t at;
  char *cmd;
} step_t;

static step_t s_steps[MAX_STEPS];
static size_t s_step_count;
static uint64_t s_capture_deadline;

static bool read_file(const char *path, char **out, size_t *size) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  char *data = NULL;
  size_t n = 0, cap = 0;
  for (int c; (c = fgetc(f)) != EOF;) {
    if (n + 1 >= cap) {
      cap = cap ? cap * 2 : 4096;
      char *grown = realloc(data, cap);
      if (!grown) break;
      data = grown;
    }
    data[n++] = (char)c;
  }
  fclose(f);
  if (!data) return n == 0 && (*out = calloc(1, 1)) != NULL && (*size = 0, true);
  data[n] = 0;
  *out = data;
  *size = n;
  return true;
}

static bool load_timeline(const char *path) {
  char *text;
  size_t size;
  if (!read_file(path, &text, &size)) return false;
  for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
    char *end;
    const unsigned long at = strtoul(line, &end, 10);
    if (end == line || *end != ' ' || s_step_count == MAX_STEPS) return false;
    s_steps[s_step_count++] = (step_t){(uint32_t)at, end + 1};
  }
  return true;
}

/* The same frame twice in a row, SETTLE_POLL_MS apart: the UI is at rest. */
static bool files_equal(const char *a, const char *b) {
  char *x, *y;
  size_t nx, ny;
  if (!read_file(a, &x, &nx)) return false;
  if (!read_file(b, &y, &ny)) {
    free(x);
    return false;
  }
  const bool equal = nx == ny && nx && !memcmp(x, y, nx);
  free(x);
  free(y);
  return equal;
}

typedef struct { char names[3][200], paths[3][PATH_MAX]; } settle_files_t;

static uint64_t settle_now(void *context) {
  (void)context;
  return gsp_sim_bridge_time_ms();
}

static uint32_t settle_phase(void *context) {
  (void)context;
  const mosaico_state_t *state = mosaico_rt_state();
  const uint8_t fields[] = {state->mode, state->style[state->mode], state->boot_stage,
                            state->prov_step, state->panel_open, state->off,
                            state->lang_en, state->onboarded};
  uint32_t result = 2166136261u;
  for (size_t i = 0; i < sizeof fields; i++) result = (result ^ fields[i]) * 16777619u;
  return result;
}

static bool settle_wait(void *context, uint32_t ms) {
  (void)context;
  return run_for(ms);
}

static bool settle_take(void *context, unsigned slot) {
  return capture(((settle_files_t *)context)->names[slot]);
}

static bool settle_equal(void *context, unsigned first, unsigned second) {
  settle_files_t *files = context;
  return files_equal(files->paths[first], files->paths[second]);
}

static bool settle_publish(void *context, unsigned slot) {
  settle_files_t *files = context;
  return rename(files->paths[slot], files->paths[0]) == 0;
}

static bool settle_capture(const char *name, uint32_t at) {
  settle_files_t files;
  snprintf(files.names[0], sizeof files.names[0], "%s", name);
  for (unsigned i = 1; i < 3; i++)
    snprintf(files.names[i], sizeof files.names[i], "%s.settling-%u", name, i);
  for (unsigned i = 0; i < 3; i++)
    snprintf(files.paths[i], sizeof files.paths[i], "%s/%s.rgb565", s_out, files.names[i]);
  const mosaico_sim_capture_ops_t ops = {settle_now, settle_phase, settle_wait,
                                         settle_take, settle_equal, settle_publish};
  const uint64_t start = gsp_sim_bridge_time_ms();
  const mosaico_sim_capture_result_t result =
      mosaico_sim_capture_settle(&ops, &files, s_capture_deadline, SETTLE_POLL_MS);
  for (unsigned i = 1; i < 3; i++) remove(files.paths[i]);
  if (result == MOSAICO_SIM_CAPTURE_ERROR) return false;
  runtime_driver_log("%s %s (timeline %u ms) after %lu ms%s",
                     result == MOSAICO_SIM_CAPTURE_SETTLED ? "settled" : "unsettled",
                     name, (unsigned)at,
                     (unsigned long)(gsp_sim_bridge_time_ms() - start),
                     result == MOSAICO_SIM_CAPTURE_PHASE_CHANGED ? " (phase changed)" :
                     result == MOSAICO_SIM_CAPTURE_DEADLINE ? " (capture deadline)" : "");
  return true;
}

static const struct {
  const char *name;
  mosaico_rt_voice_status_t status;
} k_voice[] = {
    {"offline", MOSAICO_RT_VOICE_OFFLINE},     {"connecting", MOSAICO_RT_VOICE_CONNECTING},
    {"activation", MOSAICO_RT_VOICE_ACTIVATION}, {"ready", MOSAICO_RT_VOICE_READY},
    {"listening", MOSAICO_RT_VOICE_LISTENING}, {"processing", MOSAICO_RT_VOICE_PROCESSING},
    {"speaking", MOSAICO_RT_VOICE_SPEAKING},   {"user", MOSAICO_RT_VOICE_USER_TEXT},
    {"assistant", MOSAICO_RT_VOICE_ASSISTANT_TEXT}, {"error", MOSAICO_RT_VOICE_ERROR},
    {"wake", MOSAICO_RT_VOICE_WAKE},
};

/* Both driver modes inject the same voice-service events; neither simulates
 * microphone capture or changes the platform's audio-start result. */
static bool voice_step(const char *cmd) {
  char name[24];
  int used = 0;
  if (sscanf(cmd + 6, "%23s%n", name, &used) != 1) return false;
  const char *detail = cmd + 6 + used;
  while (*detail == ' ') detail++;
  for (size_t i = 0; i < sizeof k_voice / sizeof k_voice[0]; i++) {
    if (!strcmp(name, k_voice[i].name)) {
      runtime_pc_fixture_voice(k_voice[i].status);
      mosaico_rt_voice_event(k_voice[i].status, detail[0] ? detail : NULL);
      return poll_once();
    }
  }
  return false;
}

/* One command of the reference's timeline, as the reference ran it. */
static bool timeline_step(const char *cmd, uint32_t at, bool provisioned, bool *ended) {
  int a, b, c;
  char op, word[160];
  if (!strcmp(cmd, "boot")) {
    mosaico_gsp_runtime_boot(provisioned);
    runtime_driver_log("timeline %u: boot (provisioned %d)", (unsigned)at, provisioned);
    return poll_once();
  }
  if (!strcmp(cmd, "end")) {
    *ended = true;
    return true;
  }
  if (sscanf(cmd, "t480 %d %d %c", &a, &b, &op) == 3) return pointer(a, b, op != 'u');
  if (sscanf(cmd, "k %d %c", &a, &op) == 2)
    return runtime_driver_post_board_key((uint8_t)a, op == 'd') && poll_once();
  if (sscanf(cmd, "status %d %d", &a, &b) == 2) return runtime_pc_fixture_status(a, b);
  if (sscanf(cmd, "clock %d %d", &a, &b) == 2) return clock_step(a, b);
  if (sscanf(cmd, "battery %d %d", &a, &b) == 2) {
    if (!runtime_pc_fixture_battery(a)) return false;
    mosaico_rt_set_external_power(b != 0);
    return true;
  }
  if (sscanf(cmd, "battery %d", &a) == 1) return runtime_pc_fixture_battery(a);
  if (sscanf(cmd, "power %d", &a) == 1) {
    mosaico_rt_set_external_power(a != 0);
    return true;
  }
  if (sscanf(cmd, "prov %d", &a) == 1 && a >= 0 && a <= 4) {
    runtime_pc_prov_pause();
    runtime_pc_fixture_prov((uint8_t)a);
    mosaico_rt_prov_step((uint8_t)a, NULL);
    return poll_once();
  }
  if (sscanf(cmd, "nav %d %d", &a, &b) == 2) {
    runtime_driver_log("timeline %u: nav %d %d -> %d", (unsigned)at, a, b,
                       mosaico_rt_navigate((uint8_t)a, (uint8_t)b));
    return poll_once();
  }
  if (sscanf(cmd, "sounds %d", &a) == 1) {
    mosaico_rt_set_ui_sounds(a != 0);
    return true;
  }
  if (!strcmp(cmd, "guide")) {
    mosaico_rt_show_guide();
    return poll_once();
  }
  if (!strcmp(cmd, "o")) {
    mosaico_rt_set_off(!mosaico_rt_state()->off);
    return poll_once();
  }
  if (!strncmp(cmd, "voice ", 6)) return voice_step(cmd);
  if (sscanf(cmd, "capture %159s", word) == 1) return settle_capture(word, at);
  if (sscanf(cmd, "record %150s %d %d", word, &a, &c) == 3 && a > 0 && c > 0) {
    snprintf(s_film.name, sizeof s_film.name, "%s", word);
    s_film.every = (uint32_t)a;
    s_film.index = s_film.shot = 0;
    s_film.limit = (uint32_t)c;
    s_film.start = gsp_sim_bridge_time_ms();
    s_film.active = true;
    return poll_once();
  }
  return false;
}

static int run_timeline(const char *path) {
  bool provisioned = false, ended = false;
  size_t next = 0;
  while (next < s_step_count && !strncmp(s_steps[next].cmd, "provisioned ", 12)) {
    provisioned = atoi(s_steps[next].cmd + 12) != 0;
    next++;
  }
  runtime_pc_fixture_corpus(provisioned);
  const char *reason = NULL;
  esp_gsp_err_t err = mosaico_gsp_ui_init(s_ui);
  if (err == ESP_GSP_OK) err = mosaico_gsp_runtime_start(s_ui, runtime_driver_product(), &reason);
  if (err != ESP_GSP_OK) {
    fprintf(stderr, "runtime_driver: the runtime did not start (%d): %s\n", err, reason ? reason : "");
    return 1;
  }
  if (!run_for(20)) return 1;
  runtime_driver_log("timeline %s: %zu steps, provisioned %d", path, s_step_count, provisioned);
  const uint64_t base = gsp_sim_bridge_time_ms();
  for (; next < s_step_count && !ended; next++) {
    const step_t *step = &s_steps[next];
    const uint64_t due = base + step->at;
    const uint64_t now = gsp_sim_bridge_time_ms();
    if (due > now && !run_for((uint32_t)(due - now))) return 1;
    /* Probe time is wall time, including the render fence and screenshot I/O.
     * It must never consume the next timeline command's scheduled interval. */
    s_capture_deadline = due + SETTLE_MAX_MS;
    if (next + 1 < s_step_count) {
      const uint64_t next_due = base + s_steps[next + 1].at;
      if (next_due < s_capture_deadline) s_capture_deadline = next_due;
    }
    if (!timeline_step(step->cmd, step->at, provisioned, &ended)) {
      fprintf(stderr, "runtime_driver: timeline step at %u ms failed: %s\n", (unsigned)step->at,
              step->cmd);
      return 1;
    }
  }
  while (s_film.active) {
    if (!poll_once()) return 1;
  }
  return 0;
}

/* A FIFO can be idle or contain only part of a command. Keep the bridge on
 * this thread while waiting: callbacks and timers are dispatched by poll,
 * not by the simulator's rendering thread. stdio retains buffered commands;
 * clear its transient error after a nonblocking read would wait. */
static int read_command(FILE *script, char line[LINE], bool interactive) {
  size_t used = 0;
  if (interactive && !poll_once()) return -1;
  for (;;) {
    const int c = fgetc(script);
    if (c == EOF) {
      if (ferror(script)) {
        const int error = errno;
        clearerr(script);
        if (error == EINTR) continue;
        if (interactive && (error == EAGAIN || error == EWOULDBLOCK)) {
          if (!poll_once()) return -1;
          continue;
        }
        return -1;
      }
      line[used] = 0;
      return used ? 1 : 0;
    }
    if (c == '\n') {
      line[used] = 0;
      return 1;
    }
    if (used == LINE - 1) {
      fprintf(stderr, "runtime_driver: command exceeds %u bytes\n", LINE - 1u);
      return -1;
    }
    line[used++] = (char)c;
  }
}

int main(int argc, char **argv) {
  const char *endpoint = NULL, *api = NULL, *script_path = NULL, *timeline = NULL;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--endpoint") && i + 1 < argc) endpoint = argv[++i];
    else if (!strcmp(argv[i], "--test-product")) s_test_product = true;
    else if (!strcmp(argv[i], "--api") && i + 1 < argc) api = argv[++i];
    else if (!strcmp(argv[i], "--timeline") && i + 1 < argc) timeline = argv[++i];
    else if (!script_path) script_path = argv[i];
    else if (!s_out) s_out = argv[i];
    else script_path = NULL;
  }
  if (timeline && script_path && !s_out) {
    s_out = script_path;   /* --timeline <file> <output dir> */
    script_path = NULL;
  }
  if (!endpoint || !api || (!script_path == !timeline) || !s_out || s_out[0] != '/') {
    fprintf(stderr, "usage: %s --endpoint tcp://127.0.0.1:PORT --api SOCKET "
                    "(<script> | --timeline <file>) <absolute output dir>\n",
            argv[0]);
    return 2;
  }
  if (timeline && !load_timeline(timeline)) {
    fprintf(stderr, "runtime_driver: cannot read the timeline %s\n", timeline);
    return 2;
  }
  FILE *script = timeline ? NULL : fopen(script_path, "r");
  bool interactive = false;
  if (script) {
    struct stat info;
    if (fstat(fileno(script), &info) != 0) return 2;
    interactive = S_ISFIFO(info.st_mode);
    if (interactive) {
      const int flags = fcntl(fileno(script), F_GETFL);
      if (flags < 0 || fcntl(fileno(script), F_SETFL, flags | O_NONBLOCK) < 0) {
        fprintf(stderr, "runtime_driver: cannot make command FIFO nonblocking\n");
        fclose(script);
        return 2;
      }
    }
  }
  mkdir(s_out, 0755);
  char path[PATH_MAX];
  snprintf(path, sizeof path, "%s/events.log", s_out);
  s_log = fopen(path, "w");
  snprintf(path, sizeof path, "%s/frames.json", s_out);
  s_frames = fopen(path, "w");
  if ((!script && !timeline) || !s_log || !s_frames || !api_open(api)) {
    fprintf(stderr, "runtime_driver: cannot open the script, the output or the API channel\n");
    return 2;
  }
  fputs("[", s_frames);
  if (gsp_sim_bridge_open(endpoint, &s_ui) != ESP_GSP_OK) return 1;
  s_t0 = gsp_sim_bridge_time_ms();
  mosaico_ui_gsp_set_trace(trace);
  if (timeline) {
    const int code = run_timeline(timeline);
    fputs("\n]\n", s_frames);
    fclose(s_frames);
    fclose(s_log);
    gsp_sim_bridge_close(s_ui);
    close(s_api);
    return code;
  }
  const char *reason = NULL;
  int status = 0;
  esp_gsp_err_t err = mosaico_gsp_ui_init(s_ui);
  if (err == ESP_GSP_OK) {
    const mosaico_product_descriptor_t *product = runtime_driver_product();
#ifdef MOSAICO_PRODUCT_DESCRIPTOR_GETTER
#ifdef MOSAICO_PRODUCT_BOARD_CONFIG_GETTER
    if (!s_test_product) {
      const mosaico_board_config_t *board = MOSAICO_PRODUCT_BOARD_CONFIG_GETTER();
      if (board) (void)mosaico_board_start_ex(board);
    } else
#endif
    if (product) {
      mosaico_board_config_t board = MOSAICO_BOARD_CONFIG_INIT(product);
      (void)mosaico_board_start_ex(&board);
    }
    /* Product and chrome must describe the same deterministic PC clock. */
    mosaico_board_clock_snapshot_t clock;
    if (mosaico_board_clock_snapshot(&clock)) {
      mosaico_chrome_status_t chrome;
      mosaico_hw_chrome_status(&chrome);
      int old_minutes=clock.local_time.tm_hour*60+clock.local_time.tm_min;
      clock.unix_time += (chrome.hour*60+chrome.minute-old_minutes)*60;
      clock.local_time.tm_hour=chrome.hour;
      clock.local_time.tm_min=chrome.minute;
      mosaico_board_sim_set_clock(&clock,true);
    }
    mosaico_gsp_runtime_set_board_pump(
        (mosaico_gsp_board_pump_t)(void (*)(uint32_t))(void *)mosaico_board_sim_pump_events,
        NULL);
#endif
    err = mosaico_gsp_runtime_start(s_ui, product, &reason);
  }
  if (err != ESP_GSP_OK) {
    fprintf(stderr, "runtime_driver: the runtime did not start (%d): %s\n", err, reason ? reason : "");
    status = 1;
  } else {
    runtime_driver_log("runtime started on the system scene (%s product)",
                       s_test_product ? "test" : (runtime_driver_product() ? "manifest" : "placeholder"));
    if (!run_for(20)) status = 1;
  }
  char line[LINE];
  unsigned number = 0;
  while (!status) {
    const int ready = read_command(script, line, interactive);
    if (ready <= 0) {
      if (ready < 0) {
        fprintf(stderr, "runtime_driver: %s:%u cannot read command\n", script_path, number + 1);
        status = 1;
      }
      break;
    }
    number++;
    line[strcspn(line, "\r\n")] = 0;
    if (!line[0] || line[0] == '#') continue;
    if (!execute(line)) {
      fprintf(stderr, "runtime_driver: %s:%u failed\n", script_path, number);
      status = 1;
    }
  }
  fclose(script);
  fputs("\n]\n", s_frames);
  fclose(s_frames);
  fclose(s_log);
  gsp_sim_bridge_close(s_ui);
  close(s_api);
  return status;
}
