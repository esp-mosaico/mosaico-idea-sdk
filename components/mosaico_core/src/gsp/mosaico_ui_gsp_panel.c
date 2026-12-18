/* Owns: the control centre on GSP.
 * Tested by: ui_gsp_panel_quick (tools/gsp_panel_gate.py), ui_seam_boundary;
 * tools/gsp_runtime_run.py. */
/* GSP implementation of the control centre (S8 in private/mosaico_ui.h): the
 * scene's top-edge drawer holding the main page, and a full-screen layer
 * above it holding the other pages, one opaque layer each
 * (fragments/panel.json; docs/GSP-UI-ARCHITECTURE.md).
 *
 * GSP 1.4.0's drawer takes every vertical drag inside it while it is open,
 * even hidden, and a closed, visible drawer starts its pull under any layer.
 * So while a detail page shows, the drawer is closed and hidden, and only
 * then do the Settings list and the notifications (vertical page flows)
 * scroll. GSP owns the pull, the drag and the settle of the drawer, the
 * lists' scrolling and the sliders' drags. The rows and Back report through
 * the scene's calls (panel_route with the page, panel_back); the handle
 * closes the drawer itself and reports (panel_close). The runtime routes
 * (runtime_ui_event()) and shows the page it chose. What C does:
 * - it switches the view to the state's page (view_show()), instantly as
 *   LVGL does: to a detail page it writes the page's content, shows its
 *   layer, then the detail layer, then closes and hides the drawer under
 *   them; to the main page it shows the drawer open under the detail layer
 *   before the layer hides; between two detail pages it shows the new layer
 *   before it hides the old one (the layers are opaque). The surface that
 *   covers always appears before the one under it changes, so no frame shows
 *   the Home screen, an empty sheet or two pages, whether GSP applies the
 *   writes at once (the device) or one per frame (the PC bridge). Closing
 *   the control centre from a detail page (the lock key, Home, a control, a
 *   product) returns to the main page that way, then closes the drawer as
 *   from the main page;
 * - while the detail layer covers Home, it tells the stage, which keeps the
 *   Home page flow on the state's page: GSP 1.4.0 routes a horizontal stroke
 *   on a layer to the page flow under it (mosaico_ui_gsp_stage.c);
 * - after each pointer release it reads whether the drawer ended open until
 *   the settle window ends, while the drawer holds the page shown; a state
 *   the drawer did not have when C last moved or saw it is reported as
 *   MOSAICO_UI_EV_NAV_PANEL_RELEASED;
 * - it opens and closes the drawer when the state does (the lock key, Home,
 *   Wi-Fi setup), with GSP's own animated drawer calls, and reports the
 *   settle after GSP's programmatic settle time (180 ms). gspc 0.5.0
 *   generates no typed navigation helper for a drawer; the calls take the
 *   generated scene-qualified keys;
 * - the drawer's fill takes the product's moving opacity while it moves (D2;
 *   GSP applies a drawer's opacity to its own fill only);
 * - it shows the model through the generated setters, each write guarded by
 *   the value last written (GSP suppresses no no-op write): the language's
 *   copy containers, one static label per state (the Wi-Fi and AI status,
 *   the descriptions, the AI button, the haptic switch and its state, the
 *   reset hold's copy), the numbers as runtime text, the sliders and the
 *   check marks;
 * - the factory-reset hold: the button reports its press (panel_reset_press);
 *   GSP has no "still pressing" event, so C reports the hold's heartbeat
 *   (RESET_HOLDING, whether the finger is on the button) at every GSP tick
 *   from the last pointer sample it saw, and the release from the release
 *   sample. A finger that moves further up or down than GSP's drag start has
 *   made a stroke, not a hold, and has left the button. The fill is a native
 *   progress whose value tween GSP runs once over the rest of the hold, from
 *   its first sample;
 * - the handle's hint is one GSP playback of its y, started and stopped as
 *   the runtime allows it. */
#include "mosaico_ui_gsp_surface.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mosaico_spec.h"
/* The reset fill's value property key, to tween and stop it: gspc generates
 * set and get for a progress value but no tween or stop. */
#define GSP_BUNDLE_ENABLE_RAW_IDS 1
#include "mosaico_system_gsp.h"

enum {
  /* GSP's programmatic drawer settle (esp_gsp_drawer_open/close with
   * animation; guide/navigation.md), plus one frame. */
  DRAWER_SETTLE_MS = 180 + 20,
  NOTES = 5,
  /* The reset button (fragments/panel.json), for the hold's heartbeat. */
  RESET_X0 = 24, RESET_Y0 = 332, RESET_X1 = 455, RESET_Y1 = 419,
  /* GSP's drag start (CONFIG_ESP_GSP_DRAG_START_PX, the prebuilt library's
   * default): a stroke that travels this far is a drag, not a hold. */
  DRAG_START_PX = 24,
  /* The detail pages' layers, in mosaico_ui_panel_page_t order from
   * CONNECTION (the main page is the drawer's). */
  PAGES = MOSAICO_UI_PANEL_CLAW,
  STYLES = MOSAICO_UI_PANEL_STYLES,
  /* The auto-sleep slider's detents (mosaico_idle_sleep_option_t). */
  SLEEP_OPTIONS = 6,
  /* The Settings rows below App appearance: in place under it, or a row up
   * where it hides (fragments/panel.json). */
  TAIL_Y = 330, TAIL_Y_WITHOUT_APPEARANCE = 264,
  /* What a list shows without scrolling: five 66 px rows, fewer than five
   * 80 px notifications. */
  LIST_ROWS = 5,
  /* The handle's hint: LVGL's 0 -> -4 px, 1200 ms each way, ease-in-out. */
  HINT_MS = 1200,
};

/* Every object C shows or hides. A pair's zh and en labels sit in their
 * language's container and follow the state together. */
