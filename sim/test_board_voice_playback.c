#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

#include "board_audio_playback_tail.h"
#include "board_playback_reference.h"
#include "board_voice_playback_claim.h"

typedef enum {
    INJECT_NONE = 0,
    INJECT_STREAM_ENABLE_AFTER_FALSE,
    INJECT_EFFECT_DISABLE_AFTER_TRUE,
} injection_t;

typedef struct {
    board_playback_reference_state_t *state;
    injection_t injection;
    bool applied;
    unsigned calls;
} reference_sink_t;

static void apply_reference(bool active, void *context)
{
    reference_sink_t *sink = context;
    sink->applied = active;
    sink->calls++;

    /* Deterministically model another core changing a source after this
     * caller took its publication snapshot but before it rechecks the mask. */
    if (sink->injection == INJECT_STREAM_ENABLE_AFTER_FALSE && !active) {
        sink->injection = INJECT_NONE;
        atomic_fetch_or_explicit(
                &sink->state->sources,
                BOARD_PLAYBACK_REFERENCE_PRODUCT_STREAM,
                memory_order_acq_rel);
    } else if (sink->injection == INJECT_EFFECT_DISABLE_AFTER_TRUE && active) {
        sink->injection = INJECT_NONE;
        atomic_fetch_and_explicit(
                &sink->state->sources,
                ~BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT,
                memory_order_acq_rel);
    }
}

static void test_token_rejects_aba_release(void)
{
    board_voice_playback_claim_t claim = {0};
    uint64_t first = board_voice_playback_claim_begin(&claim);
    board_voice_playback_claim_invalidate(&claim);
    uint64_t replacement = board_voice_playback_claim_begin(&claim);

    assert(first != replacement);
    assert(!board_voice_playback_claim_release(&claim, first));
    assert(claim.active_token == replacement);
    assert(board_voice_playback_claim_release(&claim, replacement));
    assert(claim.active_token == 0);

    claim.generation = UINT64_MAX;
    assert(board_voice_playback_claim_begin(&claim) == 1);
}

static void test_sources_are_independent(void)
{
    board_playback_reference_state_t state = {0};
    reference_sink_t sink = {.state = &state};

    board_playback_reference_set(
            &state, BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT, true,
            apply_reference, &sink);
    assert(sink.applied);
    board_playback_reference_set(
            &state, BOARD_PLAYBACK_REFERENCE_PRODUCT_STREAM, true,
            apply_reference, &sink);
    assert(board_playback_reference_sources(&state) ==
           (BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT |
            BOARD_PLAYBACK_REFERENCE_PRODUCT_STREAM));

    board_playback_reference_set(
            &state, BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT, false,
            apply_reference, &sink);
    assert(sink.applied);
    assert(board_playback_reference_sources(&state) ==
           BOARD_PLAYBACK_REFERENCE_PRODUCT_STREAM);
    board_playback_reference_set(
            &state, BOARD_PLAYBACK_REFERENCE_PRODUCT_STREAM, false,
            apply_reference, &sink);
    assert(!sink.applied);
    assert(board_playback_reference_sources(&state) == 0);
    assert(sink.calls == 2);
}

static void test_stale_publication_is_reconciled(void)
{
    board_playback_reference_state_t state = {
        .sources = ATOMIC_VAR_INIT(BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT),
    };
    reference_sink_t sink = {
        .state = &state,
        .injection = INJECT_STREAM_ENABLE_AFTER_FALSE,
    };
    board_playback_reference_set(
            &state, BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT, false,
            apply_reference, &sink);
    assert(sink.calls == 2);
    assert(sink.applied);
    assert(board_playback_reference_sources(&state) ==
           BOARD_PLAYBACK_REFERENCE_PRODUCT_STREAM);

    atomic_store_explicit(&state.sources, 0, memory_order_release);
    sink = (reference_sink_t) {
        .state = &state,
        .injection = INJECT_EFFECT_DISABLE_AFTER_TRUE,
    };
    board_playback_reference_set(
            &state, BOARD_PLAYBACK_REFERENCE_PRODUCT_EFFECT, true,
            apply_reference, &sink);
    assert(sink.calls == 2);
    assert(!sink.applied);
    assert(board_playback_reference_sources(&state) == 0);
}

static void test_preempted_tail_cannot_clear_replacement_reference(void)
{
    board_voice_playback_claim_t reference_claim = {0};
    board_audio_playback_tail_state_t tail = {0};
    uint64_t expired = 0;

    uint64_t preempted = board_voice_playback_claim_begin(&reference_claim);
    board_audio_playback_tail_schedule(&tail, preempted, 100, 9);
    assert(board_audio_playback_tail_take_due(&tail, 109, &expired));

    /* The audio owner claimed the old expiry, but a new effect won the voice
     * mutex before that callback could publish. Its generation must survive. */
    uint64_t replacement = board_voice_playback_claim_begin(&reference_claim);
    assert(expired == preempted);
    assert(!board_voice_playback_claim_release(&reference_claim, expired));
    assert(reference_claim.active_token == replacement);

    board_audio_playback_tail_schedule(&tail, replacement, 110, 9);
    assert(board_audio_playback_tail_take_due(&tail, 119, &expired));
    assert(board_voice_playback_claim_release(&reference_claim, expired));
}

int main(void)
{
    test_token_rejects_aba_release();
    test_sources_are_independent();
    test_stale_publication_is_reconciled();
    test_preempted_tail_cannot_clear_replacement_reference();
    puts("board voice playback ownership tests passed");
    return 0;
}
