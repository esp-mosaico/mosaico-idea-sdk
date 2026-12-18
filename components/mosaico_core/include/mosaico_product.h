/**
 * Versioned product contract for Mosaico-based applications.
 *
 * The legacy UI adapter (mosaico_content_adapter_t) holds the product's
 * definition: themes, modes, styles and guide lines. This descriptor adds
 * lifecycle, data events and optional interaction hooks.
 */
#ifndef MOSAICO_PRODUCT_H
#define MOSAICO_PRODUCT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mosaico_content_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_PRODUCT_ABI_VERSION                 3u
#define MOSAICO_PRODUCT_EVENT_PAYLOAD_CAPACITY      96u
#define MOSAICO_PRODUCT_VOICE_TEXT_CAPACITY         88u
#define MOSAICO_PRODUCT_FRAME_INTERVAL_DEFAULT_MS 1000u
#define MOSAICO_PRODUCT_FRAME_INTERVAL_MIN_MS       16u
#define MOSAICO_PRODUCT_FRAME_INTERVAL_MAX_MS    60000u

typedef enum {
  MOSAICO_PRODUCT_CAP_EVENTS   = 1u << 0,
  MOSAICO_PRODUCT_CAP_TAP      = 1u << 1,
  MOSAICO_PRODUCT_CAP_GESTURE  = 1u << 2,
  MOSAICO_PRODUCT_CAP_FRAME    = 1u << 3,
  MOSAICO_PRODUCT_CAP_VOICE    = 1u << 4,
  MOSAICO_PRODUCT_CAP_MODAL    = 1u << 5,
  MOSAICO_PRODUCT_CAP_SCENE    = 1u << 6,
  /* Stop horizontal navigation at Home and the last mode, without wrapping. */
  MOSAICO_PRODUCT_CAP_BOUNDED_NAVIGATION = 1u << 7,
} mosaico_product_capability_t;

#define MOSAICO_PRODUCT_CAPABILITY_MASK \
  (MOSAICO_PRODUCT_CAP_EVENTS | MOSAICO_PRODUCT_CAP_TAP | \
   MOSAICO_PRODUCT_CAP_GESTURE | MOSAICO_PRODUCT_CAP_FRAME | \
   MOSAICO_PRODUCT_CAP_VOICE | MOSAICO_PRODUCT_CAP_MODAL | MOSAICO_PRODUCT_CAP_SCENE | \
   MOSAICO_PRODUCT_CAP_BOUNDED_NAVIGATION)

typedef enum {
  MOSAICO_PRODUCT_EVENT_NONE = 0,
  /* Events accepted from board/application owner tasks. */
  MOSAICO_PRODUCT_EVENT_INVALIDATE = 1,
  MOSAICO_PRODUCT_EVENT_NETWORK = 2,
  MOSAICO_PRODUCT_EVENT_TIME_SYNC = 3,
  MOSAICO_PRODUCT_EVENT_SENSOR = 4,
  /* Runtime-owned state notifications. */
  MOSAICO_PRODUCT_EVENT_MODE = 5,
  MOSAICO_PRODUCT_EVENT_STYLE = 6,
  MOSAICO_PRODUCT_EVENT_THEME = 7,
  MOSAICO_PRODUCT_EVENT_ACTIVITY = 8,
  MOSAICO_PRODUCT_EVENT_PANEL = 9,
  MOSAICO_PRODUCT_EVENT_POWER = 10,
  MOSAICO_PRODUCT_EVENT_VOICE = 11,
  MOSAICO_PRODUCT_EVENT_BRIGHTNESS = 12,
  MOSAICO_PRODUCT_EVENT_VOLUME = 13,
  MOSAICO_PRODUCT_EVENT_CUSTOM_BASE = 0x8000,
} mosaico_product_event_type_t;

typedef enum {
  MOSAICO_PRODUCT_EVENT_FLAG_NONE = 0,
  MOSAICO_PRODUCT_EVENT_FLAG_INVALIDATE_CONTENT = 1u << 0,
  MOSAICO_PRODUCT_EVENT_FLAG_INVALIDATE_PANEL = 1u << 1,
} mosaico_product_event_flag_t;

