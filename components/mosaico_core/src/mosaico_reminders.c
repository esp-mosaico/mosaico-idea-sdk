#include "mosaico_reminders.h"
#include "mosaico_countdown.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define DAY_SECONDS INT64_C(86400)
#define MAX_DELAY_SECONDS (7 * 86400)
#define MAX_LATENESS_SECONDS 300

static bool text_valid(const char *text)
{
    size_t n = strnlen(text, MOSAICO_REMINDER_TEXT_BYTES + 1u);
    if (!n || n > MOSAICO_REMINDER_TEXT_BYTES) return false;
    /* Reject malformed UTF-8, embedded controls, overlongs and surrogates. */
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        uint32_t c = *p++;
        if (c < 0x80) { if (c < 0x20 || c == 0x7f) return false; continue; }
        unsigned extra = c >= 0xc2 && c <= 0xdf ? 1 :
                         c >= 0xe0 && c <= 0xef ? 2 :
                         c >= 0xf0 && c <= 0xf4 ? 3 : 0;
        if (!extra) return false;
        uint32_t minimum = extra == 1 ? 0x80 : extra == 2 ? 0x800 : 0x10000;
        c &= (1u << (6u - extra)) - 1u;
        for (unsigned i = 0; i < extra; ++i) {
            if ((*p & 0xc0) != 0x80) return false;
            c = (c << 6) | (*p++ & 0x3f);
        }
        if (c < minimum || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff))
            return false;
    }
    return true;
}

bool mosaico_reminders_valid(const mosaico_reminders_t *store)
{
    if (!store || store->next_id > INT32_MAX) return false;
    for (unsigned i = 0; i < MOSAICO_REMINDER_COUNT; ++i) {
        const mosaico_reminder_t *r = &store->entries[i];
        if (!r->id) continue;
        if (r->id > INT32_MAX || r->due_at <= 0 || r->due_at > INT64_C(4102444800) ||
            r->delay_seconds > MAX_DELAY_SECONDS || r->daily > 1 ||
            r->execute > 1 || r->reserved ||
            r->status > MOSAICO_REMINDER_SHOWN_LOCALLY || !text_valid(r->text) ||
            (r->daily && r->delay_seconds)) return false;
        for (unsigned j = 0; j < i; ++j)
            if (store->entries[j].id == r->id) return false;
    }
    return true;
}

static int digits(const char *s, unsigned n)
{
    int value = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return -1;
        value = value * 10 + s[i] - '0';
    }
    return value;
}

static int64_t parse_at(const char *at, bool daily, int64_t wall)
{
    size_t length = strnlen(at, 17);
    if (length != 5 && length != 16) return 0;
    const char *hhmm = at + (length == 16 ? 11 : 0);
    int hour = digits(hhmm, 2), minute = digits(hhmm + 3, 2);
    if (hhmm[2] != ':' || hour < 0 || hour > 23 || minute < 0 || minute > 59)
        return 0;
    if (length == 5) {
        int64_t when = wall / DAY_SECONDS * DAY_SECONDS + hour * 3600 + minute * 60;
        return when <= wall ? when + DAY_SECONDS : when;
    }
    if (daily || at[4] != '-' || at[7] != '-' || at[10] != ' ') return 0;
    int y = digits(at, 4), m = digits(at + 5, 2), d = digits(at + 8, 2);
    const unsigned days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    bool leap = !(y % 4) && (y % 100 || !(y % 400));
    if (y < 2020 || y > 2099 || m < 1 || m > 12 || d < 1 ||
        (unsigned)d > days[m - 1] + (m == 2 && leap)) return 0;
    return mosaico_calendar_wall_minute(y, m, d, hour, minute) * 60;
}

