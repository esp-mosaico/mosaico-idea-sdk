/* Owns: the Home page flow on GSP.
 * Tested by: ui_gsp_panel_quick (the stage under the control centre),
 * ui_seam_boundary; tools/gsp_runtime_run.py. */
/* GSP implementation of the UI stage (S1 in private/mosaico_ui.h): the Home
 * pages in the scene's horizontal page_flow (fragments/home.json).
 *
 * GSP owns the swipe between pages: the drag, the velocity-adaptive settle and
 * the commit rule, with its own snapshots. The runtime's gesture machine does
 * not drive it (it hands page swipes to GSP and applies the outcome), so every
 * seam call that would move the page from C (follow, rebound, settle, the
 * prewarmed snapshot and its refreshes) does nothing here. What C does:
 * - it learns where a swipe settled: after each pointer release it reads the
 *   page flow's page until the settle window ends, and a page the state does
 *   not show yet is reported as MOSAICO_UI_EV_NAV_MODE_COMMITTED with the
 *   swipe's direction (dx < 0: the next page);
 * - while a full-screen layer covers the flow (the control centre's detail
 *   pages, mosaico_ui_gsp_stage_cover()), a stroke on the layer is not a
 *   swipe: GSP 1.4.0 still routes a horizontal one to the page flow under the
 *   layer (block_scene_swipe blocks scene swipes only), so the stage puts the
 *   flow back on its page at once, out of sight, and reports nothing;
 * - it moves the flow when the state navigates (Home by gesture or key, a
 *   program's navigate): at the tick, with no finger down, a page that is not
 *   the state's is set with esp_gsp_page_flow_set_page(), GSP's own animated
 *   page change. gspc 0.5.0 generates no typed navigation helper for a page
 *   flow; the call takes the generated scene-qualified key.
 * - a commit the state asks of the stage has already happened on screen, so
 *   it is committed at once; styles share a mode page and are applied by product callbacks after
 *   the state commits. */
#include "mosaico_ui_gsp.h"

#include "mosaico_runtime.h"   /* mosaico_rt_go_home() */
#include "mosaico_system_gsp.h"

static struct {
  esp_gsp_handle_t ui;
  uint8_t pages;
  /* The page the flow shows or settles on, as C last saw or set it. */
  uint8_t page;
  bool pointer_down;
  /* A layer covers the flow; the current or last stroke began or ended under
   * it. */
  uint8_t covers;
  bool stroke_covered;
  /* Read the page until this deadline (0: not watching). */
  uint32_t watch_until;
  /* A page change C started: reads show the page it left until it lands. */
  uint32_t landing_until;
} s;

bool mosaico_ui_gsp_stage_build(esp_gsp_handle_t ui, uint8_t mode_count) {
  esp_gsp_component_info_t info;
  if (!ui || gsp_system_home_get_info(ui, &info) != ESP_GSP_OK) return false;
  s.ui = ui;
  s.pages = mode_count;
  s.page = 0;
  s.pointer_down = s.stroke_covered = false;
  s.covers = 0;
  s.watch_until = s.landing_until = 0;
  return mode_count == MOSAICO_UI_GSP_HOME_PAGES;
}

void mosaico_ui_gsp_stage_pointer(bool pressed, uint32_t now) {
  if (pressed && !s.pointer_down) s.stroke_covered = s.covers != 0;
  s.pointer_down = pressed;
  /* The flow may settle on another page after any release. */
  if (!pressed) {
    s.stroke_covered = s.stroke_covered || s.covers != 0;
    s.watch_until = now + MOSAICO_UI_GSP_SETTLE_WATCH_MS;
  }
}

void mosaico_ui_gsp_stage_cover(mosaico_ui_gsp_cover_t owner, bool covered) {
  const uint8_t previous = s.covers;
  if (covered) s.covers |= (uint8_t)owner;
  else s.covers &= (uint8_t)~owner;
  /* Stop native page-flow drags before they can paint a snapshot above the
   * overlay. The release watch below also retires any already-started drag. */
  if (s.ui && ((previous == 0) != (s.covers == 0))) {
    mosaico_ui_gsp_trace("home page flow input %s: covers 0x%02x",
                         s.covers == 0 ? "enabled" : "blocked", (unsigned)s.covers);
    mosaico_ui_gsp_report(esp_gsp_component_set_enabled(
        s.ui, GSP_SYSTEM_OBJ_KEY_HOME, s.covers == 0), "home overlay input ownership");
  }
  /* A surface shown during a contact owns it even if it hides before release. */
  if (covered && s.pointer_down) s.stroke_covered = true;
}

