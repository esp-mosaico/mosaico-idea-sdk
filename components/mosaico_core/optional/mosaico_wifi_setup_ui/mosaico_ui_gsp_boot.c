#include "mosaico_setup.h"
#if MOSAICO_WITH_WIFI_SETUP_UI
/* Wi-Fi picker, password keyboard and phone setup. One GSP surface owns
 * the scan list, joining animation, hotspot QR and retry/exit controls. */
#include "mosaico_ui_gsp_surface.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mosaico_opa.h"
#include "mosaico_qr.h"
#include "mosaico_spec.h"
/* The QR image's bind, for esp_gsp_set_image_ex(): the generated
 * set_image helper takes no cache key. */
#define GSP_BUNDLE_ENABLE_RAW_IDS 1
#include "mosaico_system_gsp.h"

enum {
  /* One frame after the fade's end, as the chrome's (mosaico_ui_gsp_chrome.c). */
  FADE_END_MARGIN_MS = 20,
  /* The LVGL UI's joining-dot breathing (the parity reference). */
  BREATHE_LOW_OPA = 102, BREATHE_MS = 550,
  QR_CANVAS = MOSAICO_SPEC_PROV_QR_CANVAS_PX,
  QR_BORDER = MOSAICO_SPEC_PROV_QR_BORDER_PX,
  QR_SIDE = QR_CANVAS + 2 * QR_BORDER,
};

/* The LVGL UI's lv_qrcode colours, and its white border. */
#define QR_DARK 0x0A0C10u
#define QR_LIGHT 0xFFFFFFu
typedef enum {
  STAGE_NONE = -1, STAGE_PREP, STAGE_SCAN, STAGE_PHONE, STAGE_JOIN, STAGE_OK,
  STAGE_FAIL, STAGE_PICK, STAGE_TYPE, STAGE_LINK, STAGE_COUNT,
} stage_t;

/* Each stage's container and its copy per language. */
static const visible_fn k_stage[STAGE_COUNT][3] = {
  {gsp_system_boot_prep_set_visible, gsp_system_boot_prep_zh_set_visible, gsp_system_boot_prep_en_set_visible},
  {gsp_system_boot_scan_set_visible, gsp_system_boot_scan_zh_set_visible, gsp_system_boot_scan_en_set_visible},
  {gsp_system_boot_phone_set_visible, gsp_system_boot_phone_zh_set_visible, gsp_system_boot_phone_en_set_visible},
  {gsp_system_boot_join_set_visible, gsp_system_boot_join_zh_set_visible, gsp_system_boot_join_en_set_visible},
  {gsp_system_boot_ok_set_visible, gsp_system_boot_ok_zh_set_visible, gsp_system_boot_ok_en_set_visible},
  {gsp_system_boot_fail_set_visible, gsp_system_boot_fail_zh_set_visible, gsp_system_boot_fail_en_set_visible},
  {gsp_system_boot_pick_set_visible, gsp_system_boot_pick_zh_set_visible, gsp_system_boot_pick_en_set_visible},
  {gsp_system_boot_type_set_visible, gsp_system_boot_type_zh_set_visible, gsp_system_boot_type_en_set_visible},
  {gsp_system_boot_link_set_visible, gsp_system_boot_link_zh_set_visible, gsp_system_boot_link_en_set_visible},
};

/* Every other object C shows or hides, in one table with its setter; what was
 * last written starts as the scene's own state, hidden. */
enum {
  V_BOOT, V_BODY, V_LANG_ZH, V_LANG_EN, V_QR, V_SSID,
  V_FULL, V_BACK_FULL_ZH, V_BACK_FULL_EN,
  V_HALF, V_BACK_HALF_ZH, V_BACK_HALF_EN,
  V_RETRY, V_RETRY_ZH, V_RETRY_EN, V_FAIL_WAIT,
  V_PICK_BUSY_ZH, V_PICK_BUSY_EN,
  V_PICK_IDLE_ZH, V_PICK_IDLE_EN, V_PICK_PANEL, V_PICK_LIST, V_PICK_LIST_SAFE,
  V_PICK_EMPTY_ZH, V_PICK_EMPTY_EN, V_PICK_PHONE_ZH, V_PICK_PHONE_EN,
  V_TYPE_JOIN_ON, V_TYPE_HINT_ZH, V_TYPE_HINT_EN,
  V_LINK_SEG0, V_STAGE0 = V_LINK_SEG0 + 12, V_COUNT = V_STAGE0 + 3 * STAGE_COUNT,
};
static const visible_fn k_visible[V_STAGE0] = {
  gsp_system_boot_set_visible, gsp_system_boot_body_set_visible,
  gsp_system_boot_lang_zh_set_visible, gsp_system_boot_lang_en_set_visible,
  gsp_system_boot_qr_set_visible, gsp_system_boot_ssid_set_visible,
  gsp_system_boot_setup_full_set_visible,
  gsp_system_boot_back_full_zh_set_visible, gsp_system_boot_back_full_en_set_visible,
  gsp_system_boot_setup_half_set_visible,
  gsp_system_boot_back_half_zh_set_visible, gsp_system_boot_back_half_en_set_visible,
  gsp_system_boot_retry_set_visible, gsp_system_boot_retry_zh_set_visible,
  gsp_system_boot_retry_en_set_visible,
  gsp_system_boot_fail_wait_set_visible,
  gsp_system_boot_pick_busy_zh_set_visible, gsp_system_boot_pick_busy_en_set_visible,
  gsp_system_boot_pick_idle_zh_set_visible, gsp_system_boot_pick_idle_en_set_visible,
  gsp_system_boot_pick_panel_set_visible, gsp_system_boot_pick_list_set_visible,
  gsp_system_boot_pick_list_safe_set_visible,
  gsp_system_boot_pick_empty_zh_set_visible, gsp_system_boot_pick_empty_en_set_visible,
  gsp_system_boot_pick_phone_zh_set_visible, gsp_system_boot_pick_phone_en_set_visible,
  gsp_system_boot_type_join_on_set_visible,
  gsp_system_boot_type_hint_zh_set_visible, gsp_system_boot_type_hint_en_set_visible,
  gsp_system_boot_link_seg0_set_visible, gsp_system_boot_link_seg1_set_visible,
  gsp_system_boot_link_seg2_set_visible, gsp_system_boot_link_seg3_set_visible,
  gsp_system_boot_link_seg4_set_visible, gsp_system_boot_link_seg5_set_visible,
  gsp_system_boot_link_seg6_set_visible, gsp_system_boot_link_seg7_set_visible,
  gsp_system_boot_link_seg8_set_visible, gsp_system_boot_link_seg9_set_visible,
  gsp_system_boot_link_seg10_set_visible, gsp_system_boot_link_seg11_set_visible,
};

/* The scanned networks: a GSP list over a recycled row template (the name
 * and the lock's colour slots), dragged by GSP itself. The rows read this
 * copy on the render task. */
enum { NETS = MOSAICO_UI_BOOT_NETS, LINK_SEGS = 12, LINK_SEG_MS = 250 };
#define LOCK_SHOWN 0xB5B6BDu
#define LOCK_HIDDEN 0x000000u
#define NET_PRESSED 0x313431u

static struct {
  esp_gsp_handle_t ui;
  uint32_t now;
  bool shown, hiding;
  uint32_t hidden_at;           /* the fade-out's end */
  stage_t stage;
  bool lang_en, identity, retry_hidden;
  bool nets_ready, safe_inset;
  uint8_t net_count;
  char net_ssid[NETS][33];
  bool net_open[NETS];
  esp_gsp_list_t net_list, net_lists[2];
  bool keyboard_on;
  bool reveal;
  int16_t type_mask, type_len;
  uint32_t link_since;
  bool breathing;
  int8_t breathing_lang;        /* the dot that breathes: 0 zh, 1 en */
  uint32_t qr_key;              /* the payload's cache key */
  uint32_t accent;              /* the accent buttons' colour, RGB565; 0xFFFFFFFF: none yet */
  int8_t written[V_COUNT];
} s;

