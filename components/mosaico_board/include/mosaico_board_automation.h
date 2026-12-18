#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional product capabilities. Bind once before mosaico_board_start_ex().
 * Names are stable, product-qualified ASCII keys such as "desk.lamp".
 * Keep the table, strings and context alive for the board's lifetime.
 * A NULL apply callback declares an event. Actions run on the render task
 * and should only enqueue work or perform a quick local update. */
typedef struct {
    const char *key;
    const char *label;
    bool (*apply)(uint16_t value, void *context);
    void *context;
    uint16_t min_value;
    uint16_t max_value;
} mosaico_board_automation_hook_t;

bool mosaico_board_automation_bind(const mosaico_board_automation_hook_t *hooks, size_t count);
/* Task context only. Signals arriving before a poll are coalesced by key. */
bool mosaico_board_automation_signal(const char *key);

#ifdef __cplusplus
}
#endif
