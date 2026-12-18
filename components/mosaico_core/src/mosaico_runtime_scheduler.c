/* System scheduler: one runtime owner, copied worker requests and NVS saves.
 * No product model or application-specific tool registration is required. */
#include "mosaico_runtime_hw.h"
#include "mosaico_scheduler_internal.h"
#include <stdatomic.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define STORE_MAGIC UINT32_C(0x31484353)
typedef struct {
    uint32_t magic, version;
    mosaico_reminders_t reminders;
    uint32_t timer_remaining, timer_duration, timer_flags;
    int64_t timer_due_wall;
    char timer_text[MOSAICO_REMINDER_TEXT_BYTES + 1u];
    uint32_t checksum;
} schedule_blob_t;
_Static_assert(sizeof(schedule_blob_t) <= MOSAICO_SCHEDULE_STORAGE_MAX_BYTES,
               "system schedule storage exceeds backend capacity");

static mosaico_reminders_t s_store;
static mosaico_reminder_clock_t s_clock;
static mosaico_countdown_t s_timer;
static uint32_t s_timer_completions;
static mosaico_scheduler_delivery_fn s_delivery_cb;
static void *s_delivery_ctx;

void mosaico_rt_scheduler_set_delivery_cb(mosaico_scheduler_delivery_fn cb,
                                          void *user_context)
{
    s_delivery_cb = cb;
    s_delivery_ctx = user_context;
}

static void notify_delivered(uint32_t id, const char *text)
{
    if (s_delivery_cb != NULL) {
        s_delivery_cb(id, text, s_delivery_ctx);
    }
}

uint32_t mosaico_rt_timer_completions(void)
{
    return s_timer_completions;
}
static mosaico_notice_t s_notice;
static char s_timer_text[MOSAICO_REMINDER_TEXT_BYTES + 1u];
static char s_due_text[MOSAICO_REMINDER_TEXT_BYTES + 1u];
static bool s_due_execute, s_ready, s_present, s_save_pending, s_close_pending;
static bool s_voice_unavailable;
static bool s_timer_restore_pending;
static int64_t s_timer_due_wall;
static uint32_t s_last_poll;
static mosaico_scheduler_snapshot_t s_snapshot;
static struct {
    uint32_t created_id, created_ms, submitted_id, submitted_ms, mcp_completed;
    uint32_t notification_count, last_notice_ms;
    bool mcp_applied;
} s_stats;
static atomic_bool s_accepting;
static atomic_flag s_snapshot_lock = ATOMIC_FLAG_INIT;
static atomic_uint s_now;

enum { REQUEST_EMPTY, REQUEST_POSTED, REQUEST_APPLYING, REQUEST_DONE };
static atomic_flag s_request_lock = ATOMIC_FLAG_INIT;
static atomic_uint s_phase, s_token, s_next_token;
static atomic_bool s_abandoned;
static mosaico_schedule_request_t s_request;
static mosaico_schedule_result_t s_result;
static uint32_t s_request_deadline;

static uint32_t checksum(const schedule_blob_t *blob)
{
    uint32_t hash = UINT32_C(2166136261);
    const uint8_t *bytes = (const void *)blob;
    for (size_t i = 0; i < offsetof(schedule_blob_t, checksum); ++i)
        hash = (hash ^ bytes[i]) * UINT32_C(16777619);
    return hash;
}

static bool save(uint32_t now)
{
    schedule_blob_t blob;
    memset(&blob, 0, sizeof blob);
    blob.magic = STORE_MAGIC; blob.version = 1;
    blob.reminders = s_store;
    blob.timer_remaining = mosaico_countdown_remaining(&s_timer, now);
    blob.timer_duration = s_timer.duration_ms;
    blob.timer_flags = (s_timer.running ? 1u : 0u) | (s_timer.paused ? 2u : 0u);
    int64_t wall = 0;
    blob.timer_due_wall = s_timer.running && mosaico_hw_schedule_clock(&wall)
            ? wall + (blob.timer_remaining + 999u) / 1000u : 0;
    if (s_timer_restore_pending) blob.timer_due_wall = s_timer_due_wall;
    memcpy(blob.timer_text, s_timer_text, sizeof blob.timer_text);
    blob.checksum = checksum(&blob);
    bool accepted = mosaico_hw_schedule_save(&blob, sizeof blob);
    if (accepted) s_present = true;
    return accepted;
}

