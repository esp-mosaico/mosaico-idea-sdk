#include "mosaico_countdown.h"
#include <limits.h>
#include <string.h>

int64_t mosaico_calendar_wall_minute(int year, unsigned month, unsigned day,
                                   unsigned hour, unsigned minute)
{
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = (unsigned)(year - era * 400);
    const unsigned m = month > 2 ? month - 3 : month + 9;
    const unsigned doy = (153 * m + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return ((int64_t)era * 146097 + doe - 719468) * 1440 + hour * 60 + minute;
}

uint32_t mosaico_countdown_remaining(const mosaico_countdown_t *timer, uint32_t now_ms)
{
    if (timer->paused) return timer->paused_ms;
    if (!timer->running || (int32_t)(now_ms - timer->deadline) >= 0) return 0;
    return timer->deadline - now_ms;
}

void mosaico_countdown_stop(mosaico_countdown_t *timer)
{
    memset(timer, 0, sizeof *timer);
}

bool mosaico_countdown_start(mosaico_countdown_t *timer, uint32_t now_ms, uint32_t duration_ms)
{
    if (duration_ms > INT32_MAX) return false;
    mosaico_countdown_stop(timer);
    if (duration_ms) {
        timer->duration_ms = duration_ms;
        timer->deadline = now_ms + duration_ms;
        timer->running = true;
    }
    return true;
}

void mosaico_countdown_pause(mosaico_countdown_t *timer, uint32_t now_ms)
{
    if (!timer->running) return;
    const uint32_t remaining = mosaico_countdown_remaining(timer, now_ms);
    if (!remaining) return;
    timer->paused_ms = remaining;
    timer->running = false;
    timer->paused = true;
}

void mosaico_countdown_resume(mosaico_countdown_t *timer, uint32_t now_ms)
{
    if (!timer->paused) return;
    timer->deadline = now_ms + timer->paused_ms;
    timer->running = true;
    timer->paused = false;
}

bool mosaico_countdown_tick(mosaico_countdown_t *timer, uint32_t now_ms)
{
    if (!timer->running || (int32_t)(now_ms - timer->deadline) < 0) return false;
    timer->running = false;
    timer->completed = true;
    return true;
}
