/* Opacity without LVGL: LVGL 9.5's opacity rules, and how the GSP port
 * reproduces them.
 *
 * LVGL: a style `opa` (not `opa_layered`) scales the opacity of everything an
 * object and its children draw. The refresh walk carries it in the layer
 * (lv_refr.c refr_obj), and the draw descriptors fold it into each part
 * (lv_obj_draw.c). The functions below follow those statements exactly; the
 * walk is root first and truncates at every step, which can differ by one from
 * lv_obj_get_style_opa_recursive().
 *
 * The scene animates rectangle, container and layer fill opacity on a
 * 0..100 scale. The other surface elements use the rules below.
 * - a translucent fill uses the rail value closest to LVGL's fill, at most one
 *   level per channel apart (D7);
 * - fading text over a solid background uses a pre-blended label colour, the
 *   one whose glyph blend is closest to LVGL's text at that opacity: at most
 *   1/2/1 levels (R/G/B) apart, as without a fade (D7).
 * The blend models are the ones measured in the GSP 1.4.0 simulator and read
 * from LVGL's C blend path; sim/test_opa.c holds the LVGL side to digests of
 * its outputs recorded when it was proven equal to real LVGL rendering.
 *
 * The LVGL rules are derived from LVGL 9.5 (src/core/lv_refr.c,
 * src/core/lv_obj_draw.c, src/misc/lv_color.c,
 * src/draw/sw/blend/lv_draw_sw_blend_to_rgb565_swapped.c):
 *
 * MIT licence
 * Copyright (c) 2025 LVGL Kft
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_OPA_TRANSP 0u
#define MOSAICO_OPA_COVER  255u
#define MOSAICO_OPA_MIN    2u   /* LV_OPA_MIN: at or below, nothing is drawn */
#define MOSAICO_OPA_MAX    253u /* LV_OPA_MAX: at or above, fully opaque */

/* LV_OPA_MIX2(). */
static inline uint8_t mosaico_opa_mix2(uint8_t a, uint8_t b) {
  return (uint8_t)(((int32_t)a * b) >> 8);
}

/* ---- LVGL's rules --------------------------------------------------------- */

/* The layer opacity inside an object whose main-part style opa is obj_opa;
 * each layer starts at MOSAICO_OPA_COVER (refr_obj). */
static inline uint8_t mosaico_opa_enter(uint8_t layer_opa, uint8_t obj_opa) {
  return obj_opa < MOSAICO_OPA_MAX ? mosaico_opa_mix2(layer_opa, obj_opa) : layer_opa;
}

/* Whether the walk draws an object's children at this layer opacity. */
static inline bool mosaico_opa_draws_children(uint8_t layer_opa) {
  return layer_opa > MOSAICO_OPA_MIN;
}

/* A part's opacity (get_layer_opa): the main part takes the layer's; another
 * part (scrollbar, indicator, knob) also its own style opa. */
static inline uint8_t mosaico_opa_part(uint8_t layer_opa, bool main_part, uint8_t part_style_opa) {
  return main_part ? layer_opa : mosaico_opa_mix2(layer_opa, part_style_opa);
}

/* A rectangle property's final opacity (bg, border, outline, shadow, bg image;
 * lv_obj_init_draw_rect_dsc). */
static inline uint8_t mosaico_opa_rect(uint8_t style_opa, uint8_t part_opa, bool main_part) {
  if (!main_part && part_opa <= MOSAICO_OPA_MIN) return MOSAICO_OPA_TRANSP;
  return part_opa < MOSAICO_OPA_MAX ? mosaico_opa_mix2(style_opa, part_opa) : style_opa;
}

/* The final opacity of text, an image, a line or an arc
 * (lv_obj_init_draw_label/image/line/arc_dsc); MOSAICO_OPA_TRANSP when LVGL
 * draws nothing. */
static inline uint8_t mosaico_opa_draw(uint8_t style_opa, uint8_t part_opa) {
  if (style_opa <= MOSAICO_OPA_MIN) return MOSAICO_OPA_TRANSP;
  const uint8_t opa = part_opa < MOSAICO_OPA_MAX ? mosaico_opa_mix2(style_opa, part_opa) : style_opa;
  return opa <= MOSAICO_OPA_MIN ? MOSAICO_OPA_TRANSP : opa;
}

/* ---- blend models, one RGB565 channel (5 or 6 bits) ---------------------- */

/* LVGL: lv_color_16_16_mix() on one channel; mix is quantised to 33 steps. */
int32_t mosaico_opa_lvgl_mix(int32_t fg, int32_t bg, uint8_t mix);
/* LVGL: a glyph (or A8 mask) pixel of coverage drawn at opa over bg
 * (lv_draw_sw_blend_color_to_rgb565_swapped, C path). */
int32_t mosaico_opa_lvgl_glyph(int32_t text, int32_t bg, uint8_t coverage, uint8_t opa);
/* GSP: fg over bg at alpha on bit-replicated 8-bit channels, re-quantised. */
int32_t mosaico_opa_gsp_mix(int32_t fg, int32_t bg, uint8_t alpha, int bits);

/* ---- the GSP port's choices ---------------------------------------------- */

/* The effective alpha of a GSP runtime opacity value 0..100. */
static inline uint8_t mosaico_opa_gsp_percent_alpha(uint8_t percent) {
  return (uint8_t)((percent * 255u + 50u) / 100u);
}

/* The GSP runtime opacity value (0..100) whose fill is closest to an LVGL
 * fill at opa: at most one level per channel apart; 0 where LVGL's fill
 * leaves the background unchanged (opa up to 3) and 100 from
 * MOSAICO_OPA_MAX. */
uint8_t mosaico_opa_gsp_fill_percent(uint8_t opa);

/* The RGB565 label colour GSP draws for text of colour `text` at opa over a
 * solid background `bg`: per channel, the level whose glyph blend is closest
 * to LVGL's over every 4 bpp coverage level. The caller hides the label when
 * mosaico_opa_draw() gives MOSAICO_OPA_TRANSP. */
uint16_t mosaico_opa_gsp_text_colour(uint16_t text, uint16_t bg, uint8_t opa);

#ifdef __cplusplus
}
#endif