static void show(int index, bool visible) {
  const visible_fn set = index < V_STAGE0 ? k_visible[index]
                                          : k_stage[(index - V_STAGE0) / 3][(index - V_STAGE0) % 3];
  show_changed(s.ui, set, &s.written[index], visible, "boot visibility");
}

static bool setup_stage(stage_t stage) {
  return stage == STAGE_PREP || stage == STAGE_SCAN || stage == STAGE_PHONE || stage == STAGE_JOIN;
}

/* Everything the state names, written where it changed. */
static void apply(void) {
  const bool zh = !s.lang_en, en = s.lang_en;
  show(V_BOOT, s.shown || s.hiding);
  show(V_BODY, s.shown && !s.hiding);
  /* The keyboard screens own the title bar. */
  const bool pill = s.stage != STAGE_PICK && s.stage != STAGE_TYPE && s.stage != STAGE_LINK;
  show(V_LANG_ZH, pill && zh);
  show(V_LANG_EN, pill && en);
  for (int i = 0; i < STAGE_COUNT; i++) {
    show(V_STAGE0 + 3 * i, s.stage == i);
    show(V_STAGE0 + 3 * i + 1, zh);
    show(V_STAGE0 + 3 * i + 2, en);
  }
  const bool fail = s.stage == STAGE_FAIL;
  show(V_QR, s.identity && (s.stage == STAGE_SCAN || fail));
  /* prov_apply_geometry(): without the hotspot's identity a failure shows the
   * spinner where the QR code would be. */
  show(V_FAIL_WAIT, !s.identity);
  show(V_SSID, s.stage == STAGE_SCAN);
  const bool full = setup_stage(s.stage) || (fail && s.retry_hidden);
  show(V_FULL, full);
  show(V_BACK_FULL_ZH, zh);
  show(V_BACK_FULL_EN, en);
  show(V_HALF, fail && !s.retry_hidden);
  show(V_BACK_HALF_ZH, zh);
  show(V_BACK_HALF_EN, en);
  show(V_RETRY, !s.retry_hidden);
  show(V_RETRY_ZH, zh);
  show(V_RETRY_EN, en);
  const bool pick = s.stage == STAGE_PICK;
  show(V_PICK_BUSY_ZH, !s.nets_ready);
  show(V_PICK_BUSY_EN, !s.nets_ready);
  show(V_PICK_IDLE_ZH, s.nets_ready);
  show(V_PICK_IDLE_EN, s.nets_ready);
  const bool networks = s.shown && !s.hiding && pick && s.nets_ready;
  const bool pick_empty = networks && s.net_count == 0;
  show(V_PICK_PANEL, networks && !pick_empty);
  show(V_PICK_EMPTY_ZH, pick_empty);
  show(V_PICK_EMPTY_EN, pick_empty);
  show(V_PICK_PHONE_ZH, zh);
  show(V_PICK_PHONE_EN, en);
  /* Native List rows are a runtime overlay, so hiding their authored boot
   * ancestors alone does not retire the recycled rows. */
  show(V_PICK_LIST, networks && !pick_empty && !s.safe_inset);
  show(V_PICK_LIST_SAFE, networks && !pick_empty && s.safe_inset);
  const bool typed = s.type_len > 0;
  show(V_TYPE_JOIN_ON, s.type_len >= 8);
  show(V_TYPE_HINT_ZH, !typed);
  show(V_TYPE_HINT_EN, !typed);
  const uint32_t segs = s.stage != STAGE_LINK ? 0
      : 1u + (uint32_t)(s.now - s.link_since) / LINK_SEG_MS;
  for (int i = 0; i < LINK_SEGS; i++)
    show(V_LINK_SEG0 + i, (uint32_t)i < segs && i < LINK_SEGS - 1);
}

/* The joining dot of the language shown breathes; any other stage stops it. */
static void breathe(bool on) {
  const int8_t lang = s.lang_en ? 1 : 0;
  if (s.breathing) {
    (void)(s.breathing_lang ? gsp_system_boot_join_dot_en_stop_opacity(s.ui)
                            : gsp_system_boot_join_dot_zh_stop_opacity(s.ui));
    CALL(s.breathing_lang ? gsp_system_boot_join_dot_en_set_opacity(s.ui, MOSAICO_OPA_COVER)
                          : gsp_system_boot_join_dot_zh_set_opacity(s.ui, MOSAICO_OPA_COVER),
         "boot joining dot");
    s.breathing = false;
  }
  if (!on) return;
  const esp_gsp_animation_config_t config = {.duration_ms = BREATHE_MS, .delay_ms = 0,
                                             .iterations = 0, .alternate = true,
                                             .ease = ESP_GSP_EASE_IN_OUT};
  const int32_t low = fill_opacity(BREATHE_LOW_OPA), high = fill_opacity(MOSAICO_OPA_COVER);
  CALL(lang ? gsp_system_boot_join_dot_en_play_opacity(s.ui, low, high, &config)
            : gsp_system_boot_join_dot_zh_play_opacity(s.ui, low, high, &config),
       "boot joining dot");
  s.breathing = true;
  s.breathing_lang = lang;
}

/* The setup layout at the model's step (prov_apply_geometry()). */
static stage_t setup_stage_of(const mosaico_ui_boot_t *m) {
  if (m->page == MOSAICO_WIFI_NETWORKS) return STAGE_PICK;
  if (m->page == MOSAICO_WIFI_PASSWORD) return STAGE_TYPE;
  if (m->page == MOSAICO_WIFI_JOINING) return STAGE_LINK;
  switch (m->prov_step) {
    case 0: return m->identity_ready ? STAGE_SCAN : STAGE_PREP;
    case 1: return STAGE_PHONE;
    case 2: return STAGE_JOIN;
    case 3: return STAGE_OK;
    default: return STAGE_FAIL;
  }
}

/* The accent: the theme token the pill, the mark, the icons and the joining
 * dot take, which the chrome writes, and the colour binds of the accent
 * buttons (a button's fill does not follow a theme token in GSP 1.4.0). */
static void apply_accent(mosaico_rgb_t accent) {
  mosaico_ui_gsp_chrome_apply_theme(accent);
  const uint32_t colour = mosaico_ui_gsp_rgb565(accent);
  if (colour == s.accent) return;
  s.accent = colour;
  CALL(gsp_system_boot_ok_button_set_color(s.ui, colour), "boot success button");
  CALL(gsp_system_boot_retry_button_set_color(s.ui, colour), "boot retry button");
}

static void take_model(const mosaico_ui_boot_t *m) {
  s.lang_en = m->lang_en;
  s.identity = m->identity_ready;
  s.retry_hidden = false;
  apply_accent(m->accent);
}

static void boot_keyboard_close(void);

static void enter(stage_t stage) {
  if (stage != STAGE_JOIN && s.breathing) breathe(false);
  if (stage != STAGE_TYPE && s.keyboard_on) boot_keyboard_close();
  if (stage == STAGE_LINK && s.stage != STAGE_LINK) s.link_since = s.now;
  s.stage = stage;
  apply();
}

void mosaico_ui_boot_form(const mosaico_ui_boot_t *boot) {
  if (!s.ui || !boot) return;
  take_model(boot);
  enter(setup_stage_of(boot));
  breathe(s.stage == STAGE_JOIN);
}

/* The QR image: LVGL's pixels at their final size, a lossless QOI file, and
 * a cache key that follows the payload. */
