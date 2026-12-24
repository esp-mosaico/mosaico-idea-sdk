#include "mosaico_runtime_internal.h"

static struct {
  bool prov_identity_ready;
  uint8_t cue_step;
  /* The untouched setup screen is dimmed to standby. */
  bool setup_dimmed;
  bool from_panel;
  mosaico_wifi_page_t page;
  uint32_t success_deadline;
  char ssid[33];
  /* The last scan, strongest first; ready once the list may show. */
  bool scan_ready;
  uint32_t scan_ms;
  uint32_t scan_start_gen;
  uint8_t net_count;
  char nets[MOSAICO_UI_BOOT_NETS][33];
  bool net_secured[MOSAICO_UI_BOOT_NETS];
} s_boot_prov;

/* The title's spinner turns at least this long, and the list shows empty
 * after the longer one. */
enum { SCAN_SPIN_MS = 120, SCAN_GIVE_UP_MS = 8000, PASSWORD_MIN = 8 };

static void show_page(mosaico_wifi_page_t page) {
  s_boot_prov.page = page;
  const mosaico_ui_boot_t model = {
    .prov_step = R.st.prov_step,
    .page = page,
    .identity_ready = s_boot_prov.prov_identity_ready,
    .lang_en = R.lang_en,
    .accent = runtime_accent(),
  };
  mosaico_ui_boot_form(&model);
}

static void setup_end(uint32_t now);

static void keyboard_forget(char *secret, size_t bytes) {
  for (volatile char *cursor = secret; cursor < secret + bytes; cursor++) *cursor = 0;
}

static void setup_reject(const char *zh, const char *en) {
  chrome_haptic(MOSAICO_HAPTIC_DOUBLE);
  chrome_toast_show(R.lang_en ? en : zh, runtime_now());
}

static void filtered_ssid(char out[33], const char *ssid) {
  mosaico_ui_text_filter(MOSAICO_UI_FONT_CONVERSATION, out, 33, ssid);
}

static void nets_publish(void) {
  char shown[MOSAICO_UI_BOOT_NETS][33];
  bool open[MOSAICO_UI_BOOT_NETS];
  for (uint8_t i = 0; i < s_boot_prov.net_count; i++) {
    filtered_ssid(shown[i], s_boot_prov.nets[i]);
    open[i] = !s_boot_prov.net_secured[i];
  }
  mosaico_ui_boot_networks(shown, open, s_boot_prov.net_count, s_boot_prov.scan_ready);
}

/* The list follows the scan cache; it waits for a fresh scan generation (or
 * the give-up timeout) so a manual refresh never flashes stale rows that
 * reorder underneath a tap when the real scan lands. */
static void nets_poll(uint32_t now) {
  const uint32_t waited = mosaico_elapsed_ms(now, s_boot_prov.scan_ms);
  const bool fresh =
      mosaico_hw_network_scan_generation() != s_boot_prov.scan_start_gen;
  const bool ready = s_boot_prov.scan_ready ||
      (waited >= SCAN_SPIN_MS && fresh) || waited >= SCAN_GIVE_UP_MS;
  if (!ready) return;
  mosaico_wifi_ap_t found[MOSAICO_UI_BOOT_NETS];
  const size_t count = mosaico_hw_network_scan_copy(found, MOSAICO_UI_BOOT_NETS);
  bool same = ready == s_boot_prov.scan_ready && count == s_boot_prov.net_count;
  for (size_t i = 0; same && i < count; i++)
    same = s_boot_prov.net_secured[i] == found[i].secured &&
           strcmp(s_boot_prov.nets[i], found[i].ssid) == 0;
  if (same) return;
  s_boot_prov.scan_ready = ready;
  s_boot_prov.net_count = (uint8_t)count;
  for (size_t i = 0; i < count; i++) {
    memcpy(s_boot_prov.nets[i], found[i].ssid, sizeof s_boot_prov.nets[i]);
    s_boot_prov.nets[i][sizeof s_boot_prov.nets[i] - 1] = '\0';
    s_boot_prov.net_secured[i] = found[i].secured;
  }
  nets_publish();
}

/* The network list, scanning afresh. */
static void nets_show(void) {
  s_boot_prov.ssid[0] = '\0';
  s_boot_prov.scan_ready = false;
  s_boot_prov.scan_ms = runtime_now();
  s_boot_prov.scan_start_gen = mosaico_hw_network_scan_generation();
  s_boot_prov.net_count = 0;
  mosaico_hw_network_scan_request();
  nets_publish();
  show_page(MOSAICO_WIFI_NETWORKS);
  nets_poll(s_boot_prov.scan_ms);
}