typedef enum {
  /* The pages' copy containers, zh then en. */
  V_LANG_FIRST,
  V_LANG_LAST = V_LANG_FIRST + 2 * 16 - 1,
  V_SOUND_ON, V_SOUND_OFF, V_SOUND_ON_ZH, V_SOUND_ON_EN, V_SOUND_OFF_ZH, V_SOUND_OFF_EN,
  V_CONN_WIFI_ON, V_CONN_WIFI_OFF, V_CONN_AI_ON, V_CONN_AI_OFF,
  V_CONN_WIFI_STATE,                      /* 3 states x 2 languages */
  V_CONN_AI_STATE = V_CONN_WIFI_STATE + 6,
  V_WIFI_ICON_ON = V_CONN_AI_STATE + 6, V_WIFI_ICON_OFF,
  V_WIFI_VALUE, V_WIFI_DESC = V_WIFI_VALUE + 6,
  V_AI_ICON_ON = V_WIFI_DESC + 6, V_AI_ICON_OFF,
  V_AI_VALUE, V_AI_DESC = V_AI_VALUE + 6, V_AI_BUTTON = V_AI_DESC + 10,
  V_AI_BUTTON_LABEL,                      /* 3 labels x 2 languages */
  V_SET_VOLUME = V_AI_BUTTON_LABEL + 6, V_SET_VOLUME_ON, V_SET_VOLUME_OFF,
  V_SET_MUTED_ZH, V_SET_MUTED_EN, V_SET_SLEEP_ZH, V_SET_SLEEP_EN, V_SET_NEVER_ZH, V_SET_NEVER_EN,
  V_SET_MANAGED_ZH, V_SET_MANAGED_EN, V_SET_APPEARANCE,
  V_HAPTIC_ON_ZH, V_HAPTIC_ON_EN, V_HAPTIC_OFF_ZH, V_HAPTIC_OFF_EN, V_SWITCH_ON, V_SWITCH_OFF,
  V_VOLUME_ICON_ON, V_VOLUME_ICON_OFF,
  V_SLEEP_RANGE,
  V_SLEEP_VALUE,                          /* 6 options x 2 languages */
  V_SLEEP_MIN_ZH = V_SLEEP_VALUE + 2 * SLEEP_OPTIONS, V_SLEEP_MIN_EN, V_SLEEP_MAX_ZH, V_SLEEP_MAX_EN,
  V_SLEEP_MANAGED_ZH, V_SLEEP_MANAGED_EN, V_SLEEP_MANAGED_NOTE_ZH, V_SLEEP_MANAGED_NOTE_EN,
  V_LANG_ZH_SELECTED, V_LANG_EN_SELECTED, V_LANG_ZH_CHECK, V_LANG_EN_CHECK,
  V_NOTES_EMPTY_ZH, V_NOTES_EMPTY_EN, V_NOTE,   /* 5 entries */
  V_RESET_IDLE_ZH = V_NOTE + NOTES, V_RESET_IDLE_EN, V_RESET_HELD_ZH, V_RESET_HELD_EN,
  V_RESET_CANCEL_ZH, V_RESET_CANCEL_EN, V_RESET_FILL,
  V_STYLE_ROW, V_STYLE_CHECK = V_STYLE_ROW + STYLES,  /* 8 each */
  /* The view: the drawer, the detail layer and its page layers. */
  V_DRAWER = V_STYLE_CHECK + STYLES, V_DETAIL, V_PAGE,
  V_COUNT = V_PAGE + PAGES
} vis_t;

#define LANG_PAIR(tag) gsp_system_panel_##tag##_zh_set_visible, gsp_system_panel_##tag##_en_set_visible
#define STATE3(prefix, a, b, c)                                                        \
  gsp_system_panel_##prefix##_##a##_zh_set_visible, gsp_system_panel_##prefix##_##a##_en_set_visible, \
  gsp_system_panel_##prefix##_##b##_zh_set_visible, gsp_system_panel_##prefix##_##b##_en_set_visible, \
  gsp_system_panel_##prefix##_##c##_zh_set_visible, gsp_system_panel_##prefix##_##c##_en_set_visible

/* In vis_t order. The language containers follow the pages, then the
 * Settings list's rows (in their own page flow). */
static const visible_fn k_vis[] = {
  LANG_PAIR(main), LANG_PAIR(conn), LANG_PAIR(settings), LANG_PAIR(wifi), LANG_PAIR(ai),
  LANG_PAIR(brightness), LANG_PAIR(volume), LANG_PAIR(sleep), LANG_PAIR(language),
  LANG_PAIR(notes), LANG_PAIR(reset), LANG_PAIR(settings_rows), LANG_PAIR(settings_tail),
  LANG_PAIR(set_appearance), LANG_PAIR(appearance), LANG_PAIR(claw),
  gsp_system_panel_sound_on_set_visible, gsp_system_panel_sound_off_set_visible,
  gsp_system_panel_sound_on_zh_set_visible, gsp_system_panel_sound_on_en_set_visible,
  gsp_system_panel_sound_off_zh_set_visible, gsp_system_panel_sound_off_en_set_visible,
  gsp_system_panel_conn_wifi_on_set_visible, gsp_system_panel_conn_wifi_off_set_visible,
  gsp_system_panel_conn_ai_on_set_visible, gsp_system_panel_conn_ai_off_set_visible,
  STATE3(conn_wifi, online, connecting, offline),
  STATE3(conn_ai, ready, connecting, notready),
  gsp_system_panel_wifi_icon_on_set_visible, gsp_system_panel_wifi_icon_off_set_visible,
  STATE3(wifi_value, online, connecting, offline),
  STATE3(wifi_desc, online, connecting, offline),
  gsp_system_panel_ai_icon_on_set_visible, gsp_system_panel_ai_icon_off_set_visible,
  STATE3(ai_value, ready, connecting, notready),
  LANG_PAIR(ai_desc_ready), LANG_PAIR(ai_desc_wifi), LANG_PAIR(ai_desc_binding),
  LANG_PAIR(ai_desc_connecting), LANG_PAIR(ai_desc_unavailable),
  gsp_system_panel_ai_button_set_visible,
  STATE3(ai_btn, talk, wifi, activation),
  gsp_system_panel_set_volume_set_visible, gsp_system_panel_set_volume_on_set_visible,
  gsp_system_panel_set_volume_off_set_visible,
  LANG_PAIR(set_muted), LANG_PAIR(set_sleep), LANG_PAIR(set_never), LANG_PAIR(set_managed),
  gsp_system_panel_set_appearance_set_visible,
  LANG_PAIR(haptic_on), LANG_PAIR(haptic_off),
  gsp_system_panel_switch_on_set_visible, gsp_system_panel_switch_off_set_visible,
  gsp_system_panel_volume_icon_on_set_visible, gsp_system_panel_volume_icon_off_set_visible,
  gsp_system_panel_sleep_range_set_visible,
  LANG_PAIR(sleep_value_0), LANG_PAIR(sleep_value_1), LANG_PAIR(sleep_value_2),
  LANG_PAIR(sleep_value_3), LANG_PAIR(sleep_value_4), LANG_PAIR(sleep_value_5),
  LANG_PAIR(sleep_min), LANG_PAIR(sleep_max), LANG_PAIR(sleep_managed), LANG_PAIR(sleep_managed_note),
  gsp_system_panel_lang_zh_selected_set_visible, gsp_system_panel_lang_en_selected_set_visible,
  gsp_system_panel_lang_zh_check_set_visible, gsp_system_panel_lang_en_check_set_visible,
  LANG_PAIR(notes_empty),
  gsp_system_panel_note_0_set_visible, gsp_system_panel_note_1_set_visible,
  gsp_system_panel_note_2_set_visible, gsp_system_panel_note_3_set_visible,
  gsp_system_panel_note_4_set_visible,
  LANG_PAIR(reset_idle), LANG_PAIR(reset_held), LANG_PAIR(reset_cancel),
  gsp_system_panel_reset_fill_set_visible,
  gsp_system_panel_style_row_0_set_visible, gsp_system_panel_style_row_1_set_visible,
  gsp_system_panel_style_row_2_set_visible, gsp_system_panel_style_row_3_set_visible,
  gsp_system_panel_style_row_4_set_visible, gsp_system_panel_style_row_5_set_visible,
  gsp_system_panel_style_row_6_set_visible, gsp_system_panel_style_row_7_set_visible,
  gsp_system_panel_style_check_0_set_visible, gsp_system_panel_style_check_1_set_visible,
  gsp_system_panel_style_check_2_set_visible, gsp_system_panel_style_check_3_set_visible,
  gsp_system_panel_style_check_4_set_visible, gsp_system_panel_style_check_5_set_visible,
  gsp_system_panel_style_check_6_set_visible, gsp_system_panel_style_check_7_set_visible,
  gsp_system_panel_set_visible, gsp_system_panel_detail_set_visible,
  gsp_system_panel_page_connection_set_visible, gsp_system_panel_page_settings_set_visible,
  gsp_system_panel_page_wifi_set_visible, gsp_system_panel_page_ai_set_visible,
  gsp_system_panel_page_brightness_set_visible, gsp_system_panel_page_volume_set_visible,
  gsp_system_panel_page_sleep_set_visible, gsp_system_panel_page_language_set_visible,
  gsp_system_panel_page_notes_set_visible, gsp_system_panel_page_reset_set_visible,
  gsp_system_panel_page_appearance_set_visible, gsp_system_panel_page_claw_set_visible,
};
_Static_assert(sizeof k_vis / sizeof k_vis[0] == V_COUNT, "k_vis is in vis_t order");

