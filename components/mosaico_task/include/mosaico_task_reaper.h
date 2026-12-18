/**
 * Deferred deletion for tasks created by the ESP-IDF WithCaps APIs.
 *
 * Capability-allocated tasks must not delete themselves. A worker that has no
 * longer-lived owner can transfer its own handle to the process-lifetime reaper,
 * then suspend until the reaper deletes it with vTaskDeleteWithCaps().
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#define MOSAICO_TASK_NORETURN [[noreturn]]
#else
#define MOSAICO_TASK_NORETURN _Noreturn
#endif

/**
 * Create the static internal queue/TCB and PSRAM-backed process-lifetime stack.
 *
 * The board initializes this eagerly and the process-wide WithCaps delete
 * wrapper initializes it lazily if an IDF worker exits first. Repeated calls
 * are idempotent.
 */
esp_err_t mosaico_task_reaper_init(void);

/**
 * Transfer the current WithCaps-created task to the reaper and suspend it.
 *
 * The worker must finish all resource cleanup before calling this function.
 * No other owner may delete or resume the task after ownership is transferred.
 */
MOSAICO_TASK_NORETURN void mosaico_task_reap_current_with_caps(void);

#ifdef __cplusplus
}
#endif

#undef MOSAICO_TASK_NORETURN
