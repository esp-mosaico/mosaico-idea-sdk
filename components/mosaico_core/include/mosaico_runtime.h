/**
 * Public product operations for the Mosaico device runtime.
 *
 * Firmware/behavior versions live in MOSAICO_FW_VERSION and
 * MOSAICO_FW_BEHAVIOR_REF below; do not restate them in prose.
 * The runtime owns global gestures, boot/provisioning flow, settings chrome,
 * indicators, HUD, toast, idle fade, and input arbitration. Product-specific
 * content is supplied only through mosaico_content_adapter_t. All display
 * coordinates use the native MOSAICO_SPEC_SCREEN_D square pixel space (480x480).
 *
 * Products must not duplicate or patch runtime
 * behavior locally. Replace the complete baseline when upgrading it.
 */
#ifndef MOSAICO_RUNTIME_H
#define MOSAICO_RUNTIME_H

#include "mosaico_setup.h"
#include <stdint.h>
#include <stdbool.h>
#include "mosaico_spec.h"
#include "mosaico_content_adapter.h"
#include "mosaico_product.h"
#include "mosaico_ui_cue.h"
#include "mosaico_haptic.h"
#include "mosaico_scheduler.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_FW_VERSION       "0.9.3"
#define MOSAICO_FW_BEHAVIOR_REF  "esp-mosaico-resolved-480 4.0.0 / sha256:2f57d3afc5bb35ce9d3803e316aaffb24ad4987a86b61a8b0d899449dcf2333f"

/* Reason codes for mosaico_state_t.off_reason. Append only. */
typedef enum {
  MOSAICO_OFF_REASON_NONE = 0,
  MOSAICO_OFF_REASON_IDLE,       /* Inactivity timeout expired. */
  MOSAICO_OFF_REASON_LOCK_KEY,   /* Lock-key click with nothing left to close. */
  MOSAICO_OFF_REASON_SYSTEM,     /* Any other explicit mosaico_rt_set_off(true). */
} mosaico_off_reason_t;

/* System-owned automatic screen-off choices. Values are translated to minutes
 * before persistence, keeping the VCB6 on-flash format stable. */
typedef enum {
  MOSAICO_IDLE_SLEEP_NEVER = 0,
  MOSAICO_IDLE_SLEEP_1_MIN,
  MOSAICO_IDLE_SLEEP_5_MIN,
  MOSAICO_IDLE_SLEEP_10_MIN,
  MOSAICO_IDLE_SLEEP_15_MIN,
  MOSAICO_IDLE_SLEEP_30_MIN,
  MOSAICO_IDLE_SLEEP_OPTION_COUNT,
} mosaico_idle_sleep_option_t;

/* Read-only state view. Mutations go through runtime APIs or input events. */
typedef struct {
  uint8_t  mode;                 /* Current mode index. */
  uint8_t  style[MOSAICO_SPEC_MAX_MODES];  /* Style index for each mode. */
  uint8_t  bri;                  /* 10..100 */
  uint8_t  vol;                  /* Configured non-zero restore level, 1..100. */
  bool     off;                  /* Screen-off state. */
  bool     panel_open;
  bool     ptt;                  /* Push-to-talk is active. */
  bool     provisioned;
  uint8_t  boot_stage;           /* 0=none, 2=Wi-Fi setup. Values 1 and 3 are reserved. */
  uint8_t  prov_step;            /* 0..4, where 4 is failure. */
  uint32_t suspend_until_ms;     /* Input suspension deadline; zero if idle. */
  bool     onboarded;            /* Onboarding completion persisted in NVS. */
  bool     skip_next;            /* Preserved for the saved state and Recovery hand-off. */
  bool     sounds;               /* System UI cues enabled; persisted. */
  /* Why the screen last went dark (mosaico_off_reason_t). Appended for field
   * diagnosis: a screen that sleeps at the wrong moment gets reported as
   * "it just went off", and the log had no way to say which rule fired. */
  uint8_t  off_reason;
  bool     speaker_muted;         /* Master output mute; vol keeps restore level. */
  bool     haptic_feedback;       /* Every system and product haptic is gated. */
  bool     lang_en;               /* Persisted UI language; false selects Chinese. */
  uint8_t  idle_sleep_minutes;    /* 0=product default, 1/5/10/15/30=minutes, 255=never. */
} mosaico_state_t;

/* Threading: product calls run on the runtime render thread from product
 * callbacks. Queue cross-task work through the board product event API.
 * The board privately owns startup, input injection and hardware hooks. */

