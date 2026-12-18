#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_REMINDER_COUNT 6u
#define MOSAICO_REMINDER_TEXT_BYTES 120u
#define MOSAICO_REMINDER_REPLY_BYTES 2048u

typedef enum {
    MOSAICO_REMINDER_WAITING = 0,
    MOSAICO_REMINDER_SUBMITTED,
    MOSAICO_REMINDER_MISSED,
    MOSAICO_REMINDER_SHOWN_LOCALLY,
} mosaico_reminder_status_t;

typedef struct {
    int32_t delay_seconds;
    char at[17]; /* Local HH:MM or YYYY-MM-DD HH:MM. */
    bool daily;
    bool execute;
    char text[MOSAICO_REMINDER_TEXT_BYTES + 1u];
} mosaico_reminder_spec_t;

typedef struct {
    int64_t due_at;
    uint32_t id;
    uint32_t delay_seconds;
    uint8_t daily;
    uint8_t execute;
    uint8_t status;
    uint8_t reserved;
    char text[MOSAICO_REMINDER_TEXT_BYTES + 1u];
} mosaico_reminder_t;

typedef struct {
    uint32_t next_id;
    mosaico_reminder_t entries[MOSAICO_REMINDER_COUNT];
} mosaico_reminders_t;

/* Monotonic deadlines are runtime-only; persisted wall deadlines restore them. */
typedef struct {
    uint32_t ids[MOSAICO_REMINDER_COUNT];
    uint32_t deadlines[MOSAICO_REMINDER_COUNT];
} mosaico_reminder_clock_t;

typedef enum {
    MOSAICO_NOTICE_WORKING, MOSAICO_NOTICE_SPEAKING,
    MOSAICO_NOTICE_IDLE, MOSAICO_NOTICE_FOLLOWUP,
    MOSAICO_NOTICE_FAILED, MOSAICO_NOTICE_USER,
} mosaico_notice_event_t;
typedef struct {
    uint32_t deadline_ms;
    bool active, working, speaking;
} mosaico_notice_t;
void mosaico_notice_begin(mosaico_notice_t *notice, uint32_t now_ms);
bool mosaico_notice_event(mosaico_notice_t *notice, mosaico_notice_event_t event);
bool mosaico_notice_timeout(mosaico_notice_t *notice, uint32_t now_ms);

bool mosaico_reminders_valid(const mosaico_reminders_t *store);
const char *mosaico_reminders_add(mosaico_reminders_t *store,
        mosaico_reminder_clock_t *clock,
        const mosaico_reminder_spec_t *spec, uint32_t now_ms,
        bool clock_valid, int64_t wall_seconds, uint32_t *id);
bool mosaico_reminders_cancel(mosaico_reminders_t *store, uint32_t id);
/* Returns the oldest due slot, or -1. changed reports newly missed tasks. */
int mosaico_reminders_due(mosaico_reminders_t *store,
        mosaico_reminder_clock_t *clock, uint32_t now_ms,
        bool clock_valid, int64_t wall_seconds, bool *changed);
void mosaico_reminders_submitted(mosaico_reminders_t *store,
        unsigned slot, int64_t wall_seconds);
void mosaico_reminders_shown_locally(mosaico_reminders_t *store,
        unsigned slot, int64_t wall_seconds);
bool mosaico_reminder_prompt(const char *text, bool execute,
                                  char *output, size_t capacity);
void mosaico_reminders_describe(const mosaico_reminders_t *store,
        bool clock_valid, int64_t wall_seconds, char *output, size_t capacity);

#ifdef __cplusplus
}
#endif
