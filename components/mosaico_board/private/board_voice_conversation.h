/**
 * State for one wake-word initiated, hands-free conversation.
 *
 * Callers serialize access to this helper. The generation token makes delayed
 * follow-up detector callbacks harmless after cancellation or a new session.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BOARD_VOICE_CONVERSATION_IDLE = 0,
    BOARD_VOICE_CONVERSATION_CAPTURE,
    BOARD_VOICE_CONVERSATION_RESPONSE,
    BOARD_VOICE_CONVERSATION_FOLLOWUP,
} board_voice_conversation_state_t;

typedef struct {
    board_voice_conversation_state_t state;
    uint32_t generation;
    bool spoken_response;
    int64_t hard_deadline_us;
} board_voice_conversation_t;

uint32_t board_voice_conversation_begin(
        board_voice_conversation_t *conversation,
        int64_t now_us,
        uint32_t max_seconds);
void board_voice_conversation_cancel(
        board_voice_conversation_t *conversation);
bool board_voice_conversation_capture_finished(
        board_voice_conversation_t *conversation);
bool board_voice_conversation_mark_spoken(
        board_voice_conversation_t *conversation);
bool board_voice_conversation_arm_followup(
        board_voice_conversation_t *conversation,
        int64_t now_us,
        uint32_t *generation_out);
bool board_voice_conversation_followup_speech(
        board_voice_conversation_t *conversation,
        uint32_t generation,
        int64_t now_us);
bool board_voice_conversation_followup_timeout(
        board_voice_conversation_t *conversation,
        uint32_t generation);
bool board_voice_conversation_active(
        const board_voice_conversation_t *conversation);

#ifdef __cplusplus
}
#endif