static bool set_qr(const char *payload) {
  const uint32_t size = (uint32_t)strlen(payload);
  uint32_t key = 0x811C9DC5u;
  for (uint32_t i = 0; i < size; i++) key = (key ^ (uint8_t)payload[i]) * 0x01000193u;
  key |= 1u;   /* nonzero: GSP reuses decoded pixels for the same key */
  if (key == s.qr_key) return true;
  enum { STRIDE = MOSAICO_QR_MIN_STRIDE(QR_CANVAS) };
  uint8_t *bits = malloc((size_t)STRIDE * QR_CANVAS);
  uint16_t *image = malloc(sizeof(*image) * QR_SIDE * QR_SIDE);
  bool rendered = false;
  if (bits && image && mosaico_qr_render(payload, size, QR_CANVAS, true, bits, STRIDE)) {
    /* Render directly inside the quiet zone, with the full image row stride. */
    const uint16_t light = (uint16_t)mosaico_ui_gsp_rgb565(QR_LIGHT);
    for (int i = 0; i < QR_SIDE * QR_SIDE; ++i) image[i] = light;
    rendered = mosaico_qr_to_rgb565(bits, STRIDE, QR_CANVAS, QR_DARK, QR_LIGHT,
                                    MOSAICO_QR_RGB565, image + QR_BORDER * (QR_SIDE + 1),
                                    2 * QR_SIDE);
  }
  free(bits);
  const size_t capacity = MOSAICO_QR_QOI_MAX_SIZE(QR_SIDE, QR_SIDE);
  uint8_t *qoi = rendered ? malloc(capacity) : NULL;
  const size_t length = qoi ? mosaico_qr_encode_qoi(image, QR_SIDE, QR_SIDE, 2 * QR_SIDE,
                                                    qoi, capacity) : 0;
  free(image);
  const esp_gsp_image_options_t options = {.ownership = ESP_GSP_IMAGE_COPY, .cache_key = key};
  const esp_gsp_err_t err = length
      ? esp_gsp_set_image_ex(s.ui, GSP_SYSTEM_BIND_BOOT_QR, qoi, length, &options)
      : ESP_GSP_ERR_NO_MEM;
  free(qoi);
  if (err != ESP_GSP_OK) {
    mosaico_ui_gsp_report(err, "Wi-Fi QR image");
    return false;
  }
  s.qr_key = key;
  return true;
}

bool mosaico_ui_boot_set_identity(const char *ssid_filtered, const char *qr_payload) {
  if (!s.ui || !qr_payload || !set_qr(qr_payload)) return false;
  CALL(gsp_system_boot_ssid_set_text(s.ui, ssid_filtered ? ssid_filtered : ""), "boot device name");
  return true;
}

enum { BOOT_TYPE_DOTS = 24 };
static char s_mask_shown[BOOT_TYPE_DOTS * 3 + 1];

static void boot_reveal_labels(void) {
  if (!s.ui) return;
  CALL(gsp_system_boot_reveal_off_set_visible(s.ui, !s.reveal), "boot reveal");
  CALL(gsp_system_boot_reveal_on_set_visible(s.ui, s.reveal), "boot reveal");
}

/* length bullets (U+2022), at most BOOT_TYPE_DOTS. */
static void boot_dots(char out[BOOT_TYPE_DOTS * 3 + 1], size_t length) {
  const size_t dots = length < BOOT_TYPE_DOTS ? length : BOOT_TYPE_DOTS;
  for (size_t i = 0; i < dots; i++) memcpy(out + i * 3, "\xE2\x80\xA2", 3);
  out[dots * 3] = '\0';
}

static int8_t s_net_pressed = -1;

/* The row's plate, the lock's cut-outs and an open network's lock all take
 * the plate's colour, so the row under the finger turns grey as a whole. */
static gsp_err_t net_row(esp_gsp_handle_t ui, esp_gsp_row_t row, uint32_t item, void *ctx) {
  (void)ctx;
  if (item >= s.net_count) return GSP_ERR_INVALID_ARG;
  const gsp_err_t err = esp_gsp_row_text(ui, row, s.net_ssid[item]);
  const uint32_t plate = mosaico_ui_gsp_rgb565((int8_t)item == s_net_pressed ? NET_PRESSED : LOCK_HIDDEN);
  const uint32_t lock = s.net_open[item] ? plate : mosaico_ui_gsp_rgb565(LOCK_SHOWN);
  (void)esp_gsp_row_set_color(ui, row, (s.safe_inset ? GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_SAFE_BOOT_PICK_ROW_PLATE_SAFE_COLOR_SLOT : GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_BOOT_PICK_ROW_PLATE_COLOR_SLOT),
                              plate);
  (void)esp_gsp_row_set_color(ui, row, (s.safe_inset ? GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_SAFE_BOOT_PICK_ROW_SHACKLE_SAFE_COLOR_SLOT : GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_BOOT_PICK_ROW_SHACKLE_COLOR_SLOT),
                              lock);
  (void)esp_gsp_row_set_color(ui, row, (s.safe_inset ? GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_SAFE_BOOT_PICK_ROW_HOLE_SAFE_COLOR_SLOT : GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_BOOT_PICK_ROW_HOLE_COLOR_SLOT),
                              plate);
  (void)esp_gsp_row_set_color(ui, row, (s.safe_inset ? GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_SAFE_BOOT_PICK_ROW_LOCK_SAFE_COLOR_SLOT : GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_BOOT_PICK_ROW_LOCK_COLOR_SLOT),
                              lock);
  (void)esp_gsp_row_set_color(ui, row, (s.safe_inset ? GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_SAFE_BOOT_PICK_ROW_KEYHOLE_SAFE_COLOR_SLOT : GSP_SYSTEM_TEMPLATE_BOOT_PICK_ROW_BOOT_PICK_ROW_KEYHOLE_COLOR_SLOT),
                              plate);
  return err;
}

/* The list's scrolling is the runtime's: a clear rect above the list takes
 * the touches, so the offset, the thumb, the coast after release and the row
 * under the finger all come from one place. Four and a half rows show. */
enum { NET_ROW_H = 88, NET_VIEW_H = 264, NET_LIST_Y = 80, NET_SLOP = 8 };
enum { NET_THUMB_Y = 88, NET_THUMB_TRACK = 248, NET_THUMB_MIN = 28, NET_THUMB_MAX = 64 };
#define NET_FRICTION_PER_MS 0.996f
#define NET_COAST_MIN 0.02f        /* px per ms */

static int net_view_height(void) { return NET_VIEW_H; }

static void net_bind(void) {
  const unsigned index = s.safe_inset ? 1u : 0u;
  s.net_list = s.net_lists[index];
  if (s.net_list != ESP_GSP_LIST_NONE) return;
  s.net_list = esp_gsp_list_bind_component(s.ui,
      s.safe_inset ? GSP_SYSTEM_OBJ_KEY_BOOT_PICK_LIST_SAFE : GSP_SYSTEM_OBJ_KEY_BOOT_PICK_LIST,
      net_row, NULL);
  s.net_lists[index] = s.net_list;
  s.written[V_PICK_LIST] = s.written[V_PICK_LIST_SAFE] = -1;
}

static void kb_safe_geometry(void);

bool mosaico_ui_gsp_boot_safe_inset(uint8_t inset_px) {
  if (!s.ui) return false;
  s.safe_inset = inset_px > 0;
  kb_safe_geometry();
  const esp_gsp_err_t thumb = gsp_system_boot_pick_scroll_thumb_set_x(s.ui, s.safe_inset ? 468 : 472);
  CALL(thumb, "boot network safe scrollbar");
  s.net_list = s.net_lists[s.safe_inset ? 1u : 0u];
  if (s.nets_ready) {
    net_bind();
    if (s.net_list != ESP_GSP_LIST_NONE) {
      CALL(esp_gsp_list_set_total(s.ui, s.net_list, s.net_count), "boot network safe count");
      CALL(esp_gsp_list_refresh(s.ui, s.net_list), "boot network safe refresh");
    }
  }
  apply();
  return thumb == ESP_GSP_OK;
}
static float s_net_scroll, s_net_velocity;
static int32_t s_net_touch_y, s_net_last_y;
static uint32_t s_net_last_ms, s_net_coast_at;
static bool s_net_touching, s_net_dragging, s_net_coasting;