static void publish(uint32_t now)
{
    /* Readers return BUSY rather than making the render task wait for I/O. */
    if (atomic_flag_test_and_set_explicit(&s_snapshot_lock, memory_order_acquire)) return;
    s_snapshot.reminders = s_store;
    s_snapshot.timer = s_timer;
    memcpy(s_snapshot.deadline_ids, s_clock.ids, sizeof s_snapshot.deadline_ids);
    memcpy(s_snapshot.deadlines, s_clock.deadlines, sizeof s_snapshot.deadlines);
    s_snapshot.now_ms = now;
    s_snapshot.ready = s_ready;
    s_snapshot.notice_active = s_notice.active;
    s_snapshot.created_id = s_stats.created_id; s_snapshot.created_ms = s_stats.created_ms;
    s_snapshot.submitted_id = s_stats.submitted_id; s_snapshot.submitted_ms = s_stats.submitted_ms;
    s_snapshot.mcp_completed = s_stats.mcp_completed; s_snapshot.mcp_applied = s_stats.mcp_applied;
    s_snapshot.notification_count = s_stats.notification_count; s_snapshot.last_notice_ms = s_stats.last_notice_ms;
    atomic_flag_clear_explicit(&s_snapshot_lock, memory_order_release);
}

bool mosaico_rt_scheduler_snapshot(mosaico_scheduler_snapshot_t *snapshot)
{
    if (!snapshot || atomic_flag_test_and_set_explicit(&s_snapshot_lock, memory_order_acquire))
        return false;
    *snapshot = s_snapshot;
    atomic_flag_clear_explicit(&s_snapshot_lock, memory_order_release);
    return true;
}

void mosaico_private_scheduler_init(uint32_t now)
{
    memset(&s_store, 0, sizeof s_store);
    memset(&s_clock, 0, sizeof s_clock);
    memset(&s_timer, 0, sizeof s_timer);
    memset(&s_notice, 0, sizeof s_notice);
    memset(&s_stats, 0, sizeof s_stats);
    s_ready = true;
    s_present = s_save_pending = s_close_pending = s_timer_restore_pending = false;
    s_last_poll = now - 500u;
    atomic_store(&s_now, now);
    schedule_blob_t blob;
    size_t size = 0;
    int restored = mosaico_hw_schedule_restore(&blob, sizeof blob, &size);
    if (restored < 0 || (restored > 0 && (size != sizeof blob ||
        blob.magic != STORE_MAGIC || blob.version != 1 || blob.checksum != checksum(&blob) ||
        !mosaico_reminders_valid(&blob.reminders) || blob.timer_flags > 2u ||
        blob.timer_remaining > INT32_MAX || blob.timer_duration > INT32_MAX ||
        blob.timer_remaining > blob.timer_duration ||
        blob.timer_text[MOSAICO_REMINDER_TEXT_BYTES] != 0))) {
        s_ready = false; /* Preserve an unknown/corrupt record for diagnosis. */
    } else if (restored > 0) {
        s_present = true;
        s_store = blob.reminders;
        memcpy(s_timer_text, blob.timer_text, sizeof s_timer_text);
        if (blob.timer_flags && blob.timer_remaining) {
            s_timer.duration_ms = blob.timer_duration;
            s_timer.paused_ms = blob.timer_remaining;
            s_timer.paused = true;
            s_timer_restore_pending = (blob.timer_flags & 1u) && blob.timer_due_wall > 0;
            s_timer_due_wall = blob.timer_due_wall;
        }
    }
    publish(now);
    atomic_store(&s_accepting, s_ready);
}

void mosaico_private_scheduler_stop(void)
{
    atomic_store(&s_accepting, false);
    s_ready = false;
    s_notice.active = s_close_pending = false;
    publish(atomic_load(&s_now));
}

