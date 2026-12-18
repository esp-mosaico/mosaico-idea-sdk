/**
 * Sample-sequence guard for a continuous realtime microphone uplink.
 *
 * The caller keeps sending fixed-cadence media frames. This helper decides
 * which prefix, if any, may contain captured PCM; the rest must be zeroed.
 * Every access is serialized by the caller. Cross-task admission is fenced
 * before calling confirm() and is deliberately outside this helper.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MOSAICO_VOICE_REALTIME_MEDIA_OPEN = 0,
    MOSAICO_VOICE_REALTIME_MEDIA_TTS_GUARDED,
    MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED,
    MOSAICO_VOICE_REALTIME_MEDIA_BARGE_ACTIVE,
    MOSAICO_VOICE_REALTIME_MEDIA_BARGE_TAIL,
    MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE,
} mosaico_voice_realtime_media_state_t;

typedef struct {
    uint32_t tts_generation;
    uint32_t epoch;
    uint32_t suppress_start_seq;
    uint32_t pass_end_seq;
    uint32_t request_id;
    uint32_t release_seq;
    mosaico_voice_realtime_media_state_t state;
    bool catch_up_pending;
} mosaico_voice_realtime_guard_t;

typedef struct {
    size_t live_samples;
    bool catch_up_after_send;
    uint32_t epoch;
    uint32_t resume_seq;
} mosaico_voice_realtime_guard_plan_t;

/** Clear media state while preserving the runtime-monotonic internal epoch. */
void mosaico_voice_realtime_guard_reset(
        mosaico_voice_realtime_guard_t *guard);

/** Close capture at a TTS START boundary and return its nonzero epoch. */
uint32_t mosaico_voice_realtime_guard_start(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t tts_generation,
        uint32_t capture_seq);

/**
 * Arm a same-lease follow-up after the exact guarded TTS response drains.
 *
 * On success, captured PCM remains suppressed, read_seq catches up to the
 * drain boundary, and the returned nonzero epoch fences the guard calls below.
 * The public layer maps it to a separate runtime-monotonic opaque token. A
 * replacement TTS invalidates both.
 */
uint32_t mosaico_voice_realtime_guard_followup_arm(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t tts_generation,
        uint32_t tts_epoch,
        uint32_t live_write_seq,
        uint32_t *read_seq);

/**
 * Admit locally-qualified follow-up speech for the exact arm token.
 *
 * rewind_seq is clamped to the post-TTS boundary, retained_floor_seq, and
 * write_seq. Success consumes the arm and enters the existing barge stream
 * path without opening a new audio lease.
 */
bool mosaico_voice_realtime_guard_followup_begin(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t followup_epoch,
        uint32_t request_id,
        uint32_t rewind_seq,
        uint32_t retained_floor_seq,
        uint32_t write_seq,
        uint32_t *read_seq);

/**
 * Retire the exact armed follow-up without ever reopening captured PCM.
 *
 * Success catches read_seq up and leaves the guard fail-closed while the
 * owner retires the same realtime lease.
 */
bool mosaico_voice_realtime_guard_followup_expire(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t followup_epoch,
        uint32_t live_write_seq,
        uint32_t *read_seq);

/**
 * Admit locally-qualified near-end speech for the exact TTS generation.
 *
 * rewind_seq is clamped to retained_floor_seq and to this response's
 * suppression boundary. read_seq never advances past unsent retained data.
 */
bool mosaico_voice_realtime_guard_confirm(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t tts_generation,
        uint32_t epoch,
        uint32_t request_id,
        uint32_t rewind_seq,
        uint32_t retained_floor_seq,
        uint32_t write_seq,
        uint32_t *read_seq);

/** Freeze a locally-ended barge utterance, including its bounded post-roll. */
bool mosaico_voice_realtime_guard_end(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t request_id,
        uint32_t release_seq);

/** Discard a locally-cancelled barge and return to zero-frame upload. */
bool mosaico_voice_realtime_guard_cancel(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t request_id,
        uint32_t live_write_seq,
        uint32_t *read_seq);

/** Decide how much of the next fixed-size frame may contain captured PCM. */
mosaico_voice_realtime_guard_plan_t mosaico_voice_realtime_guard_plan(
        const mosaico_voice_realtime_guard_t *guard,
        uint32_t read_seq,
        size_t frame_samples);

/** Apply the post-send catch-up transition requested by plan(). */
void mosaico_voice_realtime_guard_finish_frame(
        mosaico_voice_realtime_guard_t *guard,
        const mosaico_voice_realtime_guard_plan_t *plan,
        uint32_t live_write_seq,
        uint32_t *read_seq);

#ifdef __cplusplus
}
#endif
