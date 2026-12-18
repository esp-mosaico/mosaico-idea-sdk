/* The real realtime owner and sample guard run against checked dependencies.
 * Each fake lock transaction is explicit; PCM checks can require the caller
 * to keep a mailbox tuple and its guard validation inside that transaction. */
#include <assert.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "test_realtime_fake.h"
#include "mosaico_voice_pcm.h"
#include "mosaico_voice_realtime.h"
#include "mosaico_voice_realtime_guard.h"

static int allocations;
static int fail_after = -1;
static unsigned allocation_calls;
static unsigned lock_depth;
static unsigned lock_entries;
static unsigned wake_count;
static unsigned log_count;
static bool require_pcm_lock;
static int64_t now_us = 1000000;
static void (*before_lock_hook)(void *arg);
static void *before_lock_arg;

struct mosaico_voice_pcm {
    uint32_t write_seq;
    uint32_t capacity;
};

void *heap_caps_calloc(size_t count, size_t size, unsigned caps)
{
    assert(lock_depth == 0);
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) ||
           caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    allocation_calls++;
    if (fail_after == 0) return NULL;
    if (fail_after > 0) fail_after--;
    void *pointer = calloc(count, size);
    if (pointer != NULL) allocations++;
    return pointer;
}

void heap_caps_free(void *pointer)
{
    assert(lock_depth == 0);
    if (pointer != NULL) { allocations--; free(pointer); }
}

void test_lock(void *arg)
{
    (void)arg;
    assert(lock_depth == 0);
    /* Publish a racing producer tuple immediately before the owner acquires
     * its lock. An owner that sampled its serial before locking will expose
     * the wrong transaction in the deterministic mailbox race scenarios. */
    if (before_lock_hook != NULL) {
        void (*hook)(void *) = before_lock_hook;
        before_lock_hook = NULL;
        hook(before_lock_arg);
    }
    lock_depth = 1;
    lock_entries++;
}

void test_unlock(void *arg)
{
    (void)arg;
    assert(lock_depth == 1);
    lock_depth = 0;
}

void test_wake(void *arg)
{
    (void)arg;
    assert(lock_depth == 0);
    wake_count++;
}

void test_log(const char *format, ...)
{
    (void)format;
    log_count++;
}

int64_t esp_timer_get_time(void)
{
    return now_us;
}

uint32_t mosaico_voice_pcm_cursor(const mosaico_voice_pcm_t *pcm)
{
    if (require_pcm_lock) assert(lock_depth == 1);
    assert(pcm != NULL);
    return pcm->write_seq;
}

uint32_t mosaico_voice_pcm_capacity(const mosaico_voice_pcm_t *pcm)
{
    if (require_pcm_lock) assert(lock_depth == 1);
    assert(pcm != NULL);
    return pcm->capacity;
}

typedef struct {
    mosaico_voice_realtime_t *owner;
    mosaico_voice_realtime_config_t config;
    portMUX_TYPE lock;
    _Atomic uint32_t audio_generation;
    mosaico_voice_downlink_control_t downlink;
    struct mosaico_voice_pcm pcm;
} fixture_t;

static void configure(fixture_t *f)
{
    memset(f, 0, sizeof(*f));
    atomic_store(&f->audio_generation, 41);
    f->pcm = (struct mosaico_voice_pcm){.write_seq = 20000, .capacity = 32768};
    f->config = (mosaico_voice_realtime_config_t){
        .lock = &f->lock,
        .audio_generation = &f->audio_generation,
        .downlink_control = &f->downlink,
        .pcm = &f->pcm,
        .wake_owner = test_wake,
        .owner_ctx = f,
        .barge_preroll_samples = 2048,
        .followup_preroll_samples = 4096,
    };
}

static void create_fixture(fixture_t *f)
{
    configure(f);
    assert(mosaico_voice_realtime_create(&f->config, &f->owner) == ESP_OK);
    assert(f->owner != NULL);
}

static void destroy_fixture(fixture_t *f)
{
    assert(mosaico_voice_realtime_inflight(f->owner) == 0);
    mosaico_voice_realtime_destroy(f->owner);
    assert(allocations == 0);
    f->owner = NULL;
}

