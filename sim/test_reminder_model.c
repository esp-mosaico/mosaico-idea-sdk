#include "mosaico_reminders.h"
#include "mosaico_countdown.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int64_t at(int day, int hour, int minute)
{
    return mosaico_calendar_wall_minute(2026, 10, day, hour, minute) * 60;
}

int main(void)
{
    mosaico_reminders_t store = {0};
    mosaico_reminder_clock_t clock = {0};
    mosaico_reminder_spec_t spec = {.delay_seconds = 10, .text = "喝水"};
    uint32_t id;
    bool changed;
    int64_t wall = at(29, 18, 0);
    assert(mosaico_reminders_valid(&store));
    assert(mosaico_reminders_add(&store, &clock, &spec, 0, false, 0, &id));
    /* Relative deadlines survive millis wrap, NTP jumps and temporary clock loss. */
    assert(!mosaico_reminders_add(&store, &clock, &spec, UINT32_MAX - 4999, true, wall, &id));
    assert(mosaico_reminders_due(&store, &clock, 4999, true, wall + 3600, &changed) == -1);
    assert(mosaico_reminders_due(&store, &clock, 5000, false, 0, &changed) == 0);
    mosaico_reminders_submitted(&store, 0, wall + 10);
    assert(mosaico_reminders_due(&store, &clock, 5001, true, wall + 11, &changed) == -1);
    assert(store.entries[0].status == MOSAICO_REMINDER_SUBMITTED);
    assert(mosaico_reminders_cancel(&store, id));
    assert(!mosaico_reminders_cancel(&store, id));

    /* Reboot reconstruction uses the persisted absolute deadline. */
    assert(!mosaico_reminders_add(&store, &clock, &spec, 100, true, wall, &id));
    memset(&clock, 0, sizeof clock);
    assert(mosaico_reminders_due(&store, &clock, 1000, false, 0, &changed) == -1);
    assert(mosaico_reminders_due(&store, &clock, 1000, true, wall + 4, &changed) == -1);
    assert(mosaico_reminders_due(&store, &clock, 6999, true, wall + 9, &changed) == -1);
    assert(mosaico_reminders_due(&store, &clock, 7000, true, wall + 10, &changed) == 0);
    /* Rejected admission does not consume a due task. */
    assert(mosaico_reminders_due(&store, &clock, 7500, true, wall + 10, &changed) == 0);
    assert(mosaico_reminders_cancel(&store, 0));

    spec = (mosaico_reminder_spec_t){.at = "07:00", .daily = true, .text = "起床了"};
    assert(!mosaico_reminders_add(&store, &clock, &spec, 0, true, wall, &id));
    assert(store.entries[0].due_at == at(30, 7, 0));
    assert(mosaico_reminders_due(&store, &clock, 0, true, at(30, 7, 0), &changed) == 0);
    mosaico_reminders_submitted(&store, 0, at(30, 7, 0));
    assert(store.entries[0].due_at == at(31, 7, 0));
    assert(mosaico_reminders_due(&store, &clock, 0, true, at(30, 6, 59), &changed) == -1);
    /* Missed external commands are not replayed hours later. */
    assert(mosaico_reminders_due(&store, &clock, 0, true, at(31, 8, 0), &changed) == -1 && changed);
    assert(store.entries[0].due_at == at(31, 7, 0) + 86400);
    assert(mosaico_reminders_cancel(&store, 0));

    spec = (mosaico_reminder_spec_t){.at = "2026-02-30 07:00", .text = "invalid"};
    assert(mosaico_reminders_add(&store, &clock, &spec, 0, true, wall, &id));
    strcpy(spec.at, "2026-10-30 07:00");
    assert(!mosaico_reminders_add(&store, &clock, &spec, 0, true, wall, &id));
    memset(&clock, 0, sizeof clock);
    assert(mosaico_reminders_due(&store, &clock, 0, true, at(30, 7, 6), &changed) == -1 && changed);
    assert(store.entries[0].status == MOSAICO_REMINDER_MISSED);

    spec = (mosaico_reminder_spec_t){.delay_seconds = 1, .text = "test"};
    for (unsigned i = 0; i < MOSAICO_REMINDER_COUNT; ++i)
        assert(!mosaico_reminders_add(&store, &clock, &spec, 0, true, wall, &id));
    assert(mosaico_reminders_add(&store, &clock, &spec, 0, true, wall, &id));
    assert(mosaico_reminders_valid(&store));
    store.entries[1].id = store.entries[0].id;
    assert(!mosaico_reminders_valid(&store));
    assert(mosaico_reminders_cancel(&store, 0));

    /* Maximum-size UTF-8 reaches the real 255-byte voice API without truncation. */
    for (unsigned i = 0; i < 40; ++i) memcpy(spec.text + i * 3, "灯", 3);
    spec.text[120] = 0;
    char prompt[256], description[2048];
    assert(mosaico_reminder_prompt(spec.text, true, prompt, sizeof prompt));
    assert(!strcmp(prompt, "执行到点任务") && strlen(prompt) <= 24);
    assert(mosaico_reminder_prompt(spec.text, false, prompt, sizeof prompt));
    assert(!strcmp(prompt, "播报到点提醒") && strlen(prompt) <= 24);
    assert(!mosaico_reminder_prompt(spec.text, false, prompt, 10));
    spec.text[119] = 0; /* Truncated UTF-8 must never be persisted/sent. */
    assert(mosaico_reminders_add(&store, &clock, &spec, 0, true, wall, &id));
    mosaico_reminders_describe(&store, true, wall, description, sizeof description);
    assert(strstr(description, "2026-10-29 18:00:00"));
    assert(strstr(description, "没有已保存"));
    mosaico_notice_t notice;
    mosaico_notice_begin(&notice, 100);
    assert(!mosaico_notice_event(&notice, MOSAICO_NOTICE_IDLE));
    assert(!mosaico_notice_event(&notice, MOSAICO_NOTICE_WORKING));
    assert(!mosaico_notice_event(&notice, MOSAICO_NOTICE_SPEAKING));
    assert(mosaico_notice_event(&notice, MOSAICO_NOTICE_IDLE));
    assert(!notice.active && !mosaico_notice_event(&notice, MOSAICO_NOTICE_IDLE));
    mosaico_notice_begin(&notice, 100);
    assert(mosaico_notice_event(&notice, MOSAICO_NOTICE_FAILED));
    mosaico_notice_begin(&notice, 100);
    assert(!mosaico_notice_event(&notice, MOSAICO_NOTICE_SPEAKING));
    assert(!mosaico_notice_event(&notice, MOSAICO_NOTICE_USER));
    assert(!mosaico_notice_event(&notice, MOSAICO_NOTICE_IDLE));
    mosaico_notice_begin(&notice, 100);
    assert(!mosaico_notice_event(&notice, MOSAICO_NOTICE_SPEAKING));
    assert(mosaico_notice_event(&notice, MOSAICO_NOTICE_FOLLOWUP));
    mosaico_notice_begin(&notice, UINT32_MAX - 1000u);
    assert(!mosaico_notice_timeout(&notice, 43998));
    assert(mosaico_notice_timeout(&notice, 43999));
    puts("AI reminders: relative/date/daily, persistence clock, dedup, expiry, capacity, UTF-8 and prompt routing PASS");
    puts("AI notice lifecycle: completion/error auto-close, user takeover, follow-up close and watchdog wrap PASS");
}