static int net_max_offset(void) {
  const int content = (int)s.net_count * NET_ROW_H;
  const int height = net_view_height();
  return s.nets_ready && content > height ? content - height : 0;
}

static bool networks_visible(void) {
  return s.shown && !s.hiding && s.stage == STAGE_PICK && s.nets_ready;
}

static void net_thumb(void) {
  const int max_off = networks_visible() ? net_max_offset() : 0;
  CALL(gsp_system_boot_pick_scroll_thumb_set_visible(s.ui, max_off > 0), "boot network scroll");
  if (max_off <= 0) return;
  const int track = NET_THUMB_TRACK;
  const int height = net_view_height();
  int thumb = track * height / (max_off + height);
  if (thumb < NET_THUMB_MIN) thumb = NET_THUMB_MIN;
  if (thumb > NET_THUMB_MAX) thumb = NET_THUMB_MAX;
  const int y = NET_THUMB_Y + (int)(s_net_scroll * (float)(track - thumb) / (float)max_off);
  CALL(gsp_system_boot_pick_scroll_thumb_set_h(s.ui, thumb), "boot network scroll");
  CALL(gsp_system_boot_pick_scroll_thumb_set_y(s.ui, y), "boot network scroll");
}

/* Clamped to the content; `sync` repeats an unchanged offset to the list. */
static void net_scroll_to(float offset, bool sync) {
  if (!s.ui) return;
  const float max_off = (float)net_max_offset();
  if (offset > max_off) offset = max_off;
  if (offset < 0.0f) offset = 0.0f;
  const bool moved = sync || (int32_t)offset != (int32_t)s_net_scroll;
  s_net_scroll = offset;
  if (s.net_list != ESP_GSP_LIST_NONE && moved)
    CALL(esp_gsp_list_scroll_to(s.ui, s.net_list, (int32_t)offset), "boot network scroll");
  net_thumb();
}

static void net_press(int8_t item) {
  if (item >= (int8_t)s.net_count) item = -1;
  if (item == s_net_pressed) return;
  s_net_pressed = item;
  if (s.net_list != ESP_GSP_LIST_NONE) CALL(esp_gsp_list_refresh(s.ui, s.net_list), "boot network press");
}

static void boot_scroll_pointer(int32_t y, bool pressed) {
  if (!networks_visible()) {
    s_net_touching = s_net_dragging = s_net_coasting = false;
    net_press(-1);
    return;
  }
  const uint32_t now = s.now;
  if (pressed && !s_net_touching) {
    if (y < NET_LIST_Y || y >= NET_LIST_Y + net_view_height()) return;
    s_net_touching = true;
    s_net_dragging = s_net_coasting = false;
    s_net_touch_y = s_net_last_y = y;
    s_net_last_ms = now;
    s_net_velocity = 0.0f;
    net_press((int8_t)(((float)(y - NET_LIST_Y) + s_net_scroll) / (float)NET_ROW_H));
    return;
  }
  if (!s_net_touching) return;
  if (pressed) {
    if (!s_net_dragging) {
      if (abs(y - s_net_touch_y) < NET_SLOP) return;
      s_net_dragging = true;
      net_press(-1);
      s_net_last_y = y;
      s_net_last_ms = now;
      return;
    }
    const float dy = (float)(s_net_last_y - y);
    const uint32_t dt = now - s_net_last_ms;
    if (dt > 0) s_net_velocity = 0.6f * s_net_velocity + 0.4f * dy / (float)dt;
    s_net_last_y = y;
    s_net_last_ms = now;
    net_scroll_to(s_net_scroll + dy, false);
    return;
  }
  s_net_touching = false;
  if (s_net_dragging) {
    s_net_dragging = false;
    if ((uint32_t)(now - s_net_last_ms) > 80) s_net_velocity = 0.0f;   /* the finger rested */
    s_net_coasting = s_net_velocity > NET_COAST_MIN || s_net_velocity < -NET_COAST_MIN;
    s_net_coast_at = now;
    return;
  }
  const int8_t item = s_net_pressed;
  net_press(-1);
  if (item >= 0) runtime_ui_event(MOSAICO_UI_EV_PROV_NET, item);
}

/* After a flick the list coasts and slows, as GSP's own fling does. */
static void boot_scroll_coast(uint32_t now) {
  if (!networks_visible()) {
    s_net_touching = s_net_dragging = s_net_coasting = false;
    return;
  }
  if (!s_net_coasting) return;
  uint32_t dt = now - s_net_coast_at;
  s_net_coast_at = now;
  if (dt > 50) dt = 50;
  const float before = s_net_scroll;
  net_scroll_to(s_net_scroll + s_net_velocity * (float)dt, false);
  for (uint32_t i = 0; i < dt; i++) s_net_velocity *= NET_FRICTION_PER_MS;
  if (s_net_scroll == before || (s_net_velocity < NET_COAST_MIN && s_net_velocity > -NET_COAST_MIN))
    s_net_coasting = false;
}

void mosaico_ui_boot_networks(const char (*ssid)[33], const bool *open, uint8_t count,
                              bool ready) {
  if (!s.ui) return;
  if (count > NETS) count = NETS;
  for (uint8_t i = 0; i < count; i++) {
    snprintf(s.net_ssid[i], sizeof s.net_ssid[i], "%s", ssid ? ssid[i] : "");
    s.net_open[i] = open && open[i];
  }
  s.net_count = count;
  s.nets_ready = ready;
  if (s_net_pressed >= (int8_t)count) s_net_pressed = -1;
  if (ready) net_bind();
  if (s.net_list != ESP_GSP_LIST_NONE) {
    CALL(esp_gsp_list_set_total(s.ui, s.net_list, ready ? count : 0), "boot network list");
    CALL(esp_gsp_list_refresh(s.ui, s.net_list), "boot network list");
  }
  apply();
  net_scroll_to(s_net_scroll, true);
}


/* The keyboard is authored keys, so the pressed key, Shift and the letter
 * preview are drawn by the scene. Device and host share one edit buffer
 * fed from the same key table the scene draws. */
enum { KB_Y = 214, KB_ROW = 68, KB_KEY_H = 62, KB_POP = 64, KB_TEXT_MAX = 63 };
enum { KB_REPEAT_DELAY_MS = 450, KB_REPEAT_MS = 70, KB_CAPS_TAP_MS = 400, KB_JOIN_MIN = 8 };
/* Shift types one capital; a second Shift within KB_CAPS_TAP_MS locks
 * capitals. The two symbol pages hold every printable ASCII mark. */
enum { KB_LOWER, KB_UPPER, KB_CAPS, KB_SYM, KB_SYM2 };
enum { KEY_CHAR, KEY_SHIFT, KEY_DEL, KEY_MODE, KEY_PAGE, KEY_GO };

typedef struct {
  int16_t x, w;
  uint8_t row, kind;
  char text;
} kb_key_t;

