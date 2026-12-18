/* Host shim: the test implements the turn mutex as a non-recursive lock that
 * asserts balanced use, so a nested take (a deadlock on the device) fails. */
#pragma once

#include <stdbool.h>

#include "freertos/FreeRTOS.h"

typedef struct {
    bool held;
} StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;

SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *storage);
BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore);
