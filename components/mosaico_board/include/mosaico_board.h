/**
 * mosaico_board.h — Mosaico board integration layer for ESP32-S31.
 * ─────────────────────────────────────────────────────────────
 * 职责：把 mosaico_core 系统层接到 Mosaico 开发板（外部只读 esp-mosaico BSP）：
 *   显示/触摸/双键/音频/IMU/NVS/配网 的初始化编排 + 跨任务事件队列 +
 *   UI 泵（GSP 渲染任务上：按键/体感/产品事件注入与 mosaico_rt_tick）+
 *   mosaico_hw_* HOOK。
 * 产品工程零硬件代码：main 里 nvs_flash_init 后调 mosaico_board_start_ex 即可
 * （mosaico_board_product.h）。
 *
 * 线程模型（承接 mosaico_runtime.h 硬性条款）：
 *   全部 mosaico_rt_* 只在运行时线程（GSP 渲染任务）内调用；其他任务经内部
 *   队列注入；时钟统一为 FreeRTOS tick 的毫秒数。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "mosaico_content_adapter.h"
#include "mosaico_board_product.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Products start the board with mosaico_board_start_ex()
 * (mosaico_board_product.h). */

/* Optional fuel-gauge input. Call from any task when a new coarse battery
 * percentage is available; invalid values clear the sample source. */
void mosaico_board_report_battery_percent(int percent);

/* Read the latest externally reported fuel-gauge value. Returns false until a
 * valid 0..100 percentage has been reported. Safe to call from any task. */
bool mosaico_board_get_battery_percent(int *out_percent);

/**
 * 产品层从任意任务注入体感事件（内部入队，UI 泵分发到 adapter->on_sense）。
 * 板载 BMI270 摇一摇已由本组件自动注入，产品只在有自有传感器时才需要调它。
 */
void mosaico_board_post_sense(mosaico_sense_evt_t evt);

/* Inject one pointer sample into the UI as the touch panel would deliver it,
 * for remote tests (the ESP-Iris pointer service, mosaico_iris.c). x and y
 * are screen pixels; a release is pressed=false at the last position. Any
 * task. ESP_ERR_INVALID_STATE before the UI starts. */
esp_err_t mosaico_board_inject_pointer(int16_t x, int16_t y, bool pressed);

/** Non-visual performance snapshot for the latest completed telemetry window. */
typedef struct {
    uint32_t window_ms;
    uint32_t rendered_frames;
    /** Adjacent completed-refresh intervals during swipe/release motion.
     * The TE flush blocks until the panel has the frame, so a refresh
     * completing is the frame reaching the panel. */
    uint32_t active_frame_intervals;
    /** Effective presented swipe FPS, in tenths (e.g. 287 = 28.7 FPS). */
    uint32_t active_fps_tenths;
    uint32_t frame_interval_avg_us;
    uint32_t frame_interval_max_us;
    uint32_t render_avg_us;
    uint32_t render_max_us;
    uint32_t refresh_cycles;
    uint32_t refresh_avg_us;
    uint32_t refresh_max_us;
    uint32_t flush_count;
    uint32_t flush_avg_us;
    uint32_t flush_max_us;
    uint32_t flush_wait_count;
    uint32_t flush_wait_avg_us;
    uint32_t flush_wait_max_us;
    uint32_t pump_calls;
    uint32_t pump_avg_us;
    uint32_t pump_max_us;
    uint32_t queue_high_watermark;
    uint32_t queue_dropped;
    uint32_t ui_stack_min_free_bytes;
    uint32_t voice_stack_min_free_bytes;
    uint32_t audio_stack_min_free_bytes;
    uint32_t internal_free_bytes;
    uint32_t internal_min_free_bytes;
    uint32_t internal_largest_free_block;
    uint32_t psram_free_bytes;
} mosaico_board_metrics_t;

enum {
    MOSAICO_PERF_QUEUE_DROPPED       = 1u << 0,
    MOSAICO_PERF_PUMP_OVER_BUDGET    = 1u << 1,
    MOSAICO_PERF_RENDER_OVER_BUDGET  = 1u << 2,
    MOSAICO_PERF_UI_STACK_LOW        = 1u << 3,
    MOSAICO_PERF_INTERNAL_HEAP_LOW   = 1u << 4,
    MOSAICO_PERF_INTERNAL_FREE_LOW   = 1u << 5,
    MOSAICO_PERF_RENDER_MAX_EXCEEDED = 1u << 6,
    MOSAICO_PERF_REFRESH_OVER_BUDGET = 1u << 7,
    MOSAICO_PERF_VOICE_STACK_LOW      = 1u << 8,
    MOSAICO_PERF_AUDIO_STACK_LOW      = 1u << 9,
    MOSAICO_PERF_ACTIVE_FPS_LOW       = 1u << 10,
    /* Bit 11 is reserved. Do not reuse telemetry bits without a versioned
     * metrics migration. */
};