#define MOSAICO_PRODUCT_EVENT_FLAG_MASK \
  (MOSAICO_PRODUCT_EVENT_FLAG_INVALIDATE_CONTENT | \
   MOSAICO_PRODUCT_EVENT_FLAG_INVALIDATE_PANEL)

/**
 * Fixed-size value object suitable for an RTOS queue. It owns its payload.
 * MODE/STYLE use mosaico_product_navigation_payload_t; THEME/BRIGHTNESS/VOLUME
 * use mosaico_product_value_payload_t; ACTIVITY, PANEL, POWER and VOICE use the
 * corresponding payload structs below. NETWORK/TIME_SYNC/SENSOR are
 * producer-owned fixed POD payloads; legacy sense injection uses
 * mosaico_sense_evt_t for SENSOR.
 */
typedef struct mosaico_product_event {
  uint16_t type;
  uint16_t flags;
  uint32_t timestamp_ms;
  uint16_t payload_size;
  uint16_t reserved;
  uint8_t payload[MOSAICO_PRODUCT_EVENT_PAYLOAD_CAPACITY];
} mosaico_product_event_t;

typedef struct mosaico_product_navigation_payload {
  uint8_t previous_mode;
  uint8_t mode;
  uint8_t previous_style;
  uint8_t style;
} mosaico_product_navigation_payload_t;

typedef struct mosaico_product_value_payload {
  uint8_t previous_value;
  uint8_t value;
  uint8_t reserved[2];
} mosaico_product_value_payload_t;

typedef enum {
  MOSAICO_PRODUCT_ACTIVITY_TOUCH = 0,
  MOSAICO_PRODUCT_ACTIVITY_KEY = 1,
  MOSAICO_PRODUCT_ACTIVITY_SENSOR = 2,
  MOSAICO_PRODUCT_ACTIVITY_VOICE = 3,
} mosaico_product_activity_source_t;

typedef struct mosaico_product_activity_payload {
  int16_t x;
  int16_t y;
  uint8_t source;
  uint8_t pressed;
} mosaico_product_activity_payload_t;

typedef struct mosaico_product_panel_payload {
  uint8_t open;
  uint8_t reserved[3];
} mosaico_product_panel_payload_t;

typedef struct mosaico_product_power_payload {
  uint8_t off;
  uint8_t external_power;
  uint8_t reserved[2];
} mosaico_product_power_payload_t;

typedef enum {
  MOSAICO_PRODUCT_GESTURE_LEFT = 0,
  MOSAICO_PRODUCT_GESTURE_RIGHT = 1,
  MOSAICO_PRODUCT_GESTURE_UP = 2,
  MOSAICO_PRODUCT_GESTURE_DOWN = 3,
} mosaico_product_gesture_direction_t;

/* What the runtime did with a classified drag before on_gesture() saw it.
 * A system gesture is a notification after core arbitration, and until this
 * field existed a product could not tell a page swipe that navigated from
 * one released below the commit threshold and rebounded: both arrived with
 * handled_by_system set and the same coordinates. The rebounded case is the
 * one that matters for a product drawing its own controls under the press
 * origin, because the runtime moved nothing and on_tap() never ran, so that
 * press has no other owner. Append only. */
typedef enum {
  /* Not a system gesture: the product's to consume (return true). */
  MOSAICO_PRODUCT_GESTURE_OUTCOME_CONTENT = 0,
  /* The runtime navigated: page change, Home, or the control centre opened. */
  MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED = 1,
  /* Classified as page/Home/control-centre, released below the threshold;
   * the runtime rebounded and nothing changed. Delivered only with
   * policy.receive_system_gestures. */
  MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED = 2,
  /* An edge band adjusted brightness or volume. */
  MOSAICO_PRODUCT_GESTURE_OUTCOME_ADJUSTED = 3,
} mosaico_product_gesture_outcome_t;

