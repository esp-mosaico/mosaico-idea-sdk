/* Owns: the power policy's cached state: BQ27220 fuel-gauge telemetry
 * (migrated from Vibe Mode), active USB link detection, external percentage
 * overrides and charge status.
 * Tested by: charge_trend_filter (board_charge_tracker.h); hardware. */
#include "board_internal.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "board_charge_tracker.h"
#include "bsp/esp_mosaico.h"
#include "driver/i2c_master.h"
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* TinyUSB device state hooks (present when ESP-Iris USB CDC is linked). */
extern bool tud_mounted(void) __attribute__((weak));
extern bool tud_suspended(void) __attribute__((weak));

static const char *TAG = "board_power";

#define BQ27220_FLAG_DSG      (1u << 0)
#define BQ27220_FLAG_BATTPRES (1u << 3)
#define BQ27220_FLAG_FC       (1u << 9)
#define BATTERY_SAMPLE_INTERVAL_US (2LL * 1000LL * 1000LL)

typedef struct {
    uint16_t state_of_charge;
    uint16_t status_flags;
    int16_t voltage_mv;
    int16_t current_ma;
} battery_gauge_sample_t;

static i2c_master_dev_handle_t s_gauge_dev;
static _Atomic int s_external_battery_percent = -1;
static _Atomic int s_gauge_battery_percent = -1;
static _Atomic bool s_gauge_valid;
static _Atomic bool s_gauge_charging;
static _Atomic bool s_usb_active;
static board_charge_tracker_t s_charge_tracker;
static int64_t s_next_tracker_sample_us;
static bool s_last_keep_awake;
static bool s_telemetry_started;

static uint16_t le16_word(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static bool usb_link_is_active(void)
{
    if (tud_mounted != NULL && tud_suspended != NULL) {
        if (tud_mounted() && !tud_suspended()) return true;
    }
    return usb_serial_jtag_is_connected();
}

/* Borrow the BSP I2C bus and attach a checked read-only handle for BQ27220. */
static esp_err_t battery_gauge_init(void)
{
    if (s_gauge_dev != NULL) return ESP_OK;
    esp_err_t err = bsp_battery_init();
    if (err != ESP_OK) {
        /* If profile verification failed on a transient, still try attaching a
         * read-only handle on the shared I2C bus so telemetry can recover. */
        err = bsp_i2c_init();
        if (err != ESP_OK) return err;
    }
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus == NULL) return ESP_ERR_INVALID_STATE;
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BSP_BATTERY_I2C_ADDR,
        .scl_speed_hz = BSP_BATTERY_I2C_SPEED_HZ,
    };
    i2c_master_dev_handle_t device = NULL;
    err = i2c_master_bus_add_device(bus, &config, &device);
    if (err == ESP_OK) s_gauge_dev = device;
    return err;
}