static const kb_key_t k_kb_alpha[] = {
  {2, 44, 0, KEY_CHAR, 'q'}, {50, 44, 0, KEY_CHAR, 'w'}, {98, 44, 0, KEY_CHAR, 'e'}, {146, 44, 0, KEY_CHAR, 'r'},
  {194, 44, 0, KEY_CHAR, 't'}, {242, 44, 0, KEY_CHAR, 'y'}, {290, 44, 0, KEY_CHAR, 'u'}, {338, 44, 0, KEY_CHAR, 'i'},
  {386, 44, 0, KEY_CHAR, 'o'}, {434, 44, 0, KEY_CHAR, 'p'},
  {3, 49, 1, KEY_CHAR, 'a'}, {56, 49, 1, KEY_CHAR, 's'}, {109, 49, 1, KEY_CHAR, 'd'}, {162, 49, 1, KEY_CHAR, 'f'},
  {215, 49, 1, KEY_CHAR, 'g'}, {268, 49, 1, KEY_CHAR, 'h'}, {321, 49, 1, KEY_CHAR, 'j'}, {374, 49, 1, KEY_CHAR, 'k'},
  {427, 49, 1, KEY_CHAR, 'l'},
  {2, 66, 2, KEY_SHIFT, 0}, {72, 44, 2, KEY_CHAR, 'z'}, {120, 44, 2, KEY_CHAR, 'x'}, {168, 44, 2, KEY_CHAR, 'c'},
  {216, 44, 2, KEY_CHAR, 'v'}, {264, 44, 2, KEY_CHAR, 'b'}, {312, 44, 2, KEY_CHAR, 'n'}, {360, 44, 2, KEY_CHAR, 'm'},
  {408, 70, 2, KEY_DEL, 0},
  {2, 94, 3, KEY_MODE, 0}, {100, 280, 3, KEY_CHAR, ' '}, {384, 94, 3, KEY_GO, 0},
};
static const kb_key_t k_kb_sym[] = {
  {2, 44, 0, KEY_CHAR, '1'}, {50, 44, 0, KEY_CHAR, '2'}, {98, 44, 0, KEY_CHAR, '3'}, {146, 44, 0, KEY_CHAR, '4'},
  {194, 44, 0, KEY_CHAR, '5'}, {242, 44, 0, KEY_CHAR, '6'}, {290, 44, 0, KEY_CHAR, '7'}, {338, 44, 0, KEY_CHAR, '8'},
  {386, 44, 0, KEY_CHAR, '9'}, {434, 44, 0, KEY_CHAR, '0'},
  {2, 44, 1, KEY_CHAR, '-'}, {50, 44, 1, KEY_CHAR, '/'}, {98, 44, 1, KEY_CHAR, ':'}, {146, 44, 1, KEY_CHAR, ';'},
  {194, 44, 1, KEY_CHAR, '('}, {242, 44, 1, KEY_CHAR, ')'}, {290, 44, 1, KEY_CHAR, '$'}, {338, 44, 1, KEY_CHAR, '&'},
  {386, 44, 1, KEY_CHAR, '@'}, {434, 44, 1, KEY_CHAR, '"'},
  {2, 66, 2, KEY_PAGE, 0}, {72, 63, 2, KEY_CHAR, '.'}, {139, 63, 2, KEY_CHAR, ','}, {206, 63, 2, KEY_CHAR, '?'},
  {273, 63, 2, KEY_CHAR, '!'}, {340, 63, 2, KEY_CHAR, '\''}, {408, 70, 2, KEY_DEL, 0},
  {2, 94, 3, KEY_MODE, 0}, {100, 280, 3, KEY_CHAR, ' '}, {384, 94, 3, KEY_GO, 0},
};
static const kb_key_t k_kb_sym2[] = {
  {2, 44, 0, KEY_CHAR, '['}, {50, 44, 0, KEY_CHAR, ']'}, {98, 44, 0, KEY_CHAR, '{'}, {146, 44, 0, KEY_CHAR, '}'},
  {194, 44, 0, KEY_CHAR, '#'}, {242, 44, 0, KEY_CHAR, '%'}, {290, 44, 0, KEY_CHAR, '^'}, {338, 44, 0, KEY_CHAR, '*'},
  {386, 44, 0, KEY_CHAR, '+'}, {434, 44, 0, KEY_CHAR, '='},
  {4, 64, 1, KEY_CHAR, '_'}, {72, 64, 1, KEY_CHAR, '\\'}, {140, 64, 1, KEY_CHAR, '|'}, {208, 64, 1, KEY_CHAR, '~'},
  {276, 64, 1, KEY_CHAR, '<'}, {344, 64, 1, KEY_CHAR, '>'}, {412, 64, 1, KEY_CHAR, '`'},
  {2, 66, 2, KEY_PAGE, 0}, {72, 63, 2, KEY_CHAR, '.'}, {139, 63, 2, KEY_CHAR, ','}, {206, 63, 2, KEY_CHAR, '?'},
  {273, 63, 2, KEY_CHAR, '!'}, {340, 63, 2, KEY_CHAR, '\''}, {408, 70, 2, KEY_DEL, 0},
  {2, 94, 3, KEY_MODE, 0}, {100, 280, 3, KEY_CHAR, ' '}, {384, 94, 3, KEY_GO, 0},
};
static char s_kb_text[KB_TEXT_MAX + 1];
static uint8_t s_kb_len;
static uint8_t s_kb_layer;
static uint8_t s_kb_letters;            /* the letter layer 123 returns to */
static uint32_t s_kb_shift_at;
static int8_t s_kb_down = -1;
static bool s_kb_repeated;
static uint32_t s_kb_repeat_at;
static int8_t s_pop_index = -1;
static bool s_kb_go_ready;

typedef esp_err_t (*kb_vis_fn)(esp_gsp_handle_t, bool);

static const kb_vis_fn k_pop['~' - '!' + 1] = {
  gsp_system_boot_key_pop_c21_set_visible, gsp_system_boot_key_pop_c22_set_visible,
  gsp_system_boot_key_pop_c23_set_visible, gsp_system_boot_key_pop_c24_set_visible,
  gsp_system_boot_key_pop_c25_set_visible, gsp_system_boot_key_pop_c26_set_visible,
  gsp_system_boot_key_pop_c27_set_visible, gsp_system_boot_key_pop_c28_set_visible,
  gsp_system_boot_key_pop_c29_set_visible, gsp_system_boot_key_pop_c2a_set_visible,
  gsp_system_boot_key_pop_c2b_set_visible, gsp_system_boot_key_pop_c2c_set_visible,
  gsp_system_boot_key_pop_c2d_set_visible, gsp_system_boot_key_pop_c2e_set_visible,
  gsp_system_boot_key_pop_c2f_set_visible, gsp_system_boot_key_pop_c30_set_visible,
  gsp_system_boot_key_pop_c31_set_visible, gsp_system_boot_key_pop_c32_set_visible,
  gsp_system_boot_key_pop_c33_set_visible, gsp_system_boot_key_pop_c34_set_visible,
  gsp_system_boot_key_pop_c35_set_visible, gsp_system_boot_key_pop_c36_set_visible,
  gsp_system_boot_key_pop_c37_set_visible, gsp_system_boot_key_pop_c38_set_visible,
  gsp_system_boot_key_pop_c39_set_visible, gsp_system_boot_key_pop_c3a_set_visible,
  gsp_system_boot_key_pop_c3b_set_visible, gsp_system_boot_key_pop_c3c_set_visible,
  gsp_system_boot_key_pop_c3d_set_visible, gsp_system_boot_key_pop_c3e_set_visible,
  gsp_system_boot_key_pop_c3f_set_visible, gsp_system_boot_key_pop_c40_set_visible,
  gsp_system_boot_key_pop_c41_set_visible, gsp_system_boot_key_pop_c42_set_visible,
  gsp_system_boot_key_pop_c43_set_visible, gsp_system_boot_key_pop_c44_set_visible,
  gsp_system_boot_key_pop_c45_set_visible, gsp_system_boot_key_pop_c46_set_visible,
  gsp_system_boot_key_pop_c47_set_visible, gsp_system_boot_key_pop_c48_set_visible,
  gsp_system_boot_key_pop_c49_set_visible, gsp_system_boot_key_pop_c4a_set_visible,
  gsp_system_boot_key_pop_c4b_set_visible, gsp_system_boot_key_pop_c4c_set_visible,
  gsp_system_boot_key_pop_c4d_set_visible, gsp_system_boot_key_pop_c4e_set_visible,
  gsp_system_boot_key_pop_c4f_set_visible, gsp_system_boot_key_pop_c50_set_visible,
  gsp_system_boot_key_pop_c51_set_visible, gsp_system_boot_key_pop_c52_set_visible,
  gsp_system_boot_key_pop_c53_set_visible, gsp_system_boot_key_pop_c54_set_visible,
  gsp_system_boot_key_pop_c55_set_visible, gsp_system_boot_key_pop_c56_set_visible,
  gsp_system_boot_key_pop_c57_set_visible, gsp_system_boot_key_pop_c58_set_visible,
  gsp_system_boot_key_pop_c59_set_visible, gsp_system_boot_key_pop_c5a_set_visible,
  gsp_system_boot_key_pop_c5b_set_visible, gsp_system_boot_key_pop_c5c_set_visible,
  gsp_system_boot_key_pop_c5d_set_visible, gsp_system_boot_key_pop_c5e_set_visible,
  gsp_system_boot_key_pop_c5f_set_visible, gsp_system_boot_key_pop_c60_set_visible,
  gsp_system_boot_key_pop_c61_set_visible, gsp_system_boot_key_pop_c62_set_visible,
  gsp_system_boot_key_pop_c63_set_visible, gsp_system_boot_key_pop_c64_set_visible,
  gsp_system_boot_key_pop_c65_set_visible, gsp_system_boot_key_pop_c66_set_visible,
  gsp_system_boot_key_pop_c67_set_visible, gsp_system_boot_key_pop_c68_set_visible,
  gsp_system_boot_key_pop_c69_set_visible, gsp_system_boot_key_pop_c6a_set_visible,
  gsp_system_boot_key_pop_c6b_set_visible, gsp_system_boot_key_pop_c6c_set_visible,
  gsp_system_boot_key_pop_c6d_set_visible, gsp_system_boot_key_pop_c6e_set_visible,
  gsp_system_boot_key_pop_c6f_set_visible, gsp_system_boot_key_pop_c70_set_visible,
  gsp_system_boot_key_pop_c71_set_visible, gsp_system_boot_key_pop_c72_set_visible,
  gsp_system_boot_key_pop_c73_set_visible, gsp_system_boot_key_pop_c74_set_visible,
  gsp_system_boot_key_pop_c75_set_visible, gsp_system_boot_key_pop_c76_set_visible,
  gsp_system_boot_key_pop_c77_set_visible, gsp_system_boot_key_pop_c78_set_visible,
  gsp_system_boot_key_pop_c79_set_visible, gsp_system_boot_key_pop_c7a_set_visible,
  gsp_system_boot_key_pop_c7b_set_visible, gsp_system_boot_key_pop_c7c_set_visible,
  gsp_system_boot_key_pop_c7d_set_visible, gsp_system_boot_key_pop_c7e_set_visible,
};

