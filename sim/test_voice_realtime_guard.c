#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>

#include "mosaico_voice_realtime_guard.h"

#define FRAME 960u

static void test_normal_response_is_zeroed_and_caught_up(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 900;
    const uint32_t epoch = mosaico_voice_realtime_guard_start(
            &guard, 7, 1000);
    assert(epoch != 0);

    mosaico_voice_realtime_guard_plan_t plan =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 100);
    assert(plan.catch_up_after_send);
    read_seq += FRAME;
    mosaico_voice_realtime_guard_finish_frame(
            &guard, &plan, 2000, &read_seq);
    assert(read_seq == 2000);

    plan = mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 0);
    assert(!plan.catch_up_after_send);
}

static void test_barge_rewind_is_generation_fenced_and_clamped(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1800;
    const uint32_t epoch = mosaico_voice_realtime_guard_start(
            &guard, 11, 1000);

    assert(!mosaico_voice_realtime_guard_confirm(
            &guard, 12, epoch, 1, 800, 600, 1900, &read_seq));
    assert(!mosaico_voice_realtime_guard_confirm(
            &guard, 11, epoch + 1, 1, 800, 600, 1900, &read_seq));
    assert(read_seq == 1800);

    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 11, epoch, 1, 800, 600, 1900, &read_seq));
    assert(read_seq == 1000);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_BARGE_ACTIVE);
    const mosaico_voice_realtime_guard_plan_t plan =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == FRAME);
    assert(!plan.catch_up_after_send);
}

static void test_barge_never_replays_before_tts_boundary(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 900;
    const uint32_t epoch = mosaico_voice_realtime_guard_start(
            &guard, 12, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 12, epoch, 5, 1200, 600, 1900, &read_seq));
    assert(read_seq == 1200);
}

static void test_barge_end_sends_tail_then_waits_with_zeros(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1200;
    const uint32_t epoch = mosaico_voice_realtime_guard_start(
            &guard, 13, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 13, epoch, 6, 1200, 900, 2400, &read_seq));
    assert(mosaico_voice_realtime_guard_end(&guard, 6, 2600));

    mosaico_voice_realtime_guard_plan_t plan =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == FRAME);
    assert(!plan.catch_up_after_send);
    read_seq += FRAME;

    plan = mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 440);
    assert(plan.catch_up_after_send);
    read_seq += FRAME;
    mosaico_voice_realtime_guard_finish_frame(
            &guard, &plan, 4000, &read_seq);
    assert(read_seq == 4000);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE);

    plan = mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 0);
    assert(!plan.catch_up_after_send);
}

static void test_replacement_does_not_reopen_waiting_silence(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 2000;
    uint32_t epoch = mosaico_voice_realtime_guard_start(&guard, 14, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 14, epoch, 7, 1200, 900, 2100, &read_seq));
    assert(mosaico_voice_realtime_guard_end(&guard, 7, 2000));
    read_seq = 2000;
    mosaico_voice_realtime_guard_plan_t plan =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 0);
    assert(plan.catch_up_after_send);
    read_seq += FRAME;
    mosaico_voice_realtime_guard_finish_frame(
            &guard, &plan, 3000, &read_seq);

    epoch = mosaico_voice_realtime_guard_start(&guard, 15, 3500);
    assert(epoch != 0);
    plan = mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 0);
    assert(!plan.catch_up_after_send);
}

static void test_rapid_replacement_barge_stays_inside_new_boundary(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1800;
    uint32_t epoch = mosaico_voice_realtime_guard_start(&guard, 60, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 60, epoch, 8, 1200, 900, 2400, &read_seq));
    assert(read_seq == 1200);

    epoch = mosaico_voice_realtime_guard_start(&guard, 61, 2500);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 61, epoch, 9, 2000, 1000, 2800, &read_seq));
    assert(read_seq == 2500);
}

static void test_retained_floor_wins_over_old_rewind(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 2600;
    const uint32_t epoch = mosaico_voice_realtime_guard_start(
            &guard, 20, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 20, epoch, 2, 1100, 1600, 3000, &read_seq));
    assert(read_seq == 1600);
}