typedef struct mosaico_product_gesture_event {
  int16_t start_x;
  int16_t start_y;
  int16_t end_x;
  int16_t end_y;
  int16_t delta_x;
  int16_t delta_y;
  uint8_t direction;
  uint8_t handled_by_system;
  /* mosaico_product_gesture_outcome_t; non-zero exactly when
   * handled_by_system is set. Appended after the first ABI-v2 layout: a
   * product built against the shorter struct reads only the fields above. */
  uint8_t outcome;
  uint8_t reserved;
} mosaico_product_gesture_event_t;

/* Values intentionally mirror mosaico_rt_voice_status_t without introducing a
 * circular dependency between mosaico_product.h and mosaico_runtime.h. */
typedef enum {
  MOSAICO_PRODUCT_VOICE_OFFLINE = 0,
  MOSAICO_PRODUCT_VOICE_CONNECTING = 1,
  MOSAICO_PRODUCT_VOICE_ACTIVATION = 2,
  MOSAICO_PRODUCT_VOICE_READY = 3,
  MOSAICO_PRODUCT_VOICE_LISTENING = 4,
  MOSAICO_PRODUCT_VOICE_PROCESSING = 5,
  MOSAICO_PRODUCT_VOICE_SPEAKING = 6,
  MOSAICO_PRODUCT_VOICE_USER_TEXT = 7,
  MOSAICO_PRODUCT_VOICE_ASSISTANT_TEXT = 8,
  MOSAICO_PRODUCT_VOICE_ERROR = 9,
  MOSAICO_PRODUCT_VOICE_WAKE = 10,
} mosaico_product_voice_status_t;

typedef enum {
  MOSAICO_PRODUCT_VOICE_SOURCE_MANUAL_PTT = 0,
  MOSAICO_PRODUCT_VOICE_SOURCE_WAKE_WORD = 1,
} mosaico_product_voice_source_t;

typedef struct mosaico_product_voice_event {
  uint8_t status;
  uint8_t reserved[3];
  char text[MOSAICO_PRODUCT_VOICE_TEXT_CAPACITY];
} mosaico_product_voice_event_t;

typedef enum {
  /* Zero keeps zero-initialized descriptors backward compatible. */
  MOSAICO_PRODUCT_MANUAL_PTT_DEFAULT = 0,
  MOSAICO_PRODUCT_MANUAL_PTT_DENY = 1,
  MOSAICO_PRODUCT_MANUAL_PTT_ALLOW = 2,
  /* Start physical-key PTT on the first DOWN edge and stop it after every
   * active key has reported UP. Product-owned screen microphone targets still
   * use the explicit press/release runtime API. */
  MOSAICO_PRODUCT_MANUAL_PTT_PRESS_TO_TALK = 3,
} mosaico_product_manual_ptt_policy_t;

typedef enum {
  /* Zero keeps the baseline navigation toasts, so zero-initialized
   * descriptors are unaffected. */
  MOSAICO_PRODUCT_NAV_TOAST_DEFAULT = 0,
  /* Suppress the runtime toasts raised by user navigation: the mode-swipe
   * commit (『模式 i/N · 名称』), the style-swipe commit (『样式 i/N』) and
   * the single-click home return. The mode dots / style ticks indicators
   * stay visible, and status/error toasts remain runtime-owned. */
  MOSAICO_PRODUCT_NAV_TOAST_HIDDEN = 1,
} mosaico_product_nav_toast_policy_t;

typedef struct mosaico_product_policy {
  uint32_t frame_interval_ms;       /* Zero selects the 1000 ms default. */
  uint8_t receive_system_gestures; /* Notify on_gesture after core gestures. */
  uint8_t manual_ptt_policy;
  /* Non-zero hands the voice dialog to the product: the runtime keeps
   * forwarding every voice status/transcript to on_voice() but never shows
   * its own voice card (status label, waveform bars, transcript detail).
   * Error cue/haptic and offline toasts stay runtime-owned; the error toast is
   * a fallback when on_voice() does not present a product modal. Zero keeps
   * the previous behavior, so zero-initialized descriptors are unaffected
   * (former reserved byte). */
  uint8_t owns_voice_ui;
  /* mosaico_product_nav_toast_policy_t value (former reserved byte). */
  uint8_t nav_toast_policy;
} mosaico_product_policy_t;

