#pragma once
#include "freertos/FreeRTOS.h"
typedef struct host_semaphore *SemaphoreHandle_t;
typedef struct { int opaque[8]; } StaticSemaphore_t;
SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateBinary(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t wait);
BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore);