static void test_replacement_preserves_tail_then_suppresses(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1800;
    uint32_t epoch = mosaico_voice_realtime_guard_start(&guard, 30, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 30, epoch, 3, 1200, 900, 2200, &read_seq));
    assert(read_seq == 1200);

    epoch = mosaico_voice_realtime_guard_start(&guard, 31, 2500);
    assert(epoch != 0);
    mosaico_voice_realtime_guard_plan_t plan =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == FRAME);
    assert(!plan.catch_up_after_send);
    read_seq += FRAME;

    plan = mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 340);
    assert(plan.catch_up_after_send);
    read_seq += FRAME;
    mosaico_voice_realtime_guard_finish_frame(
            &guard, &plan, 3600, &read_seq);
    assert(read_seq == 3600);
    plan = mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 0);
}

static void test_drain_waits_for_admitted_barge(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1800;
    const uint32_t epoch = mosaico_voice_realtime_guard_start(
            &guard, 40, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 40, epoch, 4, 1200, 900, 2000, &read_seq));
    /* The response drains while an admitted barge owns the uplink: the
     * follow-up guard must not arm over it, even for the current reply. */
    assert(mosaico_voice_realtime_guard_followup_arm(
            &guard, guard.tts_generation, guard.epoch, 2200, &read_seq) == 0);
    assert(read_seq == 1200);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_BARGE_ACTIVE);

    const uint32_t replacement_epoch =
            mosaico_voice_realtime_guard_start(&guard, 41, 2500);
    assert(mosaico_voice_realtime_guard_followup_arm(
            &guard, 41, replacement_epoch, 4000, &read_seq) != 0);
    assert(read_seq == 4000);
    assert(guard.epoch != replacement_epoch);
    assert(guard.state ==
           MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED);
}

static void test_followup_arm_rejects_a_barge_waiting_for_its_response(void)
{
    /* A barge that was cancelled, or ended and sent its tail, leaves the guard
     * waiting for the answer with the interrupted reply's generation and epoch
     * and no request: every other fence of followup_arm() matches, only the
     * state rejects. The drain of that reply must not arm a follow-up over the
     * utterance that is still waiting. */
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1800;
    const uint32_t cancelled_epoch = mosaico_voice_realtime_guard_start(
            &guard, 90, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 90, cancelled_epoch, 11, 1200, 900, 2200, &read_seq));
    assert(mosaico_voice_realtime_guard_cancel(&guard, 11, 2400, &read_seq));
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE);
    assert(guard.request_id == 0);
    assert(guard.tts_generation == 90 && guard.epoch == cancelled_epoch);
    assert(mosaico_voice_realtime_guard_followup_arm(
            &guard, 90, cancelled_epoch, 2600, &read_seq) == 0);
    assert(read_seq == 2400);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE);
    assert(guard.epoch == cancelled_epoch);

    guard = (mosaico_voice_realtime_guard_t){0};
    read_seq = 1200;
    const uint32_t ended_epoch = mosaico_voice_realtime_guard_start(
            &guard, 91, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 91, ended_epoch, 12, 1200, 900, 2000, &read_seq));
    assert(mosaico_voice_realtime_guard_end(&guard, 12, 2000));
    read_seq = 2000;
    const mosaico_voice_realtime_guard_plan_t tail =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(tail.catch_up_after_send);
    read_seq += FRAME;
    mosaico_voice_realtime_guard_finish_frame(&guard, &tail, 3000, &read_seq);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE);
    assert(guard.request_id == 0);
    assert(guard.tts_generation == 91 && guard.epoch == ended_epoch);
    assert(mosaico_voice_realtime_guard_followup_arm(
            &guard, 91, ended_epoch, 3500, &read_seq) == 0);
    assert(read_seq == 3000);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE);
    assert(guard.epoch == ended_epoch);
}

static void test_followup_arm_is_response_fenced_and_never_opens_on_level(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1800;
    const uint32_t tts_epoch = mosaico_voice_realtime_guard_start(
            &guard, 42, 1000);
    assert(tts_epoch != 0);
    assert(mosaico_voice_realtime_guard_followup_arm(
            &guard, 43, tts_epoch, 2000, &read_seq) == 0);
    assert(mosaico_voice_realtime_guard_followup_arm(
            &guard, 42, tts_epoch + 1u, 2000, &read_seq) == 0);
    assert(read_seq == 1800);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_TTS_GUARDED);

    const uint32_t followup_epoch =
            mosaico_voice_realtime_guard_followup_arm(
                    &guard, 42, tts_epoch, 2000, &read_seq);
    assert(followup_epoch != 0);
    assert(followup_epoch != tts_epoch);
    assert(read_seq == 2000);
    assert(guard.state ==
           MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED);

    /* Guarded follow-up media takes no audio level: frame after frame the
     * plan stays closed until an explicit begin. */
    for (size_t frame = 0; frame < 4; frame++) {
        mosaico_voice_realtime_guard_plan_t plan =
                mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
        assert(plan.live_samples == 0);
        assert(!plan.catch_up_after_send);
        assert(guard.epoch == followup_epoch);
        assert(guard.state ==
               MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED);
        read_seq += FRAME;
    }
}

