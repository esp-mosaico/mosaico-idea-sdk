#pragma once

#include <stdint.h>
#include "sdkconfig.h"

void board_metrics_queue_dropped(void);

/* Events a full UI queue dropped since start-up (board_metrics_gsp.c). */
uint32_t board_metrics_gsp_dropped(void);

#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
/* The development memory report (board_metrics_gsp.c): the start-up records
 * the internal heap after each service. 20 s after boot the report logs those
 * figures, the heaps and every task's stack (size, peak, internal or PSRAM)
 * as "MEM ..." lines; then the heaps every 60 s and the task table every 10
 * minutes. */
void board_metrics_gsp_mem_phase(const char *phase);
void board_metrics_gsp_mem_report_start(void);
/* Record the internal heap after a start-up step, for the report above. */
#define BOARD_MEM_PHASE(name) board_metrics_gsp_mem_phase(name)
#else
#define BOARD_MEM_PHASE(name) ((void)0)
#endif
