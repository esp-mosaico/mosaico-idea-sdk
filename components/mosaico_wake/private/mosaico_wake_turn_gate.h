#pragma once

#include <stdbool.h>

/* Admission policy for the turns the fetch task opens. The board publishes two
 * gates. The wake-word gate (mosaico_wake_set_voice_ready) arms WakeNet and
 * admits its detections and the experimental speech barge. The manual-turn
 * gate (mosaico_wake_set_manual_turn_ready) admits only a lock-key request. A
 * product may deny the wake word and still allow manual turns, so the manual
 * gate never arms the keyword detector. */

/* The gate that admits a new turn: a lock-key request uses the manual gate,
 * every detector the wake-word gate. */
static inline bool mosaico_wake_turn_gate_open(bool manual_request,
                                               bool voice_ready,
                                               bool manual_turn_ready)
{
    return manual_request ? manual_turn_ready : voice_ready;
}

/* WakeNet listens only behind the wake-word gate, and not while a turn or a
 * follow-up wait owns the frames or before the previous turn was
 * acknowledged. */
static inline bool mosaico_wake_wakenet_armed(bool voice_ready,
                                              bool turn_active,
                                              bool followup_pending,
                                              bool rearm_blocked)
{
    return voice_ready && !turn_active && !followup_pending && !rearm_blocked;
}
