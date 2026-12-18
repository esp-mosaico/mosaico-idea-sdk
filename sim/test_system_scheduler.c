#include "mosaico_scheduler_internal.h"
#include "mosaico_runtime_hw.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t disk[MOSAICO_SCHEDULE_STORAGE_MAX_BYTES];
static size_t disk_size;
static bool save_ok = true, clock_ok = true, voice_ok = true, setup;
static int64_t wall;
static unsigned prompts, interrupts, toasts, haptics, saves;
static mosaico_state_t state;
static char toast[128];

int mosaico_hw_schedule_restore(void *data, size_t capacity, size_t *size)
{
    assert(capacity >= disk_size);
    *size = disk_size;
    memcpy(data, disk, disk_size);
    return disk_size ? 1 : 0;
}
bool mosaico_hw_schedule_save(const void *data, size_t size)
{
    if (!save_ok) return false;
    assert(size <= sizeof disk);
    memcpy(disk, data, size); disk_size = size; saves++;
    return true;
}
bool mosaico_hw_schedule_clock(int64_t *value) { *value = wall; return clock_ok; }
mosaico_schedule_voice_result_t mosaico_hw_voice_prompt(const char *text)
{
    assert(!strcmp(text, "播报到点提醒") || !strcmp(text, "执行到点任务"));
    if (!voice_ok) return MOSAICO_SCHEDULE_VOICE_UNAVAILABLE;
    prompts++;
    return MOSAICO_SCHEDULE_VOICE_ACCEPTED;
}
const mosaico_state_t *mosaico_rt_state(void) { return &state; }
bool mosaico_rt_setup_active(void) { return setup; }
void mosaico_rt_set_off(bool off) { state.off = off; }
bool mosaico_rt_product_voice_interrupt(void) { interrupts++; return true; }
void mosaico_rt_toast(const char *text) { toasts++; snprintf(toast, sizeof toast, "%s", text); }
void mosaico_rt_haptic(mosaico_haptic_t pattern) { assert(pattern == MOSAICO_HAPTIC_ALERT); haptics++; }
void mosaico_hw_chrome_status(mosaico_chrome_status_t *status)
{ memset(status, 0, sizeof *status); status->wifi_online = voice_ok; }

