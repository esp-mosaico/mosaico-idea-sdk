/* Session-task-only response lifecycle. Deadlines and observations are private;
 * decisions are non-consuming so failed close claims can retry next pass. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define MOSAICO_VOICE_RESPONSE_WAIT_US (15LL * 1000LL * 1000LL)
/* A silent or residual-echo turn may yield no server transcript. Bound the
 * initial receipt wait separately from the longer response window. */
#define MOSAICO_VOICE_RESPONSE_RECEIPT_US (6LL * 1000LL * 1000LL)

typedef struct mosaico_voice_response mosaico_voice_response_t;
typedef struct {
    bool tool_active;
    bool barrier_active;
    bool settling;
    uint32_t barrier_generation;
} mosaico_voice_response_view_t;
typedef enum {
    MOSAICO_RESPONSE_INPUT_TURN,
    MOSAICO_RESPONSE_INPUT_INTERRUPTED,
    MOSAICO_RESPONSE_INPUT_FOLLOWUP,
    MOSAICO_RESPONSE_INPUT_BARGE,
} mosaico_voice_response_input_t;
typedef enum {
    MOSAICO_RESPONSE_TOOL_UNCHANGED,
    MOSAICO_RESPONSE_TOOL_STARTED,
    MOSAICO_RESPONSE_TOOL_FINISHED,
} mosaico_voice_response_tool_t;
typedef enum {
    MOSAICO_RESPONSE_STOP_UNMATCHED,
    MOSAICO_RESPONSE_STOP_BARRIER_HELD,
    MOSAICO_RESPONSE_STOP_BARRIER_RELEASED,
    MOSAICO_RESPONSE_STOP_MATCHED,
} mosaico_voice_response_stop_t;
typedef enum {
    MOSAICO_RESPONSE_TTS_NONE,
    MOSAICO_RESPONSE_TTS_BARRIER_EXPIRED,
    MOSAICO_RESPONSE_TTS_FIRST_AUDIO_EXPIRED,
    MOSAICO_RESPONSE_TTS_SILENCE_FINISHED,
    MOSAICO_RESPONSE_TTS_DURATION_EXPIRED,
    MOSAICO_RESPONSE_TTS_AMBIGUOUS_EXPIRED,
} mosaico_voice_response_tts_due_t;
typedef enum {
    MOSAICO_RESPONSE_SETTLE_WAIT,
    MOSAICO_RESPONSE_SETTLE_READY,
    MOSAICO_RESPONSE_SETTLE_FORCED,
} mosaico_voice_response_settle_t;
enum {
    MOSAICO_RESPONSE_DUE_RECEIPT = 1u << 0,
    MOSAICO_RESPONSE_DUE_REPLY = 1u << 1,
    MOSAICO_RESPONSE_DUE_TOOL = 1u << 2,
};

esp_err_t mosaico_voice_response_create(mosaico_voice_response_t **out);
void mosaico_voice_response_destroy(mosaico_voice_response_t *response);
void mosaico_voice_response_reset(mosaico_voice_response_t *response);
mosaico_voice_response_view_t mosaico_voice_response_view(const mosaico_voice_response_t *response);
/* A queued turn consumes the prior drain; input kinds preserve the distinct
 * manual/realtime interruption lifecycles without exposing timer setters. */
void mosaico_voice_response_drain_finished(mosaico_voice_response_t *response);
void mosaico_voice_response_begin_input(mosaico_voice_response_t *response,
        mosaico_voice_response_input_t kind, int64_t now);
void mosaico_voice_response_await_reply(mosaico_voice_response_t *response,
        int64_t now, bool arm_abort_barrier);
void mosaico_voice_response_input_endpoint(mosaico_voice_response_t *response, int64_t now);
/* The first realtime turn may still carry speech after the local endpoint.
 * This never starts a new wait or admits a follow-up. */
void mosaico_voice_response_realtime_audio(mosaico_voice_response_t *response, int64_t now);
/* Receipt completion follows an admitted transcript or successful timeout
 * close claim. Tool activity alone does not complete transcript receipt. */
void mosaico_voice_response_receipt_finished(mosaico_voice_response_t *response);
void mosaico_voice_response_user_reply(mosaico_voice_response_t *response, int64_t now);
void mosaico_voice_response_assistant_text(mosaico_voice_response_t *response, bool speaking);
mosaico_voice_response_tool_t mosaico_voice_response_tool_activity(
        mosaico_voice_response_t *response, bool current_active,
        bool awaiting_reply, int64_t now);
void mosaico_voice_response_tts_started(mosaico_voice_response_t *response, int64_t now);
void mosaico_voice_response_audio_played(mosaico_voice_response_t *response, int64_t now);
void mosaico_voice_response_tts_finished(mosaico_voice_response_t *response,
        int64_t now, bool drain);
mosaico_voice_response_stop_t mosaico_voice_response_tts_stopped(
        mosaico_voice_response_t *response, uint32_t generation,
        uint32_t accepted_generation, bool speaking, bool wire_quiet, int64_t now);
bool mosaico_voice_response_stop_seen(const mosaico_voice_response_t *response, uint32_t generation);
void mosaico_voice_response_interrupt(mosaico_voice_response_t *response,
        uint32_t generation, bool response_in_flight, bool stop_quiet,
        bool realtime, int64_t now);
void mosaico_voice_response_release_barrier(mosaico_voice_response_t *response);
void mosaico_voice_response_arm_idle_barrier(mosaico_voice_response_t *response,
        bool input_idle, int64_t now);
/* Read-only evaluations, ordered by the coordinator as receipt -> reply ->
 * TTS -> settle. TTS returns its first eligible cause in protocol priority. */
unsigned mosaico_voice_response_due(const mosaico_voice_response_t *response, int64_t now);
mosaico_voice_response_tts_due_t mosaico_voice_response_tts_due(
        const mosaico_voice_response_t *response, int64_t now,
        bool speaking, bool downlink_idle);
mosaico_voice_response_settle_t mosaico_voice_response_settle_due(
        const mosaico_voice_response_t *response, int64_t now);
