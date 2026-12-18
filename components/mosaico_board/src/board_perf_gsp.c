/* Owns: the GSP run of the development gesture suite.
 * Tested by: the firmware build with sdkconfig.perf.defaults and its
 * AUTO_SWIPE lines on hardware; no host test. */
/* The automatic gesture performance suite
 * (CONFIG_MOSAICO_BOARD_DEV_AUTO_SWIPE_PERF_TEST, development only). Three
 * drags - the horizontal page swing, the bottom-edge style drag and the
 * top-edge panel pull, each returning to its origin before release so nothing
 * is committed - go into GSP's own input (esp_gsp_inject_touch), so the page
 * flow and the
 * drawer move as they do under a finger. GSP's counters give the result: the
 * frames it rendered during the drag and its render and present time per
 * frame. The finger rests at the origin for SWIPE_HOLD_MS before it lifts: GSP
 * commits a page by the release velocity of its last 100 ms, so a lift
 * straight out of the swing would change the page.
 *
 * The cases, their origins and waves are in board_perf_swipe.h. The
 * horizontal case swings to one side only: GSP's page flow holds a drag at its
 * start once the finger crosses back over it (a drag moves toward one
 * neighbour), so a swing across the origin would have nothing to draw half of
 * the time. The speed is the gesture benchmark's: MOSAICO_SPEC_MODE_ENTER_PX in
 * 300 ms.
 *
 * GSP renders only when the picture changes, so the suite also times the
 * frames themselves on the render task, from one runtime tick to the next: the
 * mean and the longest interval of the ticks that saw a frame, and the time no
 * frame was due.
 *
 * Each case logs one line (comparable with the LVGL suite's, which swung both
 * ways as "horizontal-roundtrip"):
 *   AUTO_SWIPE kind=<case> result=<PASS|FLOOR|FAIL> fps=<f> frames=<n>
 *              render=<avg>us|n/a submit=<avg>us|n/a drop=<events> samples=<n>
 *              max_tick_gap=<ms> interval=<avg>/<max>us still=<ms>
 * PASS meets the M6 target (21.6 fps), FLOOR only the 13.0 floor
 * (docs/PERFORMANCE-BASELINE.md). */
#include "board_perf_gsp.h"

#include "sdkconfig.h"

#if CONFIG_MOSAICO_BOARD_DEV_AUTO_SWIPE_PERF_TEST

#include <stdio.h>

#include "board_metrics.h"
#include "board_perf_swipe.h"
#include "esp_gsp_debug.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mosaico_runtime.h"

static const char *TAG = "mosaico_board";

#define SWIPE_SETTLE_MS 1500u
#define SWIPE_HOLD_MS 250u
#define SWIPE_TARGET_FPS_TENTHS 216u
#define SWIPE_FLOOR_FPS_TENTHS 130u

typedef enum { STAGE_WAIT, STAGE_DRAG, STAGE_HOLD, STAGE_RELEASED, STAGE_DONE } stage_t;

static struct {
    esp_gsp_handle_t ui;
    stage_t stage;
    board_perf_swipe_kind_t kind;
    uint32_t start_ms, release_ms, hold_ms;
    uint32_t frames0;
    uint64_t render0, submit0;
    uint32_t frames, dropped0;
    uint64_t render, submit;
    uint32_t elapsed;
    uint32_t samples, last_tick_ms, max_gap_ms;   /* the injection's own pace */
    /* Frame intervals, from the render task's ticks. */
    int64_t last_tick_us;
    uint32_t last_frames;
    uint32_t intervals;
    int64_t interval_sum_us, interval_max_us, still_us;
} s;

/* One runtime tick of the drag: a frame GSP rendered since the last tick ends
 * one interval (render, present and whatever waited in between); a tick
 * without one is time nothing was due. */
static void time_frames(void)
{
    const int64_t now_us = esp_timer_get_time();
    const uint32_t frames = esp_gsp_frame_count(s.ui);
    const int64_t gap_us = now_us - s.last_tick_us;
    if (frames != s.last_frames) {
        s.intervals += frames - s.last_frames;
        s.interval_sum_us += gap_us;
        if (gap_us > s.interval_max_us) s.interval_max_us = gap_us;
    } else {
        s.still_us += gap_us;
    }
    s.last_tick_us = now_us;
    s.last_frames = frames;
}

static void inject(int16_t x, int16_t y, bool pressed)
{
    (void)esp_gsp_inject_touch(s.ui, x, y, pressed);
    s.samples++;
}

