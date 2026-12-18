/* Owns: the vibration motor's pattern renderer (migrated from Vibe Mode).
 * Uses esp_timer for microsecond-accurate pulse durations (so 10 ms ticks are
 * never stretched by UI frame render times) and registers a system shutdown
 * handler so the motor cannot remain active across esp_restart(). */
#include "board_internal.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "bsp/motor.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mosaico_haptic.h"
#include "mosaico_spec.h"

static const char *TAG = "mosaico_board";

#define HAPTIC_OFF_RETRY_MS 40u
#define HAPTIC_OFF_RETRY_LIMIT 6u

typedef struct {
    uint8_t strength_pct;
    uint8_t steps[3]; /* [0]=on_ms, [1]=gap_ms, [2]=second_on_ms */
} haptic_pattern_t;

/* Vibe Mode haptic patterns:
 * - TICK:   single crisp 10 ms pulse at 100% drive
 * - CLICK:  24 ms pulse at 100% drive
 * - DOUBLE: 14 ms on, 45 ms gap, 14 ms on
 * - ALERT:  40 ms on, 60 ms gap, 40 ms on */
static const haptic_pattern_t PATTERNS[MOSAICO_HAPTIC_COUNT] = {
    [MOSAICO_HAPTIC_TICK] = {
        MOSAICO_SPEC_HAPTIC_TICK_PCT,
        { MOSAICO_SPEC_HAPTIC_TICK_MS, 0, 0 },
    },
    [MOSAICO_HAPTIC_CLICK] = {
        MOSAICO_SPEC_HAPTIC_CLICK_PCT,
        { MOSAICO_SPEC_HAPTIC_CLICK_MS, 0, 0 },
    },
    [MOSAICO_HAPTIC_DOUBLE] = {
        MOSAICO_SPEC_HAPTIC_DOUBLE_PCT,
        {
            MOSAICO_SPEC_HAPTIC_DOUBLE_MS,
            MOSAICO_SPEC_HAPTIC_DOUBLE_GAP_MS,
            MOSAICO_SPEC_HAPTIC_DOUBLE_MS,
        },
    },
    [MOSAICO_HAPTIC_ALERT] = {
        MOSAICO_SPEC_HAPTIC_ALERT_PCT,
        {
            MOSAICO_SPEC_HAPTIC_ALERT_MS,
            MOSAICO_SPEC_HAPTIC_ALERT_GAP_MS,
            MOSAICO_SPEC_HAPTIC_ALERT_MS,
        },
    },
};

static StaticSemaphore_t s_motor_lock_storage;
static SemaphoreHandle_t s_motor_lock;
static esp_timer_handle_t s_motor_timer;
static bool s_motor_ready;
static bool s_motor_failed;
static bool s_motor_shutdown;
static uint8_t s_active_pattern;
static uint8_t s_active_step;

static _Atomic bool s_off_retry_pending;
static uint8_t s_off_retries_left;
static uint32_t s_off_retry_ms;

static bool motor_write_on(uint8_t strength_pct)
{
    if (s_motor_failed || s_motor_shutdown) return false;
    esp_err_t err = bsp_motor_set_strength(strength_pct);
    if (err != ESP_OK) {
        s_motor_failed = true;
        ESP_LOGW(TAG, "Haptic motor unavailable, disabling: %s",
                 esp_err_to_name(err));
        return false;
    }
    return true;
}

static bool motor_write_off(void)
{
    esp_err_t err = bsp_motor_set_strength(0);
    if (err != ESP_OK) {
        if (!s_motor_failed) {
            ESP_LOGW(TAG, "Haptic motor OFF failed; retrying: %s",
                     esp_err_to_name(err));
        }
        s_motor_failed = true;
        return false;
    }
    s_motor_failed = false;
    return true;
}

static void arm_off_retries(void)
{
    s_off_retries_left = HAPTIC_OFF_RETRY_LIMIT;
    s_off_retry_ms = 0u;
    atomic_store_explicit(&s_off_retry_pending, true, memory_order_release);
}

static void motor_shutdown_handler(void)
{
    if (s_motor_lock == NULL) return;
    xSemaphoreTake(s_motor_lock, portMAX_DELAY);
    s_motor_shutdown = true;
    if (s_motor_timer != NULL) {
        (void)esp_timer_stop(s_motor_timer);
    }
    (void)bsp_motor_set_strength(0);
    xSemaphoreGive(s_motor_lock);
}

