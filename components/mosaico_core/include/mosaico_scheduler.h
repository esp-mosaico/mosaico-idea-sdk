#pragma once
#include "mosaico_countdown.h"
#include "mosaico_reminders.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Enabled by the framework runtime without a product registration hook.
 * Mutations below run in serialized product callbacks; snapshots are safe
 * from other tasks and return false briefly while the owner publishes. */
typedef struct {
    mosaico_reminders_t reminders;
    mosaico_countdown_t timer;
    uint32_t deadline_ids[MOSAICO_REMINDER_COUNT], deadlines[MOSAICO_REMINDER_COUNT];
    uint32_t now_ms, created_id, created_ms, submitted_id, submitted_ms;
    uint32_t mcp_completed;
    uint32_t notification_count, last_notice_ms;
    bool ready, notice_active, mcp_applied;
} mosaico_scheduler_snapshot_t;

bool mosaico_rt_scheduler_snapshot(mosaico_scheduler_snapshot_t *snapshot);
/* Optional product callback fired on the serialized runtime thread whenever a
 * timer (id == 0) or reminder (id > 0) is confirmed delivered (announced or
 * toasted locally). Pass NULL to clear. */
typedef void (*mosaico_scheduler_delivery_fn)(uint32_t id, const char *text,
                                              void *user_context);
void mosaico_rt_scheduler_set_delivery_cb(mosaico_scheduler_delivery_fn cb,
                                          void *user_context);
const char *mosaico_rt_reminder_add(const mosaico_reminder_spec_t *spec, uint32_t *id);
bool mosaico_rt_reminder_cancel(uint32_t id);
/* Import once when system storage is absent; never overwrite existing tasks. */
bool mosaico_rt_reminder_import(const mosaico_reminders_t *legacy);
bool mosaico_rt_reminder_announce(const char *text, bool execute);
bool mosaico_rt_timer_start(uint32_t duration_ms, const char *text);
void mosaico_rt_timer_pause(void);
void mosaico_rt_timer_resume(void);
void mosaico_rt_timer_stop(void);

/* Copied, bounded mailbox for MCP and other worker tasks. One outstanding
 * request owns its token until poll consumes it or abandon releases it.
 * A schedule batch commits all entries or none. IDs are returned in order. */
typedef enum {
    MOSAICO_SCHEDULE_ADD, MOSAICO_SCHEDULE_LIST, MOSAICO_SCHEDULE_CANCEL,
    MOSAICO_SCHEDULE_DUE, MOSAICO_SCHEDULE_TIMER_START,
    MOSAICO_SCHEDULE_TIMER_PAUSE, MOSAICO_SCHEDULE_TIMER_RESUME,
    MOSAICO_SCHEDULE_TIMER_STOP,
} mosaico_schedule_operation_t;
typedef struct {
    mosaico_schedule_operation_t operation;
    uint32_t id, duration_ms, count;
    mosaico_reminder_spec_t entries[MOSAICO_REMINDER_COUNT];
} mosaico_schedule_request_t;
typedef struct {
    bool applied;
    uint32_t count, ids[MOSAICO_REMINDER_COUNT];
    char text[MOSAICO_REMINDER_REPLY_BYTES];
} mosaico_schedule_result_t;

uint32_t mosaico_rt_schedule_submit(const mosaico_schedule_request_t *request);
bool mosaico_rt_schedule_poll(uint32_t token, mosaico_schedule_result_t *result);
/* False means application already started: outcome must be queried. */
bool mosaico_rt_schedule_abandon(uint32_t token);

#ifdef __cplusplus
}
#endif