static void start_session(fixture_t *f)
{
    test_lock(&f->lock);
    mosaico_voice_realtime_prepare_listen_locked(f->owner, true);
    test_unlock(&f->lock);
    assert(mosaico_voice_realtime_active(f->owner));
    assert(!mosaico_voice_realtime_closing(f->owner));
}

static uint32_t claim_text(fixture_t *f, uint32_t control_seq, bool *response_after)
{
    uint32_t authorization = 0;
    bool after = false;
    assert(mosaico_voice_realtime_admit_text(f->owner,
            atomic_load(&f->audio_generation), control_seq, &authorization, &after));
    assert(authorization != 0);
    if (response_after != NULL) *response_after = after;
    return authorization;
}

static uint32_t consume_initial_text(fixture_t *f)
{
    uint32_t authorization = claim_text(f, 10, NULL);
    assert(mosaico_voice_realtime_consume_text(f->owner,
            atomic_load(&f->audio_generation), authorization, 10));
    assert(!mosaico_voice_realtime_consume_text(f->owner,
            atomic_load(&f->audio_generation), authorization, 10));
    return authorization;
}

static uint32_t tts_start(fixture_t *f, uint32_t generation, uint32_t control_seq)
{
    uint32_t capture_seq = 0, epoch = 0;
    bool blocked = false;
    atomic_store(&f->downlink.playback_ready_tts_generation, generation - 1);
    test_lock(&f->lock);
    assert(mosaico_voice_realtime_tts_ingress_locked(f->owner,
            atomic_load(&f->audio_generation), control_seq, &blocked));
    assert(!blocked);
    assert(atomic_load(&f->downlink.playback_ready_tts_generation) == 0);
    assert(mosaico_voice_realtime_media_held_locked(f->owner));
    mosaico_voice_realtime_tts_committed_locked(f->owner, generation, &capture_seq, &epoch);
    assert(!mosaico_voice_realtime_media_held_locked(f->owner));
    test_unlock(&f->lock);
    assert(capture_seq == f->pcm.write_seq && epoch != 0);
    assert(mosaico_voice_realtime_epoch(f->owner) == epoch);
    atomic_store(&f->downlink.accepted_tts_generation, generation);
    atomic_store(&f->downlink.pending_tts_generation, 0);
    return epoch;
}

static void prepare_tts(fixture_t *f)
{
    create_fixture(f);
    start_session(f);
    consume_initial_text(f);
    tts_start(f, 77, 20);
}

static bool boundary_waiting(fixture_t *f)
{
    test_lock(&f->lock);
    bool waiting = mosaico_voice_realtime_boundary_waiting_locked(f->owner);
    test_unlock(&f->lock);
    return waiting;
}

static mosaico_voice_realtime_begin_result_t consume_barge(fixture_t *f, uint32_t *read_seq)
{
    const mosaico_voice_realtime_phase_t phase = {.stream_ready = true, .speaking = true};
    return mosaico_voice_realtime_consume_begin(f->owner, phase, read_seq);
}

static void allocation_contract(void)
{
    fixture_t f;
    configure(&f);
    assert(mosaico_voice_realtime_create(&f.config, NULL) == ESP_ERR_INVALID_ARG);
    assert(mosaico_voice_realtime_create(NULL, &f.owner) == ESP_ERR_INVALID_ARG && f.owner == NULL);
    fail_after = 0;
    allocation_calls = 0;
    assert(mosaico_voice_realtime_create(&f.config, &f.owner) == ESP_ERR_NO_MEM);
    assert(f.owner == NULL && allocation_calls == 1 && allocations == 0);
    fail_after = -1;
    mosaico_voice_realtime_destroy(NULL);
    for (unsigned n = 0; n < 5; ++n) {
        mosaico_voice_realtime_config_t bad = f.config;
        if (n == 0) bad.lock = NULL;
        if (n == 1) bad.audio_generation = NULL;
        if (n == 2) bad.downlink_control = NULL;
        if (n == 3) bad.pcm = NULL;
        if (n == 4) bad.wake_owner = NULL;
        f.owner = (void *)1;
        assert(mosaico_voice_realtime_create(&bad, &f.owner) == ESP_ERR_INVALID_ARG);
        assert(f.owner == NULL && allocations == 0);
    }
}

