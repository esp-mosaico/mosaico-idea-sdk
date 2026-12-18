/**
 * Latest-value mailbox for asynchronous speaker-volume convergence.
 *
 * A successful consumer clears only the value it actually applied. A failed
 * codec write retains that value for retry, and a concurrent newer publish is
 * never overwritten by completion of an older write.
 */
#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>

#define BOARD_AUDIO_VOLUME_NONE (-1)

typedef struct {
    _Atomic int pending;
} board_audio_volume_mailbox_t;

typedef struct {
    bool waiting;
    int failed_value;
    uint32_t retry_after;
} board_audio_volume_retry_t;

#define BOARD_AUDIO_VOLUME_MAILBOX_INITIALIZER \
    { .pending = ATOMIC_VAR_INIT(BOARD_AUDIO_VOLUME_NONE) }
#define BOARD_AUDIO_VOLUME_RETRY_INITIALIZER \
    { .waiting = false, .failed_value = BOARD_AUDIO_VOLUME_NONE, \
      .retry_after = 0u }

static inline void board_audio_volume_mailbox_publish(
    board_audio_volume_mailbox_t *mailbox, int volume)
{
    atomic_store_explicit(&mailbox->pending, volume, memory_order_release);
}

static inline int board_audio_volume_mailbox_peek(
    const board_audio_volume_mailbox_t *mailbox)
{
    return atomic_load_explicit(&mailbox->pending, memory_order_acquire);
}

static inline bool board_audio_volume_mailbox_complete(
    board_audio_volume_mailbox_t *mailbox, int applied, bool succeeded)
{
    if (!succeeded) return false;
    int expected = applied;
    return atomic_compare_exchange_strong_explicit(
        &mailbox->pending, &expected, BOARD_AUDIO_VOLUME_NONE,
        memory_order_acq_rel, memory_order_acquire);
}

static inline void board_audio_volume_mailbox_reset(
    board_audio_volume_mailbox_t *mailbox)
{
    atomic_store_explicit(&mailbox->pending, BOARD_AUDIO_VOLUME_NONE,
                          memory_order_release);
}

static inline bool board_audio_volume_retry_deferred(
    const board_audio_volume_retry_t *retry, int pending, uint32_t now)
{
    return retry->waiting && retry->failed_value == pending &&
           (int32_t)(now - retry->retry_after) < 0;
}

static inline void board_audio_volume_retry_failed(
    board_audio_volume_retry_t *retry, int failed_value,
    uint32_t retry_after)
{
    retry->waiting = true;
    retry->failed_value = failed_value;
    retry->retry_after = retry_after;
}

static inline void board_audio_volume_retry_reset(
    board_audio_volume_retry_t *retry)
{
    retry->waiting = false;
    retry->failed_value = BOARD_AUDIO_VOLUME_NONE;
    retry->retry_after = 0u;
}
