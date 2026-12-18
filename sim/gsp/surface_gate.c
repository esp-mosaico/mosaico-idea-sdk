/* The surface gate's backend (tools/gsp_surface_gate.py): the GSP
 * implementation of the seam's larger surfaces (src/gsp/mosaico_ui_gsp_*.c) as
 * a backend of the pinned GSP simulator, driven by a script of seam calls, one
 * per line (a line starting with '#' is a comment):
 *   theme <0xRRGGBB>             mosaico_ui_apply_theme()
 *   lang zh|en                   the language of static copy
 *   status <0|1>                 mosaico_ui_status_show()
 *   status_sample <hour> <minute> <wifi_online> <wifi_connecting>
 *                 <ai_ready> <ai_connecting> <battery_pct> <external_power>
 *                                one mosaico_ui_status_update() sample; an
 *                                hour or minute of -1 is an unknown clock and
 *                                a battery of -1 an unknown level
 *   status_poll                  mosaico_ui_status_update(NULL, visible)
 *   status_name <text>           the rest of the line
 *   status_name_hide
 *   status_transparent <0|1>     mosaico_ui_status_transparent(); the bar's
 *                                fill must then show exactly when opaque
 *   boot_model <step> <identity_ready>
 *                                the mosaico_ui_boot_t the boot calls below
 *                                pass (with the language and the theme accent)
 *   boot_form
 *                                _prov_step() with that model
 *   boot_identity <ssid>         mosaico_ui_boot_set_identity() with the SoftAP
 *                                payload WIFI:T:nopass;S:<ssid>;;
 *   boot_retry_hide | boot_breathe_stop | boot_theme
 *                                the language switches, in the current language
 *   boot_show | boot_hide <ms>
 *   guide_accent | guide_show | guide_hide
 *   guide_render <step> <right_edge>
 *   guide_practice <offset> <right_edge> <feedback 0..2> <ready>
 *   guide_complete | guide_idle <offset>
 *   guide_key_fill <held_ms> | guide_key_release
 *   tap <x> <y>                  a tap through GSP's pointer input
 *   drag <x0> <y0> <x1> <y1>     a stroke through GSP's pointer input
 *   advance <ms> | capture <name>
 *
 * The command line, the simulator's channels, the pointer input and the
 * script loop are gate_sim.c's. `advance <ms>` waits that many frames and runs
 * the GSP UI's tick; `capture <name>` fences the render (esp_gsp_flush) and
 * saves a raw RGB565 screenshot. A transition is replayed once per sample for
 * the motion sheets. */
#include <stdio.h>
#include <string.h>

#include "gate_runtime_stubs.h"
#include "gate_sim.h"
#include "mosaico_spec.h"
#include "mosaico_ui_gsp.h"
#include "mosaico_system_gsp.h"

static mosaico_rgb_t s_accent = MOSAICO_SPEC_COLOR_ACTIVITY_DEMO;
static bool s_lang_en, s_status_visible;
static mosaico_ui_boot_t s_boot;
/* events.txt: what the surfaces reported (runtime_ui_event()), with the
 * gate's time; the gate checks what its taps raised. */
static FILE *s_events;

static bool advance(uint32_t ms) {
  if (!gate_sim_wait(ms)) return false;
  gate_now += ms;
  /* The GSP UI's own deadlines (the boot overlay's fade-out), as the device's
   * 10 ms tick runs them. */
  mosaico_ui_gsp_tick(gate_now);
  return gate_sim_settle();
}

static void record_event(mosaico_ui_event_t event, int32_t arg) {
  static const struct { mosaico_ui_event_t event; const char *name; } k_names[] = {
    {MOSAICO_UI_EV_LANG_SELECT, "LANG_SELECT"}, {MOSAICO_UI_EV_PROV_PRIMARY, "PROV_PRIMARY"},
    {MOSAICO_UI_EV_PROV_RETRY, "PROV_RETRY"},
    {MOSAICO_UI_EV_BOOT_HIDDEN, "BOOT_HIDDEN"}, {MOSAICO_UI_EV_GUIDE_NEXT, "GUIDE_NEXT"},
    {MOSAICO_UI_EV_GUIDE_SKIP, "GUIDE_SKIP"},
  };
  const char *name = "OTHER";
  for (unsigned i = 0; i < sizeof k_names / sizeof k_names[0]; i++)
    if (k_names[i].event == event) name = k_names[i].name;
  if (s_events) fprintf(s_events, "%u %s %d\n", (unsigned)gate_now, name, (int)arg);
}

