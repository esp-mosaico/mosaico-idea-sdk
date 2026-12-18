/**
 * Product-side touch, gesture and key helpers.
 *
 * Every product on this framework ends up writing the same small pieces of
 * interaction code: a padded rectangle hit test around a chip, a "which way
 * did the finger go" check on the gesture event, and a click/double-click/hold
 * decoder for the raw action-key edges the runtime forwards. This header owns them once, pinned to the
 * design constants in mosaico_spec.h, so a product never restates a
 * threshold and the simulator and firmware agree on every one of them.
 *
 * Everything here is pure and inline: it compiles in host tests and product
 * models. Coordinates are native 480x480 screen pixels, the same space
 * product on_tap() and native scene events use.
 *
 * Threading: these helpers touch no runtime state.
 */
#ifndef MOSAICO_TOUCH_H
#define MOSAICO_TOUCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mosaico_product.h"
#include "mosaico_spec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Rectangles and tap targets                                          */
/* ------------------------------------------------------------------ */

typedef struct mosaico_rect {
  int16_t x, y, w, h;
} mosaico_rect_t;

static inline bool mosaico_rect_valid(const mosaico_rect_t *r) {
  return r != NULL && r->w > 0 && r->h > 0;
}

/* Exact containment. The right/bottom edges are exclusive, matching the
 * manifest region convention (x, y, width, height). */
static inline bool mosaico_rect_contains(const mosaico_rect_t *r,
                                         int16_t x, int16_t y) {
  return mosaico_rect_valid(r) && x >= r->x && y >= r->y &&
         x < (int32_t)r->x + r->w && y < (int32_t)r->y + r->h;
}

/* Containment with a uniform outset. A negative pad shrinks the target. */
static inline bool mosaico_rect_contains_padded(const mosaico_rect_t *r,
                                                int16_t x, int16_t y,
                                                int16_t pad) {
  if (!mosaico_rect_valid(r)) return false;
  return x >= (int32_t)r->x - pad && y >= (int32_t)r->y - pad &&
         x < (int32_t)r->x + r->w + pad && y < (int32_t)r->y + r->h + pad;
}

/* The visible rectangle grown, centred, to the spec minimum tap target
 * (MOSAICO_SPEC_MIN_TAP_TARGET on each axis). A rectangle already at least
 * that large is returned unchanged, so the hit area never shrinks. */
static inline mosaico_rect_t mosaico_rect_tap_target(const mosaico_rect_t *r) {
  mosaico_rect_t out = {0, 0, 0, 0};
  if (!mosaico_rect_valid(r)) return out;
  out = *r;
  if (out.w < MOSAICO_SPEC_MIN_TAP_TARGET) {
    const int16_t grow = (int16_t)(MOSAICO_SPEC_MIN_TAP_TARGET - out.w);
    out.x = (int16_t)(out.x - grow / 2);
    out.w = MOSAICO_SPEC_MIN_TAP_TARGET;
  }
  if (out.h < MOSAICO_SPEC_MIN_TAP_TARGET) {
    const int16_t grow = (int16_t)(MOSAICO_SPEC_MIN_TAP_TARGET - out.h);
    out.y = (int16_t)(out.y - grow / 2);
    out.h = MOSAICO_SPEC_MIN_TAP_TARGET;
  }
  return out;
}

/* Hit test against the spec minimum tap target of a rectangle. This is the
 * call to use for chips, icons and small labels: the visual stays small, the
 * finger target does not. */
static inline bool mosaico_rect_hit(const mosaico_rect_t *r,
                                    int16_t x, int16_t y) {
  const mosaico_rect_t target = mosaico_rect_tap_target(r);
  return mosaico_rect_contains(&target, x, y);
}

/* ------------------------------------------------------------------ */
/* Screen areas the runtime reserves                                   */
/* ------------------------------------------------------------------ */

/* Where an on_tap() can arrive. A release inside the bottom Home strip
 * (y >= MOSAICO_SPEC_HOME_ORIGIN_Y) is never delivered as a tap, so a product
 * tap target must fit inside this rectangle to answer every press. */
static inline mosaico_rect_t mosaico_touch_tap_area(void) {
  const mosaico_rect_t r = {0, 0, MOSAICO_SPEC_SCREEN_D, MOSAICO_SPEC_HOME_ORIGIN_Y};
  return r;
}

/* Where a drag is the product's to consume. Presses that start in the status
 * bar, the Home strip or the two edge bands are system gestures (control
 * centre, Home, brightness, volume); inside this rectangle only a horizontal
 * page swipe is claimed by the runtime and every vertical drag reaches
 * on_gesture() as content. */
static inline mosaico_rect_t mosaico_touch_content_area(void) {
  const mosaico_rect_t r = {
      MOSAICO_SPEC_EDGE_ORIGIN_PX, MOSAICO_SPEC_STATUS_BAR_H,
      MOSAICO_SPEC_SCREEN_D - 2 * MOSAICO_SPEC_EDGE_ORIGIN_PX,
      MOSAICO_SPEC_HOME_ORIGIN_Y - MOSAICO_SPEC_STATUS_BAR_H};
  return r;
}

