/* The seam between runtime state and drawing (docs/GSP-UI-ARCHITECTURE.md).
 *
 * Plain C: no GSP header. The state side (the mosaico_runtime_* units) owns
 * every decision, deadline and visibility it reads; a surface owns only its
 * objects, paint order, raising, animation internals and drawing caches.
 * State drives a surface through the intent calls below, and everything a
 * surface reports back arrives through runtime_ui_event().
 *
 * The implementation is src/gsp/ (M4c), on the precompiled system scene.
 * There is no vtable; host tests link recording stubs. Every surface draws
 * behind this seam; the runtime units hold no drawing. The runtime passes the
 * UI's root through as a void pointer and colours as 0xRRGGBB.
 *
 * Every call runs on the runtime's thread (GSP's render task). Colours are
 * 0xRRGGBB.
 */
#pragma once

#include "mosaico_runtime_namespace.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t mosaico_rgb_t;

/* ─────────── events (drawing → state) ─────────── */
typedef enum {
  MOSAICO_UI_EV_NONE = 0,
  MOSAICO_UI_EV_LANG_SELECT,          /* arg: 0 Chinese, 1 English, -1 toggle */
  MOSAICO_UI_EV_PANEL_ROUTE,          /* arg: panel page */
  MOSAICO_UI_EV_PANEL_CLOSE,
  MOSAICO_UI_EV_PANEL_BACK,
  MOSAICO_UI_EV_PANEL_SOUND_TOGGLE,
  MOSAICO_UI_EV_PANEL_HAPTIC_TOGGLE,
  MOSAICO_UI_EV_PANEL_LANGUAGE,       /* arg: 1 English */
  MOSAICO_UI_EV_PANEL_SLEEP_NOW,
  MOSAICO_UI_EV_PANEL_SLIDER,         /* arg: raw slider value; state applies the detent */
  MOSAICO_UI_EV_PANEL_STYLE,          /* arg: the current mode's style */
  MOSAICO_UI_EV_PANEL_WIFI_SETUP,          /* set up Wi-Fi with a phone */
  MOSAICO_UI_EV_PANEL_WIFI_PASSWORD,       /* type the known network's password */
  MOSAICO_UI_EV_PANEL_HELP,
  MOSAICO_UI_EV_PANEL_AI_CONNECT,
  MOSAICO_UI_EV_RESET_PRESS,
  MOSAICO_UI_EV_RESET_HOLDING,
  MOSAICO_UI_EV_RESET_RELEASE,        /* arg: 1 released inside the button */
  MOSAICO_UI_EV_RESET_CANCEL,
  MOSAICO_UI_EV_PANEL_SETTLED,
  MOSAICO_UI_EV_PROV_PRIMARY,
  MOSAICO_UI_EV_PROV_RETRY,
  MOSAICO_UI_EV_PROV_NET,          /* arg: the scanned network's list item */
  MOSAICO_UI_EV_PROV_RESCAN,       /* the network list's refresh */
  MOSAICO_UI_EV_PROV_NET_PHONE,    /* fall back to the phone SoftAP */
  MOSAICO_UI_EV_PROV_KEY_BACK,     /* the password page's close */
  MOSAICO_UI_EV_PROV_KEY_OK,       /* the keyboard's GO or the page's join */
  MOSAICO_UI_EV_PROV_KEY_TAP,      /* a finger landed on a keyboard key */
  /* The boot overlay's fade-out has ended: it no longer covers the voice
   * card. Sent from the fade's own end, never from a C deadline. */
  MOSAICO_UI_EV_BOOT_HIDDEN,
  MOSAICO_UI_EV_GUIDE_NEXT,
  MOSAICO_UI_EV_GUIDE_SKIP,
  MOSAICO_UI_EV_VOICE_END,
  MOSAICO_UI_EV_VOICE_EXPAND_TOGGLE,
  MOSAICO_UI_EV_ACTIVATION_LATER,
  MOSAICO_UI_EV_PAIRING_CANCEL,       /* the pairing card's Cancel */
  MOSAICO_UI_EV_STAGE_SETTLED,
  MOSAICO_UI_EV_NAV_MODE_COMMITTED,   /* arg: direction (GSP page_flow) */
  MOSAICO_UI_EV_NAV_MODE_REBOUNDED,
  MOSAICO_UI_EV_NAV_PANEL_RELEASED,   /* arg: 1 open (GSP drawer) */
  MOSAICO_UI_EV_COUNT
} mosaico_ui_event_t;

/* State side: the one way back from any surface. */
void runtime_ui_event(mosaico_ui_event_t event, int32_t arg);
/* State side: whether a panel control may act now (the panel is open and
 * neither dragged nor settling); asked before a control event is sent. */
