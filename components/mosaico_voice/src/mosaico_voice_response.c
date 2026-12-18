#include "mosaico_voice_response.h"
#include <string.h>
#include "esp_heap_caps.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

/* A tool may start near the ordinary reply deadline. Give execution and
 * completion bounded windows, capped per turn so a missing completion signal
 * cannot retain the audio lease indefinitely. */
#define VOICE_MCP_ACTIVITY_TIMEOUT_US (15LL * 1000LL * 1000LL)
#define VOICE_MCP_RESULT_TIMEOUT_US (15LL * 1000LL * 1000LL)
#define VOICE_MCP_TURN_MAX_US (45LL * 1000LL * 1000LL)
#define VOICE_TTS_DRAIN_US (400LL * 1000LL)
#define VOICE_RESPONSE_SETTLE_MAX_US (3LL * 1000LL * 1000LL)
#define VOICE_TTS_ABORT_BARRIER_US (450LL * 1000LL)
#define VOICE_TTS_AMBIGUOUS_DRAIN_US (3LL * 1000LL * 1000LL)
#define VOICE_TTS_MAX_US (60LL * 1000LL * 1000LL)
#define VOICE_TTS_FIRST_AUDIO_US (6LL * 1000LL * 1000LL)
#define VOICE_TTS_END_SILENCE_US (2500LL * 1000LL)

struct mosaico_voice_response {
    bool mcp_activity_active;
    bool tts_abort_barrier_active;
    bool tts_assistant_text_seen;
    bool tts_audio_seen;
    uint32_t tts_abort_barrier_generation;
    uint32_t tts_recent_stop_generation;
    int64_t response_deadline_us;
    int64_t stt_deadline_us;
    int64_t initial_receipt_limit_us;
    int64_t mcp_activity_deadline_us;
    int64_t mcp_turn_deadline_us;
    int64_t response_settle_due_us;
    int64_t tts_deadline_us;
    int64_t tts_first_audio_deadline_us;
    int64_t tts_last_audio_us;
    int64_t tts_abort_barrier_deadline_us;
    int64_t tts_ambiguous_stop_due_us;
};

