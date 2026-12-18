#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Portable, monotonic and independent of Wi-Fi or the wall clock. */
typedef struct {
    uint32_t deadline, paused_ms, duration_ms;
    bool running, paused, completed;
} mosaico_countdown_t;

bool mosaico_countdown_start(mosaico_countdown_t *timer, uint32_t now_ms, uint32_t duration_ms);
void mosaico_countdown_pause(mosaico_countdown_t *timer, uint32_t now_ms);
void mosaico_countdown_resume(mosaico_countdown_t *timer, uint32_t now_ms);
void mosaico_countdown_stop(mosaico_countdown_t *timer);
uint32_t mosaico_countdown_remaining(const mosaico_countdown_t *timer, uint32_t now_ms);
/* Consumes expiry exactly once. Pause at expiry leaves this event pending. */
bool mosaico_countdown_tick(mosaico_countdown_t *timer, uint32_t now_ms);
int64_t mosaico_calendar_wall_minute(int year, unsigned month, unsigned day,
                                   unsigned hour, unsigned minute);

#ifdef __cplusplus
}
#endif
