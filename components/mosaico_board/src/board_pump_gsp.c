/* Owns: the pump around the GSP runtime's tick on GSP's render task and the
 * hand-over of mosaico_rt_stop_product() to that task (board_ui_stop_product()).
 * Tested by: board_source_contracts; the firmware build. */
#include "board_voice_media.h"
#include "board_camera_mcp.h"
#include "board_ui.h"

#include <stdatomic.h>

#include "board_internal.h"
#include "board_perf_gsp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mosaico_gsp_ui.h"
#include "sdkconfig.h"

/* The runtime's tick runs on GSP's render task, and this pump runs around it
 * (mosaico_gsp_runtime_set_board_pump()), in this order: keys (after the power-up settle window), the queued provisioning,
 * voice and product events, and external power before the runtime's tick; the
 * board's own renderers after it. Touch reaches the runtime through GSP's
 * pointer observer, not from here. GSP's render task keeps its own priority. */
/* A task that must act on the runtime (the factory reset stopping the product)
 * hands the call to the render task: GSP has no UI lock, the render task is
 * the runtime's only owner.
 * One request at a time; the requester waits for the render task's answer. */
static _Atomic bool s_stop_product_requested;
static SemaphoreHandle_t s_stop_product_done;

static void board_ui_gsp_serve_requests(void)
{
    if (atomic_exchange_explicit(&s_stop_product_requested, false, memory_order_acq_rel)) {
        mosaico_rt_stop_product();
        xSemaphoreGive(s_stop_product_done);
    }
}

bool board_ui_stop_product(uint32_t timeout_ms)
{
    if (s_stop_product_done == NULL) {
        s_stop_product_done = xSemaphoreCreateBinary();
        if (s_stop_product_done == NULL) return false;
    }
    atomic_store_explicit(&s_stop_product_requested, true, memory_order_release);
    return xSemaphoreTake(s_stop_product_done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static void gsp_pump_before(uint32_t now)
{
    board_ui_drain(now);
    board_device_mcp_pump();
#if CONFIG_MOSAICO_CAMERA_MCP
    board_camera_pump();
#endif
    board_voice_media_pump();
    board_ui_report_external_power();
    board_ui_gsp_serve_requests();
}

static void gsp_pump_after(uint32_t now)
{
    board_indicator_tick(now);
    board_haptic_tick(now);
#if CONFIG_MOSAICO_BOARD_DEV_AUTO_SWIPE_PERF_TEST
    board_perf_gsp_tick(now);
#endif
}

bool board_ui_start(void)
{
    mosaico_gsp_runtime_set_board_pump(gsp_pump_before, gsp_pump_after);
    return true;
}
