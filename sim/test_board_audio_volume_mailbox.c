#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

#include "board_audio_volume_mailbox.h"

static void test_failed_apply_is_retained_for_retry(void)
{
    board_audio_volume_mailbox_t mailbox =
        BOARD_AUDIO_VOLUME_MAILBOX_INITIALIZER;
    board_audio_volume_mailbox_publish(&mailbox, 45);
    assert(board_audio_volume_mailbox_peek(&mailbox) == 45);
    assert(!board_audio_volume_mailbox_complete(&mailbox, 45, false));
    assert(board_audio_volume_mailbox_peek(&mailbox) == 45);
}

static void test_success_clears_only_the_applied_value(void)
{
    board_audio_volume_mailbox_t mailbox =
        BOARD_AUDIO_VOLUME_MAILBOX_INITIALIZER;
    board_audio_volume_mailbox_publish(&mailbox, 30);
    assert(board_audio_volume_mailbox_complete(&mailbox, 30, true));
    assert(board_audio_volume_mailbox_peek(&mailbox) ==
           BOARD_AUDIO_VOLUME_NONE);

    board_audio_volume_mailbox_publish(&mailbox, 60);
    board_audio_volume_mailbox_publish(&mailbox, 80);
    assert(!board_audio_volume_mailbox_complete(&mailbox, 60, true));
    assert(board_audio_volume_mailbox_peek(&mailbox) == 80);
    assert(board_audio_volume_mailbox_complete(&mailbox, 80, true));
    assert(board_audio_volume_mailbox_peek(&mailbox) ==
           BOARD_AUDIO_VOLUME_NONE);
}

static void test_new_value_bypasses_old_failure_backoff(void)
{
    board_audio_volume_retry_t retry =
        BOARD_AUDIO_VOLUME_RETRY_INITIALIZER;
    board_audio_volume_retry_failed(&retry, 45, 1250u);
    assert(board_audio_volume_retry_deferred(&retry, 45, 1100u));
    /* A newly published mute must not wait behind volume 45's failure. */
    assert(!board_audio_volume_retry_deferred(&retry, 0, 1100u));
    assert(!board_audio_volume_retry_deferred(&retry, 45, 1250u));
    board_audio_volume_retry_reset(&retry);
    assert(!board_audio_volume_retry_deferred(&retry, 45, 1100u));
}

int main(void)
{
    test_failed_apply_is_retained_for_retry();
    test_success_clears_only_the_applied_value();
    test_new_value_bypasses_old_failure_backoff();
    puts("board audio volume mailbox tests passed");
    return 0;
}
