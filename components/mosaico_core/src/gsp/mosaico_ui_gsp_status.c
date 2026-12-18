/* Owns: the status bar on GSP.
 * Tested by: ui_gsp_surface_quick (tools/gsp_surface_gate.py),
 * ui_seam_boundary; tools/gsp_runtime_run.py. */
/* GSP implementation of the seam's status bar (S4 in private/mosaico_ui.h):
 * the clock, the Wi-Fi and AI indicators with their states and connecting
 * pulse, the battery with its level and charge badge, and the mode name's
 * slot, as the LVGL UI drew them (the parity reference), and
 * tools/gsp_surface_gate.py drives it with seam calls and holds its settled
 * frames to the pinned ones that matched the LVGL UI's.
 *
 * The bar is precompiled in the system scene
 * (components/mosaico_core/ui/fragments/status.json) as shared UI above the
 * page roots (docs/GSP-UI-ARCHITECTURE.md). This file only feeds it data and
 * intent, through gspc's generated typed helpers; it never draws, lays out or
 * steps a property.
 *
 * Which GSP construct carries what:
 * - the bar: a `container` shown through its visibility setter, whose black
 *   fill is a rect of its own that a product's full-bleed scene hides
 *   (mosaico_rt_set_status_bar_transparent()). It sits outside the Home
 *   `page_flow`. The flow's viewport starts at y=48, so a drag — which
 *   snapshots that composited viewport — cannot carry the bar with the page;
 * - the clock: a `label` with a text bind. Its characters never kern, so GSP's
 *   own runtime text lands where LVGL puts it (decision O2);
 * - each indicator state: its own icon `label`, because GSP cannot change a
 *   label's glyph. C shows the one the state names;
 * - the indicator colours and the connecting pulse: the dynamic theme tokens
 *   `wifi_tint` and `bot_tint`. A theme colour is the colour gspc generates
 *   animation helpers for, so the pulse is one GSP playback
 *   (gsp_system_theme_play_*: 700 ms, alternate, repeating, ease-in-out) that
 *   GSP runs. LVGL fades the mask's text_opa 110..255 over the bar's uniform
 *   black, so the playback's other end is the pre-blended colour at 110
 *   (mosaico_opa, decision O3);
 * - the battery: the `battery` theme token tints the outline, the level and
 *   the dash together; the level and unknown dash are native-size A8 masks that retain
 *   the reference's radius-one corner coverage. At 0 % neither
 *   draws anything;
 * - the charge badge: an icon `label` the external-power state shows.
 *
 * GSP suppresses no no-op write: writing a value it already holds repaints the
 * object. Each setter below is therefore guarded by the value last written.
 *
 * The mode name is the product's (R.ad->modes[].zh/.en). It is drawn in the
 * clock's face, mosaico_emphasis_20, in the middle of the bar: the runtime
 * reveals it when a page settles and hides it MOSAICO_SPEC_STATUS_NAME_MS
 * later. Runtime text in that face cannot hold a kerned pair, so the label's
 * charset is the largest kern-free subset that still covers the placeholder
 * mode names.
 */
#include "mosaico_ui_gsp_surface.h"

#include <stdio.h>
#include <string.h>

#include "mosaico_opa.h"
#include "mosaico_spec.h"
#define GSP_BUNDLE_ENABLE_RAW_IDS 1
#include "mosaico_system_gsp.h"

enum {
  /* The LVGL UI's connecting pulse. */
  PULSE_MS = 700, PULSE_LOW_OPA = 110,
  /* As the LVGL UI: at or below, the level is drawn as low. */
  BATTERY_LOW_PCT = 20,
  /* Vibe Mode: full battery (>= 95%) is drawn in green even when not charging. */
  BATTERY_FULL_GREEN_PCT = 95,
};

