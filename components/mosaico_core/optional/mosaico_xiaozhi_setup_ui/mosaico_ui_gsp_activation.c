/* A product may include the voice card without the binding screen. */
#include "mosaico_ui_gsp_surface.h"
#include "mosaico_system_gsp.h"
#include <string.h>

enum { LANGS = 2, LATER_X0 = 12, LATER_Y0 = 388, LATER_X1 = 467, LATER_Y1 = 447 };
static struct {
  esp_gsp_handle_t ui;
  int8_t page, act_lang;
  char code[16];
} s;

static const visible_fn k_act_copy[][LANGS] = {
  {gsp_system_activation_title_zh_set_visible, gsp_system_activation_title_en_set_visible},
  {gsp_system_activation_scan_zh_1_set_visible, gsp_system_activation_scan_en_1_set_visible},
  {gsp_system_activation_scan_zh_2_set_visible, gsp_system_activation_scan_en_2_set_visible},
  {gsp_system_activation_instruction_zh_1_set_visible,
   gsp_system_activation_instruction_en_1_set_visible},
  {gsp_system_activation_instruction_zh_2_set_visible,
   gsp_system_activation_instruction_en_2_set_visible},
  {gsp_system_activation_code_label_zh_set_visible, gsp_system_activation_code_label_en_set_visible},
  {gsp_system_activation_later_zh_set_visible, gsp_system_activation_later_en_set_visible},
};

static void activation_copy(bool lang_en) {
  const int8_t lang = lang_en ? 1 : 0;
  if (s.act_lang == lang) return;
  for (size_t i = 0; i < sizeof k_act_copy / sizeof k_act_copy[0]; i++) {
    if (s.act_lang >= 0) CALL(k_act_copy[i][s.act_lang](s.ui, false), "activation copy");
    CALL(k_act_copy[i][lang](s.ui, true), "activation copy");
  }
  s.act_lang = lang;
}

bool mosaico_ui_activation_show(const char *code, bool code_dirty, bool lang_en) {
  if (!s.ui) return false;
  mosaico_ui_voice_hide();
  activation_copy(lang_en);
  bool drawn = false;
  if (!code) code = "------";
  if (code_dirty || strcmp(s.code, code) != 0) {
    CALL(gsp_system_activation_code_set_text(s.ui, code), "gsp_system_activation_code_set_text");
    strncpy(s.code, code, sizeof s.code - 1);
    s.code[sizeof s.code - 1] = '\0';
    drawn = true;
  }
  mosaico_ui_activation_page_show(true);
  return drawn;
}

void mosaico_ui_activation_page_show(bool on) {
  if (!s.ui) return;
  mosaico_ui_gsp_stage_cover(MOSAICO_GSP_COVER_ACTIVATION, on);
  show_changed(s.ui, gsp_system_activation_set_visible, &s.page, on,
               "gsp_system_activation_set_visible");
}

/* Defer is the only action on the activation page. */
mosaico_ui_act_hit_t mosaico_ui_activation_hit(int16_t x, int16_t y) {
  if (x >= LATER_X0 && x <= LATER_X1 && y >= LATER_Y0 && y <= LATER_Y1) return MOSAICO_UI_ACT_LATER;
  return MOSAICO_UI_ACT_NONE;
}


bool mosaico_ui_gsp_activation_build(esp_gsp_handle_t ui, bool lang_en) {
  esp_gsp_component_info_t info;
  if (gsp_system_activation_get_info(ui, &info) != ESP_GSP_OK) return false;
  memset(&s, 0, sizeof s);
  s.ui = ui;
  s.act_lang = -1;
  strcpy(s.code, "------");
  activation_copy(lang_en);
  return true;
}

void mosaico_ui_gsp_voice_apply_language(bool lang_en) {
  if (s.ui) activation_copy(lang_en);
}
