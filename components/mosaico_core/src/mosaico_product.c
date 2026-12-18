/* Owns: the validation and fixed-copy helpers of the versioned product ABI.
 * Tested by: adapter_validation and board_product_sim_services (compile
 * it). */
#include "mosaico_product.h"

#include <string.h>

_Static_assert(sizeof(mosaico_product_voice_event_t) <=
                   MOSAICO_PRODUCT_EVENT_PAYLOAD_CAPACITY,
               "voice event must fit the fixed product payload");
_Static_assert(sizeof(mosaico_product_event_t) == 108,
               "product event ABI size changed");

static bool fail(const char **reason, const char *message)
{
  if (reason) *reason = message;
  return false;
}

bool mosaico_product_validate(const mosaico_product_descriptor_t *product,
                            const char **reason)
{
  if (reason) *reason = NULL;
  if (!product) return fail(reason, "product is NULL");
  if (product->abi_version != MOSAICO_PRODUCT_ABI_VERSION) {
    return fail(reason, "unsupported product ABI version");
  }
  if (product->struct_size < MOSAICO_PRODUCT_DESCRIPTOR_V2_BASE_SIZE) {
    return fail(reason, "product descriptor is too small");
  }
  if (product->struct_size > MOSAICO_PRODUCT_DESCRIPTOR_V2_BASE_SIZE &&
      product->struct_size < MOSAICO_PRODUCT_DESCRIPTOR_V2_POWER_SIZE) {
    return fail(reason, "product descriptor has a partial power policy");
  }
  if (product->struct_size > MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_BASE_SIZE &&
      product->struct_size < MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_SIZE) {
    return fail(reason, "product descriptor has a partial input policy");
  }
  if (product->struct_size >
          MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_BASE_SIZE &&
      product->struct_size < MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_SIZE) {
    return fail(reason, "product descriptor has a partial navigation policy");
  }
  if (!mosaico_content_adapter_validate(product->legacy_ui, reason)) return false;
  if (product->capabilities & ~MOSAICO_PRODUCT_CAPABILITY_MASK) {
    return fail(reason, "product has unknown capabilities");
  }
  if (product->policy.manual_ptt_policy >
      MOSAICO_PRODUCT_MANUAL_PTT_PRESS_TO_TALK) {
    return fail(reason, "manual PTT policy is invalid");
  }
  if (product->policy.receive_system_gestures > 1) {
    return fail(reason, "receive_system_gestures must be zero or one");
  }
  if (product->policy.nav_toast_policy > MOSAICO_PRODUCT_NAV_TOAST_HIDDEN) {
    return fail(reason, "navigation toast policy is invalid");
  }
  if (product->struct_size >= MOSAICO_PRODUCT_DESCRIPTOR_V2_POWER_SIZE &&
      product->power.idle_sleep_policy > MOSAICO_PRODUCT_IDLE_SLEEP_NEVER) {
    return fail(reason, "idle sleep policy is invalid");
  }
  if (product->struct_size >= MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_SIZE &&
      product->input.key_policy > MOSAICO_PRODUCT_KEY_CONTENT_CHORD_PTT) {
    return fail(reason, "product key policy is invalid");
  }
  if (product->struct_size >= MOSAICO_PRODUCT_DESCRIPTOR_V2_INPUT_SIZE &&
      product->input.key_policy != MOSAICO_PRODUCT_KEY_SYSTEM_DEFAULT &&
      !(product->capabilities & MOSAICO_PRODUCT_CAP_EVENTS)) {
    return fail(reason, "product-owned keys require event capability");
  }
  if (product->struct_size >= MOSAICO_PRODUCT_DESCRIPTOR_V2_NAVIGATION_SIZE) {
    const uint8_t mode_count = product->legacy_ui->mode_count;
    const uint8_t active_mode_mask =
        (uint8_t)((1u << mode_count) - 1u);
    if (product->navigation.product_owned_style_mode_mask &
        (uint8_t)~active_mode_mask) {
      return fail(reason, "product-owned style mask exceeds the mode count");
    }
    for (uint8_t mode = 0; mode < mode_count; ++mode) {
      if (product->navigation.default_style[mode] >=
          product->legacy_ui->modes[mode].styles) {
        return fail(reason, "default style exceeds its mode style count");
      }
    }
    for (size_t i = 0; i < sizeof(product->navigation.reserved); ++i) {
      if (product->navigation.reserved[i] != 0u) {
        return fail(reason, "navigation policy reserved bytes must be zero");
      }
    }
  }

  uint32_t interval = product->policy.frame_interval_ms;
  if (interval != 0 &&
      (interval < MOSAICO_PRODUCT_FRAME_INTERVAL_MIN_MS ||
       interval > MOSAICO_PRODUCT_FRAME_INTERVAL_MAX_MS)) {
    return fail(reason, "frame interval must be zero or within 16..60000 ms");
  }

  const mosaico_product_ops_t *ops = product->ops;
  /* Policies that hand a surface to the product need the callbacks that
   * serve it. Check them before the ops-less (legacy) shortcut below. */
  if (product->policy.receive_system_gestures && (!ops || !ops->on_gesture)) {
    return fail(reason, "system gesture notifications require on_gesture");
  }
  if (product->policy.owns_voice_ui &&
      (!(product->capabilities & MOSAICO_PRODUCT_CAP_VOICE) || !ops ||
       (!ops->on_voice && !ops->on_event))) {
    /* The runtime hides its voice card and stops tap-to-cancel for such a
     * product, so something must receive the turn and render it. */
    return fail(reason,
                "owning the voice UI requires voice capability and on_voice or on_event");
  }
  if (!ops) {
    if (product->capabilities & ~(MOSAICO_PRODUCT_CAP_MODAL | MOSAICO_PRODUCT_CAP_BOUNDED_NAVIGATION)) {
      return fail(reason, "capabilities require product ops");
    }
    return true;
  }
  if ((product->capabilities & MOSAICO_PRODUCT_CAP_SCENE) && !ops->on_scene_event) {
    return fail(reason, "scene capability requires on_scene_event");
  }
  if (!(product->capabilities & MOSAICO_PRODUCT_CAP_SCENE) && ops->on_scene_event) {
    return fail(reason, "on_scene_event requires scene capability");
  }
  if ((product->capabilities & MOSAICO_PRODUCT_CAP_EVENTS) && !ops->on_event) {
    return fail(reason, "event capability requires on_event");
  }
  if (!(product->capabilities & MOSAICO_PRODUCT_CAP_EVENTS) && ops->on_event) {
    return fail(reason, "on_event requires event capability");
  }
  if ((product->capabilities & MOSAICO_PRODUCT_CAP_TAP) && !ops->on_tap) {
    return fail(reason, "tap capability requires on_tap");
  }
  if (!(product->capabilities & MOSAICO_PRODUCT_CAP_TAP) && ops->on_tap) {
    return fail(reason, "on_tap requires tap capability");
  }
  if ((product->capabilities & MOSAICO_PRODUCT_CAP_GESTURE) && !ops->on_gesture) {
    return fail(reason, "gesture capability requires on_gesture");
  }
  if (!(product->capabilities & MOSAICO_PRODUCT_CAP_GESTURE) && ops->on_gesture) {
    return fail(reason, "on_gesture requires gesture capability");
  }
  if ((product->capabilities & MOSAICO_PRODUCT_CAP_FRAME) && !ops->on_frame) {
    return fail(reason, "frame capability requires on_frame");
  }
  if (!(product->capabilities & MOSAICO_PRODUCT_CAP_FRAME) && ops->on_frame) {
    return fail(reason, "on_frame requires frame capability");
  }
  if ((product->capabilities & MOSAICO_PRODUCT_CAP_VOICE) &&
      !ops->on_voice && !ops->voice_allowed) {
    return fail(reason, "voice capability requires a voice callback");
  }
  if (!(product->capabilities & MOSAICO_PRODUCT_CAP_VOICE) &&
      (ops->on_voice || ops->voice_allowed)) {
    return fail(reason, "voice callback requires voice capability");
  }
  return true;
}