/* GSP's events (the scene's `call` actions), routed as the runtime routes them. */
static void on_event(esp_gsp_handle_t ui, const esp_gsp_event_t *event, void *ctx) {
  (void)ui;
  (void)ctx;
  mosaico_ui_gsp_event(event);
}

/* The boot overlay's and the guide's seam calls (the header lists them). */
static bool execute_flow(const char *line, const char *args) {
  int a = 0, b = 0, c = 0, d = 0;
  s_boot.lang_en = s_lang_en;
  s_boot.accent = s_accent;
  if (!strcmp(line, "boot_form") && !*args) {
    mosaico_ui_boot_form(&s_boot);
  } else if (!strcmp(line, "boot_identity") && *args) {
    char payload[96];
    snprintf(payload, sizeof payload, "WIFI:T:nopass;S:%s;;", args);
    if (!mosaico_ui_boot_set_identity(args, payload)) return false;
  } else if (!strcmp(line, "boot_retry_hide") && !*args) {
    mosaico_ui_boot_retry_hide();
  } else if (!strcmp(line, "boot_breathe_stop") && !*args) {
    mosaico_ui_boot_breathe_stop();
  } else if (!strcmp(line, "boot_theme") && !*args) {
    mosaico_ui_boot_theme(s_accent);
  } else if (!strcmp(line, "boot_show") && !*args) {
    mosaico_ui_boot_show();
  } else if (!strcmp(line, "boot_hide") && sscanf(args, "%d", &a) == 1) {
    mosaico_ui_boot_hide((uint16_t)a);
  } else if (!strcmp(line, "guide_accent") && !*args) {
    mosaico_ui_guide_accent(s_accent);
  } else if (!strcmp(line, "guide_show") && !*args) {
    mosaico_ui_guide_show();
  } else if (!strcmp(line, "guide_hide") && !*args) {
    mosaico_ui_guide_hide();
  } else if (!strcmp(line, "guide_render") && sscanf(args, "%d %d", &a, &b) == 2) {
    mosaico_ui_guide_render((uint8_t)a, s_lang_en, b != 0);
  } else if (!strcmp(line, "guide_practice") && sscanf(args, "%d %d %d %d", &a, &b, &c, &d) == 4) {
    mosaico_ui_guide_practice((int8_t)a, b != 0, (mosaico_ui_guide_fb_t)c, d != 0, s_lang_en);
  } else if (!strcmp(line, "guide_complete") && !*args) {
    mosaico_ui_guide_complete(s_lang_en);
  } else if (!strcmp(line, "guide_key_fill") && sscanf(args, "%d", &a) == 1) {
    mosaico_ui_guide_key_fill((uint32_t)a);
  } else if (!strcmp(line, "guide_key_release") && !*args) {
    mosaico_ui_guide_key_release();
  } else {
    return false;
  }
  return true;
}

