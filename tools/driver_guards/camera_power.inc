// SPDX-License-Identifier: Apache-2.0
/* CameraBoard SC101IOT uses active-high PWDN and active-low RESET. */
static esp_err_t sc101iot_board_output(int pin, int level)
{
    const gpio_config_t config = {.pin_bit_mask = UINT64_C(1) << pin, .mode = GPIO_MODE_OUTPUT};
    esp_err_t ret = gpio_config(&config);
    return ret == ESP_OK ? gpio_set_level(pin, level) : ret;
}

static esp_err_t sc101iot_power_on(esp_cam_sensor_device_t *dev)
{
    esp_err_t ret = ESP_OK;
    if (dev->xclk_pin >= 0) {
        SC101IOT_ENABLE_OUT_XCLK(dev->xclk_pin, dev->xclk_freq_hz);
    }
    if (dev->pwdn_pin >= 0) {
        ret = sc101iot_board_output(dev->pwdn_pin, 1);
        if (ret != ESP_OK) { goto fail; }
        delay_ms(10);
        ret = gpio_set_level(dev->pwdn_pin, 0);
        if (ret != ESP_OK) { goto fail; }
        delay_ms(10);
    }
    if (dev->reset_pin >= 0) {
        ret = sc101iot_board_output(dev->reset_pin, 0);
        if (ret != ESP_OK) { goto fail; }
        delay_ms(10);
        ret = gpio_set_level(dev->reset_pin, 1);
        if (ret != ESP_OK) { goto fail; }
        delay_ms(10);
    }
    esp_rom_delay_us(CONFIG_CAMERA_SC101IOT_POWER_ON_DELAY_US);
    return ESP_OK;
fail:
    if (dev->reset_pin >= 0) { (void)gpio_set_level(dev->reset_pin, 0); }
    if (dev->pwdn_pin >= 0) { (void)gpio_set_level(dev->pwdn_pin, 1); }
    return ret;
}

static esp_err_t sc101iot_power_off(esp_cam_sensor_device_t *dev)
{
    esp_err_t ret = ESP_OK;
    if (dev->reset_pin >= 0) {
        ret = gpio_set_level(dev->reset_pin, 0);
    }
    if (dev->pwdn_pin >= 0) {
        const esp_err_t err = gpio_set_level(dev->pwdn_pin, 1);
        if (ret == ESP_OK) { ret = err; }
    }
    if (dev->xclk_pin >= 0) {
        SC101IOT_DISABLE_OUT_XCLK(dev->xclk_pin);
    }
    return ret;
}