/* The runtime text C writes. */
typedef enum {
  T_SET_BRIGHTNESS, T_SET_VOLUME, T_SET_SLEEP_ZH, T_SET_SLEEP_EN, T_BRIGHTNESS, T_VOLUME,
  T_NOTE, T_SET_STYLE = T_NOTE + NOTES, T_STYLE, T_COUNT = T_STYLE + STYLES
} text_t;
static const text_fn k_text[] = {
  gsp_system_panel_set_brightness_set_text, gsp_system_panel_set_volume_set_text,
  gsp_system_panel_set_sleep_zh_set_text, gsp_system_panel_set_sleep_en_set_text,
  gsp_system_panel_brightness_value_set_text, gsp_system_panel_volume_value_set_text,
  gsp_system_panel_note_0_set_text, gsp_system_panel_note_1_set_text,
  gsp_system_panel_note_2_set_text, gsp_system_panel_note_3_set_text,
  gsp_system_panel_note_4_set_text,
  gsp_system_panel_set_style_set_text,
  gsp_system_panel_style_0_set_text, gsp_system_panel_style_1_set_text,
  gsp_system_panel_style_2_set_text, gsp_system_panel_style_3_set_text,
  gsp_system_panel_style_4_set_text, gsp_system_panel_style_5_set_text,
  gsp_system_panel_style_6_set_text, gsp_system_panel_style_7_set_text,
};
_Static_assert(sizeof k_text / sizeof k_text[0] == T_COUNT, "k_text is in text_t order");

static struct {
  esp_gsp_handle_t ui;
  /* The drawer's state as C last set or saw it: the state's (open or
   * closed) while the drawer holds the page shown. */
  bool open;
  /* The page the state shows (view_show() shows it). */
  uint8_t page;
  /* C opened the drawer at once under the detail layer: GSP applies the
   * write on its render task, so for the ticks it may take, a read of the
   * drawer says nothing about a gesture. Counts down the ticks left. */
  uint8_t drawer_pending;
  int32_t motion_opacity, settled_opacity;
  bool moving;
  uint32_t settle_at, watch_until;
  /* What C last wrote (-1: nothing yet, or GSP changed it itself); a text
   * slot of s_texts is valid once set. */
  int8_t vis[V_COUNT];
  bool text_set[T_COUNT];
  int32_t brightness_slider, volume_slider, sleep_slider, tail_y;
  int8_t hint;
  int8_t pullable;          /* -1: not written yet */
  int8_t wifi_entry, claw_hit;
  /* The station page's line as written (empty: hidden); -1 below: not yet. */
  char wifi_address[64];
  int8_t wifi_address_shown;
  /* The connection page's Claw row and its note: -1 not written yet. */
  int8_t claw_console;
  /* The AI row and page in Claw mode: -1 not written yet. */
  int8_t ai_claw;
  /* The last pointer sample's y, and the factory-reset hold: tracking from
   * the button's press to the release sample, where the press was, whether
   * the stroke has become a drag, the last sample's finger state, the fill's
   * tween started. */
  int32_t pointer_y;
  bool reset_tracking, reset_dragged, reset_pressed, reset_inside, reset_filling, reset_holding;
  int32_t reset_y0;
  bool lang_en;
  /* The notifications and the styles shown, whether a finger is down, and
   * whether the current stroke's list has been sent back to its top. */
  uint8_t notes, styles;
  bool pointer_down, notes_returned;
} s;

/* What C last wrote into each runtime text (a notification is at most 119
 * bytes), to skip writes that change nothing: 2,400 bytes allocated once, at
 * the first build, for the UI's lifetime. The shared profile's generic
 * 256-byte threshold puts them in PSRAM, not in the internal RAM the render
 * path needs. Without them every write goes to GSP. */
enum { TEXT_BYTES = 120 };
static char (*s_texts)[TEXT_BYTES];

static void show(vis_t id, bool on) {
  show_changed(s.ui, k_vis[id], &s.vis[id], on, "panel: set_visible");
}

/* A zh/en pair that follows one state (its language's container shows it). */
static void show_pair(vis_t zh, bool on) {
  show(zh, on);
  show((vis_t)(zh + 1), on);
}

/* One of n states, each a zh/en pair from first on. */
static void show_state(vis_t first, unsigned n, unsigned state) {
  for (unsigned i = 0; i < n; i++) show_pair((vis_t)(first + 2 * i), i == state);
}

static void text(text_t id, const char *value) {
  if (s_texts) {
    if (s.text_set[id] && !strcmp(s_texts[id], value)) return;
    snprintf(s_texts[id], sizeof s_texts[id], "%s", value);
    s.text_set[id] = true;
  }
  CALL(k_text[id](s.ui, value), "panel: set_text");
}

static void set_value(int32_t *cache, value_fn fn, int32_t value, const char *what) {
  if (*cache == value) return;
  *cache = value;
  CALL(fn(s.ui, value), what);
}

/* The runtime opacity value (0..255, on GSP's 0..100 rail) whose fill is
 * closest to an LVGL fill at the percentage. */
static int32_t fill_opacity_pct(uint8_t pct) {
  return fill_opacity((uint8_t)(pct >= 100u ? 255u : (unsigned)pct * 255u / 100u));
}

static void set_moving(bool moving) {
  if (s.moving == moving) return;
  s.moving = moving;
  CALL(gsp_system_panel_set_opacity(s.ui, moving ? s.motion_opacity : s.settled_opacity),
       "gsp_system_panel_set_opacity");
}

