/* Pure interaction policy shared by pointer controls and native host tests. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "mosaico_spec.h"

typedef enum {
  MOSAICO_DRAG_PENDING = 0,
  MOSAICO_DRAG_CONTENT,
  MOSAICO_DRAG_MODE,
  MOSAICO_DRAG_HOME,
  MOSAICO_DRAG_PANEL,
  MOSAICO_DRAG_BRIGHTNESS,
  MOSAICO_DRAG_VOLUME,
  MOSAICO_DRAG_REJECTED,
} mosaico_drag_kind_t;

static inline int mosaico_interaction_abs(int value) {
  return value < 0 ? -value : value;
}

static inline char mosaico_interaction_zone(int x, int y) {
  if (y >= MOSAICO_SPEC_HOME_ORIGIN_Y) return 'B';
  if (y < MOSAICO_SPEC_STATUS_BAR_H) return 'T';
  if (x < MOSAICO_SPEC_EDGE_ORIGIN_PX) return 'L';
  if (x >= MOSAICO_SPEC_SCREEN_D - MOSAICO_SPEC_EDGE_ORIGIN_PX) return 'R';
  return 'C';
}

static inline bool mosaico_interaction_axis_ready(int x, int y, int dx, int dy) {
  char zone = mosaico_interaction_zone(x, y);
  int ax = mosaico_interaction_abs(dx), ay = mosaico_interaction_abs(dy);
  /* A clear vertical edge drag can start early without stealing horizontal
   * page switches or ambiguous diagonal taps. */
  if ((zone == 'L' || zone == 'R') && ay >= 12 && ay * 2 >= ax * 3)
    return true;
  return dx * dx + dy * dy >= MOSAICO_SPEC_AXIS_LOCK_PX * MOSAICO_SPEC_AXIS_LOCK_PX;
}

/* Classification is performed once. A content-owned scroll cannot become
 * Home merely by entering the bottom band later in the pointer cycle. */
static inline mosaico_drag_kind_t mosaico_interaction_classify(
    int origin_x, int origin_y, int dx, int dy, bool modal, bool panel) {
  if (!mosaico_interaction_axis_ready(origin_x, origin_y, dx, dy))
    return MOSAICO_DRAG_PENDING;
  char zone = mosaico_interaction_zone(origin_x, origin_y);
  bool horizontal = mosaico_interaction_abs(dx) > mosaico_interaction_abs(dy);
  if (zone == 'B')
    return !horizontal && dy < 0 ? MOSAICO_DRAG_HOME : MOSAICO_DRAG_REJECTED;
  if (modal || panel) return MOSAICO_DRAG_CONTENT;
  if (horizontal)
    return zone == 'T' ? MOSAICO_DRAG_REJECTED : MOSAICO_DRAG_MODE;
  if (zone == 'T') return dy > 0 ? MOSAICO_DRAG_PANEL : MOSAICO_DRAG_REJECTED;
  if (zone == 'L') return MOSAICO_DRAG_BRIGHTNESS;
  if (zone == 'R') return MOSAICO_DRAG_VOLUME;
  return MOSAICO_DRAG_CONTENT;
}

static inline bool mosaico_interaction_confirm(
    mosaico_drag_kind_t kind, int dx, int dy) {
  int ax = mosaico_interaction_abs(dx), ay = mosaico_interaction_abs(dy);
  if (kind == MOSAICO_DRAG_MODE)
    return ax > ay && ax >= MOSAICO_SPEC_MODE_CONFIRM_PX;
  if (kind == MOSAICO_DRAG_HOME)
    return ay >= ax && -dy >= MOSAICO_SPEC_HOME_CONFIRM_PX;
  if (kind == MOSAICO_DRAG_PANEL)
    return ay >= ax && dy >= MOSAICO_SPEC_PANEL_PULL_CONFIRM_PX;
  return false;
}

/* Only the first threshold crossing requests feedback, even after retreating
 * across the threshold. The hardware funnel retains its own tick throttle. */
static inline bool mosaico_interaction_threshold(bool *cued, bool reached) {
  if (*cued || !reached) return false;
  *cued = true;
  return true;
}

typedef struct {
  uint8_t band;
  bool snapped;
} mosaico_interaction_detent_t;

static inline void mosaico_interaction_detent_init(
    mosaico_interaction_detent_t *context, int value) {
  context->band = (uint8_t)(value / 10);
  context->snapped = false;
}

static inline uint8_t mosaico_interaction_detent(
    mosaico_interaction_detent_t *context, int raw_value, int minimum,
    bool pointer, bool *crossed_band) {
  int value = raw_value < minimum ? minimum : raw_value > 100 ? 100 : raw_value;
  int midpoint_distance = mosaico_interaction_abs(value - 50);
  if (pointer && midpoint_distance <= (context->snapped ? 2 : 1)) {
    value = 50;
    context->snapped = true;
  } else {
    context->snapped = false;
  }
  uint8_t band = (uint8_t)(value / 10);
  if (crossed_band) *crossed_band = band != context->band;
  context->band = band;
  return (uint8_t)value;
}

/* Keep unsnapped hundredths separately from the displayed value so a pointer
 * can always leave the midpoint. Clamping also removes hidden overscroll. */
static inline int mosaico_interaction_edge_raw(int raw, int delta_y, int minimum) {
  raw -= delta_y * 32;
  return raw < minimum * 100 ? minimum * 100 : raw > 10000 ? 10000 : raw;
}
