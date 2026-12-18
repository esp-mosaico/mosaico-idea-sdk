/* Owns: the seam's text filter on GSP.
 * Tested by: ui_seam_boundary and the firmware build. */
/* The seam's text filter on GSP (private/mosaico_ui.h): every code point is
 * kept, since GSP draws its replacement glyph for one a font lacks, and
 * control characters become spaces, as the LVGL filter does. The fonts'
 * coverage does not reach C on GSP. */
#include "mosaico_ui_gsp.h"

#include "mosaico_text.h"

static bool any_codepoint(uint32_t codepoint, const void *context) {
  (void)codepoint;
  (void)context;
  return true;
}

void mosaico_ui_text_filter(mosaico_ui_font_t font, char *dst, size_t capacity,
                            const char *src) {
  (void)font;
  (void)mosaico_text_copy_supported_utf8(dst, capacity, src, any_codepoint, NULL);
}