static void apply_language(bool lang_en) {
  s.lang_en = lang_en;
  for (unsigned i = V_LANG_FIRST; i <= V_LANG_LAST; i += 2) {
    show((vis_t)i, !lang_en);
    show((vis_t)(i + 1), lang_en);
  }
  show(V_SOUND_ON_ZH, !lang_en);
  show(V_SOUND_OFF_ZH, !lang_en);
  show(V_SOUND_ON_EN, lang_en);
  show(V_SOUND_OFF_EN, lang_en);
}

/* The reset button's copy: at rest, or raised with the cancel hint. */
static void reset_copy(bool holding) {
  s.reset_holding = holding;
  show_pair(V_RESET_IDLE_ZH, !holding);
  show_pair(V_RESET_HELD_ZH, holding);
  show_pair(V_RESET_CANCEL_ZH, holding);
}

static void reset_fill_clear(void) {
  if (s.reset_filling)
    (void)esp_gsp_component_stop_animation(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL_RESET_FILL,
                                           GSP_SYSTEM_PROP_KEY_VALUE);
  s.reset_filling = false;
  CALL(gsp_system_panel_reset_fill_set_value(s.ui, 0), "panel: reset fill");
  show(V_RESET_FILL, false);
}

/* Whether the detail layer holds the page shown (the drawer then is closed
 * and hidden under it). */
static bool detail_shown(void) { return s.vis[V_DETAIL] != 0; }

/* One write of the view, traced in order: the panel gate replays the writes
 * and checks that no prefix of them shows the Home screen or an empty sheet
 * (tools/gsp_panel_gate.py). */
static void view_set(vis_t id, bool on) {
  if (s.vis[id] == (int8_t)on) return;
  if (id >= V_PAGE) mosaico_ui_gsp_trace("panel view: page %u %d", (unsigned)(id - V_PAGE + 1), on);
  else mosaico_ui_gsp_trace("panel view: %s %d", id == V_DRAWER ? "drawer" : "detail", on);
  show(id, on);
}

/* The drawer opened or closed at once, under the detail layer. */
static void view_drawer(bool open) {
  enum { CONFIRM_TICKS = 10 };
  mosaico_ui_gsp_trace("panel view: drawer %s", open ? "open" : "close");
  s.drawer_pending = open ? CONFIRM_TICKS : 0;
  CALL(open ? esp_gsp_drawer_open(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, false)
            : esp_gsp_drawer_close(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, false),
       "panel drawer: at once");
}

/* Independently bound rows can keep native hit priority even under a hidden
 * parent (notably over the voice card's End button). Populate the destination
 * before showing it. Disable other rows only once their page is covered,
 * otherwise the bridge can draw the outgoing Settings page with a row missing.
 * A null model removes the bindings for one page. */
static void page_hits(uint8_t page, const mosaico_ui_panel_t *m) {
  switch (page) {
  case MOSAICO_UI_PANEL_SETTINGS:
    show(V_SET_APPEARANCE, m && m->appearance);
    break;
  case MOSAICO_UI_PANEL_APPEARANCE:
    for (unsigned i = 0; i < STYLES; i++)
      show((vis_t)(V_STYLE_ROW + i), m && i < s.styles);
    break;
  case MOSAICO_UI_PANEL_WIFI: {
    const bool visible = m && m->wifi_setup && m->wifi_known;
    CALL(gsp_system_panel_wifi_setup_button_set_visible(s.ui, m && m->wifi_setup), "wifi setup");
    CALL(gsp_system_panel_wifi_setup_label_zh_set_visible(s.ui, m && m->wifi_setup), "wifi setup zh");
    CALL(gsp_system_panel_wifi_setup_label_en_set_visible(s.ui, m && m->wifi_setup), "wifi setup en");
    if (s.wifi_entry == (int8_t)visible) break;
    s.wifi_entry = (int8_t)visible;
    CALL(gsp_system_panel_wifi_password_entry_set_visible(s.ui, visible), "panel: wifi password entry");
    CALL(gsp_system_panel_wifi_password_entry_zh_set_visible(s.ui, visible), "panel: wifi password entry zh");
    CALL(gsp_system_panel_wifi_password_entry_en_set_visible(s.ui, visible), "panel: wifi password entry en");
    break;
  }
  case MOSAICO_UI_PANEL_AI:
    show(V_AI_BUTTON, m && !m->ai_claw && (m->ai_ready || (m->wifi_online ? m->ai_setup : m->wifi_setup)));
    break;
  case MOSAICO_UI_PANEL_CONNECTION:
    show_changed(s.ui, gsp_system_panel_conn_claw_hit_set_visible, &s.claw_hit,
                 m && m->claw_console, "panel: claw row");
    break;
  }
}

static void hide_inactive_hits(uint8_t page) {
  for (unsigned i = 1; i <= PAGES; i++)
    if (i != page) page_hits((uint8_t)i, NULL);
}

/* The view shows the page: the main page on the drawer; any other page as
 * its layer in the detail layer, over the drawer closed and hidden. The
 * surface that covers appears before the one under it changes: the page's
 * layer, then the detail layer, then the drawer closes and hides under them;
 * between two detail pages the new layer shows before the old one hides (the
 * layers are opaque); back on the main page, the drawer shows open under the
 * detail layer before the layer hides. No step shows the Home screen, an
 * empty sheet or two pages, whether GSP applies the writes at once (the
 * device) or one per frame (the PC bridge). On the main page the drawer's
 * open state is the state's (mosaico_ui_panel_move()); the drawer opens here
 * only to take over from the detail layer. */
static void view_show(uint8_t page) {
  if (page != MOSAICO_UI_PANEL_MAIN && page <= PAGES) {
    view_set((vis_t)(V_PAGE + page - 1), true);
    view_set(V_DETAIL, true);
    for (unsigned i = 1; i <= PAGES; i++)
      if (i != page) view_set((vis_t)(V_PAGE + i - 1), false);
    if (s.vis[V_DRAWER] != 0) {
      view_drawer(false);
      view_set(V_DRAWER, false);
    }
  } else if (page == MOSAICO_UI_PANEL_MAIN && detail_shown()) {
    view_set(V_DRAWER, true);
    view_drawer(true);
    view_set(V_DETAIL, false);
    for (unsigned i = 1; i <= PAGES; i++) view_set((vis_t)(V_PAGE + i - 1), false);
  }
  hide_inactive_hits(page);
  /* While the layer covers Home, the stage keeps the Home page flow on the
   * state's page. */
  mosaico_ui_gsp_stage_cover(MOSAICO_GSP_COVER_PANEL, detail_shown());
}

bool mosaico_ui_gsp_panel_safe_inset(uint8_t inset_px) {
  if (inset_px > 24u) return false;
  if (!s.ui) return true;
  const esp_gsp_err_t hit = gsp_system_panel_notes_hit_set_x(s.ui, 12 + inset_px);
  const esp_gsp_err_t icon = gsp_system_panel_notes_icon_set_x(s.ui, 25 + inset_px);
  return hit == ESP_GSP_OK && icon == ESP_GSP_OK;
}