static mosaico_scheduler_snapshot_t snapshot(void)
{
    mosaico_scheduler_snapshot_t result;
    assert(mosaico_rt_scheduler_snapshot(&result));
    return result;
}
static void fresh(void)
{
    disk_size = prompts = interrupts = toasts = haptics = saves = 0;
    save_ok = clock_ok = voice_ok = true;
    setup = false;
    memset(&state, 0, sizeof state);
    wall = mosaico_calendar_wall_minute(2026, 10, 30, 9, 0) * 60;
    mosaico_private_scheduler_init(0);
    assert(snapshot().ready);
}
static mosaico_schedule_result_t command(mosaico_schedule_request_t *request, uint32_t now)
{
    uint32_t token = mosaico_rt_schedule_submit(request);
    assert(token);
    mosaico_private_scheduler_tick(now);
    mosaico_schedule_result_t result;
    assert(mosaico_rt_schedule_poll(token, &result));
    return result;
}
static void test_two_consumers_and_lifecycle(void)
{
    fresh();
    /* Consumer A uses the owner API, consumer B the worker mailbox. Neither
     * has product registrations, a product model or Pillowstar source. */
    mosaico_reminder_spec_t a = {.delay_seconds = 5, .text = "喝水"};
    uint32_t id;
    assert(!mosaico_rt_reminder_add(&a, &id) && id);
    mosaico_schedule_request_t b = {.operation = MOSAICO_SCHEDULE_ADD, .count = 2};
    b.entries[0] = (mosaico_reminder_spec_t){.delay_seconds = 15, .text = "伸懒腰"};
    b.entries[1] = (mosaico_reminder_spec_t){.delay_seconds = 25, .text = "休息眼睛"};
    mosaico_schedule_result_t result = command(&b, 0);
    assert(result.applied && result.count == 2 && result.ids[0] != result.ids[1]);
    mosaico_private_scheduler_tick(5000);
    assert(prompts == 1 && snapshot().notice_active && snapshot().submitted_id == id);
    mosaico_schedule_request_t get_due = {.operation = MOSAICO_SCHEDULE_DUE};
    result = command(&get_due, 5001);
    assert(result.applied && strstr(result.text, "喝水"));
    mosaico_private_scheduler_voice(MOSAICO_RT_VOICE_PROCESSING);
    mosaico_private_scheduler_voice(MOSAICO_RT_VOICE_SPEAKING);
    mosaico_private_scheduler_voice(MOSAICO_RT_VOICE_READY);
    assert(interrupts == 0); /* Defer until the incoming event has applied. */
    mosaico_private_scheduler_tick(5002);
    assert(interrupts == 1 && !snapshot().notice_active);
    mosaico_private_scheduler_tick(15000);
    assert(prompts == 2 && snapshot().notice_active);
    result = command(&get_due, 15001);
    assert(result.applied && strstr(result.text, "伸懒腰") && !strstr(result.text, "喝水"));
    mosaico_private_scheduler_voice(MOSAICO_RT_VOICE_WAKE);
    mosaico_private_scheduler_tick(15002);
    assert(interrupts == 1 && !snapshot().notice_active); /* User takeover. */
    mosaico_private_scheduler_tick(25000);
    assert(prompts == 3 && snapshot().notice_active);
    mosaico_private_scheduler_tick(70000);
    assert(interrupts == 2 && !snapshot().notice_active);
    result = command(&get_due, 70001);
    assert(!result.applied); /* No replay of stale due content. */
    mosaico_private_scheduler_tick(71000);
    assert(prompts == 3 && snapshot().notification_count == 3);
}
static void test_atomic_batch_and_late_cancellation(void)
{
    fresh();
    mosaico_schedule_request_t batch = {.operation = MOSAICO_SCHEDULE_ADD, .count = 2};
    batch.entries[0] = (mosaico_reminder_spec_t){.delay_seconds = 10, .text = "valid"};
    batch.entries[1] = (mosaico_reminder_spec_t){.at = "2026-02-30 07:00", .text = "invalid"};
    assert(!command(&batch, 0).applied);
    assert(snapshot().reminders.next_id == 0);
    batch.count = 1;
    save_ok = false;
    assert(!command(&batch, 0).applied && snapshot().reminders.next_id == 0);
    save_ok = true;
    uint32_t token = mosaico_rt_schedule_submit(&batch);
    assert(token && !mosaico_rt_schedule_submit(&batch));
    assert(mosaico_rt_schedule_abandon(token));
    mosaico_private_scheduler_tick(1000);
    assert(snapshot().reminders.next_id == 0);
    token = mosaico_rt_schedule_submit(&batch);
    mosaico_private_scheduler_tick(2000); /* Apply window expired. */
    mosaico_schedule_result_t result;
    assert(mosaico_rt_schedule_poll(token, &result) && !result.applied);
    assert(snapshot().reminders.next_id == 0);
    assert(command(&batch, 2000).applied);
    assert(snapshot().reminders.next_id == 1);
}
static void test_timer_offline_pause_wrap_and_recovery(void)
{
    fresh();
    clock_ok = voice_ok = false;
    assert(mosaico_rt_timer_start(10000, "倒计时结束"));
    mosaico_private_scheduler_tick(4000);
    mosaico_rt_timer_pause();
    assert(snapshot().timer.paused && snapshot().timer.paused_ms == 6000);
    mosaico_private_scheduler_tick(20000);
    mosaico_rt_timer_resume();
    mosaico_private_scheduler_tick(25999);
    assert(!toasts);
    mosaico_private_scheduler_tick(26250);
    assert(toasts == 1 && haptics == 1 && strstr(toast, "倒计时"));
    mosaico_private_scheduler_tick(27000);
    assert(toasts == 1 && !snapshot().timer.running);
    mosaico_private_scheduler_tick(UINT32_MAX - 500u);
    assert(mosaico_rt_timer_start(1000, "wrap"));
    mosaico_private_scheduler_tick(800);
    assert(toasts == 2);
    assert(mosaico_rt_timer_start(15000, "offline restore"));
    mosaico_private_scheduler_init(0);
    assert(snapshot().timer.paused && !snapshot().timer.running);
    clock_ok = voice_ok = true;
    mosaico_rt_timer_stop();
    assert(mosaico_rt_timer_start(10000, "online restore"));
    wall += 4;
    mosaico_private_scheduler_init(0);
    mosaico_private_scheduler_tick(1);
    assert(snapshot().timer.running && snapshot().timer.duration_ms == 10000);
    mosaico_scheduler_snapshot_t restored = snapshot();
    assert(mosaico_countdown_remaining(&restored.timer, 1) == 6000);
}
static void test_migration_and_storage_integrity(void)
{
    fresh();
    mosaico_reminders_t legacy = {0};
    mosaico_reminder_clock_t clock = {0};
    mosaico_reminder_spec_t spec = {.delay_seconds = 30, .text = "legacy reminder"};
    uint32_t id;
    assert(!mosaico_reminders_add(&legacy, &clock, &spec, 0, true, wall, &id));
    assert(mosaico_rt_reminder_import(&legacy));
    assert(mosaico_rt_reminder_cancel(0));
    assert(mosaico_rt_reminder_import(&legacy));
    assert(snapshot().reminders.entries[0].id == 0); /* Import never resurrects cancelled tasks. */
    disk[12] ^= 1;
    unsigned previous_saves = saves;
    mosaico_private_scheduler_init(0);
    assert(!snapshot().ready && !mosaico_rt_reminder_import(&legacy));
    assert(saves == previous_saves);
    mosaico_schedule_request_t request = {.operation = MOSAICO_SCHEDULE_LIST};
    assert(!mosaico_rt_schedule_submit(&request));
}
int main(void)
{
    test_two_consumers_and_lifecycle();
    test_atomic_batch_and_late_cancellation();
    test_timer_offline_pause_wrap_and_recovery();
    test_migration_and_storage_integrity();
    puts("system scheduler: independent consumers, atomic batch, deadlines, lifecycle, timer and migration PASS");
    return 0;
}