const char *mosaico_reminders_add(mosaico_reminders_t *store,
        mosaico_reminder_clock_t *clock,
        const mosaico_reminder_spec_t *spec, uint32_t now_ms,
        bool clock_valid, int64_t wall_seconds, uint32_t *id)
{
    if (!text_valid(spec->text)) return "内容需为有效文字，最多120字节（约40个汉字）。";
    if (!clock_valid) return "设备尚未校准时间，请联网校时后重试。";
    if (spec->delay_seconds < 0 || spec->delay_seconds > MAX_DELAY_SECONDS ||
        (spec->delay_seconds && (spec->at[0] || spec->daily)))
        return "延时需为1到604800秒，且不能同时指定日期或每天重复。";
    int64_t when = spec->delay_seconds ? wall_seconds + spec->delay_seconds :
                                      parse_at(spec->at, spec->daily, wall_seconds);
    if (when <= wall_seconds) return "请指定未来日期时间，或HH:MM（下一次该时刻）。";
    unsigned slot = MOSAICO_REMINDER_COUNT;
    for (unsigned i = 0; i < MOSAICO_REMINDER_COUNT; ++i) {
        if (!store->entries[i].id ||
            store->entries[i].status != MOSAICO_REMINDER_WAITING) {
            slot = i;
            break;
        }
    }
    if (slot == MOSAICO_REMINDER_COUNT) return "已有6个待执行任务，请先取消不需要的任务。";
    do {
        store->next_id = store->next_id >= INT32_MAX ? 1 : store->next_id + 1;
        bool used = false;
        for (unsigned i = 0; i < MOSAICO_REMINDER_COUNT; ++i)
            used |= store->entries[i].id == store->next_id;
        if (!used) break;
    } while (true);
    mosaico_reminder_t *r = &store->entries[slot];
    memset(r, 0, sizeof *r);
    r->id = store->next_id;
    r->due_at = when;
    r->delay_seconds = (uint32_t)spec->delay_seconds;
    r->daily = spec->daily;
    r->execute = spec->execute;
    memcpy(r->text, spec->text, strlen(spec->text) + 1);
    clock->ids[slot] = spec->delay_seconds ? r->id : 0;
    clock->deadlines[slot] = now_ms + (uint32_t)spec->delay_seconds * 1000u;
    *id = r->id;
    return NULL;
}

bool mosaico_reminders_cancel(mosaico_reminders_t *store, uint32_t id)
{
    bool found = false;
    for (unsigned i = 0; i < MOSAICO_REMINDER_COUNT; ++i) {
        if (store->entries[i].id && (!id || store->entries[i].id == id)) {
            memset(&store->entries[i], 0, sizeof store->entries[i]);
            found = true;
        }
    }
    return found || !id;
}

int mosaico_reminders_due(mosaico_reminders_t *store,
        mosaico_reminder_clock_t *clock, uint32_t now_ms,
        bool clock_valid, int64_t wall_seconds, bool *changed)
{
    int due = -1;
    *changed = false;
    for (unsigned i = 0; i < MOSAICO_REMINDER_COUNT; ++i) {
        mosaico_reminder_t *r = &store->entries[i];
        if (!r->id || r->status != MOSAICO_REMINDER_WAITING) continue;
        bool relative = r->delay_seconds && clock->ids[i] == r->id;
        if (!relative && !clock_valid) continue;
        if (r->delay_seconds && !relative && r->due_at > wall_seconds &&
            r->due_at - wall_seconds <= MAX_DELAY_SECONDS) {
            clock->ids[i] = r->id;
            clock->deadlines[i] = now_ms + (uint32_t)(r->due_at - wall_seconds) * 1000u;
            relative = true;
        }
        int64_t late = relative ? (int32_t)(now_ms - clock->deadlines[i]) / 1000 :
                                 wall_seconds - r->due_at;
        if (relative && (int32_t)(now_ms - clock->deadlines[i]) < 0) continue;
        if (!relative && late < 0) continue;
        if (late > MAX_LATENESS_SECONDS) {
            if (r->daily) r->due_at += (late / DAY_SECONDS + 1) * DAY_SECONDS;
            else r->status = MOSAICO_REMINDER_MISSED;
            *changed = true;
            continue;
        }
        if (due < 0 || r->due_at < store->entries[due].due_at) due = (int)i;
    }
    return due;
}

void mosaico_reminders_submitted(mosaico_reminders_t *store,
        unsigned slot, int64_t wall_seconds)
{
    if (slot >= MOSAICO_REMINDER_COUNT) return;
    mosaico_reminder_t *r = &store->entries[slot];
    if (r->daily) {
        int64_t late = wall_seconds > r->due_at ? wall_seconds - r->due_at : 0;
        r->due_at += (late / DAY_SECONDS + 1) * DAY_SECONDS;
    } else r->status = MOSAICO_REMINDER_SUBMITTED;
}

