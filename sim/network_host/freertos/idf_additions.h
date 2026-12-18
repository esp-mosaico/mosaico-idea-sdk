#pragma once
#include "freertos/task.h"
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack,
                                           void *arg, UBaseType_t priority, TaskHandle_t *out,
                                           BaseType_t core, uint32_t caps);
void vTaskDeleteWithCaps(TaskHandle_t task);