/* The direction a swipe from `from` to `to` took, as the runtime's dx sign:
 * -1 to the next page, +1 to the previous one, 0 for no single step. */
static int32_t step_direction(uint8_t from, uint8_t to) {
  if (!s.pages) return 0;
  if (to == (uint8_t)((from + 1u) % s.pages)) return -1;
  if (to == (uint8_t)((from + s.pages - 1u) % s.pages)) return 1;
  return 0;
}

void mosaico_ui_stage_tick(uint32_t now) {
  if (!s.ui || !s.pages) return;
  if (s.landing_until && (int32_t)(now - s.landing_until) >= 0) s.landing_until = 0;
  if (s.watch_until) {
    uint16_t page = s.page;
    if (!s.landing_until &&
        esp_gsp_page_flow_get_page(s.ui, GSP_SYSTEM_OBJ_KEY_HOME, &page) == ESP_GSP_OK &&
        page < s.pages && page != s.page) {
      if (s.stroke_covered) {
        /* A stroke on the covering layer moved the flow under it. */
        mosaico_ui_gsp_trace("home page flow moved to page %u under a layer: back to page %u",
                             (unsigned)page, (unsigned)s.page);
        mosaico_ui_gsp_report(
            esp_gsp_page_flow_set_page(s.ui, GSP_SYSTEM_OBJ_KEY_HOME, s.page, false),
            "home page flow: back under the layer");
      } else {
        const uint8_t shown = runtime_nav_mode();
        s.page = (uint8_t)page;
        if (s.page != shown) {
          const int32_t direction = step_direction(shown, s.page);
          mosaico_ui_gsp_trace("home page flow settled on page %u: NAV_MODE_COMMITTED %d",
                               (unsigned)s.page, (int)direction);
          runtime_ui_event(MOSAICO_UI_EV_NAV_MODE_COMMITTED, direction);
        }
      }
    }
    if ((int32_t)(now - s.watch_until) >= 0) s.watch_until = 0;
  }
  /* The state navigated (Home by gesture or key, a program): GSP's page
   * change, at once. A swipe GSP is still settling leaves the state's page
   * where the flow was, so this never overrides it. */
  const uint8_t mode = runtime_nav_mode();
  if (!s.pointer_down && mode < s.pages) {
    if (mode != s.page) {
      s.page = mode;
      s.watch_until = 0;
      s.landing_until = now + MOSAICO_UI_GSP_SETTLE_WATCH_MS;
      mosaico_ui_gsp_trace("home page flow: set page %u (animated)", (unsigned)mode);
      mosaico_ui_gsp_report(esp_gsp_page_flow_set_page(s.ui, GSP_SYSTEM_OBJ_KEY_HOME, mode, true),
                            "home page flow: set page");
    } else if (!s.watch_until && !s.landing_until) {
      uint16_t actual = mode;
      if (esp_gsp_page_flow_get_page(s.ui, GSP_SYSTEM_OBJ_KEY_HOME, &actual) == ESP_GSP_OK &&
          actual != mode) {
        (void)esp_gsp_page_flow_set_page(s.ui, GSP_SYSTEM_OBJ_KEY_HOME, mode, false);
      }
    }
  }
}

/* A page swipe GSP settled: the page is on screen, so the state commits now. */
void mosaico_ui_stage_mode_commit(int dx, uint8_t mode, uint32_t now) {
  (void)dx;
  s.page = mode;
  runtime_nav_mode_committed(now);
}

/* Styles share a mode page; product callbacks update their scene bindings. */
void mosaico_ui_stage_style_change(uint8_t style, uint32_t now) {
  (void)style;
  runtime_nav_style_committed(now);
}

/* The Home gesture commits: the state goes Home and the tick moves the flow
 * to page 0 with GSP's own slide (O10: the Home gesture is a native slide). */
void mosaico_ui_stage_home_commit(uint32_t now) {
  (void)now;
  s.watch_until = 0;
  mosaico_rt_go_home();
}

/* A swipe GSP is still settling counts as a transition. */
bool mosaico_ui_stage_busy(void) { return s.watch_until != 0; }

/* Ordinary clicks also arm watch_until, so that scheduler fence cannot gate
 * native controls. Only programmatic page travel or a covering layer does. */
bool mosaico_ui_stage_product_input_ready(void) {
  return s.ui != NULL && s.covers == 0 && s.landing_until == 0u;
}
