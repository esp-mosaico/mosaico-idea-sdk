#include "mosaico_voice_response.h"
#include "esp_heap_caps.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#define SECOND 1000000LL
static bool fail_allocation;
static unsigned allocations;
void *heap_caps_calloc(size_t n, size_t size, unsigned caps)
{
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (fail_allocation) return NULL;
    void *p = calloc(n, size);
    if (p != NULL) allocations++;
    return p;
}
void heap_caps_free(void *p)
{
    if (p != NULL) { assert(allocations > 0); allocations--; }
    free(p);
}

static mosaico_voice_response_t *new_response(void)
{
    mosaico_voice_response_t *r = NULL;
    assert(mosaico_voice_response_create(&r) == ESP_OK);
    assert(r != NULL);
    return r;
}

static void test_allocation_and_reset(void)
{
    assert(mosaico_voice_response_create(NULL) == ESP_ERR_INVALID_ARG);
    mosaico_voice_response_t *r = (void *)1;
    fail_allocation = true;
    assert(mosaico_voice_response_create(&r) == ESP_ERR_NO_MEM);
    assert(r == NULL);
    fail_allocation = false;
    r = new_response();
    mosaico_voice_response_await_reply(r, 1, false);
    mosaico_voice_response_interrupt(r, 8, true, false, true, 1);
    mosaico_voice_response_tts_finished(r, 1, true);
    mosaico_voice_response_reset(r);
    mosaico_voice_response_view_t v = mosaico_voice_response_view(r);
    assert(!v.tool_active && !v.barrier_active && !v.settling && v.barrier_generation == 0);
    assert(mosaico_voice_response_due(r, 100 * SECOND) == 0);
    assert(mosaico_voice_response_tts_due(r, 100 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_settle_due(r, 100 * SECOND) == MOSAICO_RESPONSE_SETTLE_WAIT);
    mosaico_voice_response_destroy(r);
    mosaico_voice_response_destroy(NULL);
}

static void test_receipt_close_retry_and_transcript_boundary(void)
{
    mosaico_voice_response_t *r = new_response();
    const int64_t start = SECOND;
    mosaico_voice_response_await_reply(r, start, false);
    assert(mosaico_voice_response_due(r, start + 6 * SECOND - 1) == 0);
    for (unsigned failed_claim = 0; failed_claim < 3; failed_claim++) {
        assert(mosaico_voice_response_due(r, start + 6 * SECOND) == MOSAICO_RESPONSE_DUE_RECEIPT);
    }
    /* Only the successful close claim or admitted receipt completes this clock. */
    mosaico_voice_response_receipt_finished(r);
    assert(mosaico_voice_response_due(r, start + 15 * SECOND - 1) == 0);
    assert(mosaico_voice_response_due(r, start + 15 * SECOND) == MOSAICO_RESPONSE_DUE_REPLY);
    assert(mosaico_voice_response_due(r, start + 15 * SECOND) == MOSAICO_RESPONSE_DUE_REPLY);
    mosaico_voice_response_reset(r);
    assert(mosaico_voice_response_due(r, start + 15 * SECOND) == 0);

    mosaico_voice_response_await_reply(r, start, false);
    mosaico_voice_response_assistant_text(r, false);
    assert(mosaico_voice_response_due(r, start + 6 * SECOND) == 0);
    assert(mosaico_voice_response_due(r, start + 15 * SECOND) == MOSAICO_RESPONSE_DUE_REPLY);
    mosaico_voice_response_await_reply(r, start, false);
    mosaico_voice_response_receipt_finished(r);
    mosaico_voice_response_user_reply(r, start + 5 * SECOND);
    assert(mosaico_voice_response_due(r, start + 20 * SECOND - 1) == 0);
    assert(mosaico_voice_response_due(r, start + 20 * SECOND) == MOSAICO_RESPONSE_DUE_REPLY);
    mosaico_voice_response_destroy(r);
}

static void test_endpoint_does_not_extend_existing_cloud_wait(void)
{
    mosaico_voice_response_t *r = new_response();
    mosaico_voice_response_begin_input(r, MOSAICO_RESPONSE_INPUT_FOLLOWUP, 1);
    assert(mosaico_voice_response_due(r, 100 * SECOND) == 0);
    mosaico_voice_response_input_endpoint(r, SECOND);
    mosaico_voice_response_input_endpoint(r, 3 * SECOND);
    assert(mosaico_voice_response_due(r, 7 * SECOND - 1) == 0);
    assert(mosaico_voice_response_due(r, 7 * SECOND) == MOSAICO_RESPONSE_DUE_RECEIPT);
    mosaico_voice_response_await_reply(r, SECOND, false);
    mosaico_voice_response_receipt_finished(r);
    mosaico_voice_response_input_endpoint(r, 3 * SECOND);
    assert(mosaico_voice_response_due(r, 9 * SECOND) == 0);
    assert(mosaico_voice_response_due(r, 16 * SECOND) == MOSAICO_RESPONSE_DUE_REPLY);
    mosaico_voice_response_begin_input(r, MOSAICO_RESPONSE_INPUT_BARGE, 0);
    assert(mosaico_voice_response_due(r, 100 * SECOND) == 0);
    mosaico_voice_response_input_endpoint(r, 10 * SECOND);
    assert(mosaico_voice_response_due(r, 16 * SECOND) == MOSAICO_RESPONSE_DUE_RECEIPT);
    mosaico_voice_response_destroy(r);
}

static void test_long_realtime_command(void)
{
    mosaico_voice_response_t *r = NULL;
    assert(mosaico_voice_response_create(&r) == ESP_OK);
    mosaico_voice_response_await_reply(r, 0, false);
    mosaico_voice_response_realtime_audio(r, 5 * SECOND);
    assert(!mosaico_voice_response_due(r, 7 * SECOND));
    mosaico_voice_response_realtime_audio(r, 7 * SECOND);
    mosaico_voice_response_realtime_audio(r, 9 * SECOND);
    mosaico_voice_response_realtime_audio(r, 11 * SECOND);
    assert(!mosaico_voice_response_due(r, 12 * SECOND - 1));
    assert(mosaico_voice_response_due(r, 12 * SECOND) == MOSAICO_RESPONSE_DUE_RECEIPT);
    mosaico_voice_response_receipt_finished(r);
    mosaico_voice_response_realtime_audio(r, 13 * SECOND);
    assert(!mosaico_voice_response_due(r, 14 * SECOND));
    assert(mosaico_voice_response_due(r, 15 * SECOND) == MOSAICO_RESPONSE_DUE_REPLY);
    mosaico_voice_response_await_reply(r, 0, false);
    mosaico_voice_response_realtime_audio(r, 6 * SECOND);
    assert(mosaico_voice_response_due(r, 6 * SECOND) == MOSAICO_RESPONSE_DUE_RECEIPT);
    mosaico_voice_response_begin_input(r, MOSAICO_RESPONSE_INPUT_FOLLOWUP, 0);
    mosaico_voice_response_input_endpoint(r, 0);
    mosaico_voice_response_realtime_audio(r, 5 * SECOND);
    assert(mosaico_voice_response_due(r, 6 * SECOND) == MOSAICO_RESPONSE_DUE_RECEIPT);
    mosaico_voice_response_destroy(r);
}

static void test_tool_windows_are_bounded_and_not_receipts(void)
{
    mosaico_voice_response_t *r = new_response();
    mosaico_voice_response_await_reply(r, SECOND, false);
    assert(mosaico_voice_response_tool_activity(r, true, true, 5 * SECOND) == MOSAICO_RESPONSE_TOOL_STARTED);
    assert(mosaico_voice_response_view(r).tool_active);
    assert(mosaico_voice_response_due(r, 7 * SECOND) == MOSAICO_RESPONSE_DUE_RECEIPT);
    mosaico_voice_response_receipt_finished(r);
    assert(mosaico_voice_response_tool_activity(r, true, true, 15 * SECOND) == MOSAICO_RESPONSE_TOOL_UNCHANGED);
    assert(mosaico_voice_response_due(r, 20 * SECOND - 1) == 0);
    unsigned both = MOSAICO_RESPONSE_DUE_REPLY | MOSAICO_RESPONSE_DUE_TOOL;
    assert(mosaico_voice_response_due(r, 20 * SECOND) == both);
    assert(mosaico_voice_response_due(r, 20 * SECOND) == both);
    assert(mosaico_voice_response_tool_activity(r, false, true, 20 * SECOND) == MOSAICO_RESPONSE_TOOL_FINISHED);
    assert(!mosaico_voice_response_view(r).tool_active);
    assert(mosaico_voice_response_due(r, 35 * SECOND - 1) == 0);
    assert(mosaico_voice_response_due(r, 35 * SECOND) == MOSAICO_RESPONSE_DUE_REPLY);
    assert(mosaico_voice_response_tool_activity(r, true, true, 40 * SECOND) == MOSAICO_RESPONSE_TOOL_STARTED);
    assert(mosaico_voice_response_due(r, 46 * SECOND - 1) == 0);
    assert(mosaico_voice_response_due(r, 46 * SECOND) == both);
    assert(mosaico_voice_response_tool_activity(r, false, true, 45 * SECOND) == MOSAICO_RESPONSE_TOOL_FINISHED);
    assert(mosaico_voice_response_due(r, 46 * SECOND) == MOSAICO_RESPONSE_DUE_REPLY);
    /* An admitted new user response gets its own hard ceiling. */
    mosaico_voice_response_user_reply(r, 40 * SECOND);
    assert(mosaico_voice_response_tool_activity(r, true, true, 80 * SECOND) == MOSAICO_RESPONSE_TOOL_STARTED);
    assert(mosaico_voice_response_due(r, 85 * SECOND - 1) == 0);
    assert(mosaico_voice_response_due(r, 85 * SECOND) == both);
    assert(mosaico_voice_response_tool_activity(r, false, false, 85 * SECOND) == MOSAICO_RESPONSE_TOOL_UNCHANGED);
    assert(!mosaico_voice_response_view(r).tool_active);
    mosaico_voice_response_destroy(r);
}

static void test_tts_observations_and_priority(void)
{
    mosaico_voice_response_t *r = new_response();
    mosaico_voice_response_await_reply(r, SECOND, false);
    mosaico_voice_response_tool_activity(r, true, true, SECOND);
    mosaico_voice_response_tts_started(r, SECOND);
    assert(mosaico_voice_response_due(r, 100 * SECOND) == 0);
    assert(!mosaico_voice_response_view(r).tool_active);
    assert(mosaico_voice_response_tts_due(r, 7 * SECOND - 1, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tts_due(r, 7 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_FIRST_AUDIO_EXPIRED);
    assert(mosaico_voice_response_tts_due(r, 61 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_FIRST_AUDIO_EXPIRED);
    mosaico_voice_response_audio_played(r, 2 * SECOND);
    assert(mosaico_voice_response_tts_due(r, 7 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    mosaico_voice_response_assistant_text(r, true);
    assert(mosaico_voice_response_tts_due(r, 4500000 - 1, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tts_due(r, 4500000, true, false) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tts_due(r, 4500000, true, true) == MOSAICO_RESPONSE_TTS_SILENCE_FINISHED);
    assert(mosaico_voice_response_tts_due(r, 61 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_SILENCE_FINISHED);
    assert(mosaico_voice_response_tts_due(r, 61 * SECOND, true, false) == MOSAICO_RESPONSE_TTS_DURATION_EXPIRED);
    mosaico_voice_response_interrupt(r, 9, true, false, true, SECOND);
    assert(mosaico_voice_response_tts_due(r, 61 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_BARRIER_EXPIRED);
    assert(mosaico_voice_response_tts_due(r, 61 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_BARRIER_EXPIRED);
    mosaico_voice_response_release_barrier(r);
    assert(mosaico_voice_response_tts_due(r, 61 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_SILENCE_FINISHED);
    mosaico_voice_response_tts_finished(r, 0, false);
    assert(mosaico_voice_response_tts_due(r, 61 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    mosaico_voice_response_destroy(r);
}

static void test_tools_after_early_tts_start_keep_audio_wait_bounded(void)
{
    mosaico_voice_response_t *r = new_response();
    mosaico_voice_response_tts_started(r, SECOND);
    assert(mosaico_voice_response_tool_activity(r, true, false, 5 * SECOND) == MOSAICO_RESPONSE_TOOL_STARTED);
    assert(mosaico_voice_response_tts_due(r, 7 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tool_activity(r, false, false, 6 * SECOND) == MOSAICO_RESPONSE_TOOL_FINISHED);
    assert(mosaico_voice_response_tts_due(r, 21 * SECOND - 1, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tts_due(r, 21 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_FIRST_AUDIO_EXPIRED);
    assert(mosaico_voice_response_tool_activity(r, true, false, 35 * SECOND) == MOSAICO_RESPONSE_TOOL_STARTED);
    assert(mosaico_voice_response_tool_activity(r, false, false, 40 * SECOND) == MOSAICO_RESPONSE_TOOL_FINISHED);
    assert(mosaico_voice_response_tts_due(r, 46 * SECOND - 1, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tts_due(r, 46 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_FIRST_AUDIO_EXPIRED);
    mosaico_voice_response_audio_played(r, 41 * SECOND);
    assert(mosaico_voice_response_tts_due(r, 46 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    mosaico_voice_response_destroy(r);
}

static void test_ambiguous_stop_extends_on_audio_and_settle_retries(void)
{
    mosaico_voice_response_t *r = new_response();
    mosaico_voice_response_tts_started(r, SECOND);
    mosaico_voice_response_audio_played(r, 2 * SECOND);
    assert(mosaico_voice_response_tts_stopped(r, 7, 8, true, false, 3 * SECOND) == MOSAICO_RESPONSE_STOP_UNMATCHED);
    assert(mosaico_voice_response_stop_seen(r, 7));
    assert(mosaico_voice_response_tts_due(r, 6 * SECOND, true, false) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tts_due(r, 6 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_AMBIGUOUS_EXPIRED);
    mosaico_voice_response_audio_played(r, 5 * SECOND);
    assert(mosaico_voice_response_tts_due(r, 8 * SECOND - 1, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tts_due(r, 8 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_AMBIGUOUS_EXPIRED);
    assert(mosaico_voice_response_tts_due(r, 61 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_DURATION_EXPIRED);
    assert(mosaico_voice_response_tts_stopped(r, 8, 8, true, false, 8 * SECOND) == MOSAICO_RESPONSE_STOP_MATCHED);
    assert(mosaico_voice_response_tts_due(r, 100 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_view(r).settling);
    assert(mosaico_voice_response_settle_due(r, 8400000 - 1) == MOSAICO_RESPONSE_SETTLE_WAIT);
    assert(mosaico_voice_response_settle_due(r, 8400000) == MOSAICO_RESPONSE_SETTLE_READY);
    assert(mosaico_voice_response_settle_due(r, 8400000) == MOSAICO_RESPONSE_SETTLE_READY);
    assert(mosaico_voice_response_settle_due(r, 11400000 - 1) == MOSAICO_RESPONSE_SETTLE_READY);
    assert(mosaico_voice_response_settle_due(r, 11400000) == MOSAICO_RESPONSE_SETTLE_FORCED);
    assert(mosaico_voice_response_settle_due(r, 11400000) == MOSAICO_RESPONSE_SETTLE_FORCED);
    mosaico_voice_response_drain_finished(r);
    assert(!mosaico_voice_response_view(r).settling);
    assert(mosaico_voice_response_settle_due(r, 100 * SECOND) == MOSAICO_RESPONSE_SETTLE_WAIT);
    mosaico_voice_response_destroy(r);
}

static void test_barrier_stop_identity_and_local_expiry(void)
{
    mosaico_voice_response_t *r = new_response();
    mosaico_voice_response_interrupt(r, 8, true, false, false, SECOND);
    mosaico_voice_response_view_t v = mosaico_voice_response_view(r);
    assert(v.barrier_active && v.barrier_generation == 8);
    mosaico_voice_response_arm_idle_barrier(r, false, SECOND);
    assert(mosaico_voice_response_tts_due(r, 100 * SECOND, false, true) == MOSAICO_RESPONSE_TTS_NONE);
    mosaico_voice_response_arm_idle_barrier(r, true, SECOND);
    mosaico_voice_response_arm_idle_barrier(r, true, 2 * SECOND);
    assert(mosaico_voice_response_tts_due(r, 1450000 - 1, false, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tts_due(r, 1450000, false, true) == MOSAICO_RESPONSE_TTS_BARRIER_EXPIRED);
    assert(mosaico_voice_response_tts_stopped(r, 9, 8, true, true, SECOND) == MOSAICO_RESPONSE_STOP_BARRIER_HELD);
    assert(mosaico_voice_response_tts_stopped(r, 8, 8, true, false, SECOND) == MOSAICO_RESPONSE_STOP_BARRIER_HELD);
    assert(mosaico_voice_response_tts_stopped(r, 8, 8, true, true, SECOND) == MOSAICO_RESPONSE_STOP_BARRIER_RELEASED);
    assert(!mosaico_voice_response_view(r).barrier_active);
    assert(!mosaico_voice_response_stop_seen(r, 8));
    mosaico_voice_response_interrupt(r, 0, true, false, false, SECOND);
    assert(mosaico_voice_response_tts_stopped(r, 9, 8, true, true, SECOND) == MOSAICO_RESPONSE_STOP_BARRIER_RELEASED);
    mosaico_voice_response_interrupt(r, 8, true, false, false, SECOND);
    mosaico_voice_response_await_reply(r, 3 * SECOND, true);
    assert(mosaico_voice_response_tts_due(r, 3450000 - 1, false, true) == MOSAICO_RESPONSE_TTS_NONE);
    assert(mosaico_voice_response_tts_due(r, 3450000, false, true) == MOSAICO_RESPONSE_TTS_BARRIER_EXPIRED);
    mosaico_voice_response_interrupt(r, 8, true, true, true, 4 * SECOND);
    assert(!mosaico_voice_response_view(r).barrier_active);
    assert(mosaico_voice_response_tts_due(r, 100 * SECOND, false, true) == MOSAICO_RESPONSE_TTS_NONE);
    mosaico_voice_response_destroy(r);
}

static void test_input_lifecycles_preserve_only_their_owned_tail(void)
{
    mosaico_voice_response_t *r = new_response();
    mosaico_voice_response_tts_started(r, SECOND);
    mosaico_voice_response_audio_played(r, 2 * SECOND);
    mosaico_voice_response_assistant_text(r, true);
    mosaico_voice_response_begin_input(r, MOSAICO_RESPONSE_INPUT_INTERRUPTED, 3 * SECOND);
    assert(mosaico_voice_response_view(r).settling);
    assert(mosaico_voice_response_settle_due(r, 3400000) == MOSAICO_RESPONSE_SETTLE_READY);
    /* Manual replacement preserves observations until the next START/reset. */
    assert(mosaico_voice_response_tts_due(r, 4500000, true, true) == MOSAICO_RESPONSE_TTS_SILENCE_FINISHED);
    mosaico_voice_response_begin_input(r, MOSAICO_RESPONSE_INPUT_FOLLOWUP, 4 * SECOND);
    assert(mosaico_voice_response_view(r).settling);
    assert(mosaico_voice_response_tts_due(r, 4500000, true, true) == MOSAICO_RESPONSE_TTS_SILENCE_FINISHED);
    mosaico_voice_response_begin_input(r, MOSAICO_RESPONSE_INPUT_BARGE, 4 * SECOND);
    assert(!mosaico_voice_response_view(r).settling);
    assert(mosaico_voice_response_tts_due(r, 100 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_NONE);
    mosaico_voice_response_tts_started(r, 5 * SECOND);
    assert(mosaico_voice_response_tts_due(r, 11 * SECOND, true, true) == MOSAICO_RESPONSE_TTS_FIRST_AUDIO_EXPIRED);
    mosaico_voice_response_tts_finished(r, 12 * SECOND, true);
    mosaico_voice_response_begin_input(r, MOSAICO_RESPONSE_INPUT_TURN, 0);
    assert(!mosaico_voice_response_view(r).settling);
    assert(mosaico_voice_response_due(r, 100 * SECOND) == 0);
    mosaico_voice_response_destroy(r);
}

int main(void)
{
    test_allocation_and_reset();
    test_receipt_close_retry_and_transcript_boundary();
    test_endpoint_does_not_extend_existing_cloud_wait();
    test_long_realtime_command();
    test_tool_windows_are_bounded_and_not_receipts();
    test_tts_observations_and_priority();
    test_tools_after_early_tts_start_keep_audio_wait_bounded();
    test_ambiguous_stop_extends_on_audio_and_settle_retries();
    test_barrier_stop_identity_and_local_expiry();
    test_input_lifecycles_preserve_only_their_owned_tail();
    assert(allocations == 0);
    puts("voice response owner: 9 lifecycle scenarios passed");
    return 0;
}
