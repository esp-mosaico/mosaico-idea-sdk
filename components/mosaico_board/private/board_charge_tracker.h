#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BOARD_CHARGE_WINDOW_SAMPLES 7u

typedef struct {
    int8_t samples[BOARD_CHARGE_WINDOW_SAMPLES];
    uint8_t count;
    uint8_t write_index;
    uint8_t rising_windows;
    uint8_t falling_windows;
    bool charging;
} board_charge_tracker_t;

static inline int8_t board_charge_median3(int8_t a, int8_t b, int8_t c)
{
    if (a > b) { int8_t t = a; a = b; b = t; }
    if (b > c) { int8_t t = b; b = c; c = t; }
    if (a > b) { int8_t t = a; a = b; b = t; }
    return b;
}

/* Seven samples at an eight-second cadence span about 48 seconds. Two
 * consecutive rising/falling windows provide confirmation within about one
 * minute while rejecting one-sample fuel-gauge jitter. Once charging is
 * confirmed, a flat full-battery trace keeps that state; only a confirmed
 * downward trend clears it. */
static inline bool board_charge_tracker_update(board_charge_tracker_t *tracker,
                                                int percent)
{
    if (tracker == NULL || percent < 0 || percent > 100) {
        return tracker != NULL && tracker->charging;
    }

    tracker->samples[tracker->write_index] = (int8_t)percent;
    tracker->write_index = (uint8_t)((tracker->write_index + 1u) %
                                     BOARD_CHARGE_WINDOW_SAMPLES);
    if (tracker->count < BOARD_CHARGE_WINDOW_SAMPLES) tracker->count++;
    if (tracker->count < BOARD_CHARGE_WINDOW_SAMPLES) return tracker->charging;

    int8_t ordered[BOARD_CHARGE_WINDOW_SAMPLES];
    for (uint8_t i = 0; i < BOARD_CHARGE_WINDOW_SAMPLES; i++) {
        ordered[i] = tracker->samples[(tracker->write_index + i) %
                                      BOARD_CHARGE_WINDOW_SAMPLES];
    }
    int8_t early = board_charge_median3(ordered[0], ordered[1], ordered[2]);
    int8_t late = board_charge_median3(ordered[4], ordered[5], ordered[6]);
    bool rising = late >= early + 1;
    bool falling = early >= late + 1;

    if (!tracker->charging) {
        tracker->falling_windows = 0;
        tracker->rising_windows = rising
                ? (uint8_t)(tracker->rising_windows + 1u) : 0;
        if (tracker->rising_windows >= 2u) {
            tracker->charging = true;
            tracker->rising_windows = 0;
        }
    } else {
        tracker->rising_windows = 0;
        tracker->falling_windows = falling
                ? (uint8_t)(tracker->falling_windows + 1u) : 0;
        if (tracker->falling_windows >= 2u) {
            tracker->charging = false;
            tracker->falling_windows = 0;
        }
    }
    return tracker->charging;
}
