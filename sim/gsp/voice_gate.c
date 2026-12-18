/* The voice gate's backend (tools/gsp_voice_gate.py): the GSP implementation
 * of the voice card and the activation page (src/gsp/mosaico_ui_gsp_voice.c)
 * as a backend of the pinned GSP simulator, driven by a script of seam calls,
 * one per line (a line starting with '#' is a comment):
 *   theme <0xRRGGBB>             mosaico_ui_apply_theme()'s activation part
 *   lang zh|en                   the language of static copy and of the next
 *                                presents
 *   context <text>               the current app's name (the rest of the line)
 *   detail <text>                the transcript (the rest of the line); it
 *                                keeps one buffer, as the runtime does
 *   detail_none                  no transcript (NULL)
 *   present <status> <label> <bars> <animate> <processing> <focused>
 *           <assistant> <dirty>  one mosaico_ui_voice_present()
 *   card <0|1>                   mosaico_ui_voice_card_show()
 *   bars <show> <running>        mosaico_ui_voice_bars()
 *   layout <0|1>                 mosaico_ui_voice_layout()
 *   hide                         mosaico_ui_voice_hide()
 *   activation <code|-> <dirty>  mosaico_ui_activation_show(); '-' is NULL
 *   activation_page <0|1>        mosaico_ui_activation_page_show()
 *   probe <x> <y>                record mosaico_ui_voice_card_contains() and
 *                                mosaico_ui_activation_hit() at a point
 *   auto_expand                  the runtime's reading-layout decision: layout 1
 *                                when mosaico_ui_voice_detail_overflows()
 *   overflows                    record mosaico_ui_voice_detail_overflows()
 *   advance <ms> | capture <name>
 *
 * The command line, the simulator's channels and the script loop are
 * gate_sim.c's. `advance <ms>` waits that many frames; `capture <name>`
 * fences the render (esp_gsp_flush) and saves a raw RGB565 screenshot. The
 * probes and the overflow answers go to measures.json, which the gate holds
 * to the pinned answers. */
#include <stdio.h>
#include <string.h>

#include "gate_sim.h"
#include "mosaico_spec.h"
#include "mosaico_ui_gsp.h"

enum { DETAIL_CAPACITY = 192 };

static mosaico_rgb_t s_accent = MOSAICO_SPEC_COLOR_ACTIVITY_DEMO;
static bool s_lang_en;
static FILE *s_measures;
static bool s_measures_first = true;
static char s_context[64];
static char s_detail[DETAIL_CAPACITY];
static bool s_detail_set;
static char s_code[16];

static bool advance(uint32_t ms) {
  if (!gate_sim_wait(ms)) return false;
  gate_now += ms;
  return gate_sim_settle();
}

static void measure_begin(void) {
  fputs(s_measures_first ? "\n " : ",\n ", s_measures);
  s_measures_first = false;
}

