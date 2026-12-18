/**
 * mosaico_content_adapter.h - the content-layer contract (mirrors
 * window.MosaicoContentAdapter): the product's themes, modes and styles, its
 * guide lines and its callbacks (v1.1.0 added the guide fields; an adapter
 * that leaves them empty gets the default lines). The content's own drawing
 * arrives as product scenes with product ABI v3 (M5).
 *
 * Each project implements one <project>_content_adapter.c, fills this
 * structure and hands it to the runtime in its product descriptor
 * (mosaico_product.h). The system layer calls back at the right moments; the
 * content layer must not build its own global gestures, panel, position dots
 * or boot flow.
 */
#ifndef MOSAICO_CONTENT_ADAPTER_H
#define MOSAICO_CONTENT_ADAPTER_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_SPEC_MAX_MODES 6
#define MOSAICO_SPEC_MAX_STYLES 8

/* The contract's colour: 8-bit red, green and blue, stored blue first (the
 * field order the contract has always had), which the runtime reads field by
 * field. */
typedef struct {
  uint8_t blue, green, red;
} mosaico_adapter_color_t;

/* Theme (adapter.themes); acc is the theme accent that tints the system UI. */
typedef struct {
  const char *key, *zh, *en;
  mosaico_adapter_color_t acc;
  const char *tag_zh, *tag_en;   /* Boot screen tagline. */
} mosaico_theme_t;

/* Optional localized display names for a mode's appearance choices. */
typedef struct {
  const char *zh, *en;
} mosaico_style_name_t;

/* Modes own their available styles; the system appearance page selects them. */
typedef struct {
  const char *zh, *en;
  uint8_t styles;
  /* Optional, process-lifetime metadata. Missing entries or locale strings
   * retain the system's numbered Style N fallback. Legacy initializers leave
   * the pointer/count zero; no product operation or gesture changes. */
  const mosaico_style_name_t *style_names;
  uint8_t style_name_count;
} mosaico_mode_t;

/* Motion events (onSense evt.type, the same vocabulary as the web contract).
 * BLOW and PICKUP come from the board or the product's own classifier (on the
 * board's microphone and motion snapshots) through
 * mosaico_board_product_post_sense(); the system layer only dispatches them
 * and gates them behind modal surfaces. */
typedef enum {
  MOSAICO_SENSE_SHAKE = 0,
  MOSAICO_SENSE_TILT,
  MOSAICO_SENSE_KNOCK,
  MOSAICO_SENSE_CLAP,
  MOSAICO_SENSE_BLOW,
  MOSAICO_SENSE_PICKUP,
} mosaico_sense_evt_t;

/* Callback context (a reduced ctx; read the state through mosaico_rt_state()). */
typedef struct {
  uint8_t mode, style;
  bool    lang_en;
  mosaico_adapter_color_t acc;   /* Current content accent. */
} mosaico_ctx_t;

/* Guide content lines (adapter.guide.contentLines, web-runtime v1.3.0). The
 * middle lines belong to the project and explain its own content
 * interactions; the system gesture lines (swipe to switch modes) are always
 * rendered last by the system layer and cannot be removed. */
#define MOSAICO_SPEC_MAX_GUIDE_LINES 3
typedef struct {
  const char *zh, *en;           /* Main line (required). */
  const char *sub_zh, *sub_en;   /* Secondary line (may be NULL). */
} mosaico_guide_line_t;

typedef struct {
  const char *id;                /* Project code name (adapter.id). */
  const char *version;

  /* Theme and mode tables (compile-time constant arrays). */
  const mosaico_theme_t *themes;  uint8_t theme_count;  uint8_t default_theme;
  const mosaico_mode_t  *modes;   uint8_t mode_count;
  const mosaico_adapter_color_t *style_accents; uint8_t style_accent_count;  /* Optional; NULL uses the theme accent. */

  /* Content update: runs on mode, style, theme and language changes and on
   * the periodic tick (contentVals). */
  void (*content_update)(const mosaico_ctx_t *ctx);

  /* Interaction callbacks (all optional; NULL gives the system default). */
  void (*on_center_tap)(const mosaico_ctx_t *ctx);   /* v1.2.1: a tap anywhere on the screen arrives here. */
  void (*on_sense)(mosaico_sense_evt_t evt, const mosaico_ctx_t *ctx);
  /* A double-click shortcut used to live here. A lock-key double click now
   * always goes Home; custom key actions use the action key's (key 1) raw
   * edges, which reach the product adapter with no system meaning. */

  /* v1.1.0: guide customization (adapter.guide); all NULL/0 = default lines. */
  const char *guide_title_zh, *guide_title_en;          /* NULL = the default "Quick start" title. */
  const mosaico_guide_line_t *guide_lines;                /* At most 3 lines; NULL = default. */
  uint8_t guide_line_count;
} mosaico_content_adapter_t;

/**
 * Validate an adapter before the runtime starts.
 *
 * This is intentionally side-effect free and can be called before the display
 * is started.  The returned reason points to static storage and may be NULL
 * when the caller only needs the boolean result.
 */
bool mosaico_content_adapter_validate(const mosaico_content_adapter_t *adapter,
                                    const char **reason);

#ifdef __cplusplus
}
#endif
#endif /* MOSAICO_CONTENT_ADAPTER_H */
