/* Owns: the panel, touch and TE description for GSP, and the screen-off.
 * Tested by: board_source_contracts; the firmware build; the board-frame
 * against simulator-frame check (tools/gsp_device_test) on hardware. */
/* The display and touch for the ESP-GSP UI backend, described as the
 * esp-mosaico-utils Recovery describes them (firmware/vibe-mode/main/
 * board_display.c): ESP-GSP's ESP-LCD glue and esp_display_present own the
 * panel transfers, frame buffers and tearing avoidance; the board supplies the
 * hardware facts. */
#include "board_display_gsp.h"

#include "bsp/esp-bsp.h"
#include "bsp/touch.h"
#include "esp_check.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "mosaico_board";

static esp_lcd_panel_handle_t s_panel;

static esp_err_t (*read_touch_report)(esp_lcd_touch_handle_t);
static unsigned missed_reports;

/* CST9220 clears its cached coordinates on a failed report. Give transient
 * I2C errors two fresh polls, then let GSP confirm release from the empty
 * reports. Preserve sleep errors and never spin or delay on the render task. */
static esp_err_t read_touch_recover(esp_lcd_touch_handle_t touch)
{
    esp_err_t err = read_touch_report(touch);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        missed_reports = 0;
        return err;
    }
    if (missed_reports < 3) ++missed_reports;
    return missed_reports == 3 ? ESP_OK : err;
}

/* Display Off (0x28) stops the AMOLED's
 * emission, the dominant power term, and leaves the panel and GSP's present
 * path running, so the events that light the screen again keep flowing. */
void board_display_set_blank(bool blank)
{
    static bool blanked;
    if (s_panel == NULL || blanked == blank) return;
    esp_err_t err = esp_lcd_panel_disp_on_off(s_panel, !blank);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "CO5300 display %s failed: %s", blank ? "off" : "on", esp_err_to_name(err));
        return;
    }
    blanked = blank;
    ESP_LOGI(TAG, "CO5300 emission %s", blank ? "off (screen asleep)" : "on");
}

esp_err_t board_display_gsp_config(esp_gsp_esp_lcd_config_t *out)
{
    ESP_RETURN_ON_FALSE(out != NULL, ESP_ERR_INVALID_ARG, TAG, "display output missing");
    /* The BSP powers the shared 3V3 rail, brings up the QSPI bus and runs the
     * CO5300 init table; the panel has no backlight pin. */
    const bsp_display_config_t panel_cfg = BSP_DISPLAY_DEFAULT_CONFIG();
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(bsp_display_new(&panel_cfg, &panel), TAG, "CO5300 panel");
    esp_lcd_panel_io_handle_t io = bsp_display_get_panel_io();
    ESP_RETURN_ON_FALSE(panel != NULL && io != NULL, ESP_ERR_INVALID_STATE, TAG,
                        "CO5300 panel IO missing");
    s_panel = panel;

    *out = ESP_GSP_ESP_LCD_CONFIG_INIT();
    out->display = (esp_display_present_target_config_t) {
        .hw = {
            .panel = panel,
            .io = io,
            .panel_type = ESP_DISPLAY_PRESENT_PANEL_IO,
            .input_pixel_format = ESP_DISPLAY_PRESENT_PIXEL_FORMAT_RGB565,
            .rotation = ESP_DISPLAY_PRESENT_ROTATE_0,
            /* The QSPI panel takes RGB565 high byte first: GSP swaps
             * each pixel's bytes as it presents. */
            .swap_bytes = true,
#if CONFIG_BSP_CO5300_ENABLE_TE
            .te_enabled = true,
            .te_sync = {
                .gpio_num = BSP_LCD_TE,
                .bus_freq_hz = BSP_LCD_PIXEL_CLOCK_HZ,
                .data_lines = BSP_LCD_DATA_WIDTH,
            },
#endif
        },
        .fb = {
            .mode = ESP_DISPLAY_PRESENT_MODE_AUTO,
        },
        /* Two TE compose buffers: GSP composes the next frame while the
         * current one is on the QSPI bus. With one, every frame waits for its
         * own 23.5 ms transfer before the next can start and usually misses
         * the next TE window: a page drag ran 21.5 fps (46 ms per frame), with
         * two 30.6 fps (32 ms, two refresh periods) - docs/DEVELOPMENT.md,
         * "Frame rate on the board". The second buffer is 460 KB of PSRAM.
         * GSP draws into a partition buffer that stays internal: in PSRAM
         * the same drag ran 23.0 fps (42.5 ms per frame). The product
         * default is 16 rows (15 KB), instead of the presenter's default 34
         * (32 KB); both dimensions remain Kconfig-tunable for A/B tests. */
        .drawbuf = {
            .lines = CONFIG_MOSAICO_BOARD_GSP_DRAWBUF_LINES,
            .te_compose_buffers = CONFIG_MOSAICO_BOARD_GSP_TE_COMPOSE_BUFFERS,
        },
    };
    /* The CO5300 misdecodes a RAMWR window that starts or spans an odd number
     * of pixels, so GSP widens its raster areas to even start and size
     * (a 2x2 grid). */
    out->render_alignment = (esp_display_present_render_alignment_t) {
        .x_pixels = 2, .y_pixels = 2, .width_pixels = 2, .height_pixels = 2,
    };

    esp_lcd_touch_handle_t touch = NULL;
    const esp_err_t touch_err = bsp_touch_new(BSP_DISPLAY_ROTATE_0, &touch);
    if (touch_err != ESP_OK) {
        ESP_LOGW(TAG, "Touchscreen unavailable (%s); the GSP UI runs without touch",
                 esp_err_to_name(touch_err));
        touch = NULL;
    }
    if (touch && touch->read_data && touch->read_data != read_touch_recover) {
        read_touch_report = touch->read_data;
        missed_reports = 0;
        touch->read_data = read_touch_recover;
    }
    out->touch = touch;
#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
    /* GSP's own rendered-fps line every 5 s (sdkconfig.perf.defaults). */
    out->perf_log = true;
#endif
    ESP_LOGI(TAG, "GSP present target %dx%d RGB565, bytes swapped, TE %s (%d lines, %d compose buffers), touch %s",
             BSP_LCD_H_RES, BSP_LCD_V_RES,
#if CONFIG_BSP_CO5300_ENABLE_TE
             "on",
#else
             "off",
#endif
             CONFIG_MOSAICO_BOARD_GSP_DRAWBUF_LINES,
             CONFIG_MOSAICO_BOARD_GSP_TE_COMPOSE_BUFFERS,
             touch ? "on" : "off");
    return ESP_OK;
}