static bool kb_capitals(void) {
  return s_kb_layer == KB_UPPER || s_kb_layer == KB_CAPS;
}

static const kb_key_t *kb_table(int *count) {
  if (s_kb_layer == KB_SYM) {
    *count = (int)(sizeof k_kb_sym / sizeof k_kb_sym[0]);
    return k_kb_sym;
  }
  if (s_kb_layer == KB_SYM2) {
    *count = (int)(sizeof k_kb_sym2 / sizeof k_kb_sym2[0]);
    return k_kb_sym2;
  }
  *count = (int)(sizeof k_kb_alpha / sizeof k_kb_alpha[0]);
  return k_kb_alpha;
}

static char kb_char(const kb_key_t *k) {
  if (k->kind != KEY_CHAR) return 0;
  return kb_capitals() && k->text >= 'a' && k->text <= 'z' ? (char)(k->text - 32) : k->text;
}

/* Match the inset scene keys without scaling text or changing square layouts. */
static int kb_x(int x) { return s.safe_inset ? 24 + (x * 9 + 5) / 10 : x; }
static int kb_w(int w) { return s.safe_inset ? (w * 9 + 5) / 10 : w; }
static int kb_y(int y) { return y - (s.safe_inset ? 24 : 0); }

static void kb_layers(void) {
  if (!s.ui) return;
  const bool sym = s_kb_layer == KB_SYM, sym2 = s_kb_layer == KB_SYM2;
  CALL(gsp_system_boot_kb_alpha_keys_set_visible(s.ui, (!sym && !sym2) && !s.safe_inset), "boot keyboard layer");
  CALL(gsp_system_boot_kb_alpha_keys_safe_set_visible(s.ui, (!sym && !sym2) && s.safe_inset), "boot inset keyboard layer");
  CALL(gsp_system_boot_kb_sym_keys_set_visible(s.ui, (sym) && !s.safe_inset), "boot keyboard layer");
  CALL(gsp_system_boot_kb_sym_keys_safe_set_visible(s.ui, (sym) && s.safe_inset), "boot inset keyboard layer");
  CALL(gsp_system_boot_kb_sym2_keys_set_visible(s.ui, (sym2) && !s.safe_inset), "boot keyboard layer");
  CALL(gsp_system_boot_kb_sym2_keys_safe_set_visible(s.ui, (sym2) && s.safe_inset), "boot inset keyboard layer");
  CALL(gsp_system_boot_kb_lower_set_visible(s.ui, (s_kb_layer == KB_LOWER) && !s.safe_inset), "boot keyboard layer");
  CALL(gsp_system_boot_kb_lower_safe_set_visible(s.ui, (s_kb_layer == KB_LOWER) && s.safe_inset), "boot inset keyboard layer");
  CALL(gsp_system_boot_kb_upper_set_visible(s.ui, (kb_capitals()) && !s.safe_inset), "boot keyboard layer");
  CALL(gsp_system_boot_kb_upper_safe_set_visible(s.ui, (kb_capitals()) && s.safe_inset), "boot inset keyboard layer");
  CALL(gsp_system_boot_kb_sym_set_visible(s.ui, (sym) && !s.safe_inset), "boot keyboard layer");
  CALL(gsp_system_boot_kb_sym_safe_set_visible(s.ui, (sym) && s.safe_inset), "boot inset keyboard layer");
  CALL(gsp_system_boot_kb_sym2_set_visible(s.ui, (sym2) && !s.safe_inset), "boot keyboard layer");
  CALL(gsp_system_boot_kb_sym2_safe_set_visible(s.ui, (sym2) && s.safe_inset), "boot inset keyboard layer");
  CALL(gsp_system_boot_kb_shift_on_set_visible(s.ui, kb_capitals()), "boot keyboard layer");
  CALL(gsp_system_boot_kb_caps_bar_set_visible(s.ui, s_kb_layer == KB_CAPS), "boot keyboard layer");
}

static void kb_safe_geometry(void) {
  CALL(gsp_system_boot_kb_touch_set_y(s.ui, kb_y(208)), "boot inset keyboard touch");
  CALL(gsp_system_boot_kb_delete_icon_set_position(s.ui, kb_x(443) - 15, kb_y(368)), "boot inset delete icon");
  CALL(gsp_system_boot_kb_go_icon_set_position(s.ui, kb_x(431) - 13, kb_y(436)), "boot inset go icon");
  CALL(gsp_system_boot_kb_shift_on_set_position(s.ui, kb_x(2), kb_y(350)), "boot inset shift");
  CALL(gsp_system_boot_kb_shift_on_set_w(s.ui, kb_w(66)), "boot inset shift");
  CALL(gsp_system_boot_kb_go_on_set_position(s.ui, kb_x(384), kb_y(418)), "boot inset go");
  CALL(gsp_system_boot_kb_go_on_set_w(s.ui, kb_w(94)), "boot inset go");
  CALL(gsp_system_boot_kb_caps_bar_set_position(s.ui, kb_x(26), kb_y(400)), "boot inset caps");
  CALL(gsp_system_boot_kb_caps_bar_set_w(s.ui, kb_w(18)), "boot inset caps");
  kb_layers();
}

/* GO takes the accent once the password is long enough to join. */
static void kb_go_ready(bool ready) {
  if (!s.ui || s_kb_go_ready == ready) return;
  s_kb_go_ready = ready;
  CALL(gsp_system_boot_kb_go_on_set_visible(s.ui, ready), "boot keyboard go");
}