static void manual_callback_lease_survives_reset(void)
{
    fixture_t f;
    create_fixture(&f);
    assert(!mosaico_voice_realtime_active(f.owner));
    bool tracked = false;
    assert(mosaico_voice_realtime_callback_enter(f.owner, true, &tracked) && tracked);
    assert(mosaico_voice_realtime_inflight(f.owner) == 1);
    assert(!mosaico_voice_realtime_take_activity(f.owner));
    mosaico_voice_realtime_reset(f.owner);
    assert(mosaico_voice_realtime_inflight(f.owner) == 1);
    const _Atomic bool *closing = mosaico_voice_realtime_closing_sequence(f.owner);
    test_lock(&f.lock);
    mosaico_voice_realtime_close_admission_locked(f.owner);
    test_unlock(&f.lock);
    assert(atomic_load(closing));
    bool late_tracked = true;
    assert(!mosaico_voice_realtime_callback_enter(f.owner, true, &late_tracked));
    assert(!late_tracked && mosaico_voice_realtime_inflight(f.owner) == 1);
    mosaico_voice_realtime_callback_leave(f.owner, tracked);
    assert(mosaico_voice_realtime_inflight(f.owner) == 0);
    unsigned before = wake_count;
    mosaico_voice_realtime_callback_leave(f.owner, false);
    assert(wake_count == before);
    test_lock(&f.lock);
    mosaico_voice_realtime_open_admission_locked(f.owner);
    test_unlock(&f.lock);
    atomic_store(&f.audio_generation, 0);
    assert(!mosaico_voice_realtime_callback_enter(f.owner, false, &tracked));
    assert(!tracked);
    destroy_fixture(&f);
}

static void initial_nonce_survives_reset_and_recreate(void)
{
    fixture_t f;
    create_fixture(&f);
    start_session(&f);
    uint32_t first = consume_initial_text(&f);
    mosaico_voice_realtime_note_activity(f.owner);
    mosaico_voice_realtime_reset(f.owner);
    assert(mosaico_voice_realtime_take_activity(f.owner));
    assert(!mosaico_voice_realtime_take_activity(f.owner));
    start_session(&f);
    uint32_t second = consume_initial_text(&f);
    assert(first != second);
    assert(!mosaico_voice_realtime_consume_text(f.owner, 41, 0, 0));
    destroy_fixture(&f);
    create_fixture(&f);
    start_session(&f);
    uint32_t third = consume_initial_text(&f);
    assert(third != first && third != second);
    destroy_fixture(&f);
}

static void duplicate_text_preserves_first_exact_claim(void)
{
    fixture_t f;
    create_fixture(&f);
    start_session(&f);
    uint32_t first = claim_text(&f, UINT32_MAX, NULL);
    assert(mosaico_voice_realtime_take_activity(f.owner));
    atomic_store(&f.downlink.playback_ready_tts_generation, 77);
    uint32_t rejected = 9;
    bool after = true;
    assert(!mosaico_voice_realtime_admit_text(f.owner, 41, 1, &rejected, &after));
    assert(rejected == 0 && !after);
    assert(!mosaico_voice_realtime_take_activity(f.owner));
    assert(atomic_load(&f.downlink.playback_ready_tts_generation) == 0);
    assert(mosaico_voice_realtime_rejection_ready(f.owner, true) == 0);
    assert(!mosaico_voice_realtime_consume_text(f.owner, 42, first, UINT32_MAX));
    assert(!mosaico_voice_realtime_consume_text(f.owner, 41, first, 1));
    assert(mosaico_voice_realtime_consume_text(f.owner, 41, first, UINT32_MAX));
    assert(mosaico_voice_realtime_rejection_ready(f.owner, true) == 41);
    assert(mosaico_voice_realtime_rejection_ready(f.owner, true) == 41);
    mosaico_voice_realtime_rejection_retired(f.owner);
    assert(mosaico_voice_realtime_rejection_ready(f.owner, true) == 0);
    destroy_fixture(&f);
}