/* The bar's own background, which a pre-blended pulse colour blends over. */
#define STATUS_BG 0x000000u
#define STATUS_ONLINE 0xE3E7E9u
#define STATUS_OFFLINE 0x7E8790u
#define STATUS_CHARGE 0x63DCA0u

/* What was last written, so an unchanged value is not written again. */
typedef struct {
  uint32_t colour;
  bool pulsing;
  bool valid;
} tint_t;

static const visible_fn k_level_visible[] = {
  gsp_system_status_level_01_set_visible, gsp_system_status_level_02_set_visible,
  gsp_system_status_level_03_set_visible, gsp_system_status_level_04_set_visible,
  gsp_system_status_level_05_set_visible, gsp_system_status_level_06_set_visible,
  gsp_system_status_level_07_set_visible, gsp_system_status_level_08_set_visible,
  gsp_system_status_level_09_set_visible, gsp_system_status_level_10_set_visible,
  gsp_system_status_level_11_set_visible, gsp_system_status_level_12_set_visible,
  gsp_system_status_level_13_set_visible, gsp_system_status_level_14_set_visible,
  gsp_system_status_level_15_set_visible, gsp_system_status_level_16_set_visible,
};
static esp_err_t (*const k_level_tint[])(esp_gsp_handle_t, uint32_t) = {
  gsp_system_status_level_01_set_tint, gsp_system_status_level_02_set_tint,
  gsp_system_status_level_03_set_tint, gsp_system_status_level_04_set_tint,
  gsp_system_status_level_05_set_tint, gsp_system_status_level_06_set_tint,
  gsp_system_status_level_07_set_tint, gsp_system_status_level_08_set_tint,
  gsp_system_status_level_09_set_tint, gsp_system_status_level_10_set_tint,
  gsp_system_status_level_11_set_tint, gsp_system_status_level_12_set_tint,
  gsp_system_status_level_13_set_tint, gsp_system_status_level_14_set_tint,
  gsp_system_status_level_15_set_tint, gsp_system_status_level_16_set_tint,
};

static struct {
  bool built, visible;
  mosaico_ui_status_t value;
  char clock[8];
  tint_t wifi, bot, battery;
  int8_t level;                 /* the percentage last shown */
  uint8_t level_width;
  uint32_t image_tint;
  /* Which mask shows, per indicator and state: 1 shown, 0 hidden, -1 unknown. */
  int8_t wifi_on, wifi_off, bot_on, bot_off;
  int8_t level_shown, dash_shown, power_shown, battery_shown, fill_shown;
  int8_t name_shown;
  char name[64];
} s;

/* The product's choice of background, kept across a rebuild of the bar. */
static bool s_transparent;
static uint8_t s_safe_inset;

static esp_gsp_handle_t ui(void) { return mosaico_ui_gsp_handle(); }

bool mosaico_rt_set_status_bar_safe_inset(uint8_t inset_px) {
  if (inset_px > 24u) return false;
  s_safe_inset = inset_px;
  if (!ui()) return true;
  const esp_gsp_err_t left = gsp_system_status_left_set_x(ui(), inset_px);
  const esp_gsp_err_t right = gsp_system_status_right_set_x(ui(), -(int32_t)inset_px);
  return left == ESP_GSP_OK && right == ESP_GSP_OK;
}

/* The colour GSP draws a mask in while LVGL holds it at `opa` over the bar:
 * an A8 mask blends exactly as a glyph does (M3, sim/test_icon_fade.c). */
static uint32_t pre_blended(mosaico_rgb_t colour, uint8_t opa) {
  return mosaico_opa_gsp_text_colour((uint16_t)mosaico_ui_gsp_rgb565(colour),
                                     (uint16_t)mosaico_ui_gsp_rgb565(STATUS_BG), opa);
}

static void show(int8_t *last, bool visible, visible_fn set) {
  show_changed(ui(), set, last, visible, "status visibility");
}

