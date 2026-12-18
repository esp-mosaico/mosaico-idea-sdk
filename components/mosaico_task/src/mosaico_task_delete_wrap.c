#include "mosaico_task_reaper.h"

#include <stddef.h>

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

void __real_vTaskDeleteWithCaps(TaskHandle_t task);

void __wrap_vTaskDeleteWithCaps(TaskHandle_t task)
{
    TaskHandle_t current = xTaskGetCurrentTaskHandle();
    if (task == NULL || task == current) {
        /* The linker wrapper is process-wide, so initialize lazily as well as
         * from board startup. This protects an IDF component that terminates a
         * WithCaps worker before the board's eager initialization point. */
        (void)mosaico_task_reaper_init();
        mosaico_task_reap_current_with_caps();
    }

    __real_vTaskDeleteWithCaps(task);
}