static void test_followup_begin_is_token_fenced_and_clamped(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1800;
    const uint32_t tts_epoch =
            mosaico_voice_realtime_guard_start(&guard, 43, 1000);
    const uint32_t followup_epoch =
            mosaico_voice_realtime_guard_followup_arm(
                    &guard, 43, tts_epoch, 2000, &read_seq);
    assert(followup_epoch != 0);

    assert(!mosaico_voice_realtime_guard_followup_begin(
            &guard, 0, 70, 1500, 1200, 2600, &read_seq));
    assert(!mosaico_voice_realtime_guard_followup_begin(
            &guard, followup_epoch + 1u, 70, 1500, 1200, 2600,
            &read_seq));
    assert(read_seq == 2000);
    assert(guard.state ==
           MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED);

    assert(mosaico_voice_realtime_guard_followup_begin(
            &guard, followup_epoch, 70, 1500, 1200, 2600, &read_seq));
    assert(read_seq == 2000);
    assert(guard.request_id == 70);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_BARGE_ACTIVE);
    assert(!mosaico_voice_realtime_guard_followup_expire(
            &guard, followup_epoch, 3000, &read_seq));
    assert(read_seq == 2000);
}

static void test_followup_begin_honors_retained_floor(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1800;
    const uint32_t tts_epoch =
            mosaico_voice_realtime_guard_start(&guard, 44, 1000);
    const uint32_t followup_epoch =
            mosaico_voice_realtime_guard_followup_arm(
                    &guard, 44, tts_epoch, 2000, &read_seq);
    assert(followup_epoch != 0);
    assert(mosaico_voice_realtime_guard_followup_begin(
            &guard, followup_epoch, 71, 2100, 2300, 2600, &read_seq));
    assert(read_seq == 2300);
}

static void test_replacement_tts_invalidates_followup_token(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = UINT32_MAX - 500u;
    const uint32_t old_tts_epoch = mosaico_voice_realtime_guard_start(
            &guard, 45, UINT32_MAX - 700u);
    const uint32_t old_followup_epoch =
            mosaico_voice_realtime_guard_followup_arm(
                    &guard, 45, old_tts_epoch, read_seq, &read_seq);
    assert(old_followup_epoch != 0);

    mosaico_voice_realtime_guard_plan_t stale =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    const uint32_t replacement_epoch =
            mosaico_voice_realtime_guard_start(&guard, 46, 2000);
    assert(replacement_epoch != old_followup_epoch);
    assert(!mosaico_voice_realtime_guard_followup_begin(
            &guard, old_followup_epoch, 72, 1000, 1000, 3000,
            &read_seq));
    assert(!mosaico_voice_realtime_guard_followup_expire(
            &guard, old_followup_epoch, 3000, &read_seq));
    const mosaico_voice_realtime_guard_plan_t plan =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 0);
    assert(!plan.catch_up_after_send);
    uint32_t unchanged = read_seq;
    stale.catch_up_after_send = true;
    stale.resume_seq = 1234;
    mosaico_voice_realtime_guard_finish_frame(
            &guard, &stale, 4000, &unchanged);
    assert(unchanged == read_seq);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_TTS_GUARDED);

    assert(mosaico_voice_realtime_guard_followup_arm(
            &guard, 45, old_tts_epoch, 4000, &read_seq) == 0);
    const uint32_t replacement_followup_epoch =
            mosaico_voice_realtime_guard_followup_arm(
                    &guard, 46, replacement_epoch, 4000, &read_seq);
    assert(replacement_followup_epoch != 0);
    assert(replacement_followup_epoch != old_followup_epoch);
    assert(read_seq == 4000);
}