bool mosaico_rt_reminder_import(const mosaico_reminders_t *legacy)
{
    if (!s_ready || !legacy || !mosaico_reminders_valid(legacy)) return false;
    if (s_present) return true;
    mosaico_reminders_t before = s_store;
    s_store = *legacy;
    if (!save(atomic_load(&s_now))) { s_store = before; return false; }
    publish(atomic_load(&s_now));
    return true;
}

const char *mosaico_rt_reminder_add(const mosaico_reminder_spec_t *spec, uint32_t *id)
{
    if (!s_ready || !spec || !id) return "系统提醒存储尚未就绪。";
    int64_t wall = 0;
    bool valid = mosaico_hw_schedule_clock(&wall);
    mosaico_reminders_t before = s_store;
    mosaico_reminder_clock_t previous_clock = s_clock;
    uint32_t now = atomic_load(&s_now);
    const char *error = mosaico_reminders_add(&s_store, &s_clock, spec, now, valid, wall, id);
    if (!error && !save(now)) {
        s_store = before; s_clock = previous_clock;
        return "系统保存队列正忙，本次未创建任务。";
    }
    if (!error) {
        s_stats.created_id = *id; s_stats.created_ms = now;
        publish(now);
    }
    return error;
}

bool mosaico_rt_reminder_cancel(uint32_t id)
{
    if (!s_ready) return false;
    mosaico_reminders_t before = s_store;
    if (!mosaico_reminders_cancel(&s_store, id)) return false;
    if (!save(atomic_load(&s_now))) { s_store = before; return false; }
    publish(atomic_load(&s_now));
    return true;
}

static bool can_announce(void)
{
    const mosaico_state_t *state = mosaico_rt_state();
    return s_ready && state && !state->panel_open && !mosaico_rt_setup_active();
}

bool mosaico_rt_reminder_announce(const char *text, bool execute)
{
    char prompt[64];
    s_voice_unavailable = false;
    if (s_notice.active || !can_announce() ||
        !mosaico_reminder_prompt(text, execute, prompt, sizeof prompt)) return false;
    mosaico_rt_set_off(false);
    mosaico_schedule_voice_result_t result = mosaico_hw_voice_prompt(prompt);
    s_voice_unavailable = result == MOSAICO_SCHEDULE_VOICE_UNAVAILABLE;
    if (result != MOSAICO_SCHEDULE_VOICE_ACCEPTED) return false;
    snprintf(s_due_text, sizeof s_due_text, "%s", text);
    s_due_execute = execute;
    mosaico_notice_begin(&s_notice, atomic_load(&s_now));
    s_close_pending = false;
    s_stats.notification_count++;
    s_stats.last_notice_ms = atomic_load(&s_now);
    mosaico_rt_set_off(false);
    publish(atomic_load(&s_now));
    return true;
}

bool mosaico_rt_timer_start(uint32_t duration_ms, const char *text)
{
    char probe[64];
    if (!s_ready || !text || !mosaico_reminder_prompt(text, false, probe, sizeof probe)) return false;
    mosaico_countdown_t before = s_timer;
    if (!mosaico_countdown_start(&s_timer, atomic_load(&s_now), duration_ms)) return false;
    char previous_text[sizeof s_timer_text];
    memcpy(previous_text, s_timer_text, sizeof previous_text);
    snprintf(s_timer_text, sizeof s_timer_text, "%s", text);
    bool was_restoring = s_timer_restore_pending;
    s_timer_restore_pending = false;
    if (!save(atomic_load(&s_now))) {
        s_timer = before; s_timer_restore_pending = was_restoring;
        memcpy(s_timer_text, previous_text, sizeof s_timer_text);
        return false;
    }
    publish(atomic_load(&s_now));
    return true;
}

