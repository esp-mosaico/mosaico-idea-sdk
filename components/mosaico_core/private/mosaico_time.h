#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The runtime clock is a 32-bit millisecond tick. Signed subtraction keeps
 * deadlines correct across the natural ~49.7-day wrap as long as delays stay
 * below INT32_MAX milliseconds. Zero is reserved as the inactive sentinel. */
static inline uint32_t mosaico_deadline_after(uint32_t now, uint32_t delay_ms)
{
    uint32_t deadline = now + delay_ms;
    return deadline ? deadline : 1;
}

static inline bool mosaico_deadline_reached(uint32_t now, uint32_t deadline)
{
    return deadline != 0 && (int32_t)(now - deadline) >= 0;
}

static inline bool mosaico_deadline_pending(uint32_t now, uint32_t deadline)
{
    return deadline != 0 && (int32_t)(now - deadline) < 0;
}

/* Schedule after an already-due periodic callback (interval_ms > 0). Keep
 * sub-period lateness out of the next deadline so tick quantization cannot
 * accumulate drift. Drop missed periods after a stall; never replay them. */
static inline uint32_t mosaico_periodic_deadline_after(uint32_t now,
                                                       uint32_t due,
                                                       uint32_t interval_ms)
{
    const uint32_t anchor = due != 0 && now - due < interval_ms ? due : now;
    return mosaico_deadline_after(anchor, interval_ms);
}

/* Milliseconds from `since` to `now`, or zero when `since` is later. A stamp
 * taken after `now` was sampled has not aged yet; unsigned subtraction would
 * report it as about 49.7 days old. */
static inline uint32_t mosaico_elapsed_ms(uint32_t now, uint32_t since)
{
    const int32_t elapsed = (int32_t)(now - since);
    return elapsed > 0 ? (uint32_t)elapsed : 0u;
}

/* Coalesce bursts of changes into one write. Each change pushes the write
 * `quiet_ms` past the latest change, but never more than `max_delay_ms` past
 * the first unwritten one, so a steady stream of changes is still written. */
typedef struct {
    uint32_t first_ms;
    uint32_t due_ms;
    bool dirty;
} mosaico_write_coalescer_t;

static inline void mosaico_write_coalescer_mark(mosaico_write_coalescer_t *c,
                                                uint32_t now,
                                                uint32_t quiet_ms,
                                                uint32_t max_delay_ms)
{
    if (!c->dirty) {
        c->dirty = true;
        c->first_ms = now;
    }
    const uint32_t quiet = mosaico_deadline_after(now, quiet_ms);
    const uint32_t latest = mosaico_deadline_after(c->first_ms, max_delay_ms);
    c->due_ms = (int32_t)(quiet - latest) > 0 ? latest : quiet;
}

/* True once per burst, when the coalesced write is due. */
static inline bool mosaico_write_coalescer_take(mosaico_write_coalescer_t *c,
                                                uint32_t now)
{
    if (!c->dirty || !mosaico_deadline_reached(now, c->due_ms)) return false;
    c->dirty = false;
    return true;
}
