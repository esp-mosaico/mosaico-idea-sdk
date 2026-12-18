#pragma once

/* The board's side of the UI owner: the cross-task event queues and their
 * drain (board_events.c) and the pump around the runtime's tick
 * (board_pump_gsp.c). */

#include <stdbool.h>
#include <stdint.h>

/* Allocate queues before registering any background producer. */
bool board_ui_init(void);
/* Register the pump with the GSP runtime, before its start. */
bool board_ui_start(void);
/* Producers and the display must be stopped before queue deletion. */
void board_ui_deinit(void);

/* Have GSP's render task, the runtime's thread, stop the product
 * (mosaico_rt_stop_product()) and wait for it. False when the render task did
 * not answer in time. */
bool board_ui_stop_product(uint32_t timeout_ms);

/* The pump's shared part, on the runtime's thread: deliver what the producers
 * queued since the last pump, in this order - key edges (none inside the
 * power-up settle window; the generation fallback keeps the latest edge,
 * KEY-UP above all, when the key queue overflowed), the sticky XiaoZhi
 * activation deferral, at most UI_EVENT_BUDGET_PER_PUMP provisioning, sense
 * and product events, then every voice status. */
void board_ui_drain(uint32_t now);
/* Report external power to the runtime: once at the first pump, then on every
 * change. */
void board_ui_report_external_power(void);
/* A XiaoZhi connection attempt is under way: the last voice status posted
 * says so. Any task. */
bool board_ui_ai_connecting(void);