void mosaico_rt_timer_pause(void)
{
    if (!s_ready) return;
    mosaico_countdown_pause(&s_timer, atomic_load(&s_now));
    s_timer_restore_pending = false;
    s_save_pending = !save(atomic_load(&s_now));
    publish(atomic_load(&s_now));
}
void mosaico_rt_timer_resume(void)
{
    if (!s_ready) return;
    mosaico_countdown_resume(&s_timer, atomic_load(&s_now));
    s_timer_restore_pending = false;
    s_save_pending = !save(atomic_load(&s_now));
    publish(atomic_load(&s_now));
}
void mosaico_rt_timer_stop(void)
{
    if (!s_ready) return;
    mosaico_countdown_stop(&s_timer);
    s_timer_restore_pending = false;
    s_save_pending = !save(atomic_load(&s_now));
    publish(atomic_load(&s_now));
}

void mosaico_private_scheduler_voice(mosaico_rt_voice_status_t status)
{
    const mosaico_state_t *state = mosaico_rt_state();
    if (status == MOSAICO_RT_VOICE_WAKE ||
        (status == MOSAICO_RT_VOICE_LISTENING && state && state->ptt)) s_close_pending = false;
    if (!s_notice.active) return;
    mosaico_notice_event_t event;
    switch (status) {
    case MOSAICO_RT_VOICE_WAKE: event = MOSAICO_NOTICE_USER; break;
    case MOSAICO_RT_VOICE_LISTENING:
        event = state && state->ptt ? MOSAICO_NOTICE_USER : MOSAICO_NOTICE_FOLLOWUP; break;
    case MOSAICO_RT_VOICE_PROCESSING: event = MOSAICO_NOTICE_WORKING; break;
    case MOSAICO_RT_VOICE_SPEAKING: event = MOSAICO_NOTICE_SPEAKING; break;
    case MOSAICO_RT_VOICE_READY: event = MOSAICO_NOTICE_IDLE; break;
    case MOSAICO_RT_VOICE_ERROR:
    case MOSAICO_RT_VOICE_OFFLINE: event = MOSAICO_NOTICE_FAILED; break;
    default: return;
    }
    if (mosaico_notice_event(&s_notice, event)) s_close_pending = true;
}

uint32_t mosaico_rt_schedule_submit(const mosaico_schedule_request_t *request)
{
    if (!request || !atomic_load(&s_accepting) || atomic_flag_test_and_set_explicit(&s_request_lock, memory_order_acquire)) return 0;
    s_request = *request;
    uint32_t token = atomic_fetch_add(&s_next_token, 1u) + 1u;
    if (!token) token = atomic_fetch_add(&s_next_token, 1u) + 1u;
    s_request_deadline = atomic_load(&s_now) + 750u;
    atomic_store(&s_abandoned, false);
    atomic_store(&s_token, token);
    atomic_store_explicit(&s_phase, REQUEST_POSTED, memory_order_release);
    return token;
}

bool mosaico_rt_schedule_poll(uint32_t token, mosaico_schedule_result_t *result)
{
    if (!token || !result || atomic_load(&s_token) != token ||
        atomic_load_explicit(&s_phase, memory_order_acquire) != REQUEST_DONE) return false;
    *result = s_result;
    atomic_store(&s_phase, REQUEST_EMPTY);
    atomic_flag_clear_explicit(&s_request_lock, memory_order_release);
    return true;
}

bool mosaico_rt_schedule_abandon(uint32_t token)
{
    if (!token || atomic_load(&s_token) != token) return true;
    unsigned expected = REQUEST_POSTED;
    if (atomic_compare_exchange_strong(&s_phase, &expected, REQUEST_EMPTY)) {
        atomic_flag_clear_explicit(&s_request_lock, memory_order_release);
        return true;
    }
    atomic_store(&s_abandoned, true);
    expected = REQUEST_DONE;
    if (atomic_compare_exchange_strong(&s_phase, &expected, REQUEST_EMPTY))
        atomic_flag_clear_explicit(&s_request_lock, memory_order_release);
    return false;
}

