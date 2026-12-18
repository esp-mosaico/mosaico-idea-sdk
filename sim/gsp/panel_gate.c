/* The panel gate's backend (tools/gsp_panel_gate.py): the GSP implementation
 * of the control centre (src/gsp/mosaico_ui_gsp_panel.c) as a backend of the
 * pinned GSP simulator, driven by a script of seam calls, one per line (a line
 * starting with '#' is a comment). The model is the runtime's
 * mosaico_ui_panel_t, which the commands edit:
 *   theme <0xRRGGBB>          the model's accent (the runtime's theme accent)
 *   lang zh|en                the runtime's language switch: the reset label,
 *                             the sounds button and a refresh
 *   set <field> <value>       a model field: brightness, volume (0 muted),
 *                             sounds, haptic, sleep (the auto-sleep option,
 *                             0 never .. 5 30 min), managed (1: the product
 *                             manages sleep), appearance (0: the product owns
 *                             the mode's style navigation), styles (the
 *                             mode's style count), style (the selected one),
 *                             wifi (0 offline, 1 connecting, 2 online), ai
 *                             (0 not ready, 1 connecting, 2 ready), binding
 *   stylename <i> <text>      the name of style i (the rest of the line)
 *   note <text>               a notification recorded (the rest of the line):
 *                             the newest first, five at most
 *   refresh | sound           mosaico_ui_panel_refresh(), _sound()
 *   open                      mosaico_ui_panel_move(), as the lock key or a
 *                             control moves the sheet (not from a drag)
 *   close                     the runtime's close from any page
 *   page <n>                  the runtime's page change: leave_page, then
 *                             show_page with the model's page n
 *   nav <n> <x> <y>           a row that routes to page n, tapped at (x, y)
 *   back <n> <x> <y>          Back, tapped at (x, y), to the parent page n
 *   navframes | backframes <n> <x> <y> <name> <count>
 *                             nav and back, saving the transition's frames
 *   closeframes <name> <count>  close, saving the transition's frames
 *   scroll <n> <y> <x0> <y0> <x1> <y1>
 *                             page n's list stroked from (x0, y0) to (x1, y1)
 *                             (y: where it lands, -1 its end)
 *   home                      mosaico_ui_panel_home()
 *   hold <0|1> | fill <ms>    the factory-reset hold and its fill
 *   snap <value>              mosaico_ui_panel_slider_snap()
 *   hint <0|1>                what the runtime's tick allows the handle
 *   tap <x> <y> | drag <x0> <y0> <x1> <y1> | press <x> <y> <ms> <x1> <y1>
 *                             pointer input: a tap, a stroke, a press held ms
 *                             and released at (x1, y1)
 *   frames <name> <count>     the next frames as GSP shows them
 *   advance <ms> | capture <name>
 *
 * The command line, the simulator's channels, the pointer input and the
 * script loop are gate_sim.c's. `advance <ms>` waits that many frames and runs
 * the GSP UI's tick and the stage's every 10 ms, as the device's runtime
 * timer does; `capture <name>` fences the render (esp_gsp_flush), saves a raw
 * RGB565 screenshot and records the view GSP has (view.txt: the drawer's
 * visibility and open state, the detail layer's and its pages', the Home
 * page flow's page). The rows and Back only report (the scene's calls), so
 * `nav` and `back` tap them through GSP's pointer input and the gate answers
 * as the runtime does: the page a route names or Back's parent is shown
 * (mosaico_ui_panel_show_page()). `close` is the runtime's close from any
 * page (chrome_panel_set(false)): the main page, home, then the move. GSP
 * reports the taps as the runtime would receive them (events.txt), and every
 * pointer sample reaches the seam through the pointer observer, as the
 * runtime's GSP entry hands it. `frames <name> <count>` saves each of the next
 * count frames that differs from the one before (<name>_<frame>.rgb565), and
 * `navframes` and `backframes` tap a row or Back and `closeframes` closes as
 * the runtime does, saving every frame of the transition. */
#include <stdio.h>
#include <string.h>

#include "gate_runtime_stubs.h"
#include "gate_sim.h"
#include "mosaico_spec.h"
#include "mosaico_ui_gsp.h"
#include "mosaico_system_gsp.h"