bool runtime_panel_controls_live(void);

/* ─────────── services ─────────── */
/* The runtime clock, in milliseconds. Every state deadline uses it. */
uint32_t mosaico_ui_clock_ms(void);

/* The theme accent of the toast, the pills and the activation page; and the
 * language of static copy (the i18n registry). */
void mosaico_ui_apply_theme(mosaico_rgb_t accent);
void mosaico_ui_apply_language(bool lang_en);

/* The fonts system text is drawn in. */
typedef enum {
  MOSAICO_UI_FONT_BODY_24,
  MOSAICO_UI_FONT_CONVERSATION,
} mosaico_ui_font_t;
/* Copy src into dst (always terminated) as the font can draw it: a code
 * point the font lacks becomes a middle dot and control characters a space.
 * Toasts, notifications, the SSID and transcripts are filtered before state
 * keeps or compares them. */
void mosaico_ui_text_filter(mosaico_ui_font_t font, char *dst, size_t capacity,
                            const char *src);

/* ─────────── S1 stage: Home pages and their motion ─────────── */
/* The stage owns the page motion, its phases and settle deadline, and the
 * neighbour and Home previews. State owns the committed page and every
 * navigation event: the stage asks for renders and reports each commit
 * through the runtime_nav_* callbacks below. */
/* Commit a page swipe towards dx's side (mode is the incoming page), a
 * style change, or Home. */
void mosaico_ui_stage_mode_commit(int dx, uint8_t mode, uint32_t now);
void mosaico_ui_stage_style_change(uint8_t style, uint32_t now);
void mosaico_ui_stage_home_commit(uint32_t now);
void mosaico_ui_stage_tick(uint32_t now);
/* A transition or its settle is in progress. */
bool mosaico_ui_stage_busy(void);
/* A pointer-release observation window is not a navigation animation. */
bool mosaico_ui_stage_product_input_ready(void);
/* State: the committed page, and the callbacks the stage makes. */
uint8_t runtime_nav_mode(void);
/* Home is shown in its default style: a Home stroke has nothing to preview. */
bool runtime_nav_at_home(void);
/* Render a page on the live tree without committing it (home_default: Home
 * in its default style and accent). */
void runtime_nav_render(uint8_t mode, bool home_default);
/* Show a page's position dots and name. */
void runtime_nav_hint(uint8_t mode);
void runtime_nav_mode_committed(uint32_t now);
void runtime_nav_style_committed(uint32_t now);
/* State: how a page swipe or a control-centre pull ended, from GSP's page
 * flow or drawer (runtime_gesture_native_outcome()). The stroke's start and
 * end points go to the product's gesture notification. */
void runtime_nav_mode_released(bool committed, int dx, int16_t x0, int16_t y0,
                               int16_t x1, int16_t y1, uint32_t now);
void runtime_nav_panel_released(bool open, int16_t x0, int16_t y0,
                                int16_t x1, int16_t y1, uint32_t now);
/* State: the runtime clock read through its monotonic guard. */
uint32_t runtime_now(void);

/* ─────────── S2 position dots ─────────── */
/* Lay out count dots with mode selected, and reveal them. */
void mosaico_ui_dots_show(uint8_t mode, uint8_t count, mosaico_rgb_t accent);
void mosaico_ui_dots_hide(void);

/* ─────────── S3 home bar ─────────── */
void mosaico_ui_homebar_show(void);
void mosaico_ui_homebar_hide(void);
/* covered: a full-screen surface hides the bar. Otherwise keep_shown keeps
 * it shown, fully opaque and above the panel. */
void mosaico_ui_homebar_cover(bool covered, bool keep_shown);

/* ─────────── S4 status bar and mode name ─────────── */
/* One sample of the platform status, already validated. */
typedef struct {
  int8_t hour, minute;                 /* -1: unknown */
  bool wifi_online, wifi_connecting;
  bool ai_ready, ai_connecting;
  int8_t battery_pct;                  /* -1: unknown */
  bool external_power;
  mosaico_rgb_t accent;                /* a connecting indicator's colour */
} mosaico_ui_status_t;
/* Show the bar, raised above the panel sheet if that covers it, or hide it. */
void mosaico_ui_status_show(bool visible);
/* The bar's black background, or none: full-bleed product artwork shows
 * through while the clock and indicators stay. */
void mosaico_ui_status_transparent(bool transparent);
/* Draw a new sample (NULL: none since the last call). The Wi-Fi and AI
 * indicators pulse while they connect and the bar is visible. */
