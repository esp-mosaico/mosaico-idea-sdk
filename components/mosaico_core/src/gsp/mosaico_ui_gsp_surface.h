/* What the seam's GSP surface files (src/gsp/mosaico_ui_gsp_*.c) share: the
 * checked call, the signatures of gspc's generated typed helpers, the fill
 * opacity on GSP's rail and the write-once visibility. Only those files
 * include this; their hosts include mosaico_ui_gsp.h. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_gsp.h"
#include "mosaico_opa.h"
#include "mosaico_ui_gsp.h"

/* A GSP call whose failure is reported with `what` (mosaico_ui_gsp_report())
 * and never fatal: the scene and its generated header come from one build. */
#define CALL(expr, what) mosaico_ui_gsp_report((esp_gsp_err_t)(expr), (what))

/* The generated helpers of mosaico_system_gsp.h, by signature: set_visible,
 * set_text, the int32 setters (set_x, _y, _h, _value, _opacity) and a
 * property's play_ and stop_. */
typedef esp_err_t (*visible_fn)(esp_gsp_handle_t, bool);
typedef esp_err_t (*text_fn)(esp_gsp_handle_t, const char *);
typedef esp_err_t (*value_fn)(esp_gsp_handle_t, int32_t);
typedef esp_err_t (*play_fn)(esp_gsp_handle_t, int32_t, int32_t, const esp_gsp_animation_config_t *);
typedef esp_err_t (*stop_fn)(esp_gsp_handle_t);

/* The runtime opacity value (0..255, on GSP's 0..100 rail) whose fill is
 * closest to an LVGL fill at opa. */
static inline int32_t fill_opacity(uint8_t opa) {
  return mosaico_opa_gsp_percent_alpha(mosaico_opa_gsp_fill_percent(opa));
}

/* GSP repaints an object on every write, even of the value it already holds,
 * so a surface writes a visibility only when it differs from the one it last
 * wrote there (*last: 1 shown, 0 hidden, -1 unknown). */
static inline void show_changed(esp_gsp_handle_t ui, visible_fn set, int8_t *last, bool visible,
                                const char *what) {
  if (*last == (int8_t)visible) return;
  *last = (int8_t)visible;
  CALL(set(ui, visible), what);
}