static void dropped_text_revokes_only_matching_claim(void)
{
    for (unsigned matched = 0; matched < 2; ++matched) {
        fixture_t f;
        create_fixture(&f);
        start_session(&f);
        uint32_t auth = claim_text(&f, 12, NULL);
        mosaico_voice_realtime_reject_dropped_text(f.owner, 41, auth, matched ? 12 : 13);
        assert(mosaico_voice_realtime_rejection_ready(f.owner, true) == (matched ? 41 : 0));
        assert(mosaico_voice_realtime_consume_text(f.owner, 41, auth, 12) == !matched);
        assert(mosaico_voice_realtime_rejection_ready(f.owner, true) == 41);
        destroy_fixture(&f);
    }
}

static void publication_alone_does_not_authorize_text(void)
{
    fixture_t f;
    prepare_tts(&f);
    f.pcm.write_seq = 25000;
    uint32_t request = mosaico_voice_realtime_request_barge(f.owner);
    assert(request != 0 && mosaico_voice_realtime_published_request(f.owner) == request);
    assert(boundary_waiting(&f));
    uint32_t auth = 0;
    bool after = false;
    assert(!mosaico_voice_realtime_admit_text(f.owner, 41, 21, &auth, &after));
    assert(auth == 0);
    uint32_t read_seq = 20000;
    assert(!consume_barge(&f, &read_seq).admitted);
    assert(read_seq == 20000);
    assert(mosaico_voice_realtime_rejection_ready(f.owner, true) == 41);
    destroy_fixture(&f);
}

static void owner_consumption_authorizes_one_exact_begin(void)
{
    fixture_t f;
    prepare_tts(&f);
    f.pcm.write_seq = 25000;
    uint32_t request = mosaico_voice_realtime_request_barge(f.owner);
    assert(request != 0 && mosaico_voice_realtime_request_barge(f.owner) == 0);
    uint32_t read_seq = 20000;
    mosaico_voice_realtime_begin_result_t begin = consume_barge(&f, &read_seq);
    assert(begin.admitted && !begin.followup && begin.request_id == request);
    assert(begin.tts_generation == 77 && begin.followup_token == 0);
    assert(begin.guard_epoch == mosaico_voice_realtime_epoch(f.owner));
    assert(read_seq == 25000 - 2048);
    assert(!consume_barge(&f, &read_seq).admitted);
    bool after = true;
    assert(claim_text(&f, 22, &after) == request && !after);
    assert(mosaico_voice_realtime_consume_text(f.owner, 41, request, 22));
    f.pcm.write_seq = 26000;
    assert(mosaico_voice_realtime_request_finish(f.owner, request, VOICE_REALTIME_BARGE_FINISH_END));
    assert(!mosaico_voice_realtime_request_finish(f.owner, request, VOICE_REALTIME_BARGE_FINISH_CANCEL));
    assert(mosaico_voice_realtime_published_request(f.owner) == 0);
    mosaico_voice_realtime_finish_result_t finish = mosaico_voice_realtime_consume_finish(f.owner, &read_seq);
    assert(finish.applied && finish.action == VOICE_REALTIME_BARGE_FINISH_END);
    assert(finish.request_id == request && finish.release_seq == 26320);
    assert(!mosaico_voice_realtime_consume_finish(f.owner, &read_seq).applied);
    assert(!boundary_waiting(&f));
    destroy_fixture(&f);
}

