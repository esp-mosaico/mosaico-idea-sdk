/* Owns: the one-shot composition of the screen and the owners' start.
 * Tested by: board_source_contracts, ui_seam_boundary; the parity lock and
 * tools/gsp_runtime_run.py run it. */
#include "mosaico_runtime_internal.h"

/* The drawing contains process-lifetime registries and render caches. Keep
 * initialization explicitly one-shot instead of pretending those objects can
 * be rebound safely to a second screen. */
static bool s_runtime_initialized;

/* ───────────────────────── init ───────────────────────────── */
void mosaico_rt_stop_product(void) {
  mosaico_private_scheduler_stop();
  runtime_voice_stop();
  runtime_keys_reset();
  runtime_product_stop();
}

/* scr is the UI's root: the GSP UI handle. */
static void mosaico_rt_init_unchecked(
    void *scr, const mosaico_product_descriptor_t *product) {
  /* Keep the AFE closed until on_start has established the first product's
   * policy. Runtime initialization is intentionally one-shot. */
  mosaico_hw_set_wake_allowed(false);
  mosaico_hw_set_manual_voice_allowed(false);
  mosaico_hw_set_voice_processing_allowed(false);
  runtime_core_init(mosaico_ui_clock_ms());
  runtime_product_init(product);
  mosaico_private_scheduler_init(mosaico_ui_clock_ms());
  const mosaico_content_adapter_t *ad = product->legacy_ui;
  R.ad = ad; R.theme = ad->default_theme;
  R.status_bar_transparent = true;
  R.st.bri = 100; R.st.vol = MOSAICO_SPEC_VOL_DEFAULT; R.st.sounds = true;
  R.st.speaker_muted = false; R.st.haptic_feedback = true;
  R.st.idle_sleep_minutes = 0u;
  for (uint8_t mode = 0;
       mode < ad->mode_count && mode < MOSAICO_SPEC_MAX_MODES; ++mode) {
    R.st.style[mode] = product_default_style(mode);
  }
  /* The NVS read hook returns false without a saved state (defaults stay);
   * every restored field is validated again here. */
  if (mosaico_hw_restore(&R.st)) {
    if (R.st.bri < MOSAICO_SPEC_BRI_MIN ||
        R.st.bri > MOSAICO_SPEC_BRI_MAX) {
      R.st.bri = MOSAICO_SPEC_BRI_MAX;
    }
    if (R.st.vol == 0) {
      R.st.vol = MOSAICO_SPEC_VOL_DEFAULT;
      R.st.speaker_muted = true;
    } else if (R.st.vol > MOSAICO_SPEC_VOL_MAX) {
      R.st.vol = MOSAICO_SPEC_VOL_DEFAULT;
    }
    if (R.st.mode >= ad->mode_count) R.st.mode = 0;
    for (uint8_t mode = 0;
         mode < ad->mode_count && mode < MOSAICO_SPEC_MAX_MODES; ++mode) {
      if (R.st.style[mode] >= ad->modes[mode].styles) {
        R.st.style[mode] = product_default_style(mode);
      }
    }
    /* Transient fields are never restored. */
    R.st.panel_open = false; R.st.ptt = false; R.st.off = false;
    R.st.boot_stage = 0; R.st.prov_step = 0; R.st.suspend_until_ms = 0;
  }
  R.lang_en = R.st.lang_en;
  mosaico_hw_set_backlight(R.st.bri);
  mosaico_hw_set_volume(runtime_effective_volume());

  /* Every surface is built once, hidden, in paint order behind the UI seam:
   * the Home pages, the dim layer, home bar, HUD and position dots, the
   * control centre, the toast, the screen-off overlay, the voice card and activation page, the wake-guard pill, the
   * guide and the boot overlay. The runtime supplies their state and owns
   * their lifetimes, such as the HUD's 600 ms after a gesture. */
  {
    mosaico_ui_panel_t panel;
    chrome_panel_model(&panel);
    const mosaico_ui_init_t init = {
      .accent = runtime_accent(),
      .lang_en = R.lang_en,
      .mode_count = ad->mode_count,
      .brightness = R.st.bri,
      .panel = &panel,
      .panel_settled_opa_pct = panel_opa_settled_pct(),
      .panel_motion_opa_pct = panel_opa_motion_pct(),
    };
    R.hud_ready = mosaico_ui_build(scr, &init);
  }
  chrome_panel_ready();
  runtime_voice_init();
#if MOSAICO_WITH_ONBOARDING_UI
  chrome_guide_built();
#endif

  /* The status bar comes last, above every other surface. */
  mosaico_ui_status_build();
  chrome_status_build();
  chrome_status_refresh(runtime_now());
  runtime_product_start(runtime_now());
  mosaico_ctx_t c = ctx_now();
  if (R.ad->content_update) {
    R.ad->content_update(&c);
  }
}

/* The validated one-shot init; scr is the UI's root (the GSP UI handle). */
bool runtime_init_product_checked(
    void *scr, const mosaico_product_descriptor_t *product,
    const char **reason) {
  if (reason) *reason = NULL;
  if (!scr) {
    if (reason) *reason = "screen is NULL";
    return false;
  }
  if (!mosaico_product_validate(product, reason)) return false;
  if (s_runtime_initialized) {
    if (reason) *reason = "runtime is already initialized";
    return false;
  }
  s_runtime_initialized = true;
  mosaico_rt_init_unchecked(scr, product);
  return true;
}
