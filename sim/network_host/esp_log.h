#pragma once
/* The arguments are evaluated and format-checked, as on the device. */
static inline void host_esp_log(const char *tag, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
static inline void host_esp_log(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}
#define ESP_LOGE(tag, ...) host_esp_log(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) host_esp_log(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) host_esp_log(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) host_esp_log(tag, __VA_ARGS__)
