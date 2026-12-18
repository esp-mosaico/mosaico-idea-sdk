/* Host shim for the host build of board_voice.c: log lines go to stdout so a
 * failing assertion shows the board's own account of what happened. */
#pragma once

#include <stdio.h>

#include "esp_err.h"

#define MOSAICO_TEST_LOG(level, tag, format, ...) \
    printf(level " (%s) " format "\n", (tag), ##__VA_ARGS__)
#define ESP_LOGE(tag, format, ...) MOSAICO_TEST_LOG("E", tag, format, ##__VA_ARGS__)
#define ESP_LOGW(tag, format, ...) MOSAICO_TEST_LOG("W", tag, format, ##__VA_ARGS__)
#define ESP_LOGI(tag, format, ...) MOSAICO_TEST_LOG("I", tag, format, ##__VA_ARGS__)
#define ESP_LOGD(tag, format, ...) MOSAICO_TEST_LOG("D", tag, format, ##__VA_ARGS__)

/* ESP-IDF declares this in esp_err.h; the shared sim/compat copy does not. */
const char *esp_err_to_name(esp_err_t code);