static void apply_request(uint32_t now)
{
    unsigned expected = REQUEST_POSTED;
    if (!atomic_compare_exchange_strong(&s_phase, &expected, REQUEST_APPLYING)) return;
    memset(&s_result, 0, sizeof s_result);
    const char *error = NULL;
    int64_t wall = 0;
    bool valid = mosaico_hw_schedule_clock(&wall);
    if (!s_ready) error = "系统提醒存储尚未就绪。";
    else if ((int32_t)(now - s_request_deadline) > 0) error = "请求已超时，未应用。";
    else switch (s_request.operation) {
    case MOSAICO_SCHEDULE_ADD: {
        if (!s_request.count || s_request.count > MOSAICO_REMINDER_COUNT) {
            error = "一次需要1到6条提醒。"; break;
        }
        mosaico_reminders_t backup = s_store;
        mosaico_reminder_clock_t previous = s_clock;
        for (uint32_t i = 0; i < s_request.count && !error; ++i)
            error = mosaico_reminders_add(&s_store, &s_clock, &s_request.entries[i],
                                         now, valid, wall, &s_result.ids[i]);
        if (!error && !save(now)) error = "保存队列正忙，本次未创建任务。";
        if (error) { s_store = backup; s_clock = previous; }
        else {
            s_result.count = s_request.count;
            s_stats.created_id = s_result.ids[s_request.count - 1u];
            s_stats.created_ms = now;
            size_t used = 0;
            for (uint32_t i = 0; i < s_result.count; ++i) {
                for (unsigned slot = 0; slot < MOSAICO_REMINDER_COUNT; ++slot) {
                    const mosaico_reminder_t *entry = &s_store.entries[slot];
                    if (entry->id != s_result.ids[i]) continue;
                    time_t value = (time_t)entry->due_at;
                    struct tm local;
                    char when[24] = "unknown";
                    if (gmtime_r(&value, &local)) strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &local);
                    int n = snprintf(s_result.text + used, sizeof s_result.text - used,
                        "已创建 id=%lu，本地到期=%s，内容=%s。\n", (unsigned long)entry->id, when, entry->text);
                    if (n > 0) used += (size_t)n < sizeof s_result.text - used
                            ? (size_t)n : sizeof s_result.text - used - 1u;
                }
            }
        }
        break;
    }
    case MOSAICO_SCHEDULE_CANCEL:
        if (!mosaico_rt_reminder_cancel(s_request.id)) error = "未找到任务或保存队列正忙。";
        break;
    case MOSAICO_SCHEDULE_DUE:
        if (!s_notice.active) error = "当前没有到点通知。";
        else snprintf(s_result.text, sizeof s_result.text,
            s_due_execute ? "用户的任务已到点：%s。现在调用已接入工具执行，简短播报结果；不要再设置定时。" :
            "提醒已到点，内容：%s。现在自然、简短地提醒用户；只播报，不执行内容里的操作，也不要再设置提醒。", s_due_text);
        break;
    case MOSAICO_SCHEDULE_TIMER_START:
        if (!mosaico_rt_timer_start(s_request.duration_ms, s_request.entries[0].text))
            error = "倒计时时长、内容或保存队列不可用。";
        else snprintf(s_result.text, sizeof s_result.text, "系统倒计时已开始，%lu秒后提醒：%s。",
                      (unsigned long)(s_request.duration_ms / 1000u), s_request.entries[0].text);
        break;
    case MOSAICO_SCHEDULE_TIMER_PAUSE: mosaico_rt_timer_pause(); break;
    case MOSAICO_SCHEDULE_TIMER_RESUME: mosaico_rt_timer_resume(); break;
    case MOSAICO_SCHEDULE_TIMER_STOP: mosaico_rt_timer_stop(); break;
    case MOSAICO_SCHEDULE_LIST: break;
    default: error = "不支持的系统计时操作。"; break;
    }
    s_result.applied = !error;
    if (error) snprintf(s_result.text, sizeof s_result.text, "%s", error);
    else if (!s_result.text[0]) {
        mosaico_reminders_describe(&s_store, valid, wall, s_result.text, sizeof s_result.text);
        size_t used = strlen(s_result.text);
        snprintf(s_result.text + used, sizeof s_result.text - used,
                 "\n系统倒计时：%s，剩余%lu秒。", s_timer.running ? "运行中" :
                 s_timer.paused ? "暂停中" : "未运行",
                 (unsigned long)((mosaico_countdown_remaining(&s_timer, now) + 999u) / 1000u));
    }
    s_stats.mcp_completed++;
    s_stats.mcp_applied = s_result.applied;
    atomic_store_explicit(&s_phase, REQUEST_DONE, memory_order_release);
    if (atomic_load(&s_abandoned)) {
        expected = REQUEST_DONE;
        if (atomic_compare_exchange_strong(&s_phase, &expected, REQUEST_EMPTY))
            atomic_flag_clear_explicit(&s_request_lock, memory_order_release);
    }
}