bool mosaico_reminder_prompt(const char *text, bool execute,
                                  char *output, size_t capacity)
{
    if (!text_valid(text)) return false;
    /* DETECT accepts short events. The assistant obtains the complete saved
     * content through self.reminder.get_due instead of a long wake phrase. */
    int size = snprintf(output, capacity, "%s", execute ? "执行到点任务" : "播报到点提醒");
    return size > 0 && (size_t)size < capacity && size <= 255;
}

void mosaico_reminders_shown_locally(mosaico_reminders_t *store,
        unsigned slot, int64_t wall_seconds)
{
    mosaico_reminders_submitted(store, slot, wall_seconds);
    if (slot < MOSAICO_REMINDER_COUNT && !store->entries[slot].daily)
        store->entries[slot].status = MOSAICO_REMINDER_SHOWN_LOCALLY;
}

void mosaico_notice_begin(mosaico_notice_t *n, uint32_t now_ms)
{
    *n = (mosaico_notice_t){.active = true, .deadline_ms = now_ms + 45000u};
}

bool mosaico_notice_event(mosaico_notice_t *n, mosaico_notice_event_t event)
{
    if (!n->active) return false;
    if (event == MOSAICO_NOTICE_USER) { n->active = false; return false; }
    if (event == MOSAICO_NOTICE_WORKING) n->working = true;
    if (event == MOSAICO_NOTICE_SPEAKING) n->working = n->speaking = true;
    bool close = event == MOSAICO_NOTICE_FAILED ||
        (event == MOSAICO_NOTICE_IDLE && n->working) ||
        (event == MOSAICO_NOTICE_FOLLOWUP && n->speaking);
    if (close) n->active = false;
    return close;
}

bool mosaico_notice_timeout(mosaico_notice_t *n, uint32_t now_ms)
{
    if (!n->active || (int32_t)(now_ms - n->deadline_ms) < 0) return false;
    n->active = false;
    return true;
}

static void format_time(int64_t seconds, char *output, size_t size)
{
    time_t value = (time_t)seconds;
    struct tm tm;
    if (!gmtime_r(&value, &tm) || !strftime(output, size, "%Y-%m-%d %H:%M:%S", &tm))
        snprintf(output, size, "unknown");
}

void mosaico_reminders_describe(const mosaico_reminders_t *store,
        bool clock_valid, int64_t wall_seconds, char *output, size_t capacity)
{
    if (!capacity) return;
    char when[24];
    format_time(wall_seconds, when, sizeof when);
    int n = snprintf(output, capacity, "设备本地时间=%s，已校时=%s。\n",
                     clock_valid ? when : "unknown", clock_valid ? "true" : "false");
    size_t used = n > 0 && (size_t)n < capacity ? (size_t)n : capacity - 1;
    bool any = false;
    for (unsigned i = 0; i < MOSAICO_REMINDER_COUNT && used < capacity - 1; ++i) {
        const mosaico_reminder_t *r = &store->entries[i];
        if (!r->id) continue;
        any = true;
        format_time(r->due_at, when, sizeof when);
        const char *status = r->status == MOSAICO_REMINDER_WAITING ? "待触发" :
            r->status == MOSAICO_REMINDER_SUBMITTED ? "已提交小智，执行结果以小智回复为准" :
            r->status == MOSAICO_REMINDER_SHOWN_LOCALLY ? "已在设备显示，未调用小智" : "已过期未执行";
        n = snprintf(output + used, capacity - used, "id=%lu，时间=%s，重复=%s，类型=%s，状态=%s，内容=%s\n",
            (unsigned long)r->id, when, r->daily ? "每天" : "一次",
            r->execute ? "执行指令" : "语音提醒", status, r->text);
        used += n > 0 && (size_t)n < capacity - used ? (size_t)n : capacity - used - 1;
    }
    if (!any && used < capacity - 1) snprintf(output + used, capacity - used, "没有已保存的任务。");
}