/* Baseline gates for the complete UI + single-mic MR AFE + XiaoZhi workload. Large
 * workspaces and task stacks are explicitly PSRAM-backed; the internal floors
 * protect DMA/control allocations and a useful contiguous emergency reserve.
 * A zero stack/heap measurement is treated as a failed or missing service. */
#define MOSAICO_PERF_PUMP_MAX_US              5000u

/* [MOSAICO-TE] The render/refresh gates are expressed in a frame budget unit:
 * the 480x480x16bpp QSPI transfer (~23 ms at 40 MHz over four lanes) plus the
 * panel's vertical delay (~13 ms). That 36 ms unit predates measuring the
 * panel: its TE cadence is 16.9 ms (59 Hz, 512 edges, 2026-09-12; see
 * docs/PERFORMANCE-BASELINE.md), so one budget unit is ~2.1 panel periods.
 * A render or refresh timing brackets the blocking flush, so those two are
 * cadence measurements, not CPU measurements. The
 * gates allow two budget units on average and three as the outlier ceiling. */
#define MOSAICO_PERF_TE_TRANSFER_US          23000u
#define MOSAICO_PERF_TE_VERTICAL_DELAY_US    13000u
#define MOSAICO_PERF_PANEL_TE_PERIOD_US      16900u
#define MOSAICO_PERF_FRAME_BUDGET_US \
    (MOSAICO_PERF_TE_TRANSFER_US + MOSAICO_PERF_TE_VERTICAL_DELAY_US)
/* Deprecated: this was never the panel's TE period. Use
 * MOSAICO_PERF_FRAME_BUDGET_US or MOSAICO_PERF_PANEL_TE_PERIOD_US. */
#define MOSAICO_PERF_TE_PERIOD_US            MOSAICO_PERF_FRAME_BUDGET_US
#define MOSAICO_PERF_RENDER_AVG_MAX_US   (2u * MOSAICO_PERF_FRAME_BUDGET_US)
#define MOSAICO_PERF_RENDER_MAX_US       (3u * MOSAICO_PERF_FRAME_BUDGET_US)
#define MOSAICO_PERF_REFRESH_AVG_MAX_US  (2u * MOSAICO_PERF_FRAME_BUDGET_US)
#define MOSAICO_PERF_REFRESH_MAX_US      (3u * MOSAICO_PERF_FRAME_BUDGET_US)

/* Presented-frame floor for swipe motion, in tenths of a frame per second.
 * The floor is the legacy single-buffered TE_SYNC drag rate (13.3 FPS, two
 * transfers per frame) less a small margin; the default overlapped transport
 * measures 21.6 FPS, so the gate fires only on a regression below legacy. */
#define MOSAICO_PERF_ACTIVE_FPS_MIN_TENTHS     130u
#define MOSAICO_PERF_ACTIVE_FPS_MIN_INTERVALS    3u
#define MOSAICO_PERF_UI_STACK_MIN_BYTES       2048u
#define MOSAICO_PERF_VOICE_STACK_MIN_BYTES    1536u
#define MOSAICO_PERF_AUDIO_STACK_MIN_BYTES    1024u
#define MOSAICO_PERF_INTERNAL_FREE_MIN_BYTES  (32u * 1024u)
#define MOSAICO_PERF_INTERNAL_BLOCK_MIN_BYTES (24u * 1024u)

/** Thread-safe snapshot. The GSP backend reports timing through its diagnostic
 * gesture suite, so this API currently returns false. */
bool mosaico_board_get_metrics(mosaico_board_metrics_t *out);

/** Return a bitmask of MOSAICO_PERF_* violations for a snapshot. */
uint32_t mosaico_board_metrics_violations(const mosaico_board_metrics_t *metrics);

/** Reset the current and completed telemetry windows. */
void mosaico_board_reset_metrics(void);

#ifdef __cplusplus
}
#endif
