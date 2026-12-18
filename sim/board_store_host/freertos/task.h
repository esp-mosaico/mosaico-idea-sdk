#pragma once
#include "freertos/FreeRTOS.h"
typedef pthread_t *TaskHandle_t;
BaseType_t xTaskCreatePinnedToCore(void (*)(void *), const char *, uint32_t, void *, UBaseType_t, TaskHandle_t *, BaseType_t);
void vTaskDelete(TaskHandle_t);