bool mosaico_ui_gsp_panel_build(esp_gsp_handle_t ui, const mosaico_ui_init_t *init) {
  esp_gsp_component_info_t info;
  if (!ui || gsp_system_panel_get_info(ui, &info) != ESP_GSP_OK ||
      gsp_system_panel_detail_get_info(ui, &info) != ESP_GSP_OK)
    return false;
  memset(&s, 0, sizeof s);
  if (!s_texts) s_texts = calloc(T_COUNT, sizeof *s_texts);
  s.ui = ui;
  s.page = MOSAICO_UI_PANEL_MAIN;
  memset(s.vis, -1, sizeof s.vis);
  s.brightness_slider = s.volume_slider = s.sleep_slider = s.tail_y = -1;
  s.hint = -1;
  s.wifi_entry = -1;
  s.claw_hit = -1;
  s.wifi_address_shown = -1;
  s.claw_console = -1;
  s.ai_claw = -1;
  s.pullable = -1;
  s.motion_opacity = fill_opacity_pct(init->panel_motion_opa_pct);
  s.settled_opacity = fill_opacity_pct(init->panel_settled_opa_pct);
  CALL(gsp_system_panel_set_opacity(ui, s.settled_opacity), "gsp_system_panel_set_opacity");
  /* Closed on the main page: the drawer shows (its pull opens it), the
   * detail layer and its pages do not. */
  view_set(V_DRAWER, true);
  view_set(V_DETAIL, false);
  for (unsigned i = 1; i <= PAGES; i++) view_set((vis_t)(V_PAGE + i - 1), false);
  apply_language(init->lang_en);
  reset_copy(false);
  show(V_RESET_FILL, false);
  mosaico_ui_panel_hint(false);
  if (init->panel) {
    mosaico_ui_panel_refresh(init->panel);
    mosaico_ui_panel_sound(init->panel->sounds, init->panel->lang_en);
  }
  return true;
}

void mosaico_ui_gsp_panel_apply_language(bool lang_en) {
  if (s.ui) apply_language(lang_en);
}

void mosaico_ui_gsp_panel_pointer(int32_t x, int32_t y, bool pressed, uint32_t now) {
  if (pressed && !s.pointer_down) s.notes_returned = false;
  s.pointer_down = pressed;
  if (!pressed) s.watch_until = now + MOSAICO_UI_GSP_SETTLE_WATCH_MS;
  s.pointer_y = y;
  if (!s.reset_tracking) return;
  /* Once the finger has moved further up or down than GSP's drag start, the
   * press is a stroke for good: the hold has left the button. */
  const int32_t travel = y > s.reset_y0 ? y - s.reset_y0 : s.reset_y0 - y;
  s.reset_dragged = s.reset_dragged || travel >= DRAG_START_PX;
  s.reset_pressed = pressed;
  s.reset_inside = !s.reset_dragged && x >= RESET_X0 && x <= RESET_X1 && y >= RESET_Y0 &&
                   y <= RESET_Y1;
  if (!pressed) {
    s.reset_tracking = false;
    runtime_ui_event(MOSAICO_UI_EV_RESET_RELEASE, s.reset_inside);
  }
}

/* Fewer notifications or styles than fill the list leave nothing to scroll
 * to, but GSP's page flow keeps its fixed range: a stroke that moved the list
 * sends it back to its top with GSP's own page change, as LVGL's elastic list
 * springs back. Once per stroke, after the finger has left. */
static void notes_return(void) {
  gsp_component_key_t flow;
  if (s.page == MOSAICO_UI_PANEL_NOTIFICATIONS && s.notes < NOTES)
    flow = GSP_SYSTEM_OBJ_KEY_PANEL_NOTES_FLOW;
  else if (s.page == MOSAICO_UI_PANEL_APPEARANCE && s.styles <= LIST_ROWS)
    flow = GSP_SYSTEM_OBJ_KEY_PANEL_APPEARANCE_FLOW;
  else
    return;
  int32_t offset = 0;
  bool dragging = true;
  if (s.notes_returned || esp_gsp_page_flow_get_offset(s.ui, flow, &offset) != ESP_GSP_OK ||
      !offset || esp_gsp_page_flow_is_dragging(s.ui, flow, &dragging) != ESP_GSP_OK || dragging)
    return;
  s.notes_returned = true;
  CALL(esp_gsp_page_flow_set_page(s.ui, flow, 0, true), "panel: list back to the top");
}

void mosaico_ui_gsp_panel_ui_tick(uint32_t now) {
  if (!s.ui) return;
  /* The hold's heartbeat: the finger is still down, on the button or not. */
  if (s.reset_tracking && s.reset_pressed)
    runtime_ui_event(MOSAICO_UI_EV_RESET_HOLDING, s.reset_inside);
  if (s.drawer_pending) {
    /* The drawer C opened at once: until GSP shows it open, it is C's write,
     * not a gesture's outcome. */
    bool open = false;
    if (esp_gsp_drawer_is_open(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, &open) == ESP_GSP_OK && open)
      s.drawer_pending = 0;
    else
      s.drawer_pending--;
  } else if (s.watch_until) {
    /* Only a drawer that holds the page shown reports its outcome: under a
     * detail page it is closed and hidden by design, and nothing drags it. */
    bool open = s.open;
    if (!s.settle_at && !detail_shown() &&
        esp_gsp_drawer_is_open(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, &open) == ESP_GSP_OK &&
        open != s.open) {
      s.open = open;
      set_moving(false);
      mosaico_ui_gsp_trace("panel drawer settled %s: NAV_PANEL_RELEASED %d", open ? "open" : "closed",
                           open ? 1 : 0);
      runtime_ui_event(MOSAICO_UI_EV_NAV_PANEL_RELEASED, open ? 1 : 0);
    }
  }
  if (s.watch_until) {
    if (!s.pointer_down) notes_return();
    if ((int32_t)(now - s.watch_until) >= 0) {
      s.watch_until = 0;
      /* A pull that did not open the drawer (or never became GSP's drag). */
      if (!s.settle_at) set_moving(false);
    }
  }
  if (s.settle_at && (int32_t)(now - s.settle_at) >= 0) mosaico_ui_panel_settle_now(now);
}