esp_err_t mosaico_voice_response_create(mosaico_voice_response_t **out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = heap_caps_calloc(1, sizeof(**out), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return *out == NULL ? ESP_ERR_NO_MEM : ESP_OK;
}

void mosaico_voice_response_destroy(mosaico_voice_response_t *response)
{
    heap_caps_free(response);
}

void mosaico_voice_response_reset(mosaico_voice_response_t *response)
{
    memset(response, 0, sizeof(*response));
}

mosaico_voice_response_view_t mosaico_voice_response_view(const mosaico_voice_response_t *r)
{
    return (mosaico_voice_response_view_t) {
        .tool_active = r->mcp_activity_active,
        .barrier_active = r->tts_abort_barrier_active,
        .settling = r->response_settle_due_us != 0,
        .barrier_generation = r->tts_abort_barrier_generation,
    };
}

void mosaico_voice_response_drain_finished(mosaico_voice_response_t *r)
{
    r->response_settle_due_us = 0;
}

static void voice_response_clear_wait(mosaico_voice_response_t *r)
{
    r->stt_deadline_us = 0;
    r->initial_receipt_limit_us = 0;
    r->response_deadline_us = 0;
    r->mcp_turn_deadline_us = 0;
    r->mcp_activity_deadline_us = 0;
    r->mcp_activity_active = false;
}

void mosaico_voice_response_begin_input(mosaico_voice_response_t *r,
        mosaico_voice_response_input_t kind, int64_t now)
{
    r->stt_deadline_us = 0;
    r->initial_receipt_limit_us = 0;
    r->response_deadline_us = 0;
    if (kind == MOSAICO_RESPONSE_INPUT_FOLLOWUP || kind == MOSAICO_RESPONSE_INPUT_BARGE) {
        voice_response_clear_wait(r);
    }
    if (kind == MOSAICO_RESPONSE_INPUT_FOLLOWUP) {
        return;
    }
    r->tts_deadline_us = 0;
    r->tts_ambiguous_stop_due_us = 0;
    r->response_settle_due_us = kind == MOSAICO_RESPONSE_INPUT_INTERRUPTED
            ? now + VOICE_TTS_DRAIN_US : 0;
    if (kind == MOSAICO_RESPONSE_INPUT_BARGE) {
        r->tts_first_audio_deadline_us = 0;
        r->tts_last_audio_us = 0;
    }
}

void mosaico_voice_response_await_reply(mosaico_voice_response_t *r,
        int64_t now, bool arm_abort_barrier)
{
    r->response_deadline_us = now + MOSAICO_VOICE_RESPONSE_WAIT_US;
    r->stt_deadline_us = now + MOSAICO_VOICE_RESPONSE_RECEIPT_US;
    r->initial_receipt_limit_us = now + 12LL * 1000LL * 1000LL;
    r->mcp_turn_deadline_us = now + VOICE_MCP_TURN_MAX_US;
    r->mcp_activity_deadline_us = 0;
    r->mcp_activity_active = false;
    if (arm_abort_barrier && r->tts_abort_barrier_active) {
        r->tts_abort_barrier_deadline_us = now + VOICE_TTS_ABORT_BARRIER_US;
    }
}

void mosaico_voice_response_input_endpoint(mosaico_voice_response_t *r, int64_t now)
{
    if (r->response_deadline_us == 0 && r->stt_deadline_us == 0) {
        r->stt_deadline_us = now + MOSAICO_VOICE_RESPONSE_RECEIPT_US;
    }
}

void mosaico_voice_response_realtime_audio(mosaico_voice_response_t *r, int64_t now)
{
    /* Leave three seconds for the server to finish recognition. Never
     * revive an expired wait or move the reply, tool or conversation caps. */
    if (r->stt_deadline_us <= now || !r->response_deadline_us ||
            !r->initial_receipt_limit_us || r->mcp_activity_active) return;
    int64_t until = now + 3LL * 1000LL * 1000LL;
    if (until > r->initial_receipt_limit_us) until = r->initial_receipt_limit_us;
    if (until > r->stt_deadline_us) r->stt_deadline_us = until;
}

void mosaico_voice_response_receipt_finished(mosaico_voice_response_t *r)
{
    r->stt_deadline_us = 0;
}

void mosaico_voice_response_user_reply(mosaico_voice_response_t *r, int64_t now)
{
    r->response_deadline_us = now + MOSAICO_VOICE_RESPONSE_WAIT_US;
    r->mcp_turn_deadline_us = now + VOICE_MCP_TURN_MAX_US;
}

void mosaico_voice_response_assistant_text(mosaico_voice_response_t *r, bool speaking)
{
    r->stt_deadline_us = 0;
    if (speaking) {
        r->tts_assistant_text_seen = true;
    }
}

static int64_t voice_response_bound_mcp(const mosaico_voice_response_t *r, int64_t candidate)
{
    return r->mcp_turn_deadline_us != 0 && candidate > r->mcp_turn_deadline_us
            ? r->mcp_turn_deadline_us : candidate;
}

mosaico_voice_response_tool_t mosaico_voice_response_tool_activity(
        mosaico_voice_response_t *r, bool current_active, bool awaiting_reply, int64_t now)
{
    /* XiaoZhi can send TTS START before its tool calls. Until the first PCM,
     * give those calls the same bounded result window as an ordinary reply;
     * otherwise the six-second audio guard cancels a successful tool chain. */
    if (!r->tts_audio_seen && r->tts_first_audio_deadline_us != 0) {
        if (current_active && !r->mcp_activity_active) {
            r->mcp_activity_active = true;
            r->tts_first_audio_deadline_us = voice_response_bound_mcp(
                    r, now + VOICE_MCP_ACTIVITY_TIMEOUT_US);
            return MOSAICO_RESPONSE_TOOL_STARTED;
        }
        if (!current_active && r->mcp_activity_active) {
            r->mcp_activity_active = false;
            r->tts_first_audio_deadline_us = voice_response_bound_mcp(
                    r, now + VOICE_MCP_RESULT_TIMEOUT_US);
            return MOSAICO_RESPONSE_TOOL_FINISHED;
        }
        return MOSAICO_RESPONSE_TOOL_UNCHANGED;
    }
    if (current_active && awaiting_reply) {
        if (r->mcp_activity_active) {
            return MOSAICO_RESPONSE_TOOL_UNCHANGED;
        }
        r->mcp_activity_active = true;
        r->mcp_activity_deadline_us = voice_response_bound_mcp(r, now + VOICE_MCP_ACTIVITY_TIMEOUT_US);
        r->response_deadline_us = r->mcp_activity_deadline_us;
        return MOSAICO_RESPONSE_TOOL_STARTED;
    }
    if (!r->mcp_activity_active) {
        return MOSAICO_RESPONSE_TOOL_UNCHANGED;
    }
    r->mcp_activity_active = false;
    r->mcp_activity_deadline_us = 0;
    if (!awaiting_reply) {
        return MOSAICO_RESPONSE_TOOL_UNCHANGED;
    }
    r->response_deadline_us = voice_response_bound_mcp(r, now + VOICE_MCP_RESULT_TIMEOUT_US);
    return MOSAICO_RESPONSE_TOOL_FINISHED;
}

void mosaico_voice_response_tts_started(mosaico_voice_response_t *r, int64_t now)
{
    voice_response_clear_wait(r);
    r->mcp_turn_deadline_us = now + VOICE_MCP_TURN_MAX_US;
    r->response_settle_due_us = 0;
    r->tts_deadline_us = now + VOICE_TTS_MAX_US;
    r->tts_first_audio_deadline_us = now + VOICE_TTS_FIRST_AUDIO_US;
    r->tts_last_audio_us = 0;
    r->tts_assistant_text_seen = false;
    r->tts_audio_seen = false;
    r->tts_ambiguous_stop_due_us = 0;
    r->tts_recent_stop_generation = 0;
}

void mosaico_voice_response_audio_played(mosaico_voice_response_t *r, int64_t now)
{
    r->tts_audio_seen = true;
    r->tts_first_audio_deadline_us = 0;
    r->tts_last_audio_us = now;
    if (r->tts_ambiguous_stop_due_us != 0) {
        r->tts_ambiguous_stop_due_us = now + VOICE_TTS_AMBIGUOUS_DRAIN_US;
    }
}

void mosaico_voice_response_tts_finished(mosaico_voice_response_t *r, int64_t now, bool drain)
{
    r->tts_deadline_us = 0;
    r->tts_first_audio_deadline_us = 0;
    r->tts_last_audio_us = 0;
    r->tts_assistant_text_seen = false;
    r->tts_audio_seen = false;
    r->tts_ambiguous_stop_due_us = 0;
    r->response_settle_due_us = drain ? now + VOICE_TTS_DRAIN_US : 0;
}

void mosaico_voice_response_release_barrier(mosaico_voice_response_t *r)
{
    r->tts_abort_barrier_active = false;
    r->tts_abort_barrier_generation = 0;
    r->tts_abort_barrier_deadline_us = 0;
    r->tts_recent_stop_generation = 0;
}

mosaico_voice_response_stop_t mosaico_voice_response_tts_stopped(
        mosaico_voice_response_t *r, uint32_t generation,
        uint32_t accepted_generation, bool speaking, bool wire_quiet, int64_t now)
{
    r->tts_recent_stop_generation = generation;
    if (r->tts_abort_barrier_active) {
        if ((r->tts_abort_barrier_generation == 0 ||
                generation == r->tts_abort_barrier_generation) && wire_quiet) {
            mosaico_voice_response_release_barrier(r);
            return MOSAICO_RESPONSE_STOP_BARRIER_RELEASED;
        }
        return MOSAICO_RESPONSE_STOP_BARRIER_HELD;
    }
    if (!speaking || accepted_generation == 0 || accepted_generation != generation) {
        if (speaking && accepted_generation != 0) {
            r->tts_ambiguous_stop_due_us = now + VOICE_TTS_AMBIGUOUS_DRAIN_US;
        }
        return MOSAICO_RESPONSE_STOP_UNMATCHED;
    }
    mosaico_voice_response_tts_finished(r, now, true);
    return MOSAICO_RESPONSE_STOP_MATCHED;
}

bool mosaico_voice_response_stop_seen(const mosaico_voice_response_t *r, uint32_t generation)
{
    return r->tts_recent_stop_generation == generation;
}

void mosaico_voice_response_interrupt(mosaico_voice_response_t *r,
        uint32_t generation, bool response_in_flight, bool stop_quiet, bool realtime, int64_t now)
{
    if ((realtime || response_in_flight) && !stop_quiet) {
        r->tts_abort_barrier_active = true;
        r->tts_abort_barrier_generation = generation;
        r->tts_abort_barrier_deadline_us = realtime ? now + VOICE_TTS_ABORT_BARRIER_US : 0;
    } else if (realtime || stop_quiet) {
        r->tts_abort_barrier_active = false;
        r->tts_abort_barrier_generation = 0;
        if (realtime) {
            r->tts_abort_barrier_deadline_us = 0;
        } else {
            r->stt_deadline_us = 0;
            r->tts_recent_stop_generation = 0;
        }
    }
}

void mosaico_voice_response_arm_idle_barrier(mosaico_voice_response_t *r, bool input_idle, int64_t now)
{
    if (r->tts_abort_barrier_active && r->tts_abort_barrier_deadline_us == 0 && input_idle) {
        r->tts_abort_barrier_deadline_us = now + VOICE_TTS_ABORT_BARRIER_US;
    }
}

unsigned mosaico_voice_response_due(const mosaico_voice_response_t *r, int64_t now)
{
    unsigned due = 0;
    if (r->stt_deadline_us != 0 && now >= r->stt_deadline_us) {
        due |= MOSAICO_RESPONSE_DUE_RECEIPT;
    }
    if (r->response_deadline_us != 0 && now >= r->response_deadline_us) {
        due |= MOSAICO_RESPONSE_DUE_REPLY;
    }
    if (r->mcp_activity_active && r->mcp_activity_deadline_us != 0 &&
            now >= r->mcp_activity_deadline_us) {
        due |= MOSAICO_RESPONSE_DUE_TOOL;
    }
    return due;
}

mosaico_voice_response_tts_due_t mosaico_voice_response_tts_due(
        const mosaico_voice_response_t *r, int64_t now, bool speaking, bool downlink_idle)
{
    if (r->tts_abort_barrier_deadline_us != 0 && now >= r->tts_abort_barrier_deadline_us) {
        return MOSAICO_RESPONSE_TTS_BARRIER_EXPIRED;
    }
    if (speaking && !r->tts_audio_seen && r->tts_first_audio_deadline_us != 0 &&
            now >= r->tts_first_audio_deadline_us) {
        return MOSAICO_RESPONSE_TTS_FIRST_AUDIO_EXPIRED;
    }
    if (speaking && r->tts_audio_seen && r->tts_assistant_text_seen &&
            r->tts_last_audio_us != 0 &&
            now - r->tts_last_audio_us >= VOICE_TTS_END_SILENCE_US && downlink_idle) {
        return MOSAICO_RESPONSE_TTS_SILENCE_FINISHED;
    }
    if (r->tts_deadline_us != 0 && now >= r->tts_deadline_us) {
        return MOSAICO_RESPONSE_TTS_DURATION_EXPIRED;
    }
    if (r->tts_ambiguous_stop_due_us != 0 && now >= r->tts_ambiguous_stop_due_us &&
            downlink_idle) {
        return MOSAICO_RESPONSE_TTS_AMBIGUOUS_EXPIRED;
    }
    return MOSAICO_RESPONSE_TTS_NONE;
}

mosaico_voice_response_settle_t mosaico_voice_response_settle_due(
        const mosaico_voice_response_t *r, int64_t now)
{
    if (r->response_settle_due_us == 0 || now < r->response_settle_due_us) {
        return MOSAICO_RESPONSE_SETTLE_WAIT;
    }
    return now >= r->response_settle_due_us + VOICE_RESPONSE_SETTLE_MAX_US
            ? MOSAICO_RESPONSE_SETTLE_FORCED : MOSAICO_RESPONSE_SETTLE_READY;
}

#endif
