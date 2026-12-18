#include <assert.h>
#include <stdint.h>

#include "mosaico_time.h"

int main(void)
{
    uint32_t deadline = mosaico_deadline_after(100, 25);
    assert(deadline == 125);
    assert(mosaico_deadline_pending(124, deadline));
    assert(mosaico_deadline_reached(125, deadline));
    assert(mosaico_deadline_reached(126, deadline));

    deadline = mosaico_deadline_after(UINT32_MAX - 10u, 20);
    assert(deadline == 9);
    assert(mosaico_deadline_pending(UINT32_MAX - 1u, deadline));
    assert(mosaico_deadline_pending(8, deadline));
    assert(mosaico_deadline_reached(9, deadline));

    /* A wrapped result of zero is shifted by one tick to preserve the
     * inactive sentinel without making the timeout fire early. */
    deadline = mosaico_deadline_after(UINT32_MAX - 99u, 100);
    assert(deadline == 1);
    assert(!mosaico_deadline_reached(0, deadline));
    assert(mosaico_deadline_reached(1, deadline));
    assert(!mosaico_deadline_pending(123, 0));
    assert(!mosaico_deadline_reached(123, 0));

    /* A 16 ms animation sampled by a 10 ms tick keeps its intended cadence.
     * The old now+interval scheduling loses the fractional tick: 49 vs 61
     * callbacks in this window. Both paths execute at most once per tick. */
    uint32_t due = 16u, old_due = 16u;
    unsigned frames = 0u, old_frames = 0u;
    for (uint32_t now = 0u; now < 1000u; now += 10u) {
        if (mosaico_deadline_reached(now, due)) {
            frames++;
            due = mosaico_periodic_deadline_after(now, due, 16u);
            assert(mosaico_deadline_pending(now, due));
        }
        if (mosaico_deadline_reached(now, old_due)) {
            old_frames++;
            old_due = mosaico_deadline_after(now, 16u);
        }
    }
    assert(frames == 61u && old_frames == 49u);
    assert(frames > old_frames); /* Negative control: old cadence fails. */
    assert(mosaico_periodic_deadline_after(1000u, 48u, 16u) == 1016u);
    assert(mosaico_periodic_deadline_after(1000u, 984u, 16u) == 1016u);
    assert(mosaico_periodic_deadline_after(4u, UINT32_MAX - 5u, 16u) == 10u);
    assert(mosaico_periodic_deadline_after(UINT32_MAX - 1u,
                                          UINT32_MAX - 15u, 16u) == 1u);
    assert(mosaico_periodic_deadline_after(5u, 0u, 16u) == 21u);

    /* A stamp taken after `now` was sampled is zero milliseconds old. */
    assert(mosaico_elapsed_ms(1000u, 800u) == 200u);
    assert(mosaico_elapsed_ms(1000u, 1001u) == 0u);
    assert(mosaico_elapsed_ms(5u, UINT32_MAX - 4u) == 10u);
    assert(mosaico_elapsed_ms(UINT32_MAX - 4u, 5u) == 0u);

    /* Writes wait for a quiet period but are never postponed indefinitely. */
    mosaico_write_coalescer_t writes = {0};
    assert(!mosaico_write_coalescer_take(&writes, 100u));
    mosaico_write_coalescer_mark(&writes, 100u, 2000u, 10000u);
    assert(!mosaico_write_coalescer_take(&writes, 2099u));
    mosaico_write_coalescer_mark(&writes, 1500u, 2000u, 10000u);
    assert(!mosaico_write_coalescer_take(&writes, 3499u));
    assert(mosaico_write_coalescer_take(&writes, 3500u));
    assert(!mosaico_write_coalescer_take(&writes, 3500u));
    for (uint32_t t = 20000u; t < 40000u; t += 1000u) {
        mosaico_write_coalescer_mark(&writes, t, 2000u, 10000u);
        if (mosaico_write_coalescer_take(&writes, t)) {
            assert(t == 30000u);
            break;
        }
        assert(t < 30000u);
    }
    /* The bound holds across the tick wrap. */
    mosaico_write_coalescer_mark(&writes, UINT32_MAX - 99u, 2000u, 10000u);
    for (uint32_t step = 0; step < 12u; step++) {
        const uint32_t t = UINT32_MAX - 99u + step * 1000u;
        mosaico_write_coalescer_mark(&writes, t, 2000u, 10000u);
    }
    assert(!mosaico_write_coalescer_take(&writes, 9899u));
    assert(mosaico_write_coalescer_take(&writes, 9900u));
    return 0;
}
