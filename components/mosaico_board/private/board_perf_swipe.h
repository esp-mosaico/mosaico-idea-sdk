#pragma once

/* The cases of the automatic gesture performance suite
 * (CONFIG_MOSAICO_BOARD_DEV_AUTO_SWIPE_PERF_TEST, development only), which
 * board_perf_gsp.c runs: the three drags, their names, where each starts and
 * how the finger moves, and when Home is ready for one. The run times and
 * logs the frames itself. */

#include <stdbool.h>
#include <stdint.h>

#include "mosaico_runtime.h"
#include "mosaico_spec.h"

#define BOARD_PERF_SWIPE_BOOT_WAIT_MS 12000u /* no case before this uptime */
#define BOARD_PERF_SWIPE_DRAG_MS 3500u       /* the finger moves this long */
#define BOARD_PERF_SWIPE_WAVE_MS 1200u       /* one wave of that movement */

typedef enum {
    BOARD_PERF_SWIPE_HORIZONTAL = 0, /* the Home page flow */
    BOARD_PERF_SWIPE_STYLE_UP,       /* the bottom edge, upwards */
    BOARD_PERF_SWIPE_PANEL_PULL,     /* the top edge, the control centre */
    BOARD_PERF_SWIPE_KIND_COUNT,
} board_perf_swipe_kind_t;

/* GSP's page flow holds a drag at its start once the finger crosses back
 * over it, so the horizontal case swings to one side only ("swing"). */
static inline const char *board_perf_swipe_kind_name(board_perf_swipe_kind_t kind)
{
    switch (kind) {
    case BOARD_PERF_SWIPE_HORIZONTAL: return "horizontal-swing";
    case BOARD_PERF_SWIPE_STYLE_UP: return "bottom-style-up";
    case BOARD_PERF_SWIPE_PANEL_PULL: return "top-panel-pull";
    default: return "unknown";
    }
}

/* Where the finger lands, and where it lifts: every case returns here before
 * the release, so the suite neither commits a selection nor persists state. */
static inline void board_perf_swipe_origin(board_perf_swipe_kind_t kind, int16_t *x, int16_t *y)
{
    *x = MOSAICO_SPEC_SCREEN_D / 2;
    if (kind == BOARD_PERF_SWIPE_STYLE_UP) {
        *y = MOSAICO_SPEC_SCREEN_D - MOSAICO_SPEC_STRIP_W / 2;
    } else if (kind == BOARD_PERF_SWIPE_PANEL_PULL) {
        *y = MOSAICO_SPEC_STRIP_W / 2;
    } else {
        *y = MOSAICO_SPEC_SCREEN_D / 2;
    }
}

/* The finger `elapsed` ms into the drag. Horizontally it moves
 * MOSAICO_SPEC_MODE_ENTER_PX in 300 ms: centre -> the next page's side
 * (-enter) -> centre twice per wave. The edge cases move in their own
 * direction only and are back at the origin at the end of every wave. */
static inline void board_perf_swipe_drag_point(board_perf_swipe_kind_t kind, uint32_t elapsed,
                                               int16_t *x, int16_t *y)
{
    board_perf_swipe_origin(kind, x, y);
    const uint32_t phase = elapsed % BOARD_PERF_SWIPE_WAVE_MS;

    if (kind == BOARD_PERF_SWIPE_HORIZONTAL) {
        const uint32_t swing = phase % 600u;
        const uint32_t ramp = swing < 300u ? swing : 600u - swing;
        *x = (int16_t)(*x - (int32_t)(ramp * MOSAICO_SPEC_MODE_ENTER_PX / 300u));
        return;
    }

    const uint32_t half_wave = BOARD_PERF_SWIPE_WAVE_MS / 2u;
    const uint32_t ramp = phase < half_wave ? phase : BOARD_PERF_SWIPE_WAVE_MS - phase;
    const uint32_t amplitude = kind == BOARD_PERF_SWIPE_STYLE_UP
                                   ? MOSAICO_SPEC_STYLE_ENTER_PX
                                   : MOSAICO_SPEC_MODE_ENTER_PX;
    const int32_t offset = (int32_t)(ramp * amplitude / half_wave);
    *y = (int16_t)(*y + (kind == BOARD_PERF_SWIPE_STYLE_UP ? -offset : offset));
}

/* Home at rest: booted, provisioned, the screen on and the control centre
 * closed. The run adds what else it waits for. */
static inline bool board_perf_swipe_ready(const mosaico_state_t *state)
{
    return state->boot_stage == 0 && state->provisioned && !state->off && !state->panel_open;
}