static void cancelled_begin_revokes_unclaimed_authorization(void)
{
    fixture_t f;
    prepare_tts(&f);
    f.pcm.write_seq = UINT32_MAX - 500;
    /* Start a fresh response near sequence wrap, then capture across it. */
    tts_start(&f, 78, 23);
    f.pcm.write_seq = 3000;
    uint32_t request = mosaico_voice_realtime_request_barge(f.owner);
    uint32_t read_seq = UINT32_MAX - 500;
    assert(consume_barge(&f, &read_seq).admitted);
    assert(read_seq == 3000 - 2048);
    assert(mosaico_voice_realtime_request_finish(f.owner, request, VOICE_REALTIME_BARGE_FINISH_CANCEL));
    mosaico_voice_realtime_finish_result_t finish = mosaico_voice_realtime_consume_finish(f.owner, &read_seq);
    assert(finish.applied && finish.action == VOICE_REALTIME_BARGE_FINISH_CANCEL);
    assert(read_seq == 3000);
    uint32_t auth = 0;
    bool after = false;
    assert(!mosaico_voice_realtime_admit_text(f.owner, 41, 24, &auth, &after));
    assert(auth == 0);
    destroy_fixture(&f);
}

static void replacement_start_invalidates_precommit_begin(void)
{
    fixture_t f;
    prepare_tts(&f);
    f.pcm.write_seq = 25000;
    uint32_t stale_request = mosaico_voice_realtime_request_barge(f.owner);
    tts_start(&f, 78, 21);
    uint32_t read_seq = 20000;
    assert(!consume_barge(&f, &read_seq).admitted);
    assert(read_seq == 20000);
    assert(mosaico_voice_realtime_published_request(f.owner) == 0);
    assert(!mosaico_voice_realtime_request_finish(f.owner, stale_request, VOICE_REALTIME_BARGE_FINISH_END));
    destroy_fixture(&f);
}

static uint32_t prepare_followup(fixture_t *f, uint32_t *read_seq)
{
    prepare_tts(f);
    f->pcm.write_seq = 30000;
    test_lock(&f->lock);
    mosaico_voice_realtime_drain_result_t drain =
            mosaico_voice_realtime_response_drained_locked(f->owner, false,
                    f->pcm.write_seq, read_seq);
    test_unlock(&f->lock);
    assert(drain.token != 0 && !drain.rejected && *read_seq == 30000);
    atomic_store(&f->downlink.accepted_tts_generation, 0);
    atomic_store(&f->downlink.playback_ready_tts_generation, 0);
    assert(mosaico_voice_realtime_followup_token(f->owner) == drain.token);
    return drain.token;
}

static void realtime_callback_activity_and_listen_rollback(void)
{
    fixture_t f;
    create_fixture(&f);
    start_session(&f);
    bool tracked = false;
    assert(mosaico_voice_realtime_callback_enter(f.owner, true, &tracked) && tracked);
    assert(mosaico_voice_realtime_take_activity(f.owner));
    assert(!mosaico_voice_realtime_take_activity(f.owner));
    mosaico_voice_realtime_reset(f.owner);
    start_session(&f);
    assert(mosaico_voice_realtime_inflight(f.owner) == 1);
    test_lock(&f.lock);
    mosaico_voice_realtime_rollback_listen_locked(f.owner);
    test_unlock(&f.lock);
    assert(!mosaico_voice_realtime_active(f.owner) && mosaico_voice_realtime_closing(f.owner));
    bool late_tracked = true;
    assert(!mosaico_voice_realtime_callback_enter(f.owner, false, &late_tracked));
    assert(!late_tracked);
    mosaico_voice_realtime_callback_leave(f.owner, tracked);
    assert(mosaico_voice_realtime_inflight(f.owner) == 0);
    test_lock(&f.lock);
    mosaico_voice_realtime_prepare_listen_locked(f.owner, false);
    test_unlock(&f.lock);
    assert(!mosaico_voice_realtime_active(f.owner) && !mosaico_voice_realtime_closing(f.owner));
    assert(mosaico_voice_realtime_callback_enter(f.owner, true, &tracked));
    assert(!mosaico_voice_realtime_take_activity(f.owner));
    mosaico_voice_realtime_callback_leave(f.owner, tracked);
    destroy_fixture(&f);
}

