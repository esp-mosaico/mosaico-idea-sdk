/* voice_realtime_owner (test_voice_realtime_owner.c): checked native fakes for
 * the realtime owner and its guard. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_SPIRAM 2
#define MALLOC_CAP_8BIT 4
typedef struct { unsigned unused; } portMUX_TYPE;
typedef void *TaskHandle_t;
#define portMUX_INITIALIZER_UNLOCKED {0}
#define portENTER_CRITICAL(lock) test_lock(lock)
#define portEXIT_CRITICAL(lock) test_unlock(lock)
#define ESP_LOGE(tag, ...) ((void)(tag), test_log(__VA_ARGS__))
#define ESP_LOGW(tag, ...) ((void)(tag), test_log(__VA_ARGS__))
#define ESP_LOGI(tag, ...) ((void)(tag), test_log(__VA_ARGS__))
#define ESP_LOGD(tag, ...) ((void)(tag), test_log(__VA_ARGS__))
void *heap_caps_calloc(size_t count, size_t size, unsigned caps);
void heap_caps_free(void *pointer);
void test_lock(void *arg);
void test_unlock(void *arg);
void test_wake(void *arg);
void test_log(const char *format, ...);
int64_t esp_timer_get_time(void);