enum { NOTES = 5, NOTE_BYTES = 120, TICK_MS = 10, FRAME_BYTES = 480 * 480 * 2 };

/* events.txt: what the control centre reported (runtime_ui_event()), with
 * the gate's time; the gate checks what its taps, holds and moves raised.
 * view.txt: what GSP shows at each capture. */
static FILE *s_events, *s_view;
static bool s_open;
static char s_notes[NOTES][NOTE_BYTES];
/* A product's style names: product text, drawn in the conversation font. */
static char s_styles[MOSAICO_UI_PANEL_STYLES][MOSAICO_UI_PANEL_STYLE_BYTES] = {
    "经典", "极简", "Night sky"};
static mosaico_ui_panel_t s_model = {
  .wifi_setup = true, .ai_setup = true,
    .page = MOSAICO_UI_PANEL_MAIN, .brightness = 100, .volume = 45, .sounds = true,
    .haptic = true, .sleep_configurable = true, .sleep_option = 2,
    .appearance = true, .style_count = 3, .style = 0,
    .style_names = (const char (*)[MOSAICO_UI_PANEL_STYLE_BYTES])s_styles,
    .notifications = (const char (*)[NOTE_BYTES])s_notes,
    .accent = MOSAICO_SPEC_COLOR_ACTIVITY_DEMO};

/* The page Back returns to, as the runtime's chrome_panel_back() has it. */
static const uint8_t k_parent[] = {
  [MOSAICO_UI_PANEL_MAIN] = MOSAICO_UI_PANEL_MAIN,
  [MOSAICO_UI_PANEL_CONNECTION] = MOSAICO_UI_PANEL_MAIN,
  [MOSAICO_UI_PANEL_SETTINGS] = MOSAICO_UI_PANEL_MAIN,
  [MOSAICO_UI_PANEL_WIFI] = MOSAICO_UI_PANEL_CONNECTION,
  [MOSAICO_UI_PANEL_AI] = MOSAICO_UI_PANEL_CONNECTION,
  [MOSAICO_UI_PANEL_BRIGHTNESS] = MOSAICO_UI_PANEL_SETTINGS,
  [MOSAICO_UI_PANEL_VOLUME] = MOSAICO_UI_PANEL_SETTINGS,
  [MOSAICO_UI_PANEL_SLEEP] = MOSAICO_UI_PANEL_SETTINGS,
  [MOSAICO_UI_PANEL_LANGUAGE] = MOSAICO_UI_PANEL_SETTINGS,
  [MOSAICO_UI_PANEL_NOTIFICATIONS] = MOSAICO_UI_PANEL_MAIN,
  [MOSAICO_UI_PANEL_RESET] = MOSAICO_UI_PANEL_SETTINGS,
  [MOSAICO_UI_PANEL_APPEARANCE] = MOSAICO_UI_PANEL_SETTINGS,
  [MOSAICO_UI_PANEL_CLAW] = MOSAICO_UI_PANEL_CONNECTION,
};

/* The detail pages' layers, in mosaico_ui_panel_page_t order from CONNECTION. */
static esp_err_t (*const k_page_visible[])(esp_gsp_handle_t, bool *) = {
  gsp_system_panel_page_connection_get_visible, gsp_system_panel_page_settings_get_visible,
  gsp_system_panel_page_wifi_get_visible, gsp_system_panel_page_ai_get_visible,
  gsp_system_panel_page_brightness_get_visible, gsp_system_panel_page_volume_get_visible,
  gsp_system_panel_page_sleep_get_visible, gsp_system_panel_page_language_get_visible,
  gsp_system_panel_page_notes_get_visible, gsp_system_panel_page_reset_get_visible,
  gsp_system_panel_page_appearance_get_visible, gsp_system_panel_page_claw_get_visible,
};
_Static_assert(sizeof k_page_visible / sizeof k_page_visible[0] == MOSAICO_UI_PANEL_CLAW,
               "one layer per detail page");

/* One step of GSP time: the frame, the bridge's events, and at every 10 ms
 * the GSP UI's tick and the stage's (the drawer's settle, the reset hold's
 * heartbeat, the Home page flow's watch). */