bool mosaico_ui_panel_move(bool open, bool settling, uint32_t now) {
  (void)settling;
  if (!s.ui) return false;
  /* The runtime shows the main page before it closes (chrome_panel_home());
   * a close that still finds a detail page takes the same way: the drawer
   * open under the layer, the layer gone, then the drawer's own close. */
  if (!open && detail_shown()) {
    s.page = MOSAICO_UI_PANEL_MAIN;
    view_show(MOSAICO_UI_PANEL_MAIN);
  }
  /* Where the drawer rests: open if C has just opened it at once (GSP may
   * not show that yet), else as GSP has it. */
  bool shown = s.open;
  if (s.drawer_pending) shown = true;
  else (void)esp_gsp_drawer_is_open(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, &shown);
  s.drawer_pending = 0;
  s.open = open;
  if (shown == open && !s.settle_at) {
    set_moving(false);
    return false;
  }
  set_moving(true);
  mosaico_ui_gsp_trace("panel drawer: %s (animated)", open ? "open" : "close");
  CALL(open ? esp_gsp_drawer_open(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, true)
            : esp_gsp_drawer_close(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, true),
       "panel drawer: move");
  s.settle_at = now + DRAWER_SETTLE_MS;
  return true;
}

void mosaico_ui_panel_settle_now(uint32_t now) {
  (void)now;
  if (!s.settle_at) return;
  /* A detail-to-Home release can finish GSP's old pointer cycle after our
   * animated close was queued. Finish the commanded target explicitly;
   * its own delayed state must never be reported as a new user gesture. */
  CALL(s.open ? esp_gsp_drawer_open(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, false)
              : esp_gsp_drawer_close(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, false),
       "panel drawer: finish commanded target");
  s.watch_until = 0;
  s.settle_at = 0;
  set_moving(false);
  mosaico_ui_gsp_trace("panel drawer settled: PANEL_SETTLED");
  runtime_ui_event(MOSAICO_UI_EV_PANEL_SETTLED, 0);
}

/* A pull C classified: the sheet moves at the product's moving opacity. */
void mosaico_ui_panel_drag_begin(void) { set_moving(true); }

/* GSP's page flows keep their own scroll positions: Settings keeps its
 * position until the panel returns home, as LVGL's does. */

static void refresh_content(const mosaico_ui_panel_t *m);

/* The state's page: the model first, so that a page shows with its content,
 * then the view (view_show()). The notifications start at their top
 * whenever they are shown, as LVGL's page does. */
void mosaico_ui_panel_show_page(const mosaico_ui_panel_t *panel) {
  if (!s.ui || !panel) return;
  if (panel->page == MOSAICO_UI_PANEL_NOTIFICATIONS)
    CALL(esp_gsp_page_flow_set_page(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL_NOTES_FLOW, 0, false),
         "panel: notifications to the top");
  if (panel->page == MOSAICO_UI_PANEL_APPEARANCE)
    CALL(esp_gsp_page_flow_set_page(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL_APPEARANCE_FLOW, 0, false),
         "panel: styles to the top");
  s.page = panel->page;
  refresh_content(panel);
  view_show(panel->page);
}

/* The panel returns to its main page: Settings starts at its top again. */
void mosaico_ui_panel_home(void) {
  if (!s.ui) return;
  CALL(esp_gsp_page_flow_set_page(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL_SETTINGS_FLOW, 0, false),
       "panel: Settings to the top");
}

/* The Claw row, and the note under the rows that names it, only while the
 * ESP-Claw console runs; without it the page is the network and AI page. */
static void show_claw_console(bool on) {
  if (s.claw_console == (int8_t)on) return;
  s.claw_console = (int8_t)on;
  CALL(gsp_system_panel_conn_claw_rule_set_visible(s.ui, on), "panel: claw rule");
  CALL(gsp_system_panel_conn_claw_icon_set_visible(s.ui, on), "panel: claw icon");
  CALL(gsp_system_panel_conn_claw_zh_set_visible(s.ui, on), "panel: claw zh");
  CALL(gsp_system_panel_conn_claw_en_set_visible(s.ui, on), "panel: claw en");
  CALL(gsp_system_panel_conn_claw_go_set_visible(s.ui, on), "panel: claw arrow");
  CALL(gsp_system_panel_conn_note_zh_set_visible(s.ui, !on), "panel: note zh");
  CALL(gsp_system_panel_conn_note_en_set_visible(s.ui, !on), "panel: note en");
  CALL(gsp_system_panel_conn_note_claw_zh_set_visible(s.ui, on), "panel: claw note zh");
  CALL(gsp_system_panel_conn_note_claw_en_set_visible(s.ui, on), "panel: claw note en");
}

/* ESP-Claw owns the AI entry point: its labels take the place of XiaoZhi's
 * state on the AI row and page. */
static void show_ai_claw(bool on) {
  if (s.ai_claw == (int8_t)on) return;
  s.ai_claw = (int8_t)on;
  CALL(gsp_system_panel_conn_ai_claw_zh_set_visible(s.ui, on), "panel: ai claw zh");
  CALL(gsp_system_panel_conn_ai_claw_en_set_visible(s.ui, on), "panel: ai claw en");
  CALL(gsp_system_panel_ai_value_claw_zh_set_visible(s.ui, on), "panel: ai value claw zh");
  CALL(gsp_system_panel_ai_value_claw_en_set_visible(s.ui, on), "panel: ai value claw en");
  CALL(gsp_system_panel_ai_desc_claw_zh_set_visible(s.ui, on), "panel: ai desc claw zh");
  CALL(gsp_system_panel_ai_desc_claw_en_set_visible(s.ui, on), "panel: ai desc claw en");
}

static void refresh_connection(const mosaico_ui_panel_t *m) {
  show_claw_console(m->claw_console);
  show_ai_claw(m->ai_claw);
  const unsigned wifi = m->wifi_online ? 0u : m->wifi_connecting ? 1u : 2u;
  const unsigned ai = m->ai_ready ? 0u : m->ai_connecting ? 1u : 2u;
  const bool wifi_on = m->wifi_online || m->wifi_connecting;
  show(V_CONN_WIFI_ON, wifi_on);
  show(V_CONN_WIFI_OFF, !wifi_on);
  show(V_CONN_AI_ON, m->ai_ready || m->ai_connecting);
  show(V_CONN_AI_OFF, !(m->ai_ready || m->ai_connecting));
  show_state(V_CONN_WIFI_STATE, 3, wifi);
  show_state(V_CONN_AI_STATE, 3, m->ai_claw ? 3u : ai);
  show(V_WIFI_ICON_ON, wifi_on);
  show(V_WIFI_ICON_OFF, !wifi_on);
  show_state(V_WIFI_VALUE, 3, wifi);
  /* Online with a station page: its address replaces the description. */
  const char *address = m->wifi_address ? m->wifi_address : "";
  const bool addressed = wifi == 0u && address[0] != '\0';
  show_state(V_WIFI_DESC, 3, addressed ? 3u : wifi);
  if (addressed && strcmp(s.wifi_address, address) != 0) {
    snprintf(s.wifi_address, sizeof s.wifi_address, "%s", address);
    CALL(gsp_system_panel_wifi_address_set_text(s.ui, s.wifi_address), "panel: wifi address");
    CALL(gsp_system_panel_claw_address_set_text(s.ui, s.wifi_address), "panel: claw address");
  }
  if (s.wifi_address_shown != (int8_t)addressed) {
    s.wifi_address_shown = (int8_t)addressed;
    CALL(gsp_system_panel_wifi_address_set_visible(s.ui, addressed), "panel: wifi address shown");
    CALL(gsp_system_panel_claw_address_set_visible(s.ui, addressed), "panel: claw address shown");
    /* Without the address the Claw page says to join Wi-Fi first. */
    CALL(gsp_system_panel_claw_hint_zh_set_visible(s.ui, !addressed), "panel: claw hint zh");
    CALL(gsp_system_panel_claw_hint_en_set_visible(s.ui, !addressed), "panel: claw hint en");
  }
  /* The AI page: the same precedence as LVGL's (offline always leads to
   * Wi-Fi). */
  const bool ai_on = m->ai_ready || m->ai_connecting || m->binding;
  show(V_AI_ICON_ON, ai_on);
  show(V_AI_ICON_OFF, !ai_on);
  show_state(V_AI_VALUE, 3, m->ai_claw ? 3u : ai);
  const unsigned description = m->ai_claw ? 5u : m->ai_ready ? 0u : !m->wifi_online ? 1u
                             : m->binding ? 2u : m->ai_connecting ? 3u : 4u;
  show_state(V_AI_DESC, 5, description);
  const bool enabled = !m->ai_claw && (m->ai_ready || (m->wifi_online ? m->ai_setup : m->wifi_setup));
  show_state(V_AI_BUTTON_LABEL, 3, !enabled ? 3u : m->ai_ready ? 0u : !m->wifi_online ? 1u : 2u);
}