static inline bool mosaico_touch_in_home_strip(int16_t y) {
  return y >= MOSAICO_SPEC_HOME_ORIGIN_Y;
}

/* ------------------------------------------------------------------ */
/* Gesture events                                                      */
/* ------------------------------------------------------------------ */

static inline int16_t mosaico_touch_abs16(int16_t v) {
  return (int16_t)(v < 0 ? -v : v);
}

/* True when the gesture travelled at least min_px along its dominant axis in
 * the given direction. Pass MOSAICO_SPEC_AXIS_LOCK_PX to accept anything the
 * runtime classified; pass a larger value for a deliberate swipe. */
static inline bool mosaico_gesture_swipe(
    const mosaico_product_gesture_event_t *g,
    mosaico_product_gesture_direction_t direction, int16_t min_px) {
  if (g == NULL || g->direction != (uint8_t)direction) return false;
  const int16_t travel = (direction == MOSAICO_PRODUCT_GESTURE_LEFT ||
                          direction == MOSAICO_PRODUCT_GESTURE_RIGHT)
                             ? mosaico_touch_abs16(g->delta_x)
                             : mosaico_touch_abs16(g->delta_y);
  return travel >= min_px;
}

/* The runtime performed a navigation (page, Home or control centre) on this
 * release. False for content gestures, edge adjustments and system drags
 * that were released below their threshold and rebounded. */
static inline bool mosaico_gesture_committed(
    const mosaico_product_gesture_event_t *g) {
  return g != NULL &&
         g->outcome == (uint8_t)MOSAICO_PRODUCT_GESTURE_OUTCOME_COMMITTED;
}

/* A system gesture the runtime classified and then declined: the finger
 * moved past the axis lock but not past the commit threshold, and nothing on
 * screen changed. A product that draws its own controls where the press
 * started should answer it, or the press silently vanishes. Requires
 * policy.receive_system_gestures. */
static inline bool mosaico_gesture_rebounded(
    const mosaico_product_gesture_event_t *g) {
  return g != NULL &&
         g->outcome == (uint8_t)MOSAICO_PRODUCT_GESTURE_OUTCOME_REBOUNDED;
}

/* Vertical content swipe as a style step: up advances, down retreats, both
 * wrap. Uses MOSAICO_SPEC_STYLE_CONFIRM_PX so a product-driven style change
 * needs the same travel the legacy system gesture did. Returns false and
 * leaves *next untouched for anything else, including a system-handled
 * gesture and a mode with fewer than two styles. */
static inline bool mosaico_gesture_style_step(
    const mosaico_product_gesture_event_t *g, uint8_t style_count,
    uint8_t style, uint8_t *next) {
  if (g == NULL || next == NULL || g->handled_by_system ||
      style_count < 2 || style >= style_count) {
    return false;
  }
  if (mosaico_gesture_swipe(g, MOSAICO_PRODUCT_GESTURE_UP,
                            MOSAICO_SPEC_STYLE_CONFIRM_PX)) {
    *next = (uint8_t)((style + 1u) % style_count);
    return true;
  }
  if (mosaico_gesture_swipe(g, MOSAICO_PRODUCT_GESTURE_DOWN,
                            MOSAICO_SPEC_STYLE_CONFIRM_PX)) {
    *next = (uint8_t)((style + style_count - 1u) % style_count);
    return true;
  }
  return false;
}

/* ------------------------------------------------------------------ */
/* Physical key decoding                                               */
/* ------------------------------------------------------------------ */

/* The action key (key 1) and, under MOSAICO_PRODUCT_KEY_CONTENT_EXCLUSIVE,
 * the lock key reach the product as raw DOWN/UP edges in
 * MOSAICO_PRODUCT_EVENT_ACTIVITY (source KEY, x = key index). This decoder
 * turns those edges into the same click / double-click / hold vocabulary
 * the lock key uses system-wide, with the spec timings as defaults.
 *
 * Feed every edge to mosaico_key_detector_edge() and call
 * mosaico_key_detector_tick() from on_frame() or any periodic callback: a
 * hold fires from the tick while the key is still down, and a single click
 * is reported from the tick once the double-click window has closed, or on
 * the next DOWN if no tick observed the deadline. With
 * double_ms == 0 a click is reported on the release edge itself and
 * MOSAICO_KEY_DOUBLE_CLICK is never produced. With hold_ms == 0 the hold is
 * disabled and every release is a click. */
typedef enum {
  MOSAICO_KEY_NONE = 0,
  MOSAICO_KEY_CLICK,          /* One press shorter than hold_ms. */
  MOSAICO_KEY_DOUBLE_CLICK,   /* Two clicks inside double_ms. */
  MOSAICO_KEY_HOLD,           /* Held for hold_ms; fires once, while down. */
  MOSAICO_KEY_HOLD_RELEASE,   /* The UP edge that ends a reported hold. */
} mosaico_key_action_t;

typedef struct mosaico_key_detector {
  uint32_t hold_ms;
  uint32_t double_ms;
  uint32_t down_ms;
  uint32_t click_deadline_ms;
  bool down;
  bool hold_fired;
  bool click_pending;
} mosaico_key_detector_t;