static bool step(uint32_t ms) {
  if (!gate_sim_wait(ms)) return false;
  const uint32_t before = gate_now;
  gate_now += ms;
  if (!gate_sim_poll()) return false;
  if (gate_now / TICK_MS != before / TICK_MS) {
    mosaico_ui_gsp_tick(gate_now);
    mosaico_ui_stage_tick(gate_now);
  }
  return true;
}

/* GSP time in the runtime's 10 ms steps. */
static bool advance(uint32_t ms) {
  while (ms) {
    const uint32_t chunk = ms < TICK_MS ? ms : TICK_MS;
    if (!step(chunk)) return false;
    ms -= chunk;
  }
  return gate_sim_settle();
}

static void show_page(int page) {
  s_model.page = (uint8_t)page;
  mosaico_ui_panel_show_page(&s_model);
}

static void record_event(mosaico_ui_event_t event, int32_t arg) {
  static const struct { mosaico_ui_event_t event; const char *name; } k_names[] = {
    {MOSAICO_UI_EV_PANEL_ROUTE, "PANEL_ROUTE"}, {MOSAICO_UI_EV_PANEL_CLOSE, "PANEL_CLOSE"},
    {MOSAICO_UI_EV_PANEL_BACK, "PANEL_BACK"}, {MOSAICO_UI_EV_PANEL_SOUND_TOGGLE, "SOUND_TOGGLE"},
    {MOSAICO_UI_EV_PANEL_HAPTIC_TOGGLE, "HAPTIC_TOGGLE"},
    {MOSAICO_UI_EV_PANEL_LANGUAGE, "PANEL_LANGUAGE"}, {MOSAICO_UI_EV_PANEL_SLEEP_NOW, "SLEEP_NOW"},
    {MOSAICO_UI_EV_PANEL_STYLE, "PANEL_STYLE"}, {MOSAICO_UI_EV_PANEL_SLIDER, "SLIDER"},
    {MOSAICO_UI_EV_PANEL_WIFI_SETUP, "WIFI_SETUP"}, {MOSAICO_UI_EV_PANEL_AI_CONNECT, "AI_CONNECT"},
    {MOSAICO_UI_EV_RESET_PRESS, "RESET_PRESS"}, {MOSAICO_UI_EV_RESET_HOLDING, "RESET_HOLDING"},
    {MOSAICO_UI_EV_RESET_RELEASE, "RESET_RELEASE"}, {MOSAICO_UI_EV_RESET_CANCEL, "RESET_CANCEL"},
    {MOSAICO_UI_EV_PANEL_SETTLED, "PANEL_SETTLED"},
    {MOSAICO_UI_EV_NAV_PANEL_RELEASED, "NAV_PANEL_RELEASED"},
    {MOSAICO_UI_EV_NAV_MODE_COMMITTED, "NAV_MODE_COMMITTED"},
    {MOSAICO_UI_EV_NAV_MODE_REBOUNDED, "NAV_MODE_REBOUNDED"},
  };
  const char *name = "OTHER";
  for (unsigned i = 0; i < sizeof k_names / sizeof k_names[0]; i++)
    if (k_names[i].event == event) name = k_names[i].name;
  if (s_events) fprintf(s_events, "%u %s %d\n", (unsigned)gate_now, name, (int)arg);
  /* The runtime answers a route and Back with the page it shows
   * (runtime_panel_event(), chrome_panel_back()). */
  if (event == MOSAICO_UI_EV_PANEL_ROUTE && arg > MOSAICO_UI_PANEL_MAIN &&
      arg <= MOSAICO_UI_PANEL_CLAW)
    show_page(arg);
  else if (event == MOSAICO_UI_EV_PANEL_BACK)
    show_page(k_parent[s_model.page]);
}

/* What reaches the seam from GSP, in the backend's log. */
static void trace_line(const char *line) {
  fprintf(stderr, "panel_gate: %u %s\n", (unsigned)gate_now, line);
}

/* GSP's events (the scene's `call` actions), routed as the runtime routes them. */
static void on_event(esp_gsp_handle_t ui, const esp_gsp_event_t *event, void *ctx) {
  (void)ui;
  (void)ctx;
  mosaico_ui_gsp_event(event);
}