static void kb_phone(bool shown) {
  if (!s.ui) return;
  CALL(gsp_system_boot_type_phone_zh_set_visible(s.ui, shown), "boot phone entry");
  CALL(gsp_system_boot_type_phone_en_set_visible(s.ui, shown), "boot phone entry");
  CALL(gsp_system_boot_type_phone_mark_set_visible(s.ui, shown), "boot phone entry");
}

static void kb_pop_hide(void) {
  if (!s.ui) return;
  if (s_pop_index >= 0) {
    (void)k_pop[s_pop_index](s.ui, false);
    s_pop_index = -1;
    CALL(gsp_system_boot_key_pop_set_visible(s.ui, false), "boot key preview");
    kb_phone(true);
  }
}

static void kb_release_visuals(void) {
  if (!s.ui) return;
  CALL(gsp_system_boot_kb_hl_set_visible(s.ui, false), "boot key press");
  kb_pop_hide();
}

static void kb_clear(void) {
  volatile char *bytes = s_kb_text;
  for (size_t i = 0; i < sizeof s_kb_text; i++) bytes[i] = 0;
  s_kb_len = 0;
  s_kb_layer = s_kb_letters = KB_LOWER;
  s_kb_shift_at = 0;
  s_kb_down = -1;
  s_kb_repeated = false;
  kb_release_visuals();
  kb_layers();
  kb_go_ready(false);
}

/* Gaps between keys belong to the nearer key, so no touch lands on nothing. */
static int kb_hit(int32_t x, int32_t y) {
  if (s.safe_inset) {
    if (x < 24 || x >= 456 || y >= 456) return -1;
    x = (x - 24) * 10 / 9;
    y += 24;
  }
  if (y < KB_Y - 4) return -1;
  int row = (int)((y - KB_Y) / KB_ROW);
  if (y < KB_Y) row = 0;
  if (row > 3) row = 3;
  int count;
  const kb_key_t *table = kb_table(&count);
  for (int i = 0; i < count; i++) {
    if (table[i].row != row) continue;
    if (x < table[i].x + table[i].w + 2) return i;
  }
  for (int i = count - 1; i >= 0; i--)
    if (table[i].row == row) return i;
  return -1;
}

static void kb_press_show(int key) {
  int count;
  const kb_key_t *table = kb_table(&count);
  if (!s.ui || key < 0 || key >= count) return;
  const kb_key_t *k = &table[key];
  CALL(gsp_system_boot_kb_hl_set_position(s.ui, kb_x(k->x), kb_y(KB_Y + k->row * KB_ROW)), "boot key press");
  CALL(gsp_system_boot_kb_hl_set_w(s.ui, kb_w(k->w)), "boot key press");
  CALL(gsp_system_boot_kb_hl_set_visible(s.ui, true), "boot key press");
  const char text = kb_char(k);
  if (text < '!' || text > '~') {
    kb_pop_hide();
    return;
  }
  const int index = text - '!';
  if (s_pop_index != index) {
    if (s_pop_index >= 0) (void)k_pop[s_pop_index](s.ui, false);
    (void)k_pop[index](s.ui, true);
    s_pop_index = (int8_t)index;
  }
  int px = kb_x(k->x) + kb_w(k->w) / 2 - KB_POP / 2;
  const int edge = s.safe_inset ? 24 : 4;
  if (px < edge) px = edge;
  if (px > 480 - KB_POP - edge) px = 480 - KB_POP - edge;
  const int py = kb_y(KB_Y + k->row * KB_ROW - KB_POP - 2);
  kb_phone(py >= kb_y(KB_Y));
  CALL(gsp_system_boot_key_pop_set_position(s.ui, px, py), "boot key preview");
  CALL(gsp_system_boot_key_pop_set_visible(s.ui, true), "boot key preview");
}

static void kb_delete(void) {
  if (s_kb_len > 0) s_kb_text[--s_kb_len] = '\0';
}

static void kb_apply(int key) {
  int count;
  const kb_key_t *table = kb_table(&count);
  if (key < 0 || key >= count) return;
  const kb_key_t *k = &table[key];
  switch (k->kind) {
    case KEY_SHIFT:
      if (s_kb_layer == KB_LOWER) {
        s_kb_layer = KB_UPPER;
        s_kb_shift_at = s.now;
      } else if (s_kb_layer == KB_UPPER && (uint32_t)(s.now - s_kb_shift_at) < KB_CAPS_TAP_MS) {
        s_kb_layer = KB_CAPS;
      } else {
        s_kb_layer = KB_LOWER;
      }
      kb_layers();
      return;
    case KEY_MODE:
      if (s_kb_layer == KB_SYM || s_kb_layer == KB_SYM2) {
        s_kb_layer = s_kb_letters;
      } else {
        s_kb_letters = s_kb_layer == KB_CAPS ? KB_CAPS : KB_LOWER;
        s_kb_layer = KB_SYM;
      }
      kb_layers();
      return;
    case KEY_PAGE:
      s_kb_layer = s_kb_layer == KB_SYM ? KB_SYM2 : KB_SYM;
      kb_layers();
      return;
    case KEY_DEL: kb_delete(); return;
    case KEY_GO: runtime_ui_event(MOSAICO_UI_EV_PROV_KEY_OK, 0); return;
    default: break;
  }
  const char text = kb_char(k);
  if (s_kb_len >= KB_TEXT_MAX) return;
  s_kb_text[s_kb_len++] = text;
  s_kb_text[s_kb_len] = '\0';
  if (s_kb_layer == KB_UPPER) {
    s_kb_layer = KB_LOWER;
    kb_layers();
  }
}

/* GSP places the caret only while it is attached, so the field is emptied
 * before the caret leaves it; otherwise the next page starts with the caret
 * where the last password ended. */
static void boot_keyboard_close(void) {
  if (!s.ui || !s.keyboard_on) return;
  CALL(gsp_system_boot_type_mask_set_text(s.ui, ""), "boot keyboard mask");
  (void)esp_gsp_set_cursor(s.ui, ESP_GSP_NO_CURSOR);
  s_mask_shown[0] = '\0';
  s.type_mask = 0;
  s.type_len = 0;
  s.keyboard_on = false;
  kb_clear();
}

void mosaico_ui_boot_keyboard_close(void) {
  boot_keyboard_close();
}

void mosaico_ui_boot_keyboard_open(const char *ssid_filtered) {
  if (!s.ui) return;
  CALL(gsp_system_boot_type_ssid_set_text(s.ui, ssid_filtered ? ssid_filtered : ""),
       "boot keyboard network");
  boot_keyboard_close();
  (void)esp_gsp_set_cursor(s.ui, GSP_SYSTEM_BIND_BOOT_TYPE_MASK);
  CALL(gsp_system_boot_type_mask_set_text(s.ui, ""), "boot keyboard mask");
  s.type_mask = -1;
  s.type_len = 0;
  s.reveal = false;
  s_mask_shown[0] = '\0';
  boot_reveal_labels();
  kb_clear();
  s.keyboard_on = true;
  apply();
}

#ifndef ESP_PLATFORM
void mosaico_ui_gsp_panel_sim_wifi_type(const char *password) {
  if (!s.keyboard_on || !password || strlen(password) > KB_TEXT_MAX) return;
  kb_clear();
  s_kb_len = (uint8_t)strlen(password);
  memcpy(s_kb_text, password, s_kb_len + 1u);
}
void mosaico_ui_gsp_panel_sim_wifi_submit(const char *password) {
  mosaico_ui_gsp_panel_sim_wifi_type(password);
  if (s.keyboard_on) runtime_ui_event(MOSAICO_UI_EV_PROV_KEY_OK, 0);
}
#endif

bool mosaico_ui_boot_keyboard_text(char *out, size_t capacity) {
  if (!s.ui || !s.keyboard_on || !out || capacity == 0) return false;
  if (s_kb_len >= capacity) return false;
  memcpy(out, s_kb_text, (size_t)s_kb_len + 1);
  return true;
}