static bool execute(char *line, char *args) {
  int a = 0, b = 0;
  bool f = false;
  if (!strcmp(line, "theme") && sscanf(args, "%x", (unsigned *)&a) == 1) {
    /* The status bar takes the accent in each sample, not from the theme call,
     * which belongs to the chrome surfaces; the two sides stay symmetric. */
    s_accent = (mosaico_rgb_t)a;
    /* mosaico_ui_apply_theme(): the accent token, which the language pill
     * follows. */
    mosaico_ui_apply_theme(s_accent);
  } else if (!strcmp(line, "lang") && (!strcmp(args, "zh") || !strcmp(args, "en"))) {
    s_lang_en = !strcmp(args, "en");
    mosaico_ui_gsp_chrome_apply_language(s_lang_en);
  } else if (!strcmp(line, "status") && gate_sim_flag(args, &f)) {
    s_status_visible = f;
    mosaico_ui_status_show(f);
  } else if (!strcmp(line, "status_sample")) {
    int hour, minute, online, connecting, ready, ai_connecting, battery, power;
    if (sscanf(args, "%d %d %d %d %d %d %d %d", &hour, &minute, &online, &connecting, &ready,
               &ai_connecting, &battery, &power) != 8)
      return false;
    const mosaico_ui_status_t sample = {
        .hour = (int8_t)hour, .minute = (int8_t)minute,
        .wifi_online = online != 0, .wifi_connecting = connecting != 0,
        .ai_ready = ready != 0, .ai_connecting = ai_connecting != 0,
        .battery_pct = (int8_t)battery, .external_power = power != 0, .accent = s_accent};
    mosaico_ui_status_update(&sample, s_status_visible);
  } else if (!strcmp(line, "status_poll") && !*args) {
    mosaico_ui_status_update(NULL, s_status_visible);
  } else if (!strcmp(line, "status_name") && *args) {
    mosaico_ui_status_name_show(args);
  } else if (!strcmp(line, "status_name_hide") && !*args) {
    mosaico_ui_status_name_hide();
  } else if (!strcmp(line, "status_transparent") && gate_sim_flag(args, &f)) {
    mosaico_ui_status_transparent(f);
    bool fill = f;
    if (!gate_sim_settle() ||
        gsp_system_status_fill_get_visible(gate_ui, &fill) != ESP_GSP_OK || fill == f) {
      fprintf(stderr, "surface_gate: the status bar's fill does not follow transparent %d\n", f);
      return false;
    }
  } else if (!strcmp(line, "boot_model")) {
    int step, identity;
    if (sscanf(args, "%d %d", &step, &identity) != 2) return false;
    s_boot = (mosaico_ui_boot_t){.prov_step = (uint8_t)step, .identity_ready = identity != 0};
  } else if (!strncmp(line, "boot_", 5) || !strncmp(line, "guide_", 6)) {
    if (!execute_flow(line, args)) {
      fprintf(stderr, "surface_gate: invalid command: %s %s\n", line, args);
      return false;
    }
  } else if (!strcmp(line, "tap") && sscanf(args, "%d %d", &a, &b) == 2) {
    return gate_sim_tap(a, b);
  } else if (!strcmp(line, "drag")) {
    int x0, y0, x1, y1;
    if (sscanf(args, "%d %d %d %d", &x0, &y0, &x1, &y1) != 4) return false;
    return gate_sim_drag(x0, y0, x1, y1);
  } else if (!strcmp(line, "advance") && sscanf(args, "%d", &a) == 1 && a >= 0) {
    return advance((uint32_t)a);
  } else if (!strcmp(line, "capture") && *args) {
    return gate_sim_capture(args);
  } else {
    fprintf(stderr, "surface_gate: invalid command: %s %s\n", line, args);
    return false;
  }
  return gate_sim_poll();
}

/* The surfaces alone, as the chrome gate builds the chrome: the Home stage
 * and the control centre stay closed, and the status bar writes through the
 * bound handle. */
static bool build(esp_gsp_handle_t ui) {
  const mosaico_ui_init_t init = {.accent = s_accent, .lang_en = false,
                                  .mode_count = MOSAICO_UI_GSP_DOT_COUNT};
  bool ok = true;
  mosaico_ui_gsp_bind(ui);
  if (!mosaico_ui_gsp_chrome_build(ui, &init)) {
    fprintf(stderr, "surface_gate: the running bundle is not the system scene\n");
    ok = false;
  }
  /* The guide, then the boot overlay, as mosaico_ui_build() builds them. */
  if (ok && (!mosaico_ui_gsp_guide_build(ui, &init) || !mosaico_ui_gsp_boot_build(ui, &init))) {
    fprintf(stderr, "surface_gate: the running bundle has no boot overlay or guide\n");
    ok = false;
  }
  /* mosaico_runtime_init.c builds the status bar last, above every other
   * surface; the scene already holds it there. */
  mosaico_ui_status_build();
  s_events = gate_sim_output("events.txt");
  gate_ui_event_hook = record_event;
  return ok && esp_gsp_on_event(ui, on_event, NULL) == ESP_GSP_OK;
}

static void finish(void) {
  if (s_events) fclose(s_events);
}

int main(int argc, char **argv) {
  static const gate_sim_t gate = {.name = "surface_gate", .build = build, .advance = advance,
                                  .execute = execute, .finish = finish};
  return gate_sim_main(argc, argv, &gate);
}
