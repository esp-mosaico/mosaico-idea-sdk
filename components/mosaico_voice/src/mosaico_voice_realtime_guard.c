#include "mosaico_voice_realtime_guard.h"

#include <string.h>

static bool seq_before(uint32_t lhs, uint32_t rhs)
{
    return (int32_t)(lhs - rhs) < 0;
}

static uint32_t next_epoch(uint32_t epoch)
{
    epoch++;
    return epoch == 0 ? 1u : epoch;
}

static uint32_t clamp_rewind(uint32_t rewind_seq,
                             uint32_t suppress_start_seq,
                             uint32_t retained_floor_seq,
                             uint32_t write_seq)
{
    uint32_t candidate = rewind_seq;
    if (seq_before(candidate, suppress_start_seq)) {
        candidate = suppress_start_seq;
    }
    if (seq_before(candidate, retained_floor_seq)) {
        candidate = retained_floor_seq;
    }
    if (seq_before(write_seq, candidate)) {
        candidate = write_seq;
    }
    return candidate;
}

void mosaico_voice_realtime_guard_reset(
        mosaico_voice_realtime_guard_t *guard)
{
    if (guard != NULL) {
        /* Epoch fences are runtime monotonic. Resetting a lease clears all
         * media state, but must not recreate an epoch that an old producer may
         * still hold. The public layer adds an independent cross-init token. */
        const uint32_t epoch = guard->epoch;
        memset(guard, 0, sizeof(*guard));
        guard->epoch = epoch;
    }
}

uint32_t mosaico_voice_realtime_guard_start(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t tts_generation,
        uint32_t capture_seq)
{
    if (guard == NULL || tts_generation == 0) {
        return 0;
    }

    const uint32_t epoch = next_epoch(guard->epoch);
    guard->epoch = epoch;
    const mosaico_voice_realtime_media_state_t previous_state = guard->state;
    const bool previous_catch_up_pending = guard->catch_up_pending;
    guard->tts_generation = tts_generation;
    guard->suppress_start_seq = capture_seq;
    /* A replacement response may arrive while the admitted utterance is still
     * behind the paced sender. Preserve only real user PCM: an explicit local
     * END is a tighter boundary than the later server TTS START. */
    uint32_t pass_end_seq = capture_seq;
    if (guard->state == MOSAICO_VOICE_REALTIME_MEDIA_BARGE_TAIL &&
            seq_before(guard->release_seq, pass_end_seq)) {
        pass_end_seq = guard->release_seq;
    } else if (guard->state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE) {
        pass_end_seq = capture_seq;
    } else if (guard->state == MOSAICO_VOICE_REALTIME_MEDIA_TTS_GUARDED &&
            seq_before(guard->pass_end_seq, pass_end_seq)) {
        pass_end_seq = guard->pass_end_seq;
    }
    guard->pass_end_seq = pass_end_seq;
    guard->request_id = 0;
    guard->release_seq = 0;
    guard->state = MOSAICO_VOICE_REALTIME_MEDIA_TTS_GUARDED;
    guard->catch_up_pending =
            (previous_state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE ||
             previous_state == MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED)
            ? false
            : previous_state == MOSAICO_VOICE_REALTIME_MEDIA_TTS_GUARDED
                    ? previous_catch_up_pending
                    : true;
    return epoch;
}

uint32_t mosaico_voice_realtime_guard_followup_arm(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t tts_generation,
        uint32_t tts_epoch,
        uint32_t live_write_seq,
        uint32_t *read_seq)
{
    if (guard == NULL || read_seq == NULL || tts_generation == 0 ||
            tts_epoch == 0 ||
            guard->state != MOSAICO_VOICE_REALTIME_MEDIA_TTS_GUARDED ||
            guard->request_id != 0 ||
            guard->tts_generation != tts_generation ||
            guard->epoch != tts_epoch) {
        return 0;
    }

    const uint32_t followup_epoch = next_epoch(guard->epoch);
    guard->epoch = followup_epoch;
    guard->tts_generation = 0;
    guard->suppress_start_seq = live_write_seq;
    guard->pass_end_seq = 0;
    guard->request_id = 0;
    guard->release_seq = 0;
    guard->state = MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED;
    guard->catch_up_pending = false;
    *read_seq = live_write_seq;
    return followup_epoch;
}

bool mosaico_voice_realtime_guard_followup_begin(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t followup_epoch,
        uint32_t request_id,
        uint32_t rewind_seq,
        uint32_t retained_floor_seq,
        uint32_t write_seq,
        uint32_t *read_seq)
{
    if (guard == NULL || read_seq == NULL || followup_epoch == 0 ||
            request_id == 0 ||
            guard->state != MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED ||
            guard->tts_generation != 0 || guard->request_id != 0 ||
            guard->epoch != followup_epoch) {
        return false;
    }

    *read_seq = clamp_rewind(rewind_seq, guard->suppress_start_seq,
                             retained_floor_seq, write_seq);
    guard->request_id = request_id;
    guard->state = MOSAICO_VOICE_REALTIME_MEDIA_BARGE_ACTIVE;
    guard->catch_up_pending = false;
    guard->pass_end_seq = 0;
    return true;
}