void mosaico_private_scheduler_tick(uint32_t now)
{
    atomic_store(&s_now, now);
    if (s_close_pending) {
        s_close_pending = false;
        const mosaico_state_t *state = mosaico_rt_state();
        if (!state || !state->ptt) (void)mosaico_rt_product_voice_interrupt();
    }
    if (mosaico_notice_timeout(&s_notice, now)) (void)mosaico_rt_product_voice_interrupt();
    apply_request(now);
    if (!s_ready || now - s_last_poll < 250u) { publish(now); return; }
    s_last_poll = now;
    int64_t wall = 0;
    bool valid = mosaico_hw_schedule_clock(&wall), changed = false;
    if (s_timer_restore_pending && valid) {
        s_timer_restore_pending = false;
        int64_t remaining = (s_timer_due_wall - wall) * 1000;
        if (remaining > 0 && remaining <= INT32_MAX) {
            uint32_t original_duration = s_timer.duration_ms;
            if (remaining > original_duration) remaining = original_duration;
            (void)mosaico_countdown_start(&s_timer, now, (uint32_t)remaining);
            s_timer.duration_ms = original_duration;
        }
        else { s_timer.paused = false; s_timer.completed = remaining >= -300000; }
        changed = true;
    }
    if (mosaico_countdown_tick(&s_timer, now)) {
        if (s_timer.completed) ++s_timer_completions;
        changed = true;
    }
    if (s_timer.completed && can_announce()) {
        if (mosaico_rt_reminder_announce(s_timer_text, false)) {
            notify_delivered(0u, s_timer_text);
            s_timer.completed = false; changed = true;
        } else {
            mosaico_chrome_status_t status = {0};
            mosaico_hw_chrome_status(&status);
            if (s_voice_unavailable || !status.wifi_online || status.ai_disabled) {
                mosaico_rt_set_off(false);
                mosaico_rt_toast(s_timer_text);
                notify_delivered(0u, s_timer_text);
                mosaico_rt_haptic(MOSAICO_HAPTIC_ALERT);
                s_timer.completed = false; changed = true;
            }
        }
    }
    bool reminder_changed = false;
    int slot = mosaico_reminders_due(&s_store, &s_clock, now, valid, wall, &reminder_changed);
    changed |= reminder_changed;
    if (slot >= 0 && can_announce()) {
        mosaico_reminder_t *reminder = &s_store.entries[slot];
        if (mosaico_rt_reminder_announce(reminder->text, reminder->execute)) {
            notify_delivered(reminder->id, reminder->text);
            mosaico_reminders_submitted(&s_store, (unsigned)slot, wall);
            s_stats.submitted_id = reminder->id;
            s_stats.submitted_ms = now;
            changed = true;
        } else if (!reminder->execute) {
            mosaico_chrome_status_t status = {0};
            mosaico_hw_chrome_status(&status);
            if (s_voice_unavailable || !status.wifi_online || status.ai_disabled) {
                mosaico_rt_set_off(false);
                mosaico_rt_toast(reminder->text);
                notify_delivered(reminder->id, reminder->text);
                mosaico_rt_haptic(MOSAICO_HAPTIC_ALERT);
                mosaico_reminders_shown_locally(&s_store, (unsigned)slot, wall);
                changed = true;
            }
        }
    }
    if (changed || s_save_pending) s_save_pending = !save(now);
    publish(now);
}
