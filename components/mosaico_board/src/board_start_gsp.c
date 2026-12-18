/* Owns: GSP's start-up steps (board_start.h) and remote touches
 * (mosaico_board_inject_pointer()).
 * Tested by: board_source_contracts; the firmware build; the boot on
 * hardware.
 *
 * The display and the runtime on the framework's precompiled system scene
 * (mosaico_gsp_runtime_start: GSP's timer ticks it, GSP's pointer observer
 * feeds it touches, and board_pump_gsp.c's pump runs around its tick) and the
 * memory report. Product callbacks run on the render task; until product ABI
 * v3 (M5), product drawing still uses the compiled placeholder Home pages. */
#include "board_start.h"

#include "board_display_gsp.h"
#include "board_metrics.h"
#include "board_perf_gsp.h"
#include "board_ui.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mosaico_board.h"
#include "mosaico_gsp_ui.h"

static const char *TAG = "mosaico_board";

/* GSP creates and validates the UI on the caller's stack before its render
 * task runs. With the system scene the start-up peaked at 8.3 KB of stack
 * (2026-09-23, the worst of the logged boots); 12 KiB keeps a third spare.
 * The start-up runs on a task of its own instead of growing the product's
 * main task, and returns its internal stack when it ends. */
#define BOARD_GSP_START_STACK_BYTES 12288
#define BOARD_GSP_START_PRIORITY 5

static esp_gsp_handle_t s_ui;

typedef struct {
    const mosaico_product_descriptor_t *product;
    esp_gsp_err_t rt_err;
    const char *reason;
    bool ran;
} board_gsp_prepare_t;

static void board_gsp_prepare_cb(esp_gsp_handle_t ui, void *arg)
{
    board_gsp_prepare_t *prep = arg;
    prep->ran = true;
    prep->rt_err = mosaico_gsp_runtime_start_prepared(ui, prep->product, &prep->reason);
}

/* Queued for the runtime's tick, which replays one sample per 10 ms on the
 * render task, to the runtime and to GSP (mosaico_gsp_runtime_post_pointer()):
 * GSP's own injection skips the pointer observer, so the runtime would not
 * see a remote stroke, and a whole stroke arrives at once. */
esp_err_t mosaico_board_inject_pointer(int16_t x, int16_t y, bool pressed)
{
    if (s_ui == NULL) return ESP_ERR_INVALID_STATE;
    return mosaico_gsp_runtime_post_pointer(x, y, pressed) ? ESP_OK : ESP_ERR_NO_MEM;
}

typedef struct {
    esp_gsp_esp_lcd_config_t lcd;
    const mosaico_product_descriptor_t *product;
    TaskHandle_t caller;
    esp_err_t result;
    const char *reason;
    UBaseType_t stack_free_bytes;
} board_gsp_start_t;

static void board_gsp_start_task(void *arg)
{
    board_gsp_start_t *start = arg;
    const TaskHandle_t caller = start->caller;
    board_gsp_prepare_t prep = {
        .product = start->product,
        .rt_err = ESP_GSP_ERR_INVALID_STATE,
        .reason = NULL,
        .ran = false,
    };
    start->result = mosaico_gsp_ui_start_prepared(&start->lcd, board_gsp_prepare_cb, &prep, &s_ui);
    const int64_t display_ready_us = esp_timer_get_time();
    if (start->result == ESP_OK && (!prep.ran || prep.rt_err != ESP_GSP_OK)) {
        start->reason = prep.reason;
        start->result = ESP_FAIL;
    }
    if (start->result == ESP_OK) {
        /* Runtime composition and on_start belong to the render task. Keep
         * the original board order: restored volume and product policy must
         * be available before audio, IMU and voice services are started. */
        /* Like the previous synchronous initialization, wait for callbacks
         * to return before cleanup can release any service they may use. */
        while (!mosaico_gsp_runtime_ready(&start->reason)) {
            if (start->reason != NULL) {
                start->result = ESP_FAIL;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (start->result == ESP_OK) {
        const int64_t now = esp_timer_get_time();
        ESP_LOGI(TAG, "Product ready boot_ms=%lu display_to_product_ms=%lu",
                 (unsigned long)(now / 1000), (unsigned long)((now - display_ready_us) / 1000));
    }
    start->stack_free_bytes = uxTaskGetStackHighWaterMark(NULL);
    /* The notification lives in the caller's task, so nothing this task owns
     * is touched after the caller resumes. */
    xTaskNotifyGive(caller);
    vTaskDelete(NULL);
}

/* GSP brings its display up with its UI (board_backend_start_ui()). */
bool board_backend_start_display(void)
{
    return true;
}

bool board_backend_start_ui(const mosaico_board_config_t *config, bool has_network)
{
    /* The pump is registered before the runtime's tick can run. */
    if (!board_ui_start()) {
        return false;
    }
    board_gsp_start_t start = {
        .product = config->product,
        .caller = xTaskGetCurrentTaskHandle(),
        .result = ESP_FAIL,
    };
    esp_err_t err = board_display_gsp_config(&start.lcd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Display initialization failed: %s", esp_err_to_name(err));
        return false;
    }
    if (xTaskCreate(board_gsp_start_task, "gsp_ui_start", BOARD_GSP_START_STACK_BYTES,
                    &start, BOARD_GSP_START_PRIORITY, NULL) != pdPASS) {
        ESP_LOGE(TAG, "GSP start-up task allocation failed");
        return false;
    }
    (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (start.result != ESP_OK) {
        ESP_LOGE(TAG, "GSP UI start failed: %s%s%s", esp_err_to_name(start.result),
                 start.reason ? ": " : "", start.reason ? start.reason : "");
        return false;
    }
#if CONFIG_MOSAICO_BOARD_DEV_AUTO_SWIPE_PERF_TEST
    board_perf_gsp_attach(s_ui);
#endif
    mosaico_gsp_runtime_boot(has_network);
    BOARD_MEM_PHASE("gsp");
    ESP_LOGI(TAG, "GSP UI started; start-up stack headroom %u of %u bytes",
             (unsigned)start.stack_free_bytes, (unsigned)BOARD_GSP_START_STACK_BYTES);
    return true;
}

void board_backend_started(void)
{
#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
    board_metrics_gsp_mem_report_start();
#endif
}

/* GSP's display has no teardown: a start-up that fails after bringing the
 * panel up leaves it on. */
void board_backend_stop_display(void)
{
}