static void log_result(void)
{
    const uint32_t fps_tenths = s.elapsed ? (uint32_t)((uint64_t)s.frames * 10000u / s.elapsed) : 0;
    const uint32_t dropped = board_metrics_gsp_dropped() - s.dropped0;
    const char *result = dropped ? "FAIL"
                         : fps_tenths >= SWIPE_TARGET_FPS_TENTHS ? "PASS"
                         : fps_tenths >= SWIPE_FLOOR_FPS_TENTHS  ? "FLOOR"
                                                                 : "FAIL";
    /* GSP 1.4.0 accumulates its render and submit time only with one TE
     * compose buffer; with two (board_display_gsp.c) both stay 0. */
    char render[16] = "n/a", submit[16] = "n/a";
    if (s.frames && (s.render || s.submit)) {
        snprintf(render, sizeof render, "%luus", (unsigned long)(s.render / s.frames));
        snprintf(submit, sizeof submit, "%luus", (unsigned long)(s.submit / s.frames));
    }
    ESP_LOGI(TAG,
             "AUTO_SWIPE kind=%s result=%s fps=%lu.%lu frames=%lu duration=%lums "
             "render=%s submit=%s drop=%lu samples=%lu max_tick_gap=%lums "
             "interval=%lu/%luus still=%lums",
             board_perf_swipe_kind_name(s.kind), result, (unsigned long)(fps_tenths / 10u),
             (unsigned long)(fps_tenths % 10u), (unsigned long)s.frames,
             (unsigned long)s.elapsed, render, submit, (unsigned long)dropped,
             (unsigned long)s.samples, (unsigned long)s.max_gap_ms,
             (unsigned long)(s.intervals ? s.interval_sum_us / s.intervals : 0),
             (unsigned long)s.interval_max_us, (unsigned long)(s.still_us / 1000));
}

void board_perf_gsp_attach(esp_gsp_handle_t ui) { s.ui = ui; }

void board_perf_gsp_tick(uint32_t now)
{
    int16_t x, y;
    if (s.ui == NULL || s.stage == STAGE_DONE) return;
    switch (s.stage) {
    case STAGE_WAIT:
        if (now < BOARD_PERF_SWIPE_BOOT_WAIT_MS || (int32_t)(now - s.release_ms) < 0 ||
            !board_perf_swipe_ready(mosaico_rt_state())) {
            return;
        }
        board_perf_swipe_origin(s.kind, &x, &y);
        s.frames0 = esp_gsp_frame_count(s.ui);
        esp_gsp_render_phases(s.ui, &s.render0, &s.submit0);
        s.dropped0 = board_metrics_gsp_dropped();
        ESP_LOGI(TAG, "AUTO_SWIPE kind=%s begin duration=%lums",
                 board_perf_swipe_kind_name(s.kind),
                 (unsigned long)BOARD_PERF_SWIPE_DRAG_MS);
        s.samples = 0;
        s.max_gap_ms = 0;
        s.last_tick_us = esp_timer_get_time();
        s.last_frames = s.frames0;
        s.intervals = 0;
        s.interval_sum_us = s.interval_max_us = s.still_us = 0;
        inject(x, y, true);
        s.start_ms = s.last_tick_ms = now;
        s.stage = STAGE_DRAG;
        return;
    case STAGE_DRAG: {
        const uint32_t elapsed = now - s.start_ms;
        if (now - s.last_tick_ms > s.max_gap_ms) s.max_gap_ms = now - s.last_tick_ms;
        s.last_tick_ms = now;
        time_frames();
        if (elapsed < BOARD_PERF_SWIPE_DRAG_MS) {
            board_perf_swipe_drag_point(s.kind, elapsed, &x, &y);
            inject(x, y, true);
            return;
        }
        /* The drag's window ends at its last sample, before the release. */
        uint64_t render, submit;
        s.frames = esp_gsp_frame_count(s.ui) - s.frames0;
        esp_gsp_render_phases(s.ui, &render, &submit);
        s.render = render - s.render0;
        s.submit = submit - s.submit0;
        s.elapsed = elapsed;
        board_perf_swipe_origin(s.kind, &x, &y);
        inject(x, y, true);
        s.hold_ms = now;
        s.stage = STAGE_HOLD;
        return;
    }
    case STAGE_HOLD:
        board_perf_swipe_origin(s.kind, &x, &y);
        inject(x, y, true);
        if (now - s.hold_ms < SWIPE_HOLD_MS) return;
        inject(x, y, false);
        s.release_ms = now;
        s.stage = STAGE_RELEASED;
        return;
    case STAGE_RELEASED:
        if (now - s.release_ms < SWIPE_SETTLE_MS) return;
        log_result();
        if (++s.kind >= BOARD_PERF_SWIPE_KIND_COUNT) {
            ESP_LOGI(TAG, "AUTO_SWIPE suite=complete cases=%u",
                     (unsigned)BOARD_PERF_SWIPE_KIND_COUNT);
            s.stage = STAGE_DONE;
            return;
        }
        s.release_ms = now + SWIPE_SETTLE_MS;   /* a gap before the next case */
        s.stage = STAGE_WAIT;
        return;
    case STAGE_DONE:
        return;
    }
}

#endif
