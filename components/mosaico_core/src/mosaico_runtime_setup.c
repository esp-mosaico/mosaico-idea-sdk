/* Setup registration and dispatch run exclusively on the render owner. */
#include "mosaico_runtime_internal.h"
#include "mosaico_setup.h"

typedef struct {
  mosaico_setup_present_fn present;
  void *context;
} setup_handler_t;
static setup_handler_t s_pages[3];

static setup_handler_t *setup_handler(mosaico_setup_page_t page) {
  switch (page) {
    case MOSAICO_SETUP_WIFI: return &s_pages[0];
    case MOSAICO_SETUP_XIAOZHI: return &s_pages[1];
    case MOSAICO_SETUP_HELP: return &s_pages[2];
    default: return NULL;
  }
}

bool mosaico_rt_setup_register(mosaico_setup_page_t page, mosaico_setup_present_fn present,
                               void *context) {
  setup_handler_t *handler = setup_handler(page);
  if (!handler) return false;
  *handler = (setup_handler_t){present, context};
  return true;
}

bool mosaico_rt_setup_available(mosaico_setup_page_t page) {
  setup_handler_t *handler = setup_handler(page);
  if (handler && handler->present) return true;
  switch (page) {
    case MOSAICO_SETUP_WIFI: return MOSAICO_WITH_WIFI_SETUP_UI;
    case MOSAICO_SETUP_XIAOZHI: return MOSAICO_WITH_XIAOZHI_SETUP_UI;
    case MOSAICO_SETUP_HELP: return MOSAICO_WITH_ONBOARDING_UI;
    case MOSAICO_SETUP_CLAW_PAIRING: return MOSAICO_WITH_CLAW_WEB;
    default: return false;
  }
}

static bool setup_open(mosaico_setup_page_t page, bool from_panel, bool password) {
  (void)from_panel;
  (void)password;
  setup_handler_t *handler = setup_handler(page);
  if (!handler || !mosaico_rt_setup_available(page) || !R.ad || R.st.off ||
      runtime_product_modal() || mosaico_rt_setup_active() || R.st.panel_open || voice_turn_in_flight()) return false;
  if (handler->present) return handler->present(page, handler->context);
  switch (page) {
#if MOSAICO_WITH_WIFI_SETUP_UI
    case MOSAICO_SETUP_WIFI: chrome_keyboard_setup(from_panel, password); return true;
#endif
#if MOSAICO_WITH_XIAOZHI_SETUP_UI
    case MOSAICO_SETUP_XIAOZHI: return runtime_voice_activation_open();
#endif
#if MOSAICO_WITH_ONBOARDING_UI
    case MOSAICO_SETUP_HELP: mosaico_rt_show_guide(); return chrome_guide_visible();
#endif
    default: return false;
  }
}

bool mosaico_rt_setup_open(mosaico_setup_page_t page) {
  return setup_open(page, false, false);
}

bool runtime_setup_from_panel(mosaico_setup_page_t page, bool password) {
  return setup_open(page, true, password);
}

bool mosaico_rt_open_wifi_setup(void) {
  return mosaico_rt_setup_open(MOSAICO_SETUP_WIFI);
}

void mosaico_rt_set_product_managed_startup(bool enabled) {
  if (enabled) mosaico_rt_voice_activation_defer();
}

void mosaico_rt_boot_begin(bool provisioned, uint32_t now) {
  R.st.provisioned = provisioned;
  R.last_activity_ms = clock_guard(now);
  if (!mosaico_rt_setup_active()) chrome_homebar_show(R.last_activity_ms);
}

#if !MOSAICO_WITH_WIFI_SETUP_UI
/* Board event entry point remains available to headless products. */
void mosaico_rt_prov_step(uint8_t step, const char *detail) {
  (void)detail;
  if (step == 3) R.st.provisioned = true;
}
#endif