/* Queries and controlled product operations. */
const mosaico_state_t *mosaico_rt_state(void);
/* Help, Wi-Fi, activation or pairing owns the screen. Products
 * should defer optional reminders without stopping their background clocks. */
bool mosaico_rt_setup_active(void);
/** Same monotonic, wrap-safe timebase as product events and on_frame(). */
uint32_t mosaico_rt_now_ms(void);
/** Latest clamped native-screen pointer sample. A query grants no ownership:
 * products must still respect system overlays, edge strips and swipe state.
 * Intended for product-owned Canvas timers; do not replace GSP's observer. */
bool mosaico_rt_pointer_sample(int16_t *x, int16_t *y);

/** True while a mode/style/panel drag or its release transition is rendered. */
bool mosaico_rt_swipe_render_active(void);
void mosaico_rt_toast(const char *utf8_1line);  /* One-line 1.7-second toast. */
void mosaico_rt_go_home(void);                  /* Return to the default screen. */
/** Open the main control center from a product UI callback. Returns false
 * while a system surface covers the product. A released tap's observer wait
 * does not block this navigation. UI owner only. */
bool mosaico_rt_open_control_center(void);

/* What one back step consumed. The runtime unwinds its surfaces in a fixed
 * priority order; an open settings panel closes in one step, from any of its
 * pages (the panel's own Back button returns a detail page to its parent).
 * The caller decides what "nothing left to leave" means (the lock key turns
 * the screen off). */
typedef enum {
  MOSAICO_RT_BACK_NONE = 0,   /* already at home; nothing was dismissed */
  MOSAICO_RT_BACK_OVERLAY,    /* guide, activation, panel detail or panel left */
  MOSAICO_RT_BACK_PRODUCT,    /* a product modal owns this step (raw key edges) */
  MOSAICO_RT_BACK_VOICE,      /* an active voice conversation was cancelled */
  MOSAICO_RT_BACK_STYLE,      /* the current mode returned to its first style */
  MOSAICO_RT_BACK_MODE,       /* returned to the home mode */
} mosaico_rt_back_t;

/* Leave the innermost surface: activation card -> guide -> settings panel ->
 * product modal -> voice turn -> style -> mode. A product modal consumes the
 * step only when the product receives key events (on_event). */
mosaico_rt_back_t mosaico_rt_back(void);
void mosaico_rt_set_off(bool off);
/* Product data and controlled mutations share the threading contract above. */
void mosaico_rt_product_invalidate(void);
/* Notify the runtime after a product callback has already updated what its
 * content shows. This schedules one deferred refresh without running
 * content_update() again; use it for low-rate clocks or freshly polled data,
 * not for every ambient animation frame. */
void mosaico_rt_product_content_changed(void);
bool mosaico_rt_navigate(uint8_t mode, uint8_t style);
/* Change the style that Home (mode 0) currently targets. The value is checked
 * against Home's style count and persisted with system state. A visible Home
 * page updates immediately; another visible mode remains untouched. */
bool mosaico_rt_set_home_style(uint8_t style);
/* Theme selection is intentionally runtime-only. Products that need theme
 * persistence own that preference in product state and restore it from
 * on_start() with this API; the legacy mosaico_state_t NVS layout stays stable. */
bool mosaico_rt_set_theme(uint8_t theme);
/* UI-owner settings calls show brief value feedback, including unchanged
 * values. An open matching settings slider refreshes in place instead. */
bool mosaico_rt_set_brightness(uint8_t pct);
/* Volume zero mutes while preserving the last configured non-zero level;
 * setting a non-zero level also clears mute. */
bool mosaico_rt_set_volume(uint8_t pct);
/* Explicit mute preserves vol so unmute restores the previous level. */
bool mosaico_rt_set_speaker_muted(bool muted);
/* Select the system inactivity timeout. Products may mark this setting
 * app-managed; persisted state continues to store a minute value. */
bool mosaico_rt_set_idle_sleep_option(mosaico_idle_sleep_option_t option);
/* Select the system inactivity timeout directly in minutes (0 = product
 * default, 1 / 2 / 5 / 10 / 15 / 30 = minutes, 255 = never). */
bool mosaico_rt_set_idle_sleep_minutes(uint8_t minutes);
/* Query known external USB/charger power state. Returns false until the first
 * power sample has arrived from the board. */
bool mosaico_rt_external_power(bool *external);
/* Switch persisted UI language (false = Chinese, true = English) and refresh
 * all system surfaces immediately. */