/* One theme tint: a plain colour, or the connecting pulse GSP plays. */
static void tint(tint_t *last, mosaico_rgb_t colour, bool pulsing,
                 esp_err_t (*set)(esp_gsp_handle_t, uint32_t),
                 esp_err_t (*play)(esp_gsp_handle_t, uint32_t, uint32_t,
                                   const esp_gsp_animation_config_t *),
                 stop_fn stop) {
  const uint32_t value = mosaico_ui_gsp_rgb565(colour);
  if (last->valid && last->colour == value && last->pulsing == pulsing) return;
  if (last->valid && last->pulsing) (void)stop(ui());
  if (pulsing) {
    const esp_gsp_animation_config_t config = {.duration_ms = PULSE_MS,
                                               .delay_ms = 0,
                                               .iterations = 0,
                                               .alternate = true,
                                               .ease = ESP_GSP_EASE_IN_OUT};
    (void)play(ui(), pre_blended(colour, PULSE_LOW_OPA), value, &config);
  } else {
    (void)set(ui(), value);
  }
  *last = (tint_t){.colour = value, .pulsing = pulsing, .valid = true};
}

/* status_pulses_update(): an indicator pulses while it connects and the bar
 * shows. */
static void indicators(bool visible) {
  const mosaico_ui_status_t *v = &s.value;
  const bool wifi_live = v->wifi_online || v->wifi_connecting;
  const bool bot_live = v->ai_ready || v->ai_connecting;
  show(&s.wifi_on, wifi_live, gsp_system_status_wifi_set_visible);
  show(&s.wifi_off, !wifi_live, gsp_system_status_wifi_off_set_visible);
  show(&s.bot_on, bot_live, gsp_system_status_bot_set_visible);
  show(&s.bot_off, !bot_live, gsp_system_status_bot_off_set_visible);
  tint(&s.wifi,
       v->wifi_online ? STATUS_ONLINE : v->wifi_connecting ? v->accent : STATUS_OFFLINE,
       visible && v->wifi_connecting && !v->wifi_online, gsp_system_theme_set_wifi_tint,
       gsp_system_theme_play_wifi_tint, gsp_system_theme_stop_wifi_tint);
  tint(&s.bot, v->ai_ready ? STATUS_ONLINE : v->ai_connecting ? v->accent : STATUS_OFFLINE,
       visible && v->ai_connecting && !v->ai_ready, gsp_system_theme_set_bot_tint,
       gsp_system_theme_play_bot_tint, gsp_system_theme_stop_bot_tint);
}

/* The battery: the outline theme and matching mask tints, then the exact
 * native fill width, the unknown-level dash, or neither at 0 %. */
static void battery(const mosaico_ui_status_t *sample) {
  tint(&s.battery,
       (sample->external_power || sample->battery_pct >= BATTERY_FULL_GREEN_PCT) ? STATUS_CHARGE
       : sample->battery_pct < 0 ? STATUS_OFFLINE
       : sample->battery_pct <= BATTERY_LOW_PCT ? MOSAICO_SPEC_COLOR_DANGER
                                                : STATUS_ONLINE,
       false, gsp_system_theme_set_battery, gsp_system_theme_play_battery,
       gsp_system_theme_stop_battery);
  if (s.image_tint != s.battery.colour) {
    s.image_tint = s.battery.colour;
    (void)gsp_system_status_dash_set_tint(ui(), s.image_tint);
    for (size_t i = 0; i < sizeof k_level_tint / sizeof k_level_tint[0]; i++)
      (void)k_level_tint[i](ui(), s.image_tint);
  }
  show(&s.battery_shown, true, gsp_system_status_battery_set_visible);
  const int8_t pct = sample->battery_pct;
  show(&s.dash_shown, pct < 0, gsp_system_status_dash_set_visible);
  show(&s.level_shown, pct > 0, gsp_system_status_level_set_visible);
  if (pct > 0 && s.level != pct) {
    s.level = pct;
    const int32_t value = pct > 100 ? 100 : pct;
    /* The original gauge rounds to a native pixel and floors nonzero levels
     * at one pixel. Each tiny mask retains its radius-one corner coverage. */
    uint8_t width = (uint8_t)((16 * value + 50) / 100);
    if (!width) width = 1;
    if (width != s.level_width) {
      if (s.level_width) (void)k_level_visible[s.level_width - 1](ui(), false);
      (void)k_level_visible[width - 1](ui(), true);
      s.level_width = width;
    }
  }
  show(&s.power_shown, sample->external_power, gsp_system_status_power_set_visible);
}

