#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "board_voice_conversation.h"

#define SECOND_US 1000000LL
#define SESSION_SECONDS 180u

static void finish_spoken_response(board_voice_conversation_t *conversation)
{
    assert(board_voice_conversation_capture_finished(conversation));
    assert(board_voice_conversation_mark_spoken(conversation));
}

static void test_two_followup_rounds(void)
{
    board_voice_conversation_t conversation = {0};
    const int64_t started_us = 3 * SECOND_US;
    const uint32_t initial_generation = board_voice_conversation_begin(
        &conversation, started_us, SESSION_SECONDS);

    assert(initial_generation != 0);
    assert(board_voice_conversation_active(&conversation));
    assert(conversation.state == BOARD_VOICE_CONVERSATION_CAPTURE);
    assert(conversation.hard_deadline_us ==
           started_us + SESSION_SECONDS * SECOND_US);

    finish_spoken_response(&conversation);
    uint32_t first_followup = 0;
    assert(board_voice_conversation_arm_followup(
        &conversation, 5 * SECOND_US, &first_followup));
    assert(first_followup != 0 && first_followup != initial_generation);
    assert(conversation.state == BOARD_VOICE_CONVERSATION_FOLLOWUP);
    assert(board_voice_conversation_followup_speech(
        &conversation, first_followup, 6 * SECOND_US));

    finish_spoken_response(&conversation);
    uint32_t second_followup = 0;
    assert(board_voice_conversation_arm_followup(
        &conversation, 20 * SECOND_US, &second_followup));
    assert(second_followup != 0 && second_followup != first_followup);
    assert(board_voice_conversation_followup_speech(
        &conversation, second_followup, 21 * SECOND_US));
    assert(conversation.state == BOARD_VOICE_CONVERSATION_CAPTURE);
    assert(conversation.hard_deadline_us ==
           started_us + SESSION_SECONDS * SECOND_US);
}

static void test_no_spoken_response_does_not_rearm(void)
{
    board_voice_conversation_t conversation = {0};
    uint32_t followup = 0xfeedu;

    board_voice_conversation_begin(&conversation, 0, SESSION_SECONDS);
    assert(board_voice_conversation_capture_finished(&conversation));
    assert(!board_voice_conversation_arm_followup(
        &conversation, SECOND_US, &followup));
    assert(followup == 0xfeedu);
    assert(conversation.state == BOARD_VOICE_CONVERSATION_RESPONSE);
}

static void test_followup_timeout_ends_session(void)
{
    board_voice_conversation_t conversation = {0};
    uint32_t followup = 0;

    board_voice_conversation_begin(&conversation, 0, SESSION_SECONDS);
    finish_spoken_response(&conversation);
    assert(board_voice_conversation_arm_followup(
        &conversation, SECOND_US, &followup));
    const uint32_t armed_generation = conversation.generation;
    assert(board_voice_conversation_followup_timeout(
        &conversation, followup));
    assert(!board_voice_conversation_active(&conversation));
    assert(conversation.state == BOARD_VOICE_CONVERSATION_IDLE);
    assert(conversation.generation != armed_generation);
    assert(conversation.hard_deadline_us == 0);
}

static void test_stale_followup_token_is_ignored(void)
{
    board_voice_conversation_t conversation = {0};
    uint32_t stale_followup = 0;
    uint32_t current_followup = 0;

    board_voice_conversation_begin(&conversation, 0, SESSION_SECONDS);
    finish_spoken_response(&conversation);
    assert(board_voice_conversation_arm_followup(
        &conversation, SECOND_US, &stale_followup));
    board_voice_conversation_cancel(&conversation);

    board_voice_conversation_begin(&conversation, 2 * SECOND_US,
                                   SESSION_SECONDS);
    finish_spoken_response(&conversation);
    assert(board_voice_conversation_arm_followup(
        &conversation, 3 * SECOND_US, &current_followup));
    assert(stale_followup != current_followup);
    assert(!board_voice_conversation_followup_speech(
        &conversation, stale_followup, 4 * SECOND_US));
    assert(!board_voice_conversation_followup_timeout(
        &conversation, stale_followup));
    assert(conversation.state == BOARD_VOICE_CONVERSATION_FOLLOWUP);
    assert(conversation.generation == current_followup);
}