static void followup_remains_guarded_until_exact_begin_consumption(void)
{
    fixture_t f;
    uint32_t read_seq = 25000;
    uint32_t token = prepare_followup(&f, &read_seq);
    test_lock(&f.lock);
    mosaico_voice_realtime_guard_plan_t plan = mosaico_voice_realtime_plan_locked(f.owner, read_seq, 960);
    test_unlock(&f.lock);
    assert(plan.live_samples == 0);
    assert(mosaico_voice_realtime_request_followup(f.owner, token + 1) == 0);
    f.pcm.write_seq = 36000;
    uint32_t request = mosaico_voice_realtime_request_followup(f.owner, token);
    assert(request != 0 && request != token);
    assert(mosaico_voice_realtime_followup_token(f.owner) == 0);
    assert(mosaico_voice_realtime_request_followup(f.owner, token) == 0);
    assert(!mosaico_voice_realtime_request_expire(f.owner, token));
    test_lock(&f.lock);
    plan = mosaico_voice_realtime_plan_locked(f.owner, read_seq, 960);
    test_unlock(&f.lock);
    assert(plan.live_samples == 0);
    mosaico_voice_realtime_phase_t phase = {.stream_ready = true};
    mosaico_voice_realtime_begin_result_t begin = mosaico_voice_realtime_consume_begin(f.owner, phase, &read_seq);
    assert(begin.admitted && begin.followup && begin.request_id == request);
    assert(begin.followup_token == token && begin.tts_generation == 0);
    assert(read_seq == 36000 - 4096);
    test_lock(&f.lock);
    plan = mosaico_voice_realtime_plan_locked(f.owner, read_seq, 960);
    test_unlock(&f.lock);
    assert(plan.live_samples == 960);
    assert(claim_text(&f, 30, NULL) == request);
    assert(mosaico_voice_realtime_consume_text(f.owner, 41, request, 30));
    destroy_fixture(&f);
}

static void followup_expiry_is_terminal_for_tts_start(void)
{
    fixture_t f;
    uint32_t read_seq = 0;
    uint32_t token = prepare_followup(&f, &read_seq);
    assert(mosaico_voice_realtime_request_expire(f.owner, token));
    assert(mosaico_voice_realtime_followup_token(f.owner) == 0);
    assert(!mosaico_voice_realtime_request_expire(f.owner, token));
    assert(mosaico_voice_realtime_request_followup(f.owner, token) == 0);
    assert(boundary_waiting(&f));
    test_lock(&f.lock);
    assert(mosaico_voice_realtime_start_blocked_locked(f.owner, 41));
    test_unlock(&f.lock);
    f.pcm.write_seq = 40000;
    assert(mosaico_voice_realtime_consume_expire(f.owner, true, &read_seq) == token);
    assert(read_seq == 40000);
    assert(mosaico_voice_realtime_consume_expire(f.owner, true, &read_seq) == 0);
    test_lock(&f.lock);
    assert(mosaico_voice_realtime_start_blocked_locked(f.owner, 41));
    bool blocked = false;
    assert(!mosaico_voice_realtime_tts_ingress_locked(f.owner, 41, 30, &blocked));
    assert(blocked && mosaico_voice_realtime_media_held_locked(f.owner));
    mosaico_voice_realtime_guard_plan_t plan = mosaico_voice_realtime_plan_locked(f.owner, read_seq, 960);
    test_unlock(&f.lock);
    assert(plan.live_samples == 0);
    destroy_fixture(&f);
}

static void tts_ingress_invalidates_followup_before_wire_commit(void)
{
    fixture_t f;
    uint32_t read_seq = 0;
    uint32_t token = prepare_followup(&f, &read_seq);
    test_lock(&f.lock);
    bool blocked = false;
    assert(mosaico_voice_realtime_tts_ingress_locked(f.owner, 41, 30, &blocked));
    assert(!blocked && mosaico_voice_realtime_media_held_locked(f.owner));
    test_unlock(&f.lock);
    assert(mosaico_voice_realtime_followup_token(f.owner) == 0);
    assert(mosaico_voice_realtime_request_followup(f.owner, token) == 0);
    assert(!mosaico_voice_realtime_request_expire(f.owner, token));
    assert(read_seq == 30000);
    destroy_fixture(&f);
}

