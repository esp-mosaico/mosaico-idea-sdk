/* voice_storage_owners (test_voice_owners.c): the PCM and downlink owners
 * against a deterministic, bounded RTOS fake. voice_uplink_owner builds on it
 * (fake_uplink.h). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_SPIRAM 2
#define MALLOC_CAP_8BIT 4
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY UINT32_MAX
#define portMUX_INITIALIZER_UNLOCKED 0
typedef unsigned TickType_t;
typedef int portMUX_TYPE;
typedef struct test_queue *QueueHandle_t;
typedef struct test_semaphore *SemaphoreHandle_t;
typedef struct test_task *TaskHandle_t;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
void *heap_caps_calloc(size_t n, size_t size, unsigned caps);
void heap_caps_free(void *p);
QueueHandle_t xQueueCreateWithCaps(unsigned depth, size_t size, unsigned caps);
int xQueueSend(QueueHandle_t queue, const void *item, TickType_t wait);
int xQueueReceive(QueueHandle_t queue, void *item, TickType_t wait);
void vQueueDeleteWithCaps(QueueHandle_t queue);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateBinary(void);
int xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t wait);
int xSemaphoreGive(SemaphoreHandle_t semaphore);
void vSemaphoreDelete(SemaphoreHandle_t semaphore);
int xTaskCreatePinnedToCoreWithCaps(void (*entry)(void *), const char *name,
        unsigned stack, void *arg, unsigned priority, TaskHandle_t *out,
        unsigned core, unsigned caps);
void xTaskNotifyGive(TaskHandle_t task);
unsigned ulTaskNotifyTake(int clear, TickType_t wait);
void vTaskSuspend(void *task);
void vTaskDeleteWithCaps(TaskHandle_t task);
int64_t esp_timer_get_time(void);
const char *esp_err_to_name(esp_err_t error);