static void test_followup_expire_is_token_fenced_and_stays_closed(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1000;
    const uint32_t tts_epoch =
            mosaico_voice_realtime_guard_start(&guard, 47, 900);
    const uint32_t followup_epoch =
            mosaico_voice_realtime_guard_followup_arm(
                    &guard, 47, tts_epoch, 1200, &read_seq);
    assert(followup_epoch != 0);

    assert(!mosaico_voice_realtime_guard_followup_expire(
            &guard, 0, 5000, &read_seq));
    assert(!mosaico_voice_realtime_guard_followup_expire(
            &guard, followup_epoch + 1u, 5000, &read_seq));
    assert(read_seq == 1200);
    assert(mosaico_voice_realtime_guard_followup_expire(
            &guard, followup_epoch, 5000, &read_seq));
    assert(read_seq == 5000);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE);
    assert(!mosaico_voice_realtime_guard_followup_expire(
            &guard, followup_epoch, 6000, &read_seq));
    assert(read_seq == 5000);

    const mosaico_voice_realtime_guard_plan_t plan =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 0);
    assert(!plan.catch_up_after_send);
}

static void test_cancel_discards_rewind_and_waits_with_zeros(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1800;
    const uint32_t epoch = mosaico_voice_realtime_guard_start(
            &guard, 45, 1000);
    assert(mosaico_voice_realtime_guard_confirm(
            &guard, 45, epoch, 10, 1200, 900, 2200, &read_seq));
    assert(read_seq == 1200);

    assert(mosaico_voice_realtime_guard_cancel(
            &guard, 10, 2400, &read_seq));
    assert(read_seq == 2400);
    assert(guard.request_id == 0);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_WAIT_RESPONSE);
    const mosaico_voice_realtime_guard_plan_t plan =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, FRAME);
    assert(plan.live_samples == 0);
    assert(!plan.catch_up_after_send);
}

static void test_reset_preserves_epoch_and_rejects_old_followup(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = 1000;
    const uint32_t tts_epoch =
            mosaico_voice_realtime_guard_start(&guard, 51, 900);
    const uint32_t stale_followup_epoch =
            mosaico_voice_realtime_guard_followup_arm(
                    &guard, 51, tts_epoch, 1200, &read_seq);
    assert(stale_followup_epoch != 0);

    mosaico_voice_realtime_guard_reset(&guard);
    assert(guard.epoch == stale_followup_epoch);
    assert(guard.state == MOSAICO_VOICE_REALTIME_MEDIA_OPEN);
    assert(!mosaico_voice_realtime_guard_followup_begin(
            &guard, stale_followup_epoch, 80, 1000, 1000, 1400,
            &read_seq));
    assert(!mosaico_voice_realtime_guard_followup_expire(
            &guard, stale_followup_epoch, 1400, &read_seq));

    const uint32_t replacement_epoch =
            mosaico_voice_realtime_guard_start(&guard, 52, 1400);
    assert(replacement_epoch != 0);
    assert(replacement_epoch != stale_followup_epoch);
    assert(!mosaico_voice_realtime_guard_followup_begin(
            &guard, stale_followup_epoch, 81, 1400, 1400, 1600,
            &read_seq));
}

static void test_sequence_wrap_is_ordered(void)
{
    mosaico_voice_realtime_guard_t guard = {0};
    uint32_t read_seq = UINT32_MAX - 199u;
    const uint32_t start_seq = UINT32_MAX - 99u;
    (void)mosaico_voice_realtime_guard_start(&guard, 50, start_seq);
    const mosaico_voice_realtime_guard_plan_t plan =
            mosaico_voice_realtime_guard_plan(&guard, read_seq, 200);
    assert(plan.live_samples == 100);
    assert(plan.catch_up_after_send);
}

int main(void)
{
    test_normal_response_is_zeroed_and_caught_up();
    test_barge_rewind_is_generation_fenced_and_clamped();
    test_barge_never_replays_before_tts_boundary();
    test_barge_end_sends_tail_then_waits_with_zeros();
    test_replacement_does_not_reopen_waiting_silence();
    test_rapid_replacement_barge_stays_inside_new_boundary();
    test_retained_floor_wins_over_old_rewind();
    test_replacement_preserves_tail_then_suppresses();
    test_drain_waits_for_admitted_barge();
    test_followup_arm_rejects_a_barge_waiting_for_its_response();
    test_followup_arm_is_response_fenced_and_never_opens_on_level();
    test_followup_begin_is_token_fenced_and_clamped();
    test_followup_begin_honors_retained_floor();
    test_replacement_tts_invalidates_followup_token();
    test_followup_expire_is_token_fenced_and_stays_closed();
    test_cancel_discards_rewind_and_waits_with_zeros();
    test_reset_preserves_epoch_and_rejects_old_followup();
    test_sequence_wrap_is_ordered();
    return 0;
}