static void join(const char *password) {
  const mosaico_wifi_request_t request =
      mosaico_hw_network_connect_request(s_boot_prov.ssid, password);
  if (request != MOSAICO_WIFI_REQUEST_ACCEPTED) {
    if (request == MOSAICO_WIFI_REQUEST_INVALID)
      setup_reject("密码至少 8 位", "Enter at least 8 characters");
    else
      setup_reject("网络忙，请稍后再试", "Wi-Fi is busy, try again shortly");
    return;
  }
  char visible[33];
  filtered_ssid(visible, s_boot_prov.ssid);
  mosaico_ui_boot_link_ssid(visible);
  show_page(MOSAICO_WIFI_JOINING);
}

void chrome_keyboard_setup(bool from_panel, bool password) {
  s_boot_prov.cue_step = 0xff;
  R.st.boot_stage = 2;
  R.st.prov_step = 0;
  s_boot_prov.from_panel = from_panel;
  s_boot_prov.prov_identity_ready = false;
  R.last_activity_ms = runtime_now();
  nets_show();
  if (password && mosaico_hw_network_ssid(s_boot_prov.ssid, sizeof s_boot_prov.ssid)) {
    char visible[33];
    filtered_ssid(visible, s_boot_prov.ssid);
    show_page(MOSAICO_WIFI_PASSWORD);
    mosaico_ui_boot_keyboard_open(visible);
  }
  R.boot_covering = true;
  mosaico_ui_boot_show();
}

/* The password page's close: back to the list, forgetting what was typed. */
static bool keyboard_back(void) {
  if (R.st.boot_stage != 2 || s_boot_prov.page != MOSAICO_WIFI_PASSWORD) return false;
  chrome_haptic(MOSAICO_HAPTIC_TICK);
  s_boot_prov.ssid[0] = '\0';
  show_page(MOSAICO_WIFI_NETWORKS);
  return true;
}

bool chrome_keyboard_wifi_result(mosaico_wifi_change_result_t result) {
  if (R.st.boot_stage != 2 || s_boot_prov.page != MOSAICO_WIFI_JOINING) return false;
  if (result == MOSAICO_WIFI_CHANGE_CONNECTED) {
    s_boot_prov.page = MOSAICO_WIFI_PHONE;
    mosaico_rt_prov_step(3, NULL);
    return true;
  }
  nets_show();
  if (result == MOSAICO_WIFI_CHANGE_CONNECTED_UNSAVED)
    setup_reject("已连接，但未能保存，请重试", "Connected, but not saved. Try again.");
  else
    setup_reject("连接失败，请检查密码", "Couldn't join, check the password");
  return true;
}

/* A network from the list: a secured one asks for its password, an open one
 * joins at once. */
static void net_pressed(int32_t item) {
  if (R.st.boot_stage != 2 || s_boot_prov.page != MOSAICO_WIFI_NETWORKS) return;
  if (item < 0 || item >= (int32_t)s_boot_prov.net_count) return;
  chrome_haptic(MOSAICO_HAPTIC_TICK);
  memcpy(s_boot_prov.ssid, s_boot_prov.nets[item], sizeof s_boot_prov.ssid);
  s_boot_prov.ssid[sizeof s_boot_prov.ssid - 1] = '\0';
  if (!s_boot_prov.net_secured[item]) {
    join("");
    return;
  }
  show_page(MOSAICO_WIFI_PASSWORD);
  char visible[33];
  filtered_ssid(visible, s_boot_prov.ssid);
  mosaico_ui_boot_keyboard_open(visible);
}

static void rescan_pressed(void) {
  if (R.st.boot_stage != 2 || s_boot_prov.page != MOSAICO_WIFI_NETWORKS || !s_boot_prov.scan_ready) return;
  chrome_haptic(MOSAICO_HAPTIC_TICK);
  nets_show();
}

static void keyboard_phone_pressed(void) {
  if (R.st.boot_stage != 2 ||
      (s_boot_prov.page != MOSAICO_WIFI_NETWORKS &&
       s_boot_prov.page != MOSAICO_WIFI_PASSWORD)) return;
  chrome_haptic(MOSAICO_HAPTIC_TICK);
  s_boot_prov.prov_identity_ready = false;
  R.st.prov_step = 0;
  show_page(MOSAICO_WIFI_PHONE);
  mosaico_hw_prov_start();
}

/* GO or the page's join. */
static void keyboard_ok_pressed(void) {
  if (R.st.boot_stage != 2 || s_boot_prov.page != MOSAICO_WIFI_PASSWORD) return;
  char password[65];
  if (!mosaico_ui_boot_keyboard_text(password, sizeof password)) return;
  if (strlen(password) < PASSWORD_MIN) {
    keyboard_forget(password, sizeof password);
    setup_reject("密码至少 8 位", "Enter at least 8 characters");
    return;
  }
  chrome_haptic(MOSAICO_HAPTIC_TICK);
  join(password);
  keyboard_forget(password, sizeof password);
}