static void pending_followup_begin_is_superseded_by_tts_ingress(void)
{
    fixture_t f;
    uint32_t read_seq = 0;
    uint32_t token = prepare_followup(&f, &read_seq);
    f.pcm.write_seq = 36000;
    uint32_t request = mosaico_voice_realtime_request_followup(f.owner, token);
    assert(request != 0);
    test_lock(&f.lock);
    bool blocked = false;
    assert(mosaico_voice_realtime_tts_ingress_locked(f.owner, 41, 30, &blocked));
    test_unlock(&f.lock);
    mosaico_voice_realtime_phase_t phase = {.stream_ready = true};
    assert(!mosaico_voice_realtime_consume_begin(f.owner, phase, &read_seq).admitted);
    assert(read_seq == 30000 && mosaico_voice_realtime_published_request(f.owner) == 0);
    assert(!mosaico_voice_realtime_request_finish(f.owner, request, VOICE_REALTIME_BARGE_FINISH_END));
    destroy_fixture(&f);
}

static void response_drain_respects_turns_and_unconsumed_transcripts(void)
{
    fixture_t f;
    prepare_tts(&f);
    uint32_t read_seq = 25000;
    test_lock(&f.lock);
    mosaico_voice_realtime_drain_result_t drain =
            mosaico_voice_realtime_response_drained_locked(f.owner, true, 30000, &read_seq);
    test_unlock(&f.lock);
    assert(drain.token == 0 && !drain.rejected && read_seq == 25000);
    destroy_fixture(&f);

    create_fixture(&f);
    start_session(&f);
    /* Keep the initial transcript authorization unclaimed as the response ends. */
    tts_start(&f, 77, 20);
    atomic_store(&f.downlink.playback_ready_tts_generation, 77);
    test_lock(&f.lock);
    drain = mosaico_voice_realtime_response_drained_locked(f.owner, false, 30000, &read_seq);
    assert(mosaico_voice_realtime_media_held_locked(f.owner));
    test_unlock(&f.lock);
    assert(drain.token == 0 && drain.rejected);
    assert(atomic_load(&f.downlink.playback_ready_tts_generation) == 0);
    assert(mosaico_voice_realtime_rejection_ready(f.owner, true) == 41);
    destroy_fixture(&f);
}

typedef struct {
    fixture_t *fixture;
    uint32_t request, token;
    voice_realtime_barge_finish_t action;
} race_t;

static void publish_barge_at_lock(void *arg)
{
    race_t *race = arg;
    race->fixture->pcm.write_seq = 28000;
    race->request = mosaico_voice_realtime_request_barge(race->fixture->owner);
    assert(race->request != 0);
}

static void publish_finish_at_lock(void *arg)
{
    race_t *race = arg;
    race->fixture->pcm.write_seq = 29000;
    assert(mosaico_voice_realtime_request_finish(race->fixture->owner, race->request, race->action));
}

static void publish_expiry_at_lock(void *arg)
{
    race_t *race = arg;
    assert(mosaico_voice_realtime_request_expire(race->fixture->owner, race->token));
}

static void publish_rejection_at_lock(void *arg)
{
    race_t *race = arg;
    mosaico_voice_realtime_reject(race->fixture->owner, 41);
}