void mosaico_ui_status_update(const mosaico_ui_status_t *sample, bool visible);
/* The mode name in the middle of the bar: revealed, or faded out. */
void mosaico_ui_status_name_show(const char *name);
void mosaico_ui_status_name_hide(void);

/* ─────────── S5 brightness and volume HUD ─────────── */
typedef enum { MOSAICO_UI_HUD_BRIGHTNESS, MOSAICO_UI_HUD_VOLUME } mosaico_ui_hud_kind_t;
/* Show the applied value (0..100) above every other surface, over the app,
 * which stays visible around the readout card. */
void mosaico_ui_hud_show(mosaico_ui_hud_kind_t kind, uint8_t value, bool lang_en,
                         mosaico_rgb_t accent);
/* Retarget the fill to a 0..10000 level; the number stays at the value. */
void mosaico_ui_hud_follow(uint16_t level);
void mosaico_ui_hud_hide(void);

/* ─────────── S6 toast ─────────── */
/* One slot, last wins; the text is already filtered. */
void mosaico_ui_toast_show(const char *text);
/* Hide at once: its lifetime ended, or the panel opened over it. */
void mosaico_ui_toast_hide(void);
/* Withdraw it early: also stops an entry animation still running. */
void mosaico_ui_toast_dismiss(void);

/* ─────────── S7 wake-guard pill ─────────── */
/* Shown above all chrome while the wake guard lasts. */
void mosaico_ui_pill_show(void);
void mosaico_ui_pill_hide(void);

/* ─────────── S8 control centre ─────────── */
typedef enum {
  MOSAICO_UI_PANEL_MAIN, MOSAICO_UI_PANEL_CONNECTION, MOSAICO_UI_PANEL_SETTINGS,
  MOSAICO_UI_PANEL_WIFI, MOSAICO_UI_PANEL_AI, MOSAICO_UI_PANEL_BRIGHTNESS,
  MOSAICO_UI_PANEL_VOLUME, MOSAICO_UI_PANEL_SLEEP, MOSAICO_UI_PANEL_LANGUAGE,
  MOSAICO_UI_PANEL_NOTIFICATIONS, MOSAICO_UI_PANEL_RESET, MOSAICO_UI_PANEL_APPEARANCE, MOSAICO_UI_PANEL_CLAW,
} mosaico_ui_panel_page_t;
enum { MOSAICO_UI_PANEL_STYLES = 8, MOSAICO_UI_PANEL_STYLE_BYTES = 64 };
/* What the control centre shows. The Wi-Fi and AI fields are sampled only
 * for the connection pages, which alone show them. */
typedef struct {
  uint8_t page;                        /* mosaico_ui_panel_page_t */
  bool lang_en;
  uint8_t brightness, volume;          /* volume: the effective volume, 0 muted */
  bool sounds, haptic;
  /* Auto sleep: the user's choice (mosaico_idle_sleep_option_t), unless the
   * product manages sleep itself. */
  bool sleep_configurable;
  uint8_t sleep_option;
  /* App appearance: shown unless the product owns the mode's style
   * navigation; the mode's styles, their names (product text) and the one
   * selected. */
  bool appearance;
  uint8_t style_count, style;
  const char (*style_names)[MOSAICO_UI_PANEL_STYLE_BYTES];
  bool wifi_online, wifi_connecting;
  /* The station has a configured network: the Wi-Fi page offers typing its
   * password on the device. */
  bool wifi_known, wifi_setup, ai_setup;
  /* Online with a product page on the joined network: where to open it
   * ("浏览器打开 10.18.40.42"), shown in place of the online description;
   * empty otherwise. */
  const char *wifi_address;
  /* The ESP-Claw management console runs: the connection page offers the
   * Claw page (MOSAICO_UI_PANEL_CLAW). */
  bool claw_console;
  bool ai_ready, ai_connecting, binding;
  /* ESP-Claw owns the AI entry point: the AI row and page say so instead of
   * XiaoZhi's state, and offer no action. */
  bool ai_claw;
  uint8_t notification_count;
  const char (*notifications)[120];
  mosaico_rgb_t accent;
} mosaico_ui_panel_t;
/* Send the sheet open or closed. true: it animates, and PANEL_SETTLED (or
 * the state's deadline through settle_now) ends it; false: it was already
 * resting there. settling: an earlier move has not settled yet. */
bool mosaico_ui_panel_move(bool open, bool settling, uint32_t now);
void mosaico_ui_panel_settle_now(uint32_t now);
/* A pull GSP's drawer follows: the sheet takes its moving opacity. */
void mosaico_ui_panel_drag_begin(void);
/* The page being left keeps its scroll position; show_page builds the
 * model's page; home forgets the Settings scroll. */