void mosaico_ui_boot_link_ssid(const char *ssid_filtered) {
  if (!s.ui) return;
  CALL(gsp_system_boot_link_ssid_set_text(s.ui, ssid_filtered ? ssid_filtered : ""),
       "boot joining network");
}

/* Mirror the keyboard into the password dots. */
static void boot_keyboard_mirror(void) {
  if (!s.keyboard_on) return;
  const char *text = s_kb_text;
  const size_t length = s_kb_len;
  if ((int16_t)length != s.type_len) {
    s.type_len = (int16_t)length;
    kb_go_ready(length >= KB_JOIN_MIN);
    apply();
  }
  char shown[BOOT_TYPE_DOTS * 3 + 1];
  if (s.reveal) {
    const size_t n = length < 63 ? length : 63;
    memcpy(shown, text, n);
    shown[n] = '\0';
  } else {
    boot_dots(shown, length);
  }
  if (strcmp(shown, s_mask_shown) == 0) return;
  memcpy(s_mask_shown, shown, strlen(shown) + 1);
  s.type_mask = (int16_t)length;
  CALL(gsp_system_boot_type_mask_set_text(s.ui, shown), "boot keyboard mask");
}

/* Retry hides itself and gives the primary button its full width back. */
void mosaico_ui_boot_retry_hide(void) {
  if (!s.ui) return;
  s.retry_hidden = true;
  apply();
}

void mosaico_ui_boot_breathe_stop(void) {
  if (s.ui && s.breathing) breathe(false);
}

/* The accent-following parts. */
void mosaico_ui_boot_theme(mosaico_rgb_t accent) {
  if (s.ui) apply_accent(accent);
}

void mosaico_ui_boot_setup_language(bool lang_en) {
  if (!s.ui || s.lang_en == lang_en) return;
  s.lang_en = lang_en;
  apply();
  if (s.stage == STAGE_JOIN) breathe(true);
}

void mosaico_ui_boot_show(void) {
  if (!s.ui) return;
  mosaico_ui_gsp_stage_cover(MOSAICO_GSP_COVER_BOOT, true);
  s.shown = true;
  s.hiding = false;
  apply();
  (void)gsp_system_boot_ground_stop_opacity(s.ui);
  CALL(gsp_system_boot_ground_set_opacity(s.ui, MOSAICO_OPA_COVER), "boot ground");
}

void mosaico_ui_boot_hide(uint16_t fade_ms) {
  if (!s.ui) return;
  if (s.hiding) return;
  s.hiding = true;
  s.shown = false;
  apply();
  CALL(gsp_system_boot_ground_animate_opacity_to(s.ui, 0, fade_ms, ESP_GSP_EASE_OUT), "boot ground");
  s.hidden_at = s.now + fade_ms + FADE_END_MARGIN_MS;
}

static void boot_keyboard_repeat(void);

void mosaico_ui_gsp_boot_tick(uint32_t now) {
  s.now = now;
  if (!s.ui || (!s.shown && !s.hiding)) return;
  boot_scroll_coast(now);
  if (s.keyboard_on) {
    boot_keyboard_repeat();
    boot_keyboard_mirror();
  }
  if (s.shown && s.stage == STAGE_LINK) apply();
  if (!s.hiding || (int32_t)(now - s.hidden_at) < 0) return;
  s.hiding = false;
  if (s.breathing) breathe(false);
  apply();
  mosaico_ui_gsp_stage_cover(MOSAICO_GSP_COVER_BOOT, false);
  runtime_ui_event(MOSAICO_UI_EV_BOOT_HIDDEN, 0);
}

void mosaico_ui_gsp_boot_event(const esp_gsp_event_t *event) {
  gsp_system_call_event_t call;
  if (!s.ui || !gsp_system_event_decode_call(event, &call)) return;
  switch (call.action) {
    case GSP_SYSTEM_ACTION_BOOT_PRIMARY: runtime_ui_event(MOSAICO_UI_EV_PROV_PRIMARY, 0); break;
    case GSP_SYSTEM_ACTION_BOOT_RETRY: runtime_ui_event(MOSAICO_UI_EV_PROV_RETRY, 0); break;
    case GSP_SYSTEM_ACTION_BOOT_NET:
      if (event->list != ESP_GSP_LIST_NONE)
        runtime_ui_event(MOSAICO_UI_EV_PROV_NET, (int32_t)event->item);
      break;
    case GSP_SYSTEM_ACTION_BOOT_RESCAN: runtime_ui_event(MOSAICO_UI_EV_PROV_RESCAN, 0); break;
    case GSP_SYSTEM_ACTION_BOOT_JOIN: runtime_ui_event(MOSAICO_UI_EV_PROV_KEY_OK, 0); break;
    case GSP_SYSTEM_ACTION_BOOT_NET_PHONE: runtime_ui_event(MOSAICO_UI_EV_PROV_NET_PHONE, 0); break;
    case GSP_SYSTEM_ACTION_BOOT_KEY_BACK: runtime_ui_event(MOSAICO_UI_EV_PROV_KEY_BACK, 0); break;
    case GSP_SYSTEM_ACTION_BOOT_REVEAL:
      s.reveal = !s.reveal;
      boot_reveal_labels();
      s_mask_shown[0] = '\0';
      boot_keyboard_mirror();
      break;
    case GSP_SYSTEM_ACTION_BOOT_LANG:
      runtime_ui_event(MOSAICO_UI_EV_LANG_SELECT, (int32_t)call.arg ? 1 : 0);
      break;
    default: break;
  }
}

bool mosaico_ui_gsp_boot_build(esp_gsp_handle_t ui, const mosaico_ui_init_t *init) {
  esp_gsp_component_info_t info;
  if (!ui || !init || gsp_system_boot_get_info(ui, &info) != ESP_GSP_OK) return false;
  memset(&s, 0, sizeof s);   /* every named object starts hidden (fragments/boot.json) */
  s.ui = ui;
  s.stage = STAGE_NONE;
  s.net_list = s.net_lists[0] = s.net_lists[1] = ESP_GSP_LIST_NONE;
  s.accent = 0xFFFFFFFFu;
  s.lang_en = init->lang_en;
  apply();
  mosaico_ui_boot_theme(init->accent);
  return true;
}

/* A touch that starts on a key may slide to its neighbours; the key under
 * the finger at release is typed. A touch that starts elsewhere types nothing. */
static void boot_keyboard_pointer(int32_t x, int32_t y, bool pressed) {
  static bool touching, tracking;
  if (pressed) {
    const int key = kb_hit(x, y);
    if (!touching) {
      touching = true;
      tracking = key >= 0;
      if (tracking) runtime_ui_event(MOSAICO_UI_EV_PROV_KEY_TAP, 0);
    }
    if (!tracking || key == s_kb_down) return;
    s_kb_down = (int8_t)key;
    s_kb_repeated = false;
    s_kb_repeat_at = s.now + KB_REPEAT_DELAY_MS;
    if (key < 0) kb_release_visuals();
    else kb_press_show(key);
    return;
  }
  const int key = s_kb_down;
  const bool typed = tracking && !s_kb_repeated;
  touching = tracking = false;
  s_kb_down = -1;
  kb_release_visuals();
  if (typed && key >= 0) kb_apply(key);
  boot_keyboard_mirror();
}

/* Holding Delete keeps deleting. */
static void boot_keyboard_repeat(void) {
  int count;
  const kb_key_t *table = kb_table(&count);
  if (s_kb_down < 0 || s_kb_down >= count || table[s_kb_down].kind != KEY_DEL) return;
  if ((int32_t)(s.now - s_kb_repeat_at) < 0) return;
  kb_delete();
  s_kb_repeated = true;
  s_kb_repeat_at = s.now + KB_REPEAT_MS;
}

void mosaico_ui_gsp_boot_pointer(int32_t x, int32_t y, bool pressed) {
  if (s.keyboard_on) {
    boot_keyboard_pointer(x, y, pressed);
    return;
  }
  boot_scroll_pointer(y, pressed);
  (void)x;
}

#endif