/* Every pointer sample GSP is about to route, as mosaico_gsp_runtime_entry.c
 * hands it to the seam. */
static void on_pointer(esp_gsp_handle_t ui, int32_t x, int32_t y, bool pressed, void *ctx) {
  (void)ui;
  (void)ctx;
  mosaico_ui_gsp_pointer(x, y, pressed, gate_now);
}

/* A press held for ms, the finger resting (a sample every 10 ms, as a
 * panel reports it), then released. */
static bool press_hold(int x, int y, int ms, int x1, int y1) {
  if (!gate_sim_feed(x, y, true) || !advance(10)) return false;
  for (int t = 10; t < ms; t += 10)
    if (!gate_sim_feed(x, y, true) || !advance(10)) return false;
  return gate_sim_feed(x1, y1, false) && advance(60);
}

/* The next count frames, one millisecond each, each saved when it differs
 * from the one before: a transition's frames as the simulator shows them. */
static bool frames(const char *name, int count) {
  static unsigned char previous[FRAME_BYTES], current[FRAME_BYTES];
  bool have = false;
  for (int i = 0; i < count; i++) {
    char file[160];
    snprintf(file, sizeof file, "%s_%03d.rgb565", name, i);
    if (!gate_sim_screenshot(file)) return false;
    FILE *in = gate_sim_input(file);
    const size_t got = in ? fread(current, 1, sizeof current, in) : 0;
    if (in) fclose(in);
    if (got != sizeof current) return false;
    if (have && !memcmp(current, previous, sizeof current)) gate_sim_remove(file);
    else memcpy(previous, current, sizeof previous);
    have = true;
    if (i + 1 < count && !step(1)) return false;
  }
  return true;
}

/* The runtime's close from any page (chrome_panel_set(false)): the main
 * page, home, then the move. */
static void close_panel(void) {
  s_open = false;
  if (s_model.page != MOSAICO_UI_PANEL_MAIN) show_page(MOSAICO_UI_PANEL_MAIN);
  mosaico_ui_panel_home();
  (void)mosaico_ui_panel_move(false, false, gate_now);
}

/* What GSP shows: the drawer (visible, open), the detail layer, which of its
 * page layers show (bit n-1 for page n) and the Home page flow's page. */
static bool record_view(const char *name) {
  bool drawer = false, open = false, detail = false;
  uint16_t home = 0;
  unsigned pages = 0;
  esp_gsp_handle_t ui = gate_ui;
  if (gsp_system_panel_get_visible(ui, &drawer) != ESP_GSP_OK ||
      esp_gsp_drawer_is_open(ui, GSP_SYSTEM_OBJ_KEY_PANEL, &open) != ESP_GSP_OK ||
      gsp_system_panel_detail_get_visible(ui, &detail) != ESP_GSP_OK ||
      esp_gsp_page_flow_get_page(ui, GSP_SYSTEM_OBJ_KEY_HOME, &home) != ESP_GSP_OK)
    return false;
  for (unsigned i = 0; i < MOSAICO_UI_PANEL_CLAW; i++) {
    bool shown = false;
    if (k_page_visible[i](ui, &shown) != ESP_GSP_OK) return false;
    if (shown) pages |= 1u << i;
  }
  fprintf(s_view, "%s drawer=%d open=%d detail=%d pages=%u home=%u\n", name, drawer, open, detail,
          pages, (unsigned)home);
  return true;
}

