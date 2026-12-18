/* Bench-only operations. No pointer from the local capture is returned to
 * the network path. The test image is built from constants in separate RAM. */
#pragma once

static void camera_test_local(void)
{
    uint8_t *local = heap_caps_aligned_alloc(16, JPEG_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!local) {
        ESP_LOGE(TAG, "Local camera test allocation failed");
        return;
    }
    for (unsigned i = 0; i < 3; ++i) {
        int bytes = 0;
        int64_t start = esp_timer_get_time();
        esp_err_t err = capture(local, &bytes);
        bool valid = err == ESP_OK && bytes >= 4 && bytes <= JPEG_CAPACITY &&
                     local[0] == 0xff && local[1] == 0xd8 &&
                     local[bytes - 2] == 0xff && local[bytes - 1] == 0xd9;
        ESP_LOGI(TAG, "Local camera test n=%u result=%s jpeg_valid=%d bytes=%d ms=%u",
                 i + 1, esp_err_to_name(err), valid, bytes,
                 (unsigned)((esp_timer_get_time() - start) / 1000));
        for (int j = 0; j < JPEG_CAPACITY; j++) ((volatile uint8_t *)local)[j] = 0;
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    free(local);
}

static esp_err_t camera_test_bars(uint8_t *jpeg, int *bytes)
{
    enum { WIDTH = 480, HEIGHT = 320, LENGTH = WIDTH * HEIGHT * 2 };
    static const uint8_t bars[3][4] = {
        {81, 90, 81, 240}, {145, 54, 145, 34}, {41, 240, 41, 110}
    };
    uint8_t *pixels = heap_caps_aligned_alloc(16, LENGTH, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels) return ESP_ERR_NO_MEM;
    for (int i = 0; i < WIDTH * HEIGHT; i += 2)
        memcpy(pixels + i * 2, bars[(i % WIDTH) / (WIDTH / 3)], 4);
    jpeg_enc_config_t config = DEFAULT_JPEG_ENC_CONFIG();
    config.width = WIDTH;
    config.height = HEIGHT;
    config.src_type = JPEG_PIXEL_FORMAT_YCbYCr;
    jpeg_enc_handle_t encoder = NULL;
    esp_err_t result = ESP_FAIL;
    if (jpeg_enc_open(&config, &encoder) == JPEG_ERR_OK) {
        if (jpeg_enc_process(encoder, pixels, LENGTH, jpeg, JPEG_CAPACITY, bytes) == JPEG_ERR_OK &&
            *bytes > 0 && *bytes <= JPEG_CAPACITY) result = ESP_OK;
        jpeg_enc_close(encoder);
    }
    free(pixels);
    return result;
}
