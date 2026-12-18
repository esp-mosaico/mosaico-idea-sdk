/* Owns: the board's single-colour product indicator.
 * Tested by: board_source_contracts (its tick); hardware. */
#include "board_internal.h"

#include <stdatomic.h>

#include "bsp/esp-bsp.h"
#include "esp_log.h"

#define INDICATOR_BLINK_HALF_PERIOD_MS 250u

static const char *TAG = "mosaico_indicator";
/* [MOSAICO] The status LED is a bare GPIO (bsp_led_init/bsp_led_set), not a
 * led_indicator handle; availability is tracked with a plain flag. */
static bool s_indicator;
static _Atomic uint8_t s_requested_mode;
static _Atomic bool s_available;
static uint8_t s_applied_mode = UINT8_MAX;
static bool s_output_on;
static uint32_t s_next_toggle_ms;

static bool deadline_reached(uint32_t now_ms, uint32_t deadline_ms)
{
    return (int32_t)(now_ms - deadline_ms) >= 0;
}

static bool apply_output(bool on)
{
    if (!s_indicator) return false;
    if (s_output_on == on) return true;
    esp_err_t err = bsp_led_set(on);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Indicator update failed: %s", esp_err_to_name(err));
        return false;
    }
    s_output_on = on;
    return true;
}

bool board_indicator_init(void)
{
    if (atomic_load_explicit(&s_available, memory_order_acquire)) return true;

    esp_err_t err = bsp_led_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Indicator initialization failed: %s",
                 esp_err_to_name(err));
        return false;
    }

    s_indicator = true;
    s_output_on = true;
    if (!apply_output(false)) {
        s_indicator = false;
        s_output_on = false;
        return false;
    }
    s_applied_mode = UINT8_MAX;
    s_next_toggle_ms = 0;
    atomic_store_explicit(&s_requested_mode,
                          MOSAICO_BOARD_PRODUCT_INDICATOR_OFF,
                          memory_order_relaxed);
    atomic_store_explicit(&s_available, true, memory_order_release);
    ESP_LOGI(TAG, "Single-color product indicator ready");
    return true;
}

void board_indicator_tick(uint32_t now_ms)
{
    if (!atomic_load_explicit(&s_available, memory_order_acquire)) return;

    uint8_t mode = atomic_load_explicit(&s_requested_mode,
                                        memory_order_relaxed);
    if (mode != s_applied_mode) {
        s_next_toggle_ms = now_ms + INDICATOR_BLINK_HALF_PERIOD_MS;
        if (apply_output(mode != MOSAICO_BOARD_PRODUCT_INDICATOR_OFF)) {
            s_applied_mode = mode;
        }
        return;
    }
    if (mode == MOSAICO_BOARD_PRODUCT_INDICATOR_BLINK_FAST &&
        deadline_reached(now_ms, s_next_toggle_ms)) {
        s_next_toggle_ms = now_ms + INDICATOR_BLINK_HALF_PERIOD_MS;
        (void)apply_output(!s_output_on);
    }
}

void board_indicator_deinit(void)
{
    atomic_store_explicit(&s_available, false, memory_order_release);
    atomic_store_explicit(&s_requested_mode,
                          MOSAICO_BOARD_PRODUCT_INDICATOR_OFF,
                          memory_order_relaxed);
    if (!s_indicator) return;

    (void)apply_output(false);
    s_indicator = false;
    s_applied_mode = UINT8_MAX;
    s_output_on = false;
    s_next_toggle_ms = 0;
}

bool mosaico_board_product_indicator_set(
        mosaico_board_product_indicator_mode_t mode)
{
    if ((unsigned)mode >
        (unsigned)MOSAICO_BOARD_PRODUCT_INDICATOR_BLINK_FAST ||
        !atomic_load_explicit(&s_available, memory_order_acquire)) {
        return false;
    }
    atomic_store_explicit(&s_requested_mode, (uint8_t)mode,
                          memory_order_release);
    return true;
}