void mosaico_ui_panel_show_page(const mosaico_ui_panel_t *panel);
void mosaico_ui_panel_home(void);
void mosaico_ui_panel_refresh(const mosaico_ui_panel_t *panel);
void mosaico_ui_panel_sound(bool sounds, bool lang_en);
/* The reset label's language, unless a hold is showing its progress. */
void mosaico_ui_panel_language(bool lang_en, bool reset_holding);
void mosaico_ui_panel_slider_snap(uint8_t value);
/* The factory-reset hold: raised while held, or cleared; the fill follows
 * the time held. */
void mosaico_ui_panel_reset_hold(bool holding, bool lang_en);
void mosaico_ui_panel_reset_fill(uint32_t held_ms);
/* The handle's bounce, while the settled main page shows. */
void mosaico_ui_panel_hint(bool allowed);
/* Disable top-edge pulls while a full-screen overlay owns input. */
void mosaico_ui_panel_pullable(bool pullable);
/* The panel's pixels changed: changed refreshes its cached image once the
 * closed sheet is parked; mark_dirty whenever it is closed. */
/* The sheet's own timers at their place in the runtime tick: hint_allowed
 * lets the handle resume, closed lets the cache refresh. */
void mosaico_ui_panel_tick(uint32_t now, bool hint_allowed, bool closed);

/* Wi-Fi setup. The board reports hotspot, phone joined, connecting,
 * connected and failed as steps 0..4. */
typedef enum {
  MOSAICO_WIFI_PHONE, MOSAICO_WIFI_NETWORKS, MOSAICO_WIFI_PASSWORD, MOSAICO_WIFI_JOINING,
} mosaico_wifi_page_t;
typedef struct {
  uint8_t prov_step;
  mosaico_wifi_page_t page;
  bool identity_ready, lang_en;
  mosaico_rgb_t accent;
} mosaico_ui_boot_t;
/* The Wi-Fi setup layout at the current step. */
void mosaico_ui_boot_form(const mosaico_ui_boot_t *boot);
/* The hotspot's name as the font draws it, and its no-password Wi-Fi QR. */
bool mosaico_ui_boot_set_identity(const char *ssid_filtered, const char *qr_payload);
/* The scanned networks, strongest first: up to MOSAICO_UI_BOOT_NETS filtered
 * names and which are open. Until ready the title's spinner turns and the
 * list is hidden; then the refresh shows. */
enum { MOSAICO_UI_BOOT_NETS = 12 };
void mosaico_ui_boot_networks(const char (*ssid)[33], const bool *open, uint8_t count,
                              bool ready);
/* Open the password page and its keyboard for ssid_filtered; GSP's edit
 * buffer starts empty. Closing detaches it and forgets what was typed. */
void mosaico_ui_boot_keyboard_open(const char *ssid_filtered);
void mosaico_ui_boot_keyboard_close(void);
bool mosaico_ui_boot_keyboard_text(char *out, size_t capacity);
void mosaico_ui_boot_link_ssid(const char *ssid_filtered);
/* Retry hides itself and gives the primary button its full width back. */
void mosaico_ui_boot_retry_hide(void);
/* The joining dot stops breathing. */
void mosaico_ui_boot_breathe_stop(void);
/* The overlay's accent-following parts (spinner, retry). */
void mosaico_ui_boot_theme(mosaico_rgb_t accent);
void mosaico_ui_boot_setup_language(bool lang_en);
void mosaico_ui_boot_show(void);
/* The overlay keeps covering until the fade ends and BOOT_HIDDEN is sent. */
void mosaico_ui_boot_hide(uint16_t fade_ms);

/* ─────────── S10 gesture guide ─────────── */
/* The footer buttons (Skip, Next) overlap real gesture origins; the state
 * decides which presses they own. */
enum { MOSAICO_UI_GUIDE_FOOTER_Y = 400, MOSAICO_UI_GUIDE_FOOTER_H = 60 };
typedef enum {
  MOSAICO_UI_GUIDE_HINT, MOSAICO_UI_GUIDE_KEEP_GOING, MOSAICO_UI_GUIDE_RELEASE,
} mosaico_ui_guide_fb_t;
/* A page (0..4); right_edge: a practice stroke started at the right edge. */
void mosaico_ui_guide_render(uint8_t step, bool lang_en, bool right_edge);
/* Tinted with the theme accent before it shows (a 250 ms fade in). */
void mosaico_ui_guide_accent(mosaico_rgb_t accent);
void mosaico_ui_guide_show(void);
void mosaico_ui_guide_hide(void);
/* A practice stroke in progress (offset 0..10 along the illustration, -1:
 * outside the page's origin), and a completed one. */