/* LVGL builds the bar above every other surface; the scene already holds it
 * there, so the build only starts the bar's own state. */
void mosaico_ui_status_build(void) {
  if (!ui()) return;
  memset(&s, 0, sizeof s);
  s.built = true;
  (void)mosaico_rt_set_status_bar_safe_inset(s_safe_inset);
  s.value = (mosaico_ui_status_t){.hour = -1, .minute = -1, .battery_pct = -2};
  s.wifi_on = s.wifi_off = s.bot_on = s.bot_off = -1;
  s.level = -2;
  s.image_tint = UINT32_MAX;
  s.level_shown = s.dash_shown = s.power_shown = s.battery_shown = s.fill_shown = -1;
  s.name_shown = -1;
  (void)gsp_system_status_set_visible(ui(), false);
  show(&s.fill_shown, !s_transparent, gsp_system_status_fill_set_visible);
  snprintf(s.clock, sizeof s.clock, "--:--");
  (void)gsp_system_status_time_set_text(ui(), s.clock);
}

void mosaico_ui_status_show(bool visible) {
  if (!s.built || s.visible == visible) return;
  s.visible = visible;
  (void)gsp_system_status_set_visible(ui(), visible);
  if (visible) (void)gsp_system_status_time_set_text(ui(), s.clock);
}

/* Over a transparent bar the connecting pulse's low end stays the colour
 * pre-blended over black: GSP has no runtime text opacity to blend it over
 * the product's artwork instead. */
void mosaico_ui_status_transparent(bool transparent) {
  s_transparent = transparent;
  if (s.built) show(&s.fill_shown, !transparent, gsp_system_status_fill_set_visible);
}

void mosaico_ui_status_update(const mosaico_ui_status_t *sample, bool visible) {
  if (!s.built) return;
  if (sample) {
    char clock[8];
    if (sample->hour >= 0 && sample->minute >= 0)
      snprintf(clock, sizeof clock, "%02d:%02d", sample->hour, sample->minute);
    else
      snprintf(clock, sizeof clock, "--:--");
    if (strcmp(s.clock, clock)) {
      snprintf(s.clock, sizeof s.clock, "%s", clock);
      (void)gsp_system_status_time_set_text(ui(), s.clock);
    }
    battery(sample);
    s.value = *sample;
  }
  indicators(visible);
}

/* The page name, centred in the bar. Empty text hides it. */
void mosaico_ui_status_name_show(const char *name) {
  char shown[sizeof s.name];
  if (!s.built || !ui()) return;
  mosaico_ui_text_filter(MOSAICO_UI_FONT_CONVERSATION, shown, sizeof shown,
                         name ? name : "");
  if (!shown[0]) {
    mosaico_ui_status_name_hide();
    return;
  }
  if (s.name_shown == 1 && strcmp(s.name, shown) == 0) return;
  snprintf(s.name, sizeof s.name, "%s", shown);
  CALL(gsp_system_status_name_set_text(ui(), s.name), "status name");
  show(&s.name_shown, true, gsp_system_status_name_set_visible);
}

void mosaico_ui_status_name_hide(void) {
  if (!s.built || !ui()) return;
  show(&s.name_shown, false, gsp_system_status_name_set_visible);
  s.name[0] = 0;
}