static void refresh_content(const mosaico_ui_panel_t *m) {
  if (s.lang_en != m->lang_en || s.vis[V_LANG_FIRST] < 0) apply_language(m->lang_en);
  char value[32];
  /* The haptic switch's two states (its track takes the accent token) and
   * their copy. */
  show(V_SWITCH_ON, m->haptic);
  show(V_SWITCH_OFF, !m->haptic);
  show_pair(V_HAPTIC_ON_ZH, m->haptic);
  show_pair(V_HAPTIC_OFF_ZH, !m->haptic);
  /* The Settings summaries. */
  snprintf(value, sizeof value, "%u%%", m->brightness);
  text(T_SET_BRIGHTNESS, value);
  text(T_BRIGHTNESS, value);
  snprintf(value, sizeof value, "%u%%", m->volume);
  text(T_SET_VOLUME, value);
  text(T_VOLUME, value);
  show(V_SET_VOLUME, m->volume != 0);
  show_pair(V_SET_MUTED_ZH, m->volume == 0);
  show(V_SET_VOLUME_ON, m->volume != 0);
  show(V_SET_VOLUME_OFF, m->volume == 0);
  show(V_VOLUME_ICON_ON, m->volume != 0);
  show(V_VOLUME_ICON_OFF, m->volume == 0);
  /* Auto sleep: the summary, and the page's slider with the chosen value, or
   * the note that the product manages sleep. */
  static const uint8_t k_minutes[SLEEP_OPTIONS] = {0, 1, 5, 10, 15, 30};
  const uint8_t option = m->sleep_option < SLEEP_OPTIONS ? m->sleep_option : 0u;
  const bool timed = m->sleep_configurable && option != 0;
  if (timed) {
    snprintf(value, sizeof value, "%u 分钟", (unsigned)k_minutes[option]);
    text(T_SET_SLEEP_ZH, value);
    snprintf(value, sizeof value, "%u min", (unsigned)k_minutes[option]);
    text(T_SET_SLEEP_EN, value);
  }
  show_pair(V_SET_SLEEP_ZH, timed);
  show_pair(V_SET_NEVER_ZH, m->sleep_configurable && option == 0);
  show_pair(V_SET_MANAGED_ZH, !m->sleep_configurable);
  show(V_SLEEP_RANGE, m->sleep_configurable && m->page == MOSAICO_UI_PANEL_SLEEP);
  show_state(V_SLEEP_VALUE, SLEEP_OPTIONS, m->sleep_configurable ? option : SLEEP_OPTIONS);
  show_pair(V_SLEEP_MIN_ZH, m->sleep_configurable);
  show_pair(V_SLEEP_MAX_ZH, m->sleep_configurable);
  show_pair(V_SLEEP_MANAGED_ZH, !m->sleep_configurable);
  show_pair(V_SLEEP_MANAGED_NOTE_ZH, !m->sleep_configurable);
  if (m->sleep_configurable)
    set_value(&s.sleep_slider, gsp_system_panel_sleep_slider_set_value, option,
              "panel: sleep slider");
  /* App appearance: the Settings row (the rows below it move up a row where
   * it hides), and the mode's styles with a check on the one selected. */
  const unsigned styles = m->style_names && m->style_count < STYLES ? m->style_count
                        : m->style_names ? STYLES : 0u;
  s.styles = (uint8_t)styles;
  set_value(&s.tail_y, gsp_system_panel_settings_tail_set_y,
            m->appearance ? TAIL_Y : TAIL_Y_WITHOUT_APPEARANCE, "panel: Settings rows");
  if (m->appearance && m->style < styles) text(T_SET_STYLE, m->style_names[m->style]);
  for (unsigned i = 0; i < STYLES; i++) {
    if (i < styles) text((text_t)(T_STYLE + i), m->style_names[i]);
    show((vis_t)(V_STYLE_CHECK + i), i < styles && i == m->style);
  }
  /* The language page. */
  show(V_LANG_ZH_SELECTED, !m->lang_en);
  show(V_LANG_EN_SELECTED, m->lang_en);
  show(V_LANG_ZH_CHECK, !m->lang_en);
  show(V_LANG_EN_CHECK, m->lang_en);
  /* The sliders show the model's values (the detent's, once applied). */
  set_value(&s.brightness_slider, gsp_system_panel_brightness_slider_set_value, m->brightness,
            "panel: brightness slider");
  set_value(&s.volume_slider, gsp_system_panel_volume_slider_set_value, m->volume,
            "panel: volume slider");
  /* The connection pages alone sample the platform (the model's Wi-Fi and
   * AI fields are zero elsewhere). */
  if (m->page == MOSAICO_UI_PANEL_CONNECTION || m->page == MOSAICO_UI_PANEL_WIFI ||
      m->page == MOSAICO_UI_PANEL_AI || m->page == MOSAICO_UI_PANEL_CLAW)
    refresh_connection(m);
  /* The notifications, the newest first. */
  const unsigned count = m->notification_count < NOTES ? m->notification_count : NOTES;
  s.notes = (uint8_t)count;
  show_pair(V_NOTES_EMPTY_ZH, count == 0);
  for (unsigned i = 0; i < NOTES; i++) {
    if (i < count) text((text_t)(T_NOTE + i), m->notifications[i]);
    show((vis_t)(V_NOTE + i), i < count);
  }
  page_hits(m->page, m);
}

void mosaico_ui_panel_refresh(const mosaico_ui_panel_t *m) {
  if (!s.ui || !m) return;
  refresh_content(m);
  hide_inactive_hits(m->page);
}