static bool set_field(const char *args) {
  char field[24];
  int value = 0;
  if (sscanf(args, "%23s %d", field, &value) != 2) return false;
  if (!strcmp(field, "brightness")) s_model.brightness = (uint8_t)value;
  else if (!strcmp(field, "volume")) s_model.volume = (uint8_t)value;
  else if (!strcmp(field, "sounds")) s_model.sounds = value != 0;
  else if (!strcmp(field, "haptic")) s_model.haptic = value != 0;
  else if (!strcmp(field, "sleep")) s_model.sleep_option = (uint8_t)value;
  else if (!strcmp(field, "managed")) s_model.sleep_configurable = value == 0;
  else if (!strcmp(field, "appearance")) s_model.appearance = value != 0;
  else if (!strcmp(field, "styles")) s_model.style_count = (uint8_t)value;
  else if (!strcmp(field, "style")) s_model.style = (uint8_t)value;
  else if (!strcmp(field, "wifi")) {
    s_model.wifi_online = value == 2;
    s_model.wifi_connecting = value == 1;
  } else if (!strcmp(field, "ai")) {
    s_model.ai_ready = value == 2;
    s_model.ai_connecting = value == 1;
  } else if (!strcmp(field, "binding")) s_model.binding = value != 0;
  else if (!strcmp(field, "claw")) s_model.claw_console = value != 0;
  /* The station page's line, as the runtime words it in each language. */
  else if (!strcmp(field, "address"))
    s_model.wifi_address = !value ? "" : s_model.lang_en ? "Open 10.18.40.42 in a browser"
                                                         : "浏览器打开 10.18.40.42";
  else if (!strcmp(field, "ai_claw")) s_model.ai_claw = value != 0;
  else return false;
  return true;
}

static bool execute(char *line, char *args) {
  int a = 0, b = 0, c = 0, d = 0, e = 0, g = 0;
  bool f = false;
  char name[96];
  if (!strcmp(line, "theme") && sscanf(args, "%x", (unsigned *)&a) == 1) {
    s_model.accent = (mosaico_rgb_t)a;
    mosaico_ui_apply_theme(s_model.accent);
  } else if (!strcmp(line, "lang") && (!strcmp(args, "zh") || !strcmp(args, "en"))) {
    s_model.lang_en = !strcmp(args, "en");
    mosaico_ui_panel_language(s_model.lang_en, false);
    mosaico_ui_panel_sound(s_model.sounds, s_model.lang_en);
    mosaico_ui_panel_refresh(&s_model);
  } else if (!strcmp(line, "set")) {
    return set_field(args);
  } else if (!strcmp(line, "note") && *args) {
    for (unsigned i = NOTES - 1; i > 0; i--) memcpy(s_notes[i], s_notes[i - 1], NOTE_BYTES);
    snprintf(s_notes[0], NOTE_BYTES, "%s", args);
    if (s_model.notification_count < NOTES) s_model.notification_count++;
  } else if (!strcmp(line, "stylename") && sscanf(args, "%d %n", &a, &b) == 1 && a >= 0 &&
             a < MOSAICO_UI_PANEL_STYLES) {
    snprintf(s_styles[a], sizeof s_styles[a], "%s", args + b);
  } else if (!strcmp(line, "refresh") && !*args) {
    mosaico_ui_panel_refresh(&s_model);
  } else if (!strcmp(line, "sound") && !*args) {
    mosaico_ui_panel_sound(s_model.sounds, s_model.lang_en);
  } else if (!strcmp(line, "open") && !*args) {
    s_open = true;
    (void)mosaico_ui_panel_move(true, false, gate_now);
  } else if (!strcmp(line, "close") && !*args) {
    close_panel();
  } else if (!strcmp(line, "closeframes") && sscanf(args, "%95s %d", name, &a) == 2 && a > 0) {
    /* The frame before, the close, and each frame after it. */
    char before[112];
    snprintf(before, sizeof before, "%s_before.rgb565", name);
    if (!gate_sim_screenshot(before)) return false;
    close_panel();
    return frames(name, a);
  } else if ((!strcmp(line, "navframes") || !strcmp(line, "backframes")) &&
             sscanf(args, "%d %d %d %95s %d", &a, &b, &c, name, &d) == 5 && d > 0) {
    /* A row or Back pressed for 30 frames and released, and each frame from
     * the press on; the gate answers the call as the runtime does. */
    char pressed[112];
    snprintf(pressed, sizeof pressed, "%s_press", name);
    return gate_sim_feed(b, c, true) && frames(pressed, 30) && gate_sim_feed(b, c, false) &&
           frames(name, d) && gate_sim_poll();
  } else if (!strcmp(line, "page") && sscanf(args, "%d", &a) == 1) {
    show_page(a);
  } else if ((!strcmp(line, "nav") || !strcmp(line, "back")) &&
             sscanf(args, "%d %d %d", &a, &b, &c) == 3) {
    /* The row (or Back) GSP routes; its call reports the navigation, and the
     * gate answers as the runtime does (record_event()). */
    return gate_sim_tap(b, c) && gate_sim_poll();
  } else if (!strcmp(line, "home") && !*args) {
    mosaico_ui_panel_home();
  } else if (!strcmp(line, "hold") && gate_sim_flag(args, &f)) {
    mosaico_ui_panel_reset_hold(f, s_model.lang_en);
  } else if (!strcmp(line, "fill") && sscanf(args, "%d", &a) == 1) {
    mosaico_ui_panel_reset_fill((uint32_t)a);
  } else if (!strcmp(line, "snap") && sscanf(args, "%d", &a) == 1) {
    mosaico_ui_panel_slider_snap((uint8_t)a);
  } else if (!strcmp(line, "hint") && gate_sim_flag(args, &f)) {
    mosaico_ui_panel_hint(f);
  } else if (!strcmp(line, "tap") && sscanf(args, "%d %d", &a, &b) == 2) {
    return gate_sim_tap(a, b);
  } else if (!strcmp(line, "drag") && sscanf(args, "%d %d %d %d", &a, &b, &c, &d) == 4) {
    return gate_sim_drag(a, b, c, d);
  } else if (!strcmp(line, "scroll") &&
             sscanf(args, "%d %d %d %d %d %d", &a, &b, &c, &d, &e, &g) == 6) {
    /* A stroke on a list: GSP's page flow scrolls itself. */
    return gate_sim_drag(c, d, e, g);
  } else if (!strcmp(line, "press") && sscanf(args, "%d %d %d %d %d", &a, &b, &c, &d, &e) == 5) {
    return press_hold(a, b, c, d, e);
  } else if (!strcmp(line, "frames") && sscanf(args, "%95s %d", name, &a) == 2 && a > 0) {
    return frames(name, a);
  } else if (!strcmp(line, "advance") && sscanf(args, "%d", &a) == 1 && a >= 0) {
    return advance((uint32_t)a);
  } else if (!strcmp(line, "capture") && *args) {
    /* In the trace too, where the gate matches the view's writes against it. */
    fprintf(stderr, "panel_gate: %u capture %s\n", (unsigned)gate_now, args);
    return gate_sim_capture(args) && record_view(args);
  } else {
    fprintf(stderr, "panel_gate: invalid command: %s %s\n", line, args);
    return false;
  }
  return gate_sim_poll();
}

