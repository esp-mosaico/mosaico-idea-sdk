#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "mosaico_time.h"

/* A screen interaction that cancels voice owns the current physical-key
 * release cycle (lock key GPIO7 / action key BOOT). The settle deadline
 * accepts the next deliberate press after the key surface is quiet; the
 * fail-safe prevents a lost UP edge from locking the keys forever. */
typedef struct {
    uint32_t settle_deadline_ms;
    uint32_t fail_safe_deadline_ms;
    uint8_t physical_mask;
    bool suppressed;
} mosaico_key_cancel_guard_t;

static inline void mosaico_key_cancel_guard_reset(
        mosaico_key_cancel_guard_t *guard)
{
    guard->settle_deadline_ms = 0;
    guard->fail_safe_deadline_ms = 0;
    guard->physical_mask = 0;
    guard->suppressed = false;
}

static inline void mosaico_key_cancel_guard_observe(
        mosaico_key_cancel_guard_t *guard, uint8_t key_bit, bool pressed,
        bool composite_release)
{
    if (pressed) {
        guard->physical_mask |= key_bit;
    } else if (composite_release) {
        guard->physical_mask = 0;
    } else {
        guard->physical_mask &= (uint8_t)~key_bit;
    }
}

static inline void mosaico_key_cancel_guard_arm(
        mosaico_key_cancel_guard_t *guard, uint32_t now,
        uint32_t settle_ms, uint32_t fail_safe_ms)
{
    guard->suppressed = true;
    guard->settle_deadline_ms = guard->physical_mask == 0
            ? mosaico_deadline_after(now, settle_ms)
            : 0;
    guard->fail_safe_deadline_ms = mosaico_deadline_after(now, fail_safe_ms);
}

static inline bool mosaico_key_cancel_guard_expire(
        mosaico_key_cancel_guard_t *guard, uint32_t now)
{
    if (!guard->suppressed) return false;
    const bool released = guard->physical_mask == 0 &&
            mosaico_deadline_reached(now, guard->settle_deadline_ms);
    const bool failed_safe = mosaico_deadline_reached(
            now, guard->fail_safe_deadline_ms);
    if (!released && !failed_safe) return false;
    mosaico_key_cancel_guard_reset(guard);
    return true;
}

static inline bool mosaico_key_cancel_guard_consume(
        mosaico_key_cancel_guard_t *guard, uint8_t key_bit, bool pressed,
        bool composite_release, uint32_t now, uint32_t settle_ms)
{
    /* Expire before observing the new edge so the first deliberate DOWN at
     * the deadline is processed instead of starting another settle cycle. */
    (void)mosaico_key_cancel_guard_expire(guard, now);
    mosaico_key_cancel_guard_observe(
            guard, key_bit, pressed, composite_release);
    if (!guard->suppressed) return false;

    guard->settle_deadline_ms = !pressed && guard->physical_mask == 0
            ? mosaico_deadline_after(now, settle_ms)
            : 0;
    return true;
}

static inline uint8_t mosaico_key_cancel_product_release_mask(
        uint8_t logical_mask, bool product_owned,
        bool product_keys_exclusive)
{
    return product_owned || !product_keys_exclusive ? logical_mask : 0;
}