/* Zero selects the spec timing: MOSAICO_SPEC_KEY_HOLD_MS for hold_ms and
 * MOSAICO_SPEC_KEY_DBL_WINDOW_MS for double_ms. Pass
 * MOSAICO_KEY_DETECTOR_DISABLED to switch that feature off. */
#define MOSAICO_KEY_DETECTOR_DISABLED UINT32_MAX

static inline void mosaico_key_detector_init(mosaico_key_detector_t *d,
                                             uint32_t hold_ms,
                                             uint32_t double_ms) {
  d->hold_ms = hold_ms == 0 ? MOSAICO_SPEC_KEY_HOLD_MS
             : hold_ms == MOSAICO_KEY_DETECTOR_DISABLED ? 0 : hold_ms;
  d->double_ms = double_ms == 0 ? MOSAICO_SPEC_KEY_DBL_WINDOW_MS
               : double_ms == MOSAICO_KEY_DETECTOR_DISABLED ? 0 : double_ms;
  d->down_ms = 0;
  d->click_deadline_ms = 0;
  d->down = false;
  d->hold_fired = false;
  d->click_pending = false;
}

/* Forget the current press and any pending click, reporting nothing. Use it
 * when a modal opens, the screen turns off or the product stops. */
static inline void mosaico_key_detector_cancel(mosaico_key_detector_t *d) {
  d->down = false;
  d->hold_fired = false;
  d->click_pending = false;
  d->down_ms = 0;
  d->click_deadline_ms = 0;
}

static inline bool mosaico_key_detector_pressed(const mosaico_key_detector_t *d) {
  return d->down;
}

/* Time held so far. An edge stamped with a fresher clock than `now` has not
 * been held at all, rather than for about 49.7 days. */
static inline uint32_t mosaico_key_detector_held_ms(const mosaico_key_detector_t *d,
                                                    uint32_t now) {
  const int32_t held = (int32_t)(now - d->down_ms);
  return held > 0 ? (uint32_t)held : 0u;
}

static inline mosaico_key_action_t mosaico_key_detector_edge(
    mosaico_key_detector_t *d, bool pressed, uint32_t now) {
  if (pressed) {
    if (d->down) return MOSAICO_KEY_NONE;          /* Duplicate DOWN. */
    const bool expired_click = d->click_pending &&
        (int32_t)(now - d->click_deadline_ms) >= 0;
    if (expired_click) {
      d->click_pending = false;
      d->click_deadline_ms = 0;
    }
    d->down = true;
    d->hold_fired = false;
    d->down_ms = now;
    return expired_click ? MOSAICO_KEY_CLICK : MOSAICO_KEY_NONE;
  }
  if (!d->down) return MOSAICO_KEY_NONE;           /* Unmatched UP. */
  d->down = false;
  if (d->hold_fired) {
    d->hold_fired = false;
    return MOSAICO_KEY_HOLD_RELEASE;
  }
  /* A hold that the tick never observed (both edges between two frames
   * longer than hold_ms apart) still counts as a hold on release. */
  if (d->hold_ms && mosaico_key_detector_held_ms(d, now) >= d->hold_ms) {
    d->click_pending = false;
    d->click_deadline_ms = 0;
    return MOSAICO_KEY_HOLD;
  }
  if (d->click_pending) {
    d->click_pending = false;
    d->click_deadline_ms = 0;
    return MOSAICO_KEY_DOUBLE_CLICK;
  }
  if (d->double_ms == 0) return MOSAICO_KEY_CLICK;
  d->click_pending = true;
  d->click_deadline_ms = now + d->double_ms;
  return MOSAICO_KEY_NONE;
}

static inline mosaico_key_action_t mosaico_key_detector_tick(
    mosaico_key_detector_t *d, uint32_t now) {
  if (d->down && !d->hold_fired && d->hold_ms &&
      mosaico_key_detector_held_ms(d, now) >= d->hold_ms) {
    d->hold_fired = true;
    d->click_pending = false;
    d->click_deadline_ms = 0;
    return MOSAICO_KEY_HOLD;
  }
  if (d->click_pending && !d->down &&
      (int32_t)(now - d->click_deadline_ms) >= 0) {
    d->click_pending = false;
    d->click_deadline_ms = 0;
    return MOSAICO_KEY_CLICK;
  }
  return MOSAICO_KEY_NONE;
}

/* Convenience: decode a copied ACTIVITY payload for one key index. Returns
 * false when the payload is not a KEY edge for that key. */
static inline bool mosaico_key_detector_activity(
    mosaico_key_detector_t *d, const mosaico_product_activity_payload_t *a,
    uint8_t key, uint32_t now, mosaico_key_action_t *action) {
  if (a == NULL || a->source != (uint8_t)MOSAICO_PRODUCT_ACTIVITY_KEY ||
      a->x != (int16_t)key) {
    return false;
  }
  const mosaico_key_action_t out =
      mosaico_key_detector_edge(d, a->pressed != 0u, now);
  if (action) *action = out;
  return true;
}

#ifdef __cplusplus
}
#endif
#endif /* MOSAICO_TOUCH_H */