void mosaico_rt_set_language(bool lang_en);
/* Request a board factory reset through the runtime owner. */
void mosaico_rt_factory_reset(void);
/* Enable or disable every system UI cue. The preference persists alongside
 * the other user settings and also gates mosaico_rt_ui_cue(). */
void mosaico_rt_set_ui_sounds(bool on);
/* Inset the status bar's edge content for rounded cover glass (0..24 px).
 * The default zero preserves the square-panel layout. Product owner only. */
bool mosaico_rt_set_status_bar_safe_inset(uint8_t inset_px);
/* Select the 480px rounded-cover layout (R82, 4px guard) for system edges
 * and tutorial footers. Disabled preserves the default square geometry.
 * Call on the product owner after startup. */
bool mosaico_rt_set_rounded_glass_layout(bool enabled);
/* Enable or disable every system and product haptic. Disabling immediately
 * stops an active or pending motor pattern. */
bool mosaico_rt_set_haptic_feedback(bool enabled);
/* Request one system cue for a product-owned interaction (product keys,
 * content buttons). Honors the user's sounds switch; never blocks. */
void mosaico_rt_ui_cue(mosaico_ui_cue_t cue);
/* Request one haptic pattern for a product-owned event (e.g. a reminder).
 * Haptics are not coupled to the sounds switch; the product applies its own
 * quiet policy before requesting. Never blocks. */
void mosaico_rt_haptic(mosaico_haptic_t pattern);
/* Let full-bleed product artwork show through the system status bar while
 * keeping its clock and connectivity indicators visible. The default is the
 * opaque black system background; products must restore that default when
 * leaving a full-bleed surface. */
void mosaico_rt_set_status_bar_transparent(bool transparent);
/* Show or hide the top system bar for the current product scene. System-owned
 * boot, guide and panel-detail surfaces retain their own visibility rules, and
 * the top-edge pull gesture remains available while the bar is hidden. */
void mosaico_rt_set_status_bar_visible(bool visible);
void mosaico_rt_set_product_modal(bool visible);
/* Toggle a product-owned tap-to-talk turn. The runtime still owns microphone
 * consent, audio focus, system-modal gates, and the shared voice chrome. This
 * is intended for a visible product microphone control invoked from on_tap(). */
bool mosaico_rt_product_voice_toggle(void);
/* Start and stop a product-owned hold-to-talk turn from copied touch activity
 * edges. A successful press captures that pointer until release so drift out
 * of the visible microphone target cannot become a system/content gesture.
 * Both calls are idempotent for duplicate edges. */
bool mosaico_rt_product_voice_press(void);
bool mosaico_rt_product_voice_release(void);
/* Interrupt the in-flight voice turn without opening a microphone turn: stop
 * an active product tap-to-talk capture, or abort a listening/processing/
 * speaking response (codec mute plus transport abort) so playback halts
 * immediately. The "stop speaking" affordance of a product-owned voice
 * dialog. Also dismisses the shared surface's completed transcript.
 * Returns true when something was interrupted or dismissed. */
bool mosaico_rt_product_voice_interrupt(void);
/* Start a hands-free automatic voice turn (same path as wake word / lock key).
 * Returns false while off, booting, or when the control centre is open. */
bool mosaico_rt_voice_start_handsfree(void);
/* True while the shared voice card or XiaoZhi activation page is visible. */
bool mosaico_rt_voice_overlay_active(void);
/* Cancel any active voice turn or passive follow-up window immediately. */
bool mosaico_rt_voice_cancel(void);
/* Queue a product-composed answer for the shared conversation surface.
 * Serialized product callbacks only; this does not submit a hardware action. */
void mosaico_rt_product_voice_answer(const char *utf8_text);
/* Re-evaluate voice_allowed() after product state changes outside on_event()
 * or navigation (for example in on_tap/on_frame), and publish the resulting
 * wake-word and manual policies to the board. */
void mosaico_rt_refresh_voice_policy(void);

/* Compatibility entry for products that handle setup themselves. Enabling it
 * defers activation. Startup always enters the product directly. */
void mosaico_rt_set_product_managed_startup(bool enabled);
/* Open the shared Wi-Fi picker from product content; Back returns to content.
 * UI owner only. Returns false when busy or when no presenter is available. */
bool mosaico_rt_open_wifi_setup(void);

/* Open Help if selected by the product and no other flow owns input. */
void mosaico_rt_show_guide(void);

#ifdef __cplusplus
}
#endif
#endif /* MOSAICO_RUNTIME_H */
