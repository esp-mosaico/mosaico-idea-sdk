#pragma once

#include <stdbool.h>

/* The board turn mutex serializes these phase fields. An arbitrary-speech
 * detector is valid only while the response is both busy and explicitly
 * replaceable. This rejects a delayed detector callback after playback has
 * already reached READY. Wake-word events retain their existing idle and
 * speaking-phase admission behavior. */
static inline bool board_voice_wake_phase_allows(bool speech_barge,
                                                 bool voice_turn_busy,
                                                 bool wake_barge_allowed)
{
    if (speech_barge) {
        return voice_turn_busy && wake_barge_allowed;
    }
    return !voice_turn_busy || wake_barge_allowed;
}

/* What opened a hands-free turn: a WakeNet detection, arbitrary speech over a
 * reply (experimental), or the lock-key hold. */
typedef enum {
    BOARD_VOICE_WAKE_ORIGIN_KEYWORD = 0,
    BOARD_VOICE_WAKE_ORIGIN_SPEECH_BARGE,
    BOARD_VOICE_WAKE_ORIGIN_MANUAL,
} board_voice_wake_origin_t;

/* The product permission that governs a turn of this origin, and the
 * conversation it opens. The lock-key hold is a manual request; the detectors
 * run under the wake-word permission. */
static inline bool board_voice_wake_origin_allowed(
        board_voice_wake_origin_t origin,
        bool wake_allowed,
        bool manual_allowed)
{
    return origin == BOARD_VOICE_WAKE_ORIGIN_MANUAL ? manual_allowed
                                                    : wake_allowed;
}

typedef struct {
    bool wake;          /* WakeNet may listen and admit a detection. */
    bool speech_barge;  /* Arbitrary speech may replace the playing reply. */
    bool manual;        /* A lock-key request may open a turn. */
} board_voice_wake_gates_t;

/* The gates published to the wake pipeline. They share the phase, service and
 * turn-owner conditions and differ only in the product permission, so a
 * product that denies the wake word keeps WakeNet off and can still serve the
 * lock-key hold. voice_ready is the caller's view of whether XiaoZhi can accept
 * a new turn. */
static inline board_voice_wake_gates_t board_voice_wake_gates(
        bool voice_ready,
        bool voice_turn_busy,
        bool wake_barge_allowed,
        bool service_ready,
        bool owner_blocks,
        bool wake_allowed,
        bool manual_allowed)
{
    const bool phase_allows_wake =
            (voice_ready && !voice_turn_busy) || wake_barge_allowed;
    const bool open = phase_allows_wake && service_ready && !owner_blocks;
    const board_voice_wake_gates_t gates = {
        .wake = open && wake_allowed,
        .speech_barge = voice_turn_busy && wake_barge_allowed &&
                        open && wake_allowed,
        .manual = open && manual_allowed,
    };
    return gates;
}