/* The control centre, closed on its main page, as mosaico_ui_build() builds
 * it, and the Home stage under it (the page flow a stroke on a detail page
 * reaches); the chrome build sets the accent theme. The other surfaces stay
 * as the scene starts them. */
static bool build(esp_gsp_handle_t ui) {
  const mosaico_ui_init_t init = {.accent = s_model.accent, .lang_en = false,
                                  .mode_count = MOSAICO_UI_GSP_DOT_COUNT, .panel = &s_model,
                                  .panel_settled_opa_pct = 100,
                                  .panel_motion_opa_pct = MOSAICO_SPEC_PANEL_OPA_MOTION_PCT};
  s_events = gate_sim_output("events.txt");
  s_view = gate_sim_output("view.txt");
  if (!s_events || !s_view) return false;
  mosaico_ui_gsp_bind(ui);
  if (!mosaico_ui_gsp_stage_build(ui, MOSAICO_UI_GSP_HOME_PAGES) ||
      !mosaico_ui_gsp_chrome_build(ui, &init) || !mosaico_ui_gsp_panel_build(ui, &init)) {
    fprintf(stderr, "panel_gate: the running bundle is not the system scene\n");
    return false;
  }
  gate_ui_event_hook = record_event;
  mosaico_ui_gsp_set_trace(trace_line);
  return esp_gsp_on_event(ui, on_event, NULL) == ESP_GSP_OK &&
         esp_gsp_set_pointer_observer(ui, on_pointer, NULL) == ESP_GSP_OK;
}

static void finish(void) {
  if (s_events) fclose(s_events);
  if (s_view) fclose(s_view);
}

int main(int argc, char **argv) {
  static const gate_sim_t gate = {.name = "panel_gate", .build = build, .advance = advance,
                                  .execute = execute, .finish = finish};
  return gate_sim_main(argc, argv, &gate);
}