static esp_err_t battery_gauge_read(battery_gauge_sample_t *out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (s_gauge_dev == NULL) return ESP_ERR_INVALID_STATE;

    /* Standard 2-byte BQ27220 registers: Voltage (0x08), BatteryStatus (0x0a),
     * Current (0x0c), StateOfCharge (0x2c). Any failed word invalidates the
     * whole observation rather than publishing a synthetic 0% reading. */
    static const uint8_t commands[4] = { 0x08u, 0x0au, 0x0cu, 0x2cu };
    uint16_t values[4] = {0};
    for (unsigned i = 0; i < 4u; ++i) {
        uint8_t bytes[2] = {0};
        esp_err_t err = i2c_master_transmit_receive(
            s_gauge_dev, &commands[i], 1, bytes, sizeof(bytes), 100);
        if (err != ESP_OK) return err;
        values[i] = le16_word(bytes);
    }
    const battery_gauge_sample_t sample = {
        .voltage_mv = (int16_t)values[0],
        .status_flags = values[1],
        .current_ma = (int16_t)values[2],
        .state_of_charge = values[3],
    };
    *out = sample;
    if ((sample.status_flags & BQ27220_FLAG_BATTPRES) == 0u) {
        return ESP_ERR_NOT_FOUND;
    }
    if (sample.voltage_mv <= 0 || sample.state_of_charge > 100u) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

static void power_telemetry_task(void *arg)
{
    (void)arg;
    bool gauge_ready = (battery_gauge_init() == ESP_OK);
    int64_t next_battery_us = 0;
    bool prev_usb = false;
    unsigned last_logged_state = ~0u;
    esp_err_t last_logged_error = ESP_OK;

    for (;;) {
        const int64_t now = esp_timer_get_time();
        const bool usb_active = usb_link_is_active();
        if (usb_active != prev_usb) {
            prev_usb = usb_active;
            next_battery_us = 0;
        }
        atomic_store_explicit(&s_usb_active, usb_active, memory_order_release);

        if (!gauge_ready && now >= next_battery_us) {
            gauge_ready = (battery_gauge_init() == ESP_OK);
            if (!gauge_ready) {
                next_battery_us = now + 5LL * 1000LL * 1000LL;
            }
        }
        if (gauge_ready && now >= next_battery_us) {
            battery_gauge_sample_t sample = {0};
            const esp_err_t err = battery_gauge_read(&sample);
            const bool valid =
                (err == ESP_OK) &&
                sample.voltage_mv > 0 &&
                sample.state_of_charge <= 100u &&
                ((sample.status_flags & BQ27220_FLAG_BATTPRES) != 0u);
            const int soc = valid ? (int)sample.state_of_charge : -1;
            const bool charging =
                valid &&
                ((sample.status_flags & BQ27220_FLAG_DSG) == 0u) &&
                (sample.current_ma > 0 ||
                 (usb_active && ((sample.status_flags & BQ27220_FLAG_FC) != 0u)));

            atomic_store_explicit(&s_gauge_battery_percent, soc,
                                  memory_order_release);
            atomic_store_explicit(&s_gauge_charging, charging,
                                  memory_order_release);
            atomic_store_explicit(&s_gauge_valid, valid,
                                  memory_order_release);

            const unsigned state =
                (unsigned)(valid ? sample.state_of_charge : 0u) |
                ((unsigned)valid << 8) |
                ((unsigned)charging << 9) |
                ((unsigned)usb_active << 10);
            if (state != last_logged_state || err != last_logged_error) {
                ESP_LOGI(TAG,
                         "power usb=%u known=%u soc=%u charge=%u mv=%d ma=%d flags=%04x err=%x",
                         (unsigned)usb_active, (unsigned)valid,
                         (unsigned)(valid ? sample.state_of_charge : 0u),
                         (unsigned)charging, sample.voltage_mv,
                         sample.current_ma, sample.status_flags,
                         (unsigned)err);
                last_logged_state = state;
                last_logged_error = err;
            }
            next_battery_us = now + BATTERY_SAMPLE_INTERVAL_US;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

void board_power_init(void)
{
    if (s_telemetry_started) return;
    TaskHandle_t task = NULL;
    if (xTaskCreatePinnedToCoreWithCaps(
            power_telemetry_task, "mosaico_power", 4096, NULL, 2, &task, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
        s_telemetry_started = true;
    } else if (xTaskCreate(
            power_telemetry_task, "mosaico_power", 3072, NULL, 2, &task) == pdPASS) {
        s_telemetry_started = true;
    } else {
        ESP_LOGW(TAG, "battery telemetry task unavailable; external percentage reports enabled");
    }
}

void board_power_report_battery_percent(int percent)
{
    atomic_store_explicit(&s_external_battery_percent,
                          percent >= 0 && percent <= 100 ? percent : -1,
                          memory_order_release);
}

bool board_power_get_battery_percent(int *out_percent)
{
    if (out_percent == NULL) return false;
    int percent = atomic_load_explicit(&s_gauge_battery_percent,
                                       memory_order_acquire);
    if (percent < 0 || percent > 100) {
        percent = atomic_load_explicit(&s_external_battery_percent,
                                       memory_order_acquire);
    }
    if (percent < 0 || percent > 100) return false;
    *out_percent = percent;
    return true;
}

bool board_power_get_snapshot(board_power_snapshot_t *out)
{
    if (out == NULL) return false;
    memset(out, 0, sizeof(*out));
    int percent = -1;
    if (!board_power_get_battery_percent(&percent)) return false;
    out->available = true;
    out->state_of_charge = (uint8_t)percent;
    if (atomic_load_explicit(&s_gauge_valid, memory_order_acquire)) {
        out->charging = atomic_load_explicit(&s_gauge_charging,
                                             memory_order_acquire);
    } else {
        out->charging = s_charge_tracker.charging;
    }
    return true;
}

bool board_power_keep_awake(void)
{
    const int64_t now = esp_timer_get_time();
    if (s_next_tracker_sample_us == 0 || now >= s_next_tracker_sample_us) {
        int percent = -1;
        (void)board_power_get_battery_percent(&percent);
        (void)board_charge_tracker_update(&s_charge_tracker, percent);
        s_next_tracker_sample_us = now + 8LL * 1000LL * 1000LL;
    }

    const bool usb_active =
        atomic_load_explicit(&s_usb_active, memory_order_acquire) ||
        usb_link_is_active();
    const bool charging =
        atomic_load_explicit(&s_gauge_valid, memory_order_acquire)
            ? atomic_load_explicit(&s_gauge_charging, memory_order_acquire)
            : s_charge_tracker.charging;
    const bool keep_awake = usb_active || charging;
    if (keep_awake != s_last_keep_awake) {
        ESP_LOGI(TAG, "automatic screen-off %s (usb_active=%d charging=%d)",
                 keep_awake ? "inhibited" : "enabled",
                 usb_active, charging);
        s_last_keep_awake = keep_awake;
    }
    return keep_awake;
}
