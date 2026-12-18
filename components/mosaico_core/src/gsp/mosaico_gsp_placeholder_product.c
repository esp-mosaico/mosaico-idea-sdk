/* Owns: the reference firmware's product when no descriptor is supplied.
 * Tested by: tools/gsp_runtime_run.py; the firmware build. */
/* The reference firmware's NULL-descriptor product: three modes with one
 * style each, matching the
 * system scene's placeholder Home pages (fragments/home.json,
 * MOSAICO_UI_GSP_HOME_PAGES), one theme in the reference app's first accent,
 * and no content callbacks (nothing is mounted on GSP). */
#include "mosaico_gsp_ui.h"

#include "mosaico_ui_gsp.h"

static const mosaico_theme_t k_themes[] = {
  /* 0xF39B62, the reference app's first theme accent. */
  {.key = "placeholder", .zh = "占位", .en = "Placeholder",
   .acc = {.blue = 0x62, .green = 0x9B, .red = 0xF3}},
};

static const mosaico_mode_t k_modes[MOSAICO_SPEC_MAX_MODES] = {
  {.zh = "主页", .en = "Home", .styles = 1},
  {.zh = "模式 2", .en = "Mode 2", .styles = 1},
  {.zh = "模式 3", .en = "Mode 3", .styles = 1},
  {.zh = "模式 4", .en = "Mode 4", .styles = 1},
  {.zh = "模式 5", .en = "Mode 5", .styles = 1},
  {.zh = "模式 6", .en = "Mode 6", .styles = 1},
};

static const mosaico_content_adapter_t k_adapter = {
  .id = "gsp-placeholder",
  .version = "0.1.0",
  .themes = k_themes,
  .theme_count = 1,
  .default_theme = 0,
  .modes = k_modes,
  .mode_count = MOSAICO_UI_GSP_HOME_PAGES,
};

const mosaico_product_descriptor_t *mosaico_gsp_placeholder_product(void) {
  static mosaico_product_descriptor_t product;
  static bool built;
  if (!built) {
    mosaico_product_descriptor_from_legacy(&product, &k_adapter);
    built = true;
  }
  return &product;
}
