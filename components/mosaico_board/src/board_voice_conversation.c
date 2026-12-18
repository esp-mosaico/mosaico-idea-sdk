/* Owns: the state of one hands-free conversation (capture, response,
 * follow-up) for the board's voice turn arbiter; plain C.
 * Tested by: board_voice_conversation, board_voice_manual_turn (compile it),
 * voice_source_contracts, voice_realtime_followup_state,
 * board_source_contracts. */
#include "board_voice_conversation.h"

#include <limits.h>
#include <stddef.h>

static uint32_t next_generation(uint32_t generation)
{
    generation++;
    return generation == 0 || generation > INT32_MAX ? 1 : generation;
}

uint32_t board_voice_conversation_begin(
        board_voice_conversation_t *conversation,
        int64_t now_us,
        uint32_t max_seconds)
{
    if (conversation == NULL) return 0;

    conversation->generation = next_generation(conversation->generation);
    conversation->state = BOARD_VOICE_CONVERSATION_CAPTURE;
    conversation->spoken_response = false;

    const int64_t duration_us = (int64_t)max_seconds * 1000000LL;
    conversation->hard_deadline_us =
        now_us > INT64_MAX - duration_us ? INT64_MAX : now_us + duration_us;
    return conversation->generation;
}

void board_voice_conversation_cancel(
        board_voice_conversation_t *conversation)
{
    if (conversation == NULL) return;

    conversation->generation = next_generation(conversation->generation);
    conversation->state = BOARD_VOICE_CONVERSATION_IDLE;
    conversation->spoken_response = false;
    conversation->hard_deadline_us = 0;
}

bool board_voice_conversation_capture_finished(
        board_voice_conversation_t *conversation)
{
    if (conversation == NULL ||
        conversation->state != BOARD_VOICE_CONVERSATION_CAPTURE) {
        return false;
    }

    conversation->state = BOARD_VOICE_CONVERSATION_RESPONSE;
    conversation->spoken_response = false;
    return true;
}

bool board_voice_conversation_mark_spoken(
        board_voice_conversation_t *conversation)
{
    if (conversation == NULL ||
        conversation->state != BOARD_VOICE_CONVERSATION_RESPONSE) {
        return false;
    }

    conversation->spoken_response = true;
    return true;
}

bool board_voice_conversation_arm_followup(
        board_voice_conversation_t *conversation,
        int64_t now_us,
        uint32_t *generation_out)
{
    if (conversation == NULL || generation_out == NULL ||
        conversation->state != BOARD_VOICE_CONVERSATION_RESPONSE ||
        !conversation->spoken_response ||
        now_us >= conversation->hard_deadline_us) {
        return false;
    }

    conversation->generation = next_generation(conversation->generation);
    conversation->state = BOARD_VOICE_CONVERSATION_FOLLOWUP;
    conversation->spoken_response = false;
    *generation_out = conversation->generation;
    return true;
}

bool board_voice_conversation_followup_speech(
        board_voice_conversation_t *conversation,
        uint32_t generation,
        int64_t now_us)
{
    if (conversation == NULL || generation == 0 ||
        conversation->state != BOARD_VOICE_CONVERSATION_FOLLOWUP ||
        conversation->generation != generation ||
        now_us >= conversation->hard_deadline_us) {
        return false;
    }

    conversation->state = BOARD_VOICE_CONVERSATION_CAPTURE;
    conversation->spoken_response = false;
    return true;
}

bool board_voice_conversation_followup_timeout(
        board_voice_conversation_t *conversation,
        uint32_t generation)
{
    if (conversation == NULL || generation == 0 ||
        conversation->state != BOARD_VOICE_CONVERSATION_FOLLOWUP ||
        conversation->generation != generation) {
        return false;
    }

    board_voice_conversation_cancel(conversation);
    return true;
}

bool board_voice_conversation_active(
        const board_voice_conversation_t *conversation)
{
    return conversation != NULL &&
           conversation->state != BOARD_VOICE_CONVERSATION_IDLE;
}