void chrome_boot_tick(uint32_t now) {
  /* spec boot.provisionDimMs: an untouched setup screen dims to standby while
   * the SoftAP keeps running; any input brings it back. */
  const bool setup_idle = R.st.boot_stage == 2 && R.last_activity_ms &&
      mosaico_elapsed_ms(now, R.last_activity_ms) >= MOSAICO_SPEC_PROV_DIM_MS;
  if (setup_idle != s_boot_prov.setup_dimmed) {
    s_boot_prov.setup_dimmed = setup_idle;
    mosaico_hw_set_backlight(setup_idle ? MOSAICO_SPEC_BRI_MIN : R.st.bri);
  }
  if (R.st.boot_stage == 2 && s_boot_prov.page == MOSAICO_WIFI_NETWORKS)
    nets_poll(now);
  if (R.st.boot_stage == 2 && R.st.prov_step == 3 &&
      mosaico_deadline_reached(now, s_boot_prov.success_deadline)) setup_end(now);
}

static void setup_end(uint32_t now) {
  R.st.boot_stage = 0;
  mosaico_ui_boot_keyboard_close();
  mosaico_ui_boot_breathe_stop();
  R.last_activity_ms = now;
  mosaico_ui_boot_hide(160);
  chrome_homebar_show(now);
}

void runtime_wifi_setup_back(uint32_t now) {
  if (R.st.boot_stage != 2 || keyboard_back()) return;
  mosaico_hw_prov_stop();
  setup_end(now);
  if (s_boot_prov.from_panel) chrome_panel_set(true, now);
}

static void prov_primary_pressed(void) {
  if (R.st.boot_stage != 2) return;
  chrome_haptic(MOSAICO_HAPTIC_TICK);
  runtime_wifi_setup_back(runtime_now());
}

static void prov_retry_pressed(void) {
  if (R.st.boot_stage != 2 || s_boot_prov.page != MOSAICO_WIFI_PHONE) return;
  chrome_haptic(MOSAICO_HAPTIC_TICK);
  s_boot_prov.prov_identity_ready = false;
  mosaico_ui_boot_retry_hide();
  R.st.prov_step = 0;
  mosaico_hw_prov_start();
}

/* What the boot overlay reports. */
void runtime_boot_event(mosaico_ui_event_t event, int32_t arg) {
  switch (event) {
    case MOSAICO_UI_EV_PROV_PRIMARY: prov_primary_pressed(); break;
    case MOSAICO_UI_EV_PROV_RETRY: prov_retry_pressed(); break;
    case MOSAICO_UI_EV_PROV_NET: net_pressed(arg); break;
    case MOSAICO_UI_EV_PROV_RESCAN: rescan_pressed(); break;
    case MOSAICO_UI_EV_PROV_NET_PHONE: keyboard_phone_pressed(); break;
    case MOSAICO_UI_EV_PROV_KEY_BACK: (void)keyboard_back(); break;
    case MOSAICO_UI_EV_PROV_KEY_OK: keyboard_ok_pressed(); break;
    case MOSAICO_UI_EV_PROV_KEY_TAP: chrome_haptic(MOSAICO_HAPTIC_TICK); break;
    default: break;
  }
}

void mosaico_rt_prov_step(uint8_t step, const char *detail) {
  if (R.st.boot_stage != 2 || s_boot_prov.page != MOSAICO_WIFI_PHONE) return;
  if (step > 4) step = 4;
  const bool new_ap = step == 0 && detail && detail[0];
  if (new_ap) {
    char visible[33], wifi_qr[80];
    mosaico_ui_text_filter(MOSAICO_UI_FONT_BODY_24, visible, sizeof visible, detail);
    snprintf(wifi_qr, sizeof wifi_qr, "WIFI:T:nopass;S:%.32s;;", detail);
    if (mosaico_ui_boot_set_identity(visible, wifi_qr)) {
      s_boot_prov.prov_identity_ready = true;
    } else {
      s_boot_prov.prov_identity_ready = false;
      step = 4;
    }
  }
  R.st.prov_step = step;
  /* Repeated notifications must not extend the success screen. */
  if (new_ap || step != s_boot_prov.cue_step) {
    s_boot_prov.cue_step = step;
    if (step == 3) {
      R.st.provisioned = true;
      chrome_cue(MOSAICO_UI_CUE_CONFIRM);
      chrome_haptic(MOSAICO_HAPTIC_CLICK);
      s_boot_prov.success_deadline = mosaico_deadline_after(runtime_clock_now(), 600);
    } else if (step == 4) {
      chrome_cue(MOSAICO_UI_CUE_ERROR);
      chrome_haptic(MOSAICO_HAPTIC_DOUBLE);
    }
    if (R.st.sounds) mosaico_hw_prov_prompt(step, R.lang_en);
  }
  show_page(MOSAICO_WIFI_PHONE);
}