/* Product power policy controls the default system sleep behavior. DEFAULT
 * follows the shared spec and charging policy; DISABLED gives sleep ownership
 * to the app; ALWAYS allows the default timeout on external power (a desk
 * product on USB power would otherwise never reach the off overlay, and a
 * static AMOLED watchface left emitting indefinitely invites burn-in); NEVER
 * starts with no timeout while keeping the system setting user-selectable.
 * An explicit user choice applies on battery and USB. */
typedef enum {
  MOSAICO_PRODUCT_IDLE_SLEEP_DEFAULT = 0,
  MOSAICO_PRODUCT_IDLE_SLEEP_DISABLED = 1,
  MOSAICO_PRODUCT_IDLE_SLEEP_ALWAYS = 2,
  /* Start with no automatic timeout, while allowing the user to choose one. */
  MOSAICO_PRODUCT_IDLE_SLEEP_NEVER = 3,
} mosaico_product_idle_sleep_policy_t;

typedef struct mosaico_product_power_policy {
  uint8_t idle_sleep_policy;
  /* Product-specific default timeout for DEFAULT/ALWAYS. Zero follows the
   * shared spec; user-selectable values include 1/5/10/15/30 minutes.
   * Former reserved byte, so zero-initialized descriptors remain compatible. */
  uint8_t idle_sleep_minutes;
  uint8_t reserved[2];
} mosaico_product_power_policy_t;

/* Physical keys remain baseline-owned unless a visible product explicitly
 * requests product ownership. Exclusive content ownership delivers raw KEY
 * activity edges to on_event() and suppresses generic home/PTT; raw edges
 * still let the product cancel its own holds. The chord-PTT value is a
 * historical one — see its Deprecated note below. Boot, power-off, guide and
 * settings surfaces retain system ownership. */
typedef enum {
  MOSAICO_PRODUCT_KEY_SYSTEM_DEFAULT = 0,
  MOSAICO_PRODUCT_KEY_CONTENT_EXCLUSIVE = 1,
  /* Deprecated. This board has one lock key and one product-only action key,
   * so no two-key chord can be formed; the value is accepted and behaves like
   * CONTENT_EXCLUSIVE so existing descriptors keep validating. */
  MOSAICO_PRODUCT_KEY_CONTENT_CHORD_PTT = 2,
} mosaico_product_key_policy_t;

typedef struct mosaico_product_input_policy {
  uint8_t key_policy;
  uint8_t reserved[3];
} mosaico_product_input_policy_t;

/* Products may own style selection for individual modes while the runtime
 * continues to own horizontal mode navigation and system chrome. A set mode
 * bit disables the generic appearance row and the implicit first-style back
 * step for that mode. Products then select styles explicitly with
 * mosaico_rt_navigate() or, for Home, mosaico_rt_set_home_style(). Zero keeps
 * every legacy descriptor on the runtime's style-zero defaults. */
typedef struct mosaico_product_navigation_policy {
  uint8_t default_style[MOSAICO_SPEC_MAX_MODES];
  uint8_t product_owned_style_mode_mask;
  uint8_t reserved[1];
} mosaico_product_navigation_policy_t;

/* Every callback runs synchronously on the runtime's thread (mosaico_runtime.h).
 * Products must not depend on a stable callback task identity. on_tap returning
 * true suppresses the legacy center-tap callback. on_gesture consumption is
 * meaningful for product/content gestures; system gestures are notifications
 * after core arbitration. on_frame runs only while unobscured content is
 * visible and is never replayed in a catch-up loop. voice_allowed() must be
 * fast and side-effect free: the runtime evaluates it on its thread
 * whenever product state may have changed, then publishes the wake-word
 * and manual policies to the board before the AFE may acquire a turn.
 * WAKE_WORD governs the keyword detector; MANUAL_PTT governs press-to-talk and
 * the lock-key hands-free turn, which works while the wake word is denied. A
 * hands-free conversation stays governed by the source that opened it. on_stop
 * must synchronously quiesce product event producers before it returns. */