static void mailbox_consumers_snapshot_after_acquiring_lock(void)
{
    fixture_t f;
    prepare_tts(&f);
    f.pcm.write_seq = 24000;
    uint32_t old_request = mosaico_voice_realtime_request_barge(f.owner);
    assert(mosaico_voice_realtime_request_finish(f.owner, old_request, VOICE_REALTIME_BARGE_FINISH_END));
    race_t race = {.fixture = &f};
    before_lock_hook = publish_barge_at_lock;
    before_lock_arg = &race;
    uint32_t read_seq = 20000;
    mosaico_voice_realtime_begin_result_t begin = consume_barge(&f, &read_seq);
    assert(before_lock_hook == NULL && race.request != old_request);
    assert(begin.admitted && begin.request_id == race.request);
    assert(read_seq == 28000 - 2048);
    assert(!mosaico_voice_realtime_consume_finish(f.owner, &read_seq).applied);
    assert(claim_text(&f, 30, NULL) == race.request);
    assert(mosaico_voice_realtime_consume_text(f.owner, 41, race.request, 30));
    before_lock_hook = publish_finish_at_lock;
    before_lock_arg = &race;
    race.action = VOICE_REALTIME_BARGE_FINISH_CANCEL;
    mosaico_voice_realtime_finish_result_t finish = mosaico_voice_realtime_consume_finish(f.owner, &read_seq);
    assert(before_lock_hook == NULL && finish.applied && finish.request_id == race.request);
    assert(finish.action == VOICE_REALTIME_BARGE_FINISH_CANCEL && read_seq == 29000);
    destroy_fixture(&f);

    race.token = prepare_followup(&f, &read_seq);
    f.pcm.write_seq = 32000;
    before_lock_hook = publish_expiry_at_lock;
    before_lock_arg = &race;
    assert(mosaico_voice_realtime_consume_expire(f.owner, true, &read_seq) == race.token);
    assert(before_lock_hook == NULL && read_seq == 32000);
    destroy_fixture(&f);

    create_fixture(&f);
    start_session(&f);
    before_lock_hook = publish_rejection_at_lock;
    before_lock_arg = &race;
    assert(mosaico_voice_realtime_rejection_ready(f.owner, true) == 41);
    assert(before_lock_hook == NULL);
    destroy_fixture(&f);
}

static void stale_frame_plan_cannot_override_replacement_guard(void)
{
    fixture_t f;
    prepare_tts(&f);
    uint32_t read_seq = 19500;
    test_lock(&f.lock);
    mosaico_voice_realtime_guard_plan_t plan = mosaico_voice_realtime_plan_locked(f.owner, read_seq, 960);
    test_unlock(&f.lock);
    assert(plan.live_samples == 500 && plan.catch_up_after_send);
    f.pcm.write_seq = 22000;
    uint32_t replacement_epoch = tts_start(&f, 78, 30);
    assert(replacement_epoch != plan.epoch);
    read_seq += 960;
    test_lock(&f.lock);
    mosaico_voice_realtime_finish_frame_locked(f.owner, &plan, 23000, &read_seq);
    mosaico_voice_realtime_accept_tts_locked(f.owner, 78, 22000, replacement_epoch);
    test_unlock(&f.lock);
    assert(read_seq == 20460);
    assert(mosaico_voice_realtime_epoch(f.owner) == replacement_epoch);
    test_lock(&f.lock);
    mosaico_voice_realtime_hold_media_locked(f.owner);
    plan = mosaico_voice_realtime_plan_locked(f.owner, 19500, 960);
    test_unlock(&f.lock);
    assert(plan.live_samples == 0 && !plan.catch_up_after_send);
    destroy_fixture(&f);
}

int main(void)
{
    require_pcm_lock = true;
    allocation_contract();
    manual_callback_lease_survives_reset();
    initial_nonce_survives_reset_and_recreate();
    duplicate_text_preserves_first_exact_claim();
    dropped_text_revokes_only_matching_claim();
    publication_alone_does_not_authorize_text();
    owner_consumption_authorizes_one_exact_begin();
    cancelled_begin_revokes_unclaimed_authorization();
    replacement_start_invalidates_precommit_begin();
    realtime_callback_activity_and_listen_rollback();
    followup_remains_guarded_until_exact_begin_consumption();
    followup_expiry_is_terminal_for_tts_start();
    tts_ingress_invalidates_followup_before_wire_commit();
    pending_followup_begin_is_superseded_by_tts_ingress();
    response_drain_respects_turns_and_unconsumed_transcripts();
    mailbox_consumers_snapshot_after_acquiring_lock();
    stale_frame_plan_cannot_override_replacement_guard();
    assert(allocations == 0 && lock_depth == 0 && lock_entries > 0 && wake_count > 0);
    puts("17 production realtime-owner scenarios passed");
    return 0;
}