void mosaico_ui_guide_practice(int8_t offset, bool right_edge,
                               mosaico_ui_guide_fb_t feedback, bool ready,
                               bool lang_en);
void mosaico_ui_guide_complete(bool lang_en);
/* One frame of the C-timed illustration loop (offset 0..10). */
/* The key page's hold demo: filled over the held time, emptied on release. */
void mosaico_ui_guide_key_fill(uint32_t held_ms);
void mosaico_ui_guide_key_release(void);

/* ─────────── S11 voice card, S12 activation page ─────────── */
/* The card's status line. */
typedef enum {
  MOSAICO_UI_VOICE_CONNECTING, MOSAICO_UI_VOICE_LISTENING_SPEAK,
  MOSAICO_UI_VOICE_LISTENING_TAP, MOSAICO_UI_VOICE_LISTENING_RELEASE,
  MOSAICO_UI_VOICE_THINKING, MOSAICO_UI_VOICE_REPLYING, MOSAICO_UI_VOICE_REPLY,
  MOSAICO_UI_VOICE_TRANSCRIBED, MOSAICO_UI_VOICE_OFFLINE, MOSAICO_UI_VOICE_ERROR,
} mosaico_ui_voice_label_t;
/* One presentation of the card. */
typedef struct {
  uint8_t status;         /* the voice status: a new one relayouts the card */
  uint8_t label;          /* mosaico_ui_voice_label_t */
  bool lang_en, bars, animate;
  bool processing;        /* the thinking bars are short */
  bool focused;           /* the expanded reading layout */
  const char *context;    /* the current app's name */
  const char *detail;     /* the transcript (runtime lifetime); NULL hides it */
  bool detail_dirty;      /* the transcript's text changed in place */
  bool assistant;
} mosaico_ui_voice_t;
/* true: the transcript was drawn, so detail_dirty is consumed. */
bool mosaico_ui_voice_present(const mosaico_ui_voice_t *voice);
/* The card hides with its bars still and its transcript hidden. */
void mosaico_ui_voice_hide(void);
void mosaico_ui_voice_card_show(bool show);
void mosaico_ui_voice_bars(bool show, bool running);
/* The collapsed or the expanded reading layout. */
void mosaico_ui_voice_layout(bool focused);
/* Whether a point is on the card in its current layout. */
bool mosaico_ui_voice_card_contains(int16_t x, int16_t y);
/* Whether the text needs more than the collapsed card's two lines. */
bool mosaico_ui_voice_detail_overflows(const char *text);
typedef enum {
  MOSAICO_UI_ACT_NONE, MOSAICO_UI_ACT_LATER,
} mosaico_ui_act_hit_t;
/* The page covers the card; code is the six-digit binding code (runtime
 * lifetime) or NULL for a placeholder. true: the code was drawn, so a dirty
 * code is consumed. */
bool mosaico_ui_activation_show(const char *code, bool code_dirty, bool lang_en);
void mosaico_ui_activation_page_show(bool show);
/* Which of the page's controls a point lands on. */
mosaico_ui_act_hit_t mosaico_ui_activation_hit(int16_t x, int16_t y);

/* ─────────── S13 power: off overlay and dim layer ─────────── */
/* Fade the black overlay in (150 ms) or out (120 ms). */
void mosaico_ui_power_set_off(bool off);
/* The charging screen's state: shown in place of the off overlay while
 * charging; percent -1 is unknown. */
void mosaico_ui_power_set_charging(bool charging, int percent);
/* The pairing card: a full-screen code a web client asked for, above the
 * app and the panel, below the off overlay. code: six digits. */
void mosaico_ui_pairing_show(const char *code, bool lang_en);
void mosaico_ui_pairing_hide(void);

/* ─────────── build ─────────── */
typedef struct {
  mosaico_rgb_t accent;                /* the default theme's */
  bool lang_en;
  uint8_t mode_count;
  uint8_t brightness;                  /* the simulator's dim layer */
  const mosaico_ui_panel_t *panel;     /* the control centre, closed on its main page */
  uint8_t panel_settled_opa_pct, panel_motion_opa_pct;
} mosaico_ui_init_t;
/* Build every surface once, hidden, in paint order under the native root,
 * except the status bar, which status_build adds above everything last.
 * true: the HUD was built. */
bool mosaico_ui_build(void *native_root, const mosaico_ui_init_t *init);
void mosaico_ui_status_build(void);