struct esp_gsp_event;

typedef struct mosaico_product_ops {
  void (*on_start)(void *context);
  void (*on_stop)(void *context);
  void (*on_event)(void *context, const mosaico_product_event_t *event);
  bool (*on_tap)(void *context, const mosaico_ctx_t *ctx,
                 int16_t x, int16_t y);
  bool (*on_gesture)(void *context, const mosaico_ctx_t *ctx,
                     const mosaico_product_gesture_event_t *gesture);
  void (*on_frame)(void *context, const mosaico_ctx_t *ctx,
                   uint32_t now_ms, uint32_t elapsed_ms);
  void (*on_voice)(void *context,
                   const mosaico_product_voice_event_t *voice);
  bool (*voice_allowed)(void *context,
                        mosaico_product_voice_source_t source);
  /* ABI v3 native scene calls, delivered only while product content owns
   * input. Match actions with the generated product event helpers. */
  bool (*on_scene_event)(void *context, const mosaico_ctx_t *ctx,
                         const struct esp_gsp_event *event);
} mosaico_product_ops_t;

typedef struct mosaico_product_descriptor {
  uint32_t abi_version;
  uint32_t struct_size;
  const mosaico_content_adapter_t *legacy_ui;
  const mosaico_product_ops_t *ops;
  void *context;
  uint32_t capabilities;
  mosaico_product_policy_t policy;
#ifdef __cplusplus
  alignas(void *) mosaico_product_power_policy_t power;
  alignas(void *) mosaico_product_input_policy_t input;
  alignas(void *) mosaico_product_navigation_policy_t navigation;
#else
  _Alignas(void *) mosaico_product_power_policy_t power;
  _Alignas(void *) mosaico_product_input_policy_t input;
  _Alignas(void *) mosaico_product_navigation_policy_t navigation;
#endif
} mosaico_product_descriptor_t;

/* The pointer-aligned tail preserves descriptors compiled against the first
 * ABI-v2 layout, whose sizeof includes native pointer tail padding. */
#define MOSAICO_PRODUCT_DESCRIPTOR_V2_BASE_SIZE \
  ((uint32_t)offsetof(mosaico_product_descriptor_t, power))
#define MOSAICO_PRODUCT_DESCRIPTOR_V2_POWER_SIZE \
  ((uint32_t)(offsetof(mosaico_product_descriptor_t, power) + \
              sizeof(mosaico_product_power_policy_t)))
#define MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_BASE_SIZE \
  ((uint32_t)offsetof(mosaico_product_descriptor_t, input))
#define MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_SIZE \
  ((uint32_t)(offsetof(mosaico_product_descriptor_t, input) + \
              sizeof(mosaico_product_input_policy_t)))
#define MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_BASE_SIZE \
  ((uint32_t)offsetof(mosaico_product_descriptor_t, navigation))
#define MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_SIZE \
  ((uint32_t)(offsetof(mosaico_product_descriptor_t, navigation) + \
              sizeof(mosaico_product_navigation_policy_t)))

bool mosaico_product_validate(const mosaico_product_descriptor_t *product,
                            const char **reason);

void mosaico_product_descriptor_from_legacy(
    mosaico_product_descriptor_t *out,
    const mosaico_content_adapter_t *adapter);

void mosaico_product_event_init(mosaico_product_event_t *event,
                              mosaico_product_event_type_t type,
                              uint32_t timestamp_ms);
bool mosaico_product_event_set_payload(mosaico_product_event_t *event,
                                     const void *payload,
                                     size_t payload_size);
bool mosaico_product_event_set_text(mosaico_product_event_t *event,
                                  const char *text);

#ifdef __cplusplus
}
#endif
#endif /* MOSAICO_PRODUCT_H */
