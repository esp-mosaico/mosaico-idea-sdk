/* Owns: the Home-page navigation the stage animates: the page and style
 * commits, and the renders its previews ask for. The stage itself (the live
 * content tree, its snapshot and every transition) draws behind the UI seam.
 * Tested by: board_source_contracts, ui_seam_boundary; the parity lock and
 * tools/gsp_runtime_run.py run it. */
#include "mosaico_runtime_internal.h"

/* A page or style change in flight, from its start to its commit. */
static struct {
  uint8_t pending_style_mode;
  uint8_t pending_style;
  bool pending_mode_committed;
  uint8_t pending_mode;
  uint8_t pending_mode_previous;
  uint8_t pending_mode_previous_style;
} s_nav;

uint8_t runtime_nav_mode(void) { return R.st.mode; }

/* The style Home returns to: the product's default for Home, or the style it
 * last selected when the product owns Home's style navigation. */
uint8_t runtime_home_style(void) {
  return product_owns_style_navigation(0) ? R.st.style[0]
                                          : product_default_style(0);
}

bool runtime_nav_at_home(void) {
  return R.st.mode == 0 && R.st.style[0] == runtime_home_style();
}

/* Render `mode` on the live tree without touching R.st: adapters read the
 * ctx, so a preview build never leaks into state, persistence or products.
 * The Home stroke previews Home in the style and accent it returns to. */
void runtime_nav_render(uint8_t mode, bool home_default) {
  if (!R.ad->content_update) return;
  mosaico_ctx_t c = ctx_for_mode(mode);
  if (home_default) {
    const uint8_t home_style = runtime_home_style();
    c.style = home_style;
    c.acc = R.ad->style_accents && home_style < R.ad->style_accent_count
        ? R.ad->style_accents[home_style] : R.ad->themes[R.theme].acc;
  }
  R.ad->content_update(&c);
}

void runtime_nav_hint(uint8_t mode) { chrome_mode_hint(mode, runtime_now()); }

/* The stage commits a style change at the end of its exit phase, or when it
 * is settled early. */
void runtime_nav_style_committed(uint32_t now) {
  uint8_t previous_style = R.st.style[s_nav.pending_style_mode];
  R.st.style[s_nav.pending_style_mode] = s_nav.pending_style;
  mosaico_ctx_t c = ctx_now();
  if (R.ad->content_update) {
    R.ad->content_update(&c);
  }
  product_emit_navigation(MOSAICO_PRODUCT_EVENT_STYLE, R.st.mode,
                          previous_style, now);
  persist_later(now);
  if (!product_nav_toast_hidden()) {
    static char tb[32];
    uint8_t style_count = R.ad->modes[s_nav.pending_style_mode].styles;
    snprintf(tb, sizeof tb, R.lang_en ? "Style %d/%d" : "样式 %d/%d",
             s_nav.pending_style + 1, style_count);
    chrome_toast_show(tb, now);
  }
}

void chrome_style_transition_start(uint8_t next_style, uint32_t now) {
  s_nav.pending_style_mode = R.st.mode;
  s_nav.pending_style = next_style;
  mosaico_ui_stage_style_change(next_style, now);
}

/* The stage commits a page swipe once, as it starts the glide. */
void runtime_nav_mode_committed(uint32_t now) {
  if (s_nav.pending_mode_committed) return;
  s_nav.pending_mode_committed = true;
  R.st.mode = s_nav.pending_mode;
  /* A page commit is silent; the direction cue is sound only. */
  mosaico_ctx_t c = ctx_now();
  if (R.ad->content_update) {
    R.ad->content_update(&c);
  }
  product_emit_navigation(MOSAICO_PRODUCT_EVENT_MODE,
                          s_nav.pending_mode_previous,
                          s_nav.pending_mode_previous_style, now);
  /* The image still contains the outgoing page. Preserve it only for this
   * handoff and force a fresh capture before the next gesture. */
  chrome_dots_show(now);
  persist_later(now);
}

void chrome_mode_transition_start(int dx, uint32_t now) {
  const uint8_t previous_mode = R.st.mode;
  if (product_bounded_navigation() &&
      ((dx > 0 && previous_mode == 0) ||
       (dx < 0 && previous_mode + 1 >= R.ad->mode_count))) return;
  s_nav.pending_mode_previous = previous_mode;
  s_nav.pending_mode_previous_style = R.st.style[previous_mode];
  s_nav.pending_mode_committed = false;
  s_nav.pending_mode =
      (previous_mode +
       (dx < 0 ? 1 : R.ad->mode_count - 1)) % R.ad->mode_count;
  mosaico_ui_stage_mode_commit(dx, s_nav.pending_mode, now);
}
