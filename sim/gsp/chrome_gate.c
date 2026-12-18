/* The chrome gate's backend (tools/gsp_chrome_gate.py): the GSP
 * implementation of the seam's small chrome surfaces
 * (src/gsp/mosaico_ui_gsp_chrome.c) as a backend of the pinned GSP simulator,
 * driven by a script of seam calls, one per line (a line starting with '#' is
 * a comment):
 *   theme <0xRRGGBB>             the theme accent; later dots and HUD calls
 *                                pass it
 *   lang zh|en                   the language (the pill's label, the HUD)
 *   toast_show <text>            the rest of the line
 *   toast_hide | toast_dismiss
 *   toast_width <px>             the text's measured width
 *   pill_show | pill_hide
 *   dots_show <mode> <count> | dots_hide
 *   homebar_show | homebar_hide | homebar_cover <0|1> <0|1>
 *   hud_show bri|vol <value> | hud_follow <level> | hud_hide
 *   off <0|1>
 *   advance <ms> | capture <name>
 *
 * The command line, the simulator's channels and the script loop are
 * gate_sim.c's. `advance <ms>` waits that many frames and then runs the
 * chrome's own tick (the fade-outs' hides) at the gate's clock; `capture
 * <name>` fences the render (esp_gsp_flush) and saves a raw RGB565
 * screenshot. A transition is replayed once per frame for the motion sheets.
 * The chrome is driven on the system scene without the runtime
 * (mosaico_ui_gsp_chrome_build() and the chrome's own theme and language
 * calls). */
#include <stdio.h>
#include <string.h>

#include "gate_sim.h"
#include "mosaico_spec.h"
#include "mosaico_ui_gsp.h"

static mosaico_rgb_t s_accent = MOSAICO_SPEC_COLOR_ACTIVITY_DEMO;
static bool s_lang_en;

static bool advance(uint32_t ms) {
  if (!gate_sim_wait(ms)) return false;
  gate_now += ms;
  mosaico_ui_gsp_chrome_tick(gate_now);
  return gate_sim_settle();
}

static bool execute(char *line, char *args) {
  int a = 0, b = 0;
  bool f = false;
  char word[16];
  if (!strcmp(line, "theme") && sscanf(args, "%x", (unsigned *)&a) == 1) {
    s_accent = (mosaico_rgb_t)a;
    mosaico_ui_gsp_chrome_apply_theme(s_accent);
  } else if (!strcmp(line, "lang") && (!strcmp(args, "zh") || !strcmp(args, "en"))) {
    s_lang_en = !strcmp(args, "en");
    mosaico_ui_gsp_chrome_apply_language(s_lang_en);
  } else if (!strcmp(line, "toast_show") && *args) {
    mosaico_ui_toast_show(args);
  } else if (!strcmp(line, "toast_hide") && !*args) {
    mosaico_ui_toast_hide();
  } else if (!strcmp(line, "toast_dismiss") && !*args) {
    mosaico_ui_toast_dismiss();
  } else if (!strcmp(line, "pill_show") && !*args) {
    mosaico_ui_pill_show();
  } else if (!strcmp(line, "pill_hide") && !*args) {
    mosaico_ui_pill_hide();
  } else if (!strcmp(line, "dots_show") && sscanf(args, "%d %d", &a, &b) == 2 && a >= 0 && b > 0 &&
             a < b && b <= (int)MOSAICO_UI_GSP_DOT_COUNT) {
    mosaico_ui_dots_show((uint8_t)a, (uint8_t)b, s_accent);
  } else if (!strcmp(line, "dots_hide") && !*args) {
    mosaico_ui_dots_hide();
  } else if (!strcmp(line, "homebar_show") && !*args) {
    mosaico_ui_homebar_show();
  } else if (!strcmp(line, "homebar_hide") && !*args) {
    mosaico_ui_homebar_hide();
  } else if (!strcmp(line, "homebar_cover") && sscanf(args, "%d %d", &a, &b) == 2 && a >= 0 &&
             a <= 1 && b >= 0 && b <= 1) {
    mosaico_ui_homebar_cover(a != 0, b != 0);
  } else if (!strcmp(line, "hud_show") && sscanf(args, "%15s %d", word, &a) == 2 &&
             (!strcmp(word, "bri") || !strcmp(word, "vol")) && a >= 0 && a <= 100) {
    mosaico_ui_hud_show(!strcmp(word, "vol") ? MOSAICO_UI_HUD_VOLUME : MOSAICO_UI_HUD_BRIGHTNESS,
                        (uint8_t)a, s_lang_en, s_accent);
  } else if (!strcmp(line, "hud_follow") && sscanf(args, "%d", &a) == 1 && a >= 0 && a <= 10000) {
    mosaico_ui_hud_follow((uint16_t)a);
  } else if (!strcmp(line, "hud_hide") && !*args) {
    mosaico_ui_hud_hide();
  } else if (!strcmp(line, "off") && gate_sim_flag(args, &f)) {
    mosaico_ui_power_set_off(f);
  } else if (!strcmp(line, "advance") && sscanf(args, "%d", &a) == 1 && a >= 0) {
    return advance((uint32_t)a);
  } else if (!strcmp(line, "capture") && *args) {
    return gate_sim_capture(args);
  } else {
    fprintf(stderr, "chrome_gate: invalid command: %s %s\n", line, args);
    return false;
  }
  return gate_sim_poll();
}

/* The chrome alone, on the system scene, without the runtime. */
static bool build(esp_gsp_handle_t ui) {
  const mosaico_ui_init_t init = {.accent = s_accent, .lang_en = false,
                                  .mode_count = MOSAICO_UI_GSP_DOT_COUNT};
  if (mosaico_ui_gsp_chrome_build(ui, &init)) return true;
  fprintf(stderr, "chrome_gate: the running bundle does not hold the chrome\n");
  return false;
}

int main(int argc, char **argv) {
  static const gate_sim_t gate = {.name = "chrome_gate", .build = build, .advance = advance,
                                  .execute = execute};
  return gate_sim_main(argc, argv, &gate);
}