void mosaico_ui_panel_sound(bool sounds, bool lang_en) {
  if (!s.ui) return;
  if (s.lang_en != lang_en) apply_language(lang_en);
  show(V_SOUND_ON, sounds);
  show(V_SOUND_OFF, !sounds);
}

/* The reset button's copy follows the language unless a hold shows it
 * raised (the language containers carry both). */
void mosaico_ui_panel_language(bool lang_en, bool reset_holding) {
  if (!s.ui) return;
  (void)reset_holding;
  if (s.lang_en != lang_en) apply_language(lang_en);
}

/* The slider shows the value the detent applied. */
void mosaico_ui_panel_slider_snap(uint8_t value) {
  if (!s.ui) return;
  if (s.page == MOSAICO_UI_PANEL_BRIGHTNESS)
    set_value(&s.brightness_slider, gsp_system_panel_brightness_slider_set_value, value,
              "panel: brightness slider");
  else if (s.page == MOSAICO_UI_PANEL_VOLUME)
    set_value(&s.volume_slider, gsp_system_panel_volume_slider_set_value, value,
              "panel: volume slider");
}

/* The factory-reset hold: raised while held; cleared, the fill snaps back to
 * zero with no rollback animation. */
void mosaico_ui_panel_reset_hold(bool holding, bool lang_en) {
  if (!s.ui) return;
  (void)lang_en;
  if (!holding) reset_fill_clear();
  reset_copy(holding);
}

/* The first sample of a hold starts the fill's tween to full over the rest of
 * the hold; later samples find it running. */
void mosaico_ui_panel_reset_fill(uint32_t held_ms) {
  if (!s.ui || s.reset_filling) return;
  s.reset_filling = true;
  show(V_RESET_FILL, true);
  if (held_ms >= MOSAICO_SPEC_RESET_HOLD_MS) {
    CALL(gsp_system_panel_reset_fill_set_value(s.ui, 100), "panel: reset fill");
    return;
  }
  const int32_t from = (int32_t)(held_ms * 100u / MOSAICO_SPEC_RESET_HOLD_MS);
  CALL(esp_gsp_component_animate_value(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL_RESET_FILL, from, 100,
                                       MOSAICO_SPEC_RESET_HOLD_MS - held_ms, ESP_GSP_EASE_LINEAR),
       "panel: reset fill");
}

/* The handle's hint: one GSP playback while the runtime allows it; at rest
 * otherwise. */
void mosaico_ui_panel_hint(bool allowed) {
  if (!s.ui || s.hint == (int8_t)allowed) return;
  s.hint = (int8_t)allowed;
  if (allowed) {
    const esp_gsp_animation_config_t loop = {.duration_ms = HINT_MS, .iterations = 0,
                                             .alternate = true, .ease = ESP_GSP_EASE_IN_OUT};
    CALL(gsp_system_panel_handle_play_y(s.ui, 0, -4, &loop), "panel: handle hint");
  } else {
    (void)gsp_system_panel_handle_stop_y(s.ui);
    CALL(gsp_system_panel_handle_set_y(s.ui, 0), "panel: handle at rest");
  }
}

/* The drawer authors `enabled`, which gates its edge pull (GSP 1.5 structural
 * gestures); programmatic opens still work. */
void mosaico_ui_panel_pullable(bool pullable) {
  if (!s.ui || s.pullable == (int8_t)pullable) return;
  s.pullable = (int8_t)pullable;
  CALL(esp_gsp_component_set_enabled(s.ui, GSP_SYSTEM_OBJ_KEY_PANEL, pullable),
       "panel: drawer pull");
}

/* The sheet's timers are GSP's (the settle, the hint's playback). */
void mosaico_ui_panel_tick(uint32_t now, bool hint_allowed, bool closed) {
  (void)now; (void)hint_allowed; (void)closed;
}

/* The controls' calls, for the runtime to act on: a route or Back comes back
 * as the page it shows (mosaico_ui_panel_show_page()). */
void mosaico_ui_gsp_panel_event(const esp_gsp_event_t *event) {
  gsp_system_call_event_t call;
  if (!gsp_system_event_decode_call(event, &call)) return;
  const int32_t arg = (int32_t)call.arg;
  mosaico_ui_gsp_trace("panel call %u arg %d", (unsigned)call.action, (int)arg);
  switch (call.action) {
    case GSP_SYSTEM_ACTION_PANEL_ROUTE:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_ROUTE, arg);
      break;
    case GSP_SYSTEM_ACTION_PANEL_BACK:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_BACK, 0);
      break;
    case GSP_SYSTEM_ACTION_PANEL_CLOSE:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_CLOSE, 0);
      break;
    case GSP_SYSTEM_ACTION_PANEL_SOUND_TOGGLE:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_SOUND_TOGGLE, 0);
      break;
    case GSP_SYSTEM_ACTION_PANEL_HAPTIC_TOGGLE:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_HAPTIC_TOGGLE, 0);
      break;
    case GSP_SYSTEM_ACTION_PANEL_LANGUAGE:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_LANGUAGE, arg);
      break;
    case GSP_SYSTEM_ACTION_PANEL_STYLE:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_STYLE, arg);
      break;
    case GSP_SYSTEM_ACTION_PANEL_SLEEP_NOW:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_SLEEP_NOW, 0);
      break;
    case GSP_SYSTEM_ACTION_PANEL_SLIDER:
      /* The slider shows what it reported until the detent answers. */
      if (s.page == MOSAICO_UI_PANEL_BRIGHTNESS) s.brightness_slider = arg;
      else if (s.page == MOSAICO_UI_PANEL_VOLUME) s.volume_slider = arg;
      else if (s.page == MOSAICO_UI_PANEL_SLEEP) s.sleep_slider = arg;
      runtime_ui_event(MOSAICO_UI_EV_PANEL_SLIDER, arg);
      break;
    case GSP_SYSTEM_ACTION_PANEL_WIFI_SETUP:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_WIFI_SETUP, 0);
      break;
    case GSP_SYSTEM_ACTION_PANEL_WIFI_PASSWORD:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_WIFI_PASSWORD, 0);
      break;
#if MOSAICO_WITH_ONBOARDING_UI
    case GSP_SYSTEM_ACTION_PANEL_HELP:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_HELP, 0);
      break;
#endif
    case GSP_SYSTEM_ACTION_PANEL_AI_CONNECT:
      runtime_ui_event(MOSAICO_UI_EV_PANEL_AI_CONNECT, 0);
      break;
    case GSP_SYSTEM_ACTION_PANEL_RESET_PRESS:
      /* GSP routes the press sample after its pointer observer saw it. */
      s.reset_tracking = s.reset_pressed = s.reset_inside = true;
      s.reset_dragged = false;
      s.reset_y0 = s.pointer_y;
      runtime_ui_event(MOSAICO_UI_EV_RESET_PRESS, 0);
      break;
    default:
      break;
  }
}