void mosaico_product_descriptor_from_legacy(
    mosaico_product_descriptor_t *out,
    const mosaico_content_adapter_t *adapter)
{
  if (!out) return;
  memset(out, 0, sizeof(*out));
  out->abi_version = MOSAICO_PRODUCT_ABI_VERSION;
  out->struct_size = sizeof(*out);
  out->legacy_ui = adapter;
  out->policy.manual_ptt_policy = MOSAICO_PRODUCT_MANUAL_PTT_DEFAULT;
}

void mosaico_product_event_init(mosaico_product_event_t *event,
                              mosaico_product_event_type_t type,
                              uint32_t timestamp_ms)
{
  if (!event) return;
  memset(event, 0, sizeof(*event));
  event->type = (uint16_t)type;
  event->timestamp_ms = timestamp_ms;
}

bool mosaico_product_event_set_payload(mosaico_product_event_t *event,
                                     const void *payload,
                                     size_t payload_size)
{
  if (!event) return false;
  event->payload_size = 0;
  memset(event->payload, 0, sizeof(event->payload));
  if (payload_size > sizeof(event->payload)) return false;
  if (payload_size != 0 && !payload) return false;
  if (payload_size != 0) memcpy(event->payload, payload, payload_size);
  event->payload_size = (uint16_t)payload_size;
  return true;
}

bool mosaico_product_event_set_text(mosaico_product_event_t *event,
                                  const char *text)
{
  if (!event) return false;
  event->payload_size = 0;
  memset(event->payload, 0, sizeof(event->payload));
  if (!text) return true;

  size_t length = 0;
  while (length < sizeof(event->payload) && text[length] != '\0') length++;
  bool complete = length < sizeof(event->payload);
  size_t copy_length = complete ? length : sizeof(event->payload) - 1;
  if (!complete) {
    /* Keep a valid UTF-8 prefix when the final code point crosses the fixed
     * payload boundary. ASCII text still uses every available byte. */
    while (copy_length > 0 &&
           (((unsigned char)text[copy_length] & 0xc0u) == 0x80u)) {
      copy_length--;
    }
  }
  memcpy(event->payload, text, copy_length);
  event->payload[copy_length] = '\0';
  event->payload_size = (uint16_t)(copy_length + 1);
  return complete;
}