static void motor_timer_step(void *ctx)
{
    (void)ctx;
    if (s_motor_lock == NULL) return;
    xSemaphoreTake(s_motor_lock, portMAX_DELAY);
    if (s_motor_shutdown) {
        xSemaphoreGive(s_motor_lock);
        return;
    }
    const haptic_pattern_t *pat = &PATTERNS[s_active_pattern];
    const uint8_t step = ++s_active_step;
    const uint8_t duration_ms = step < 3u ? pat->steps[step] : 0u;
    const bool turn_on = (duration_ms != 0u) && ((step & 1u) == 0u);
    if (turn_on) {
        if (motor_write_on(pat->strength_pct)) {
            (void)esp_timer_start_once(s_motor_timer,
                                       (uint64_t)duration_ms * 1000ULL);
        } else {
            (void)motor_write_off();
        }
    } else {
        if (!motor_write_off()) {
            arm_off_retries();
        } else if (duration_ms != 0u) {
            (void)esp_timer_start_once(s_motor_timer,
                                       (uint64_t)duration_ms * 1000ULL);
        }
    }
    xSemaphoreGive(s_motor_lock);
}

static bool ensure_motor_ready(void)
{
    if (s_motor_lock == NULL) {
        s_motor_lock = xSemaphoreCreateMutexStatic(&s_motor_lock_storage);
        if (s_motor_lock == NULL) return false;
    }
    if (s_motor_ready) return true;
    if (s_motor_failed) return false;
    if (bsp_motor_init() != ESP_OK) {
        s_motor_failed = true;
        return false;
    }
    const esp_timer_create_args_t timer_args = {
        .callback = motor_timer_step,
        .name = "vibe_haptic",
    };
    if (esp_timer_create(&timer_args, &s_motor_timer) != ESP_OK) {
        s_motor_failed = true;
        return false;
    }
    (void)esp_register_shutdown_handler(motor_shutdown_handler);
    s_motor_ready = true;
    return true;
}

void board_haptic_post(uint8_t pattern)
{
    if (pattern >= (uint8_t)MOSAICO_HAPTIC_COUNT) return;
    if (!ensure_motor_ready()) return;
    if (xSemaphoreTake(s_motor_lock, pdMS_TO_TICKS(5)) != pdTRUE) return;
    if (!s_motor_shutdown &&
        !atomic_load_explicit(&s_off_retry_pending, memory_order_acquire)) {
        (void)esp_timer_stop(s_motor_timer);
        s_active_pattern = pattern;
        s_active_step = 0u;
        const haptic_pattern_t *pat = &PATTERNS[pattern];
        if (motor_write_on(pat->strength_pct)) {
            (void)esp_timer_start_once(s_motor_timer,
                                       (uint64_t)pat->steps[0] * 1000ULL);
        } else {
            (void)motor_write_off();
        }
    }
    xSemaphoreGive(s_motor_lock);
}

void board_haptic_tick(uint32_t now_ms)
{
    if (!atomic_load_explicit(&s_off_retry_pending, memory_order_acquire)) {
        return;
    }
    if (s_motor_lock == NULL ||
        xSemaphoreTake(s_motor_lock, 0) != pdTRUE) {
        return;
    }
    if (s_off_retry_ms != 0u && (int32_t)(now_ms - s_off_retry_ms) < 0) {
        xSemaphoreGive(s_motor_lock);
        return;
    }
    if (motor_write_off()) {
        s_off_retries_left = 0u;
        atomic_store_explicit(&s_off_retry_pending, false,
                              memory_order_release);
    } else if (--s_off_retries_left == 0u) {
        atomic_store_explicit(&s_off_retry_pending, false,
                              memory_order_release);
        ESP_LOGE(TAG, "Haptic motor OFF retry limit reached");
    } else {
        s_off_retry_ms = now_ms + HAPTIC_OFF_RETRY_MS;
    }
    xSemaphoreGive(s_motor_lock);
}

void board_haptic_stop(void)
{
    if (s_motor_lock == NULL) {
        s_motor_lock = xSemaphoreCreateMutexStatic(&s_motor_lock_storage);
        if (s_motor_lock == NULL) return;
    }
    xSemaphoreTake(s_motor_lock, portMAX_DELAY);
    if (s_motor_timer != NULL) {
        (void)esp_timer_stop(s_motor_timer);
    }
    s_active_step = 3u;
    if (motor_write_off()) {
        s_off_retries_left = 0u;
        atomic_store_explicit(&s_off_retry_pending, false,
                              memory_order_release);
    } else {
        arm_off_retries();
    }
    xSemaphoreGive(s_motor_lock);
}
