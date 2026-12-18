/* voice_tts_owner (test_voice_tts_owner.c): checked RTOS and allocator
 * boundaries for the TTS owner. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_SPIRAM 2
#define MALLOC_CAP_8BIT 4
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portMUX_INITIALIZER_UNLOCKED 0
typedef unsigned TickType_t;
typedef unsigned UBaseType_t;
typedef int portMUX_TYPE;
typedef struct test_queue *QueueHandle_t;
typedef struct test_semaphore *SemaphoreHandle_t;
void test_enter_critical(portMUX_TYPE *lock);
void test_exit_critical(portMUX_TYPE *lock);
#define portENTER_CRITICAL(lock) test_enter_critical(lock)
#define portEXIT_CRITICAL(lock) test_exit_critical(lock)
void *heap_caps_calloc(size_t n, size_t size, unsigned caps);
void heap_caps_free(void *p);
QueueHandle_t xQueueCreateWithCaps(unsigned depth, size_t size, unsigned caps);
int xQueueSend(QueueHandle_t queue, const void *item, TickType_t wait);
int xQueueReceive(QueueHandle_t queue, void *item, TickType_t wait);
int xQueueReset(QueueHandle_t queue);
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t queue);
void vQueueDeleteWithCaps(QueueHandle_t queue);
SemaphoreHandle_t xSemaphoreCreateMutexWithCaps(unsigned caps);
int xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t wait);
int xSemaphoreGive(SemaphoreHandle_t semaphore);
void vSemaphoreDeleteWithCaps(SemaphoreHandle_t semaphore);