static bool execute(char *line, char *args) {
  int a = 0, b = 0;
  bool f = false;
  if (!strcmp(line, "theme") && sscanf(args, "%x", (unsigned *)&a) == 1) {
    /* The activation page's title and code border take the system accent, the
     * chrome's theme token. */
    s_accent = (mosaico_rgb_t)a;
    mosaico_ui_gsp_chrome_apply_theme(s_accent);
  } else if (!strcmp(line, "lang") && (!strcmp(args, "zh") || !strcmp(args, "en"))) {
    s_lang_en = !strcmp(args, "en");
    mosaico_ui_gsp_voice_apply_language(s_lang_en);
  } else if (!strcmp(line, "context")) {
    snprintf(s_context, sizeof s_context, "%s", args);
  } else if (!strcmp(line, "detail") && *args) {
    snprintf(s_detail, sizeof s_detail, "%s", args);
    s_detail_set = true;
  } else if (!strcmp(line, "detail_none") && !*args) {
    s_detail_set = false;
  } else if (!strcmp(line, "present")) {
    int v[8];
    if (sscanf(args, "%d %d %d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
               &v[7]) != 8)
      return false;
    const mosaico_ui_voice_t view = {
        .status = (uint8_t)v[0], .label = (uint8_t)v[1], .lang_en = s_lang_en,
        .bars = v[2] != 0, .animate = v[3] != 0, .processing = v[4] != 0,
        .focused = v[5] != 0, .context = s_context,
        .detail = s_detail_set ? s_detail : NULL, .detail_dirty = v[7] != 0,
        .assistant = v[6] != 0};
    (void)mosaico_ui_voice_present(&view);
  } else if (!strcmp(line, "card") && gate_sim_flag(args, &f)) {
    mosaico_ui_voice_card_show(f);
  } else if (!strcmp(line, "bars") && sscanf(args, "%d %d", &a, &b) == 2) {
    mosaico_ui_voice_bars(a != 0, b != 0);
  } else if (!strcmp(line, "layout") && gate_sim_flag(args, &f)) {
    mosaico_ui_voice_layout(f);
  } else if (!strcmp(line, "hide") && !*args) {
    mosaico_ui_voice_hide();
  } else if (!strcmp(line, "activation")) {
    char code[16];
    if (sscanf(args, "%15s %d", code, &a) != 2) return false;
    snprintf(s_code, sizeof s_code, "%s", code);
    (void)mosaico_ui_activation_show(strcmp(s_code, "-") ? s_code : NULL, a != 0, s_lang_en);
  } else if (!strcmp(line, "activation_page") && gate_sim_flag(args, &f)) {
    mosaico_ui_activation_page_show(f);
  } else if (!strcmp(line, "probe") && sscanf(args, "%d %d", &a, &b) == 2) {
    measure_begin();
    fprintf(s_measures, "{\"probe\": [%d, %d], \"card\": %s, \"activation\": %d}", a, b,
            mosaico_ui_voice_card_contains((int16_t)a, (int16_t)b) ? "true" : "false",
            (int)mosaico_ui_activation_hit((int16_t)a, (int16_t)b));
  } else if (!strcmp(line, "auto_expand") && !*args) {
    /* The runtime's own decision (mosaico_runtime_voice.c): a reply that
     * needs more than the collapsed card's two lines opens the reading
     * layout. Each implementation answers for itself. */
    if (s_detail_set && mosaico_ui_voice_detail_overflows(s_detail)) mosaico_ui_voice_layout(true);
  } else if (!strcmp(line, "overflows") && !*args) {
    measure_begin();
    fprintf(s_measures, "{\"overflows\": %s}",
            mosaico_ui_voice_detail_overflows(s_detail) ? "true" : "false");
  } else if (!strcmp(line, "advance") && sscanf(args, "%d", &a) == 1 && a >= 0) {
    return advance((uint32_t)a);
  } else if (!strcmp(line, "capture") && *args) {
    return gate_sim_capture(args);
  } else {
    fprintf(stderr, "voice_gate: invalid command: %s %s\n", line, args);
    return false;
  }
  return gate_sim_poll();
}

/* The surfaces alone, as the chrome gate builds the chrome: the Home stage,
 * the control centre and the status bar stay hidden. The chrome build sets
 * the accent theme the activation page shares. */
static bool build(esp_gsp_handle_t ui) {
  const mosaico_ui_init_t init = {.accent = s_accent, .lang_en = false,
                                  .mode_count = MOSAICO_UI_GSP_DOT_COUNT};
  s_measures = gate_sim_output("measures.json");
  if (!s_measures) return false;
  fputs("[", s_measures);
  mosaico_ui_gsp_bind(ui);
  if (mosaico_ui_gsp_chrome_build(ui, &init) && mosaico_ui_gsp_voice_build(ui, false)) return true;
  fprintf(stderr, "voice_gate: the running bundle is not the system scene\n");
  return false;
}

static void finish(void) {
  if (!s_measures) return;
  fputs("\n]\n", s_measures);
  fclose(s_measures);
}

int main(int argc, char **argv) {
  static const gate_sim_t gate = {.name = "voice_gate", .build = build, .advance = advance,
                                  .execute = execute, .finish = finish};
  return gate_sim_main(argc, argv, &gate);
}
