#include <assert.h>
#include <stdbool.h>

#include "board_charge_tracker.h"

static bool feed(board_charge_tracker_t *tracker, const int *samples, int count)
{
    bool result = false;
    for (int i = 0; i < count; i++) {
        result = board_charge_tracker_update(tracker, samples[i]);
    }
    return result;
}

int main(void)
{
    board_charge_tracker_t tracker = {0};
    const int noisy_flat[] = {50, 50, 51, 50, 50, 50, 50, 50, 50};
    assert(!feed(&tracker, noisy_flat,
                 (int)(sizeof(noisy_flat) / sizeof(noisy_flat[0]))));

    tracker = (board_charge_tracker_t){0};
    const int rising[] = {50, 50, 50, 50, 50, 51, 51, 51};
    assert(feed(&tracker, rising, (int)(sizeof(rising) / sizeof(rising[0]))));
    const int full_flat[] = {51, 51, 51, 51, 51, 51, 51, 51};
    assert(feed(&tracker, full_flat,
                (int)(sizeof(full_flat) / sizeof(full_flat[0]))));

    const int falling[] = {51, 51, 51, 51, 50, 50, 50, 50};
    assert(!feed(&tracker, falling,
                 (int)(sizeof(falling) / sizeof(falling[0]))));
    assert(!board_charge_tracker_update(&tracker, -1));
    return 0;
}