bool mosaico_voice_realtime_guard_followup_expire(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t followup_epoch,
        uint32_t live_write_seq,
        uint32_t *read_seq)
{
    if (guard == NULL || read_seq == NULL || followup_epoch == 0 ||
            guard->state != MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED ||
            guard->tts_generation != 0 || guard->request_id != 0 ||
            guard->epoch != followup_epoch) {
        return false;
    }

    guard->suppress_start_seq = 0;
    guard->pass_end_seq = 0;
    guard->request_id = 0;
    guard->release_seq = 0;
    guard->state = MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE;
    guard->catch_up_pending = false;
    *read_seq = live_write_seq;
    return true;
}

bool mosaico_voice_realtime_guard_confirm(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t tts_generation,
        uint32_t epoch,
        uint32_t request_id,
        uint32_t rewind_seq,
        uint32_t retained_floor_seq,
        uint32_t write_seq,
        uint32_t *read_seq)
{
    if (guard == NULL || read_seq == NULL ||
            guard->state != MOSAICO_VOICE_REALTIME_MEDIA_TTS_GUARDED ||
            guard->request_id != 0 || tts_generation == 0 || epoch == 0 ||
            request_id == 0 ||
            guard->tts_generation != tts_generation || guard->epoch != epoch) {
        return false;
    }

    *read_seq = clamp_rewind(rewind_seq, guard->suppress_start_seq,
                             retained_floor_seq, write_seq);
    guard->request_id = request_id;
    guard->state = MOSAICO_VOICE_REALTIME_MEDIA_BARGE_ACTIVE;
    guard->catch_up_pending = false;
    guard->pass_end_seq = 0;
    return true;
}

bool mosaico_voice_realtime_guard_end(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t request_id,
        uint32_t release_seq)
{
    if (guard == NULL || request_id == 0 ||
            guard->state != MOSAICO_VOICE_REALTIME_MEDIA_BARGE_ACTIVE ||
            guard->request_id != request_id) {
        return false;
    }
    guard->release_seq = release_seq;
    guard->state = MOSAICO_VOICE_REALTIME_MEDIA_BARGE_TAIL;
    return true;
}

bool mosaico_voice_realtime_guard_cancel(
        mosaico_voice_realtime_guard_t *guard,
        uint32_t request_id,
        uint32_t live_write_seq,
        uint32_t *read_seq)
{
    if (guard == NULL || read_seq == NULL || request_id == 0 ||
            guard->request_id != request_id ||
            (guard->state != MOSAICO_VOICE_REALTIME_MEDIA_BARGE_ACTIVE &&
             guard->state != MOSAICO_VOICE_REALTIME_MEDIA_BARGE_TAIL)) {
        return false;
    }
    guard->request_id = 0;
    guard->release_seq = 0;
    guard->state = MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE;
    guard->catch_up_pending = false;
    *read_seq = live_write_seq;
    return true;
}

mosaico_voice_realtime_guard_plan_t mosaico_voice_realtime_guard_plan(
        const mosaico_voice_realtime_guard_t *guard,
        uint32_t read_seq,
        size_t frame_samples)
{
    mosaico_voice_realtime_guard_plan_t plan = {
        .live_samples = frame_samples,
        .catch_up_after_send = false,
        .epoch = guard != NULL ? guard->epoch : 0,
    };
    if (guard == NULL || frame_samples == 0 ||
            guard->state == MOSAICO_VOICE_REALTIME_MEDIA_OPEN ||
            guard->state == MOSAICO_VOICE_REALTIME_MEDIA_BARGE_ACTIVE) {
        return plan;
    }

    plan.live_samples = 0;
    uint32_t pass_end_seq = guard->pass_end_seq;
    if (guard->state == MOSAICO_VOICE_REALTIME_MEDIA_BARGE_TAIL) {
        pass_end_seq = guard->release_seq;
    } else if (guard->state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE ||
            !guard->catch_up_pending) {
        return plan;
    }
    if (!seq_before(read_seq, pass_end_seq)) {
        plan.catch_up_after_send = true;
        return plan;
    }

    const uint32_t distance = pass_end_seq - read_seq;
    plan.live_samples = distance < frame_samples ? (size_t)distance
                                                 : frame_samples;
    plan.catch_up_after_send = distance <= frame_samples;
    return plan;
}

void mosaico_voice_realtime_guard_finish_frame(
        mosaico_voice_realtime_guard_t *guard,
        const mosaico_voice_realtime_guard_plan_t *plan,
        uint32_t live_write_seq,
        uint32_t *read_seq)
{
    if (guard == NULL || plan == NULL || read_seq == NULL ||
            !plan->catch_up_after_send || plan->epoch != guard->epoch) {
        return;
    }
    guard->catch_up_pending = false;
    *read_seq = live_write_seq;
    if (guard->state == MOSAICO_VOICE_REALTIME_MEDIA_BARGE_TAIL) {
        guard->request_id = 0;
        guard->release_seq = 0;
        guard->state = MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE;
    }
}