static void test_explicit_cancel_invalidates_pending_followup(void)
{
    board_voice_conversation_t conversation = {0};
    uint32_t pending_followup = 0;

    board_voice_conversation_begin(&conversation, 0, SESSION_SECONDS);
    finish_spoken_response(&conversation);
    assert(board_voice_conversation_arm_followup(
        &conversation, SECOND_US, &pending_followup));
    const uint32_t pending_generation = conversation.generation;

    board_voice_conversation_cancel(&conversation);
    assert(!board_voice_conversation_active(&conversation));
    assert(conversation.state == BOARD_VOICE_CONVERSATION_IDLE);
    assert(conversation.generation != pending_generation);
    assert(!board_voice_conversation_followup_speech(
        &conversation, pending_followup, 2 * SECOND_US));
    assert(!board_voice_conversation_followup_timeout(
        &conversation, pending_followup));
}

static void test_wake_barge_replaces_response_with_new_conversation(void)
{
    board_voice_conversation_t conversation = {0};
    const uint32_t first_generation = board_voice_conversation_begin(
        &conversation, 0, SESSION_SECONDS);
    finish_spoken_response(&conversation);
    const int64_t first_deadline_us = conversation.hard_deadline_us;

    /* A wake phrase during TTS starts a separate hands-free conversation. */
    const uint32_t replacement_generation = board_voice_conversation_begin(
        &conversation, 10 * SECOND_US, SESSION_SECONDS);
    assert(replacement_generation != first_generation);
    assert(conversation.state == BOARD_VOICE_CONVERSATION_CAPTURE);
    assert(!conversation.spoken_response);
    assert(conversation.hard_deadline_us ==
           (10 + SESSION_SECONDS) * SECOND_US);
    assert(conversation.hard_deadline_us > first_deadline_us);
}

static void test_hard_deadline_is_exclusive(void)
{
    board_voice_conversation_t before_deadline = {0};
    board_voice_conversation_t at_deadline = {0};
    uint32_t followup = 0;
    const int64_t deadline_us = SESSION_SECONDS * SECOND_US;

    board_voice_conversation_begin(&before_deadline, 0, SESSION_SECONDS);
    finish_spoken_response(&before_deadline);
    assert(board_voice_conversation_arm_followup(
        &before_deadline, deadline_us - 1, &followup));
    assert(!board_voice_conversation_followup_speech(
        &before_deadline, followup, deadline_us));
    assert(before_deadline.state == BOARD_VOICE_CONVERSATION_FOLLOWUP);

    board_voice_conversation_begin(&at_deadline, 0, SESSION_SECONDS);
    finish_spoken_response(&at_deadline);
    followup = 0;
    assert(!board_voice_conversation_arm_followup(
        &at_deadline, deadline_us, &followup));
    assert(at_deadline.state == BOARD_VOICE_CONVERSATION_RESPONSE);
}

static void test_generation_wrap_skips_zero(void)
{
    board_voice_conversation_t conversation = {
        .state = BOARD_VOICE_CONVERSATION_IDLE,
        .generation = UINT32_MAX,
    };

    assert(board_voice_conversation_begin(
        &conversation, 0, SESSION_SECONDS) == 1);
    assert(conversation.generation == 1);

    conversation.generation = UINT32_MAX;
    board_voice_conversation_cancel(&conversation);
    assert(conversation.generation == 1);

    conversation.generation = UINT32_MAX - 1u;
    assert(board_voice_conversation_begin(
        &conversation, 0, SESSION_SECONDS) == 1);

    conversation.generation = INT32_MAX - 1u;
    assert(board_voice_conversation_begin(
        &conversation, 0, SESSION_SECONDS) == INT32_MAX);
    assert(board_voice_conversation_begin(
        &conversation, 0, SESSION_SECONDS) == 1);
}

int main(void)
{
    test_two_followup_rounds();
    test_no_spoken_response_does_not_rearm();
    test_followup_timeout_ends_session();
    test_stale_followup_token_is_ignored();
    test_explicit_cancel_invalidates_pending_followup();
    test_wake_barge_replaces_response_with_new_conversation();
    test_hard_deadline_is_exclusive();
    test_generation_wrap_skips_zero();
    puts("board voice conversation tests passed");
    return 0;
}
