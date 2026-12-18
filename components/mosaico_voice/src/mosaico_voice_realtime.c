#include "mosaico_voice_realtime.h"
#include <inttypes.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE
static const char *TAG = "mosaico_voice";
#define VOICE_PCM_OVERWRITE_GUARD_SAMPLES (MOSAICO_VOICE_UPLINK_FRAME_SAMPLES + MOSAICO_VOICE_PCM_INGRESS_CHUNK_SAMPLES)
#define VOICE_BARGE_PREROLL_SAMPLES ctx->config.barge_preroll_samples
#define VOICE_FOLLOWUP_PREROLL_SAMPLES ctx->config.followup_preroll_samples
#define VOICE_POSTROLL_SAMPLES ((MOSAICO_VOICE_SAMPLE_RATE_HZ * 20u) / 1000u)

/* Every field is protected by s_turn_lock. Producers use this owner-published
 * snapshot instead of reading ordinary owner-task fields. The public follow-up
 * token is deliberately distinct from the guard's lease-local epoch. */
typedef struct {
    uint32_t audio_generation;
    uint32_t published_followup_token;
    uint32_t consumed_followup_token;
    uint32_t followup_guard_epoch;
    uint32_t user_text_authorization_id;
    uint32_t user_text_authorization_tts_control_seq;
    uint32_t user_text_claimed_id;
    uint32_t user_text_claimed_control_seq;
    uint32_t last_tts_start_control_seq;
    bool user_text_requires_local_begin;
    bool followup_expire_requested;
    bool protocol_rejected;
} voice_realtime_admission_snapshot_t;

struct mosaico_voice_realtime {
    mosaico_voice_realtime_config_t config;
    _Atomic bool realtime_lease_active;
    _Atomic bool realtime_lease_closing;
    _Atomic uint32_t requested_realtime_activity_seq;
    _Atomic uint32_t requested_realtime_barge_serial;
    _Atomic uint32_t requested_realtime_barge_audio_generation;
    _Atomic uint32_t requested_realtime_barge_tts_generation;
    _Atomic uint32_t requested_realtime_barge_guard_epoch;
    _Atomic uint32_t requested_realtime_barge_followup_token;
    _Atomic uint32_t requested_realtime_barge_rewind_seq;
    _Atomic uint32_t published_realtime_barge_request_id;
    _Atomic uint32_t published_realtime_followup_token;
    _Atomic uint32_t requested_realtime_followup_expire_serial;
    _Atomic uint32_t requested_realtime_followup_expire_token;
    _Atomic uint32_t requested_realtime_followup_expire_audio_generation;
    _Atomic uint32_t requested_realtime_followup_expire_guard_epoch;
    _Atomic uint32_t requested_realtime_protocol_reject_serial;
    _Atomic uint32_t requested_realtime_protocol_reject_audio_generation;
    _Atomic uint32_t requested_realtime_barge_finish_serial;
    _Atomic uint32_t requested_realtime_barge_finish_request_id;
    _Atomic uint32_t requested_realtime_barge_finish_release_seq;
    _Atomic int requested_realtime_barge_finish_action;
    _Atomic uint32_t realtime_guard_epoch;
    _Atomic uint32_t realtime_callback_inflight;
    uint32_t observed_realtime_activity_seq;
    uint32_t observed_realtime_barge_serial;
    uint32_t observed_realtime_barge_finish_serial;
    uint32_t observed_realtime_followup_expire_serial;
    uint32_t observed_realtime_protocol_reject_serial;
    uint32_t pending_realtime_protocol_reject_audio_generation;
    uint32_t realtime_barge_request_id;
    bool realtime_media_fail_closed;
    mosaico_voice_realtime_guard_t realtime_guard;
    voice_realtime_admission_snapshot_t realtime_admission;
};

/* Deliberately process-scoped: reset/re-init must not recreate held tokens. */
static _Atomic uint32_t s_realtime_followup_token_nonce;

static uint32_t voice_next_realtime_followup_token(void)
{
    uint32_t observed = atomic_load_explicit(
            &s_realtime_followup_token_nonce, memory_order_acquire);
    for (;;) {
        uint32_t next = observed + 1u;
        if (next == 0) next = 1u;
        if (atomic_compare_exchange_weak_explicit(
                    &s_realtime_followup_token_nonce, &observed, next,
                    memory_order_acq_rel, memory_order_acquire)) {
            return next;
        }
    }
}

esp_err_t mosaico_voice_realtime_create(const mosaico_voice_realtime_config_t *config, mosaico_voice_realtime_t **out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (config == NULL || config->lock == NULL || config->audio_generation == NULL ||
            config->downlink_control == NULL || config->pcm == NULL || config->wake_owner == NULL)
        return ESP_ERR_INVALID_ARG;
    mosaico_voice_realtime_t *ctx = heap_caps_calloc(1, sizeof(*ctx), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (ctx == NULL) return ESP_ERR_NO_MEM;
    ctx->config = *config;
    *out = ctx;
    return ESP_OK;
}

void mosaico_voice_realtime_destroy(mosaico_voice_realtime_t *ctx)
{
    heap_caps_free(ctx);
}

static bool voice_publish_realtime_protocol_reject_locked(
        mosaico_voice_realtime_t *ctx, uint32_t audio_generation)
{
    if (audio_generation == 0 ||
            ctx->realtime_admission.audio_generation != audio_generation ||
            audio_generation != atomic_load_explicit(
                    ctx->config.audio_generation,
                    memory_order_acquire) ||
            !atomic_load_explicit(&ctx->realtime_lease_active,
                                  memory_order_acquire) ||
            atomic_load_explicit(&ctx->realtime_lease_closing,
                                 memory_order_acquire)) {
        return false;
    }
    if (ctx->realtime_admission.protocol_rejected) {
        return true;
    }

    ctx->realtime_admission.protocol_rejected = true;
    ctx->realtime_admission.published_followup_token = 0;
    ctx->realtime_admission.consumed_followup_token = 0;
    ctx->realtime_admission.followup_guard_epoch = 0;
    ctx->realtime_admission.user_text_authorization_id = 0;
    ctx->realtime_admission.user_text_authorization_tts_control_seq = 0;
    /* Preserve an earlier exact claim already queued for the owner. A later
     * unauthorized duplicate closes media immediately but must not erase the
     * first authorized transcript before it is consumed exactly once. */
    ctx->realtime_media_fail_closed = true;
    atomic_store_explicit(&ctx->config.downlink_control->playback_ready_tts_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->published_realtime_followup_token, 0,
                          memory_order_relaxed);
    atomic_store_explicit(&ctx->published_realtime_barge_request_id, 0,
                          memory_order_relaxed);
    atomic_store_explicit(
            &ctx->requested_realtime_protocol_reject_audio_generation,
            audio_generation, memory_order_relaxed);
    uint32_t serial = atomic_load_explicit(
            &ctx->requested_realtime_protocol_reject_serial,
            memory_order_relaxed) + 1u;
    if (serial == 0) serial = 1u;
    atomic_store_explicit(&ctx->requested_realtime_protocol_reject_serial,
                          serial, memory_order_release);
    return true;
}

static bool voice_realtime_tts_start_blocked_locked(
        const mosaico_voice_realtime_t *ctx, uint32_t audio_generation)
{
    if (!atomic_load_explicit(&ctx->realtime_lease_active,
                              memory_order_acquire)) {
        return false;
    }
    return ctx->realtime_admission.audio_generation != audio_generation ||
           ctx->realtime_admission.protocol_rejected ||
           ctx->realtime_admission.followup_expire_requested ||
           atomic_load_explicit(
                   &ctx->requested_realtime_followup_expire_serial,
                   memory_order_acquire) !=
                   ctx->observed_realtime_followup_expire_serial;
}

void mosaico_voice_realtime_reject(
        mosaico_voice_realtime_t *ctx, uint32_t audio_generation)
{
    bool published = false;
    portENTER_CRITICAL(ctx->config.lock);
    published = voice_publish_realtime_protocol_reject_locked(
            ctx, audio_generation);
    portEXIT_CRITICAL(ctx->config.lock);
    if (published) ctx->config.wake_owner(ctx->config.owner_ctx);
}

bool mosaico_voice_realtime_admit_text(
        mosaico_voice_realtime_t *ctx,
        uint32_t audio_generation,
        uint32_t control_seq,
        uint32_t *authorization_id,
        bool *response_started_after_authorization)
{
    if (authorization_id == NULL ||
            response_started_after_authorization == NULL) {
        return false;
    }
    *authorization_id = 0;
    *response_started_after_authorization = false;

    bool admitted = true;
    bool rejected = false;
    portENTER_CRITICAL(ctx->config.lock);
    const bool realtime_current =
            atomic_load_explicit(&ctx->realtime_lease_active,
                                 memory_order_acquire) &&
            !atomic_load_explicit(&ctx->realtime_lease_closing,
                                  memory_order_acquire) &&
            ctx->realtime_admission.audio_generation == audio_generation;
    if (realtime_current &&
            ctx->realtime_admission.user_text_requires_local_begin) {
        const uint32_t request_id =
                ctx->realtime_admission.user_text_authorization_id;
        if (!ctx->realtime_admission.protocol_rejected && request_id != 0 &&
                ctx->realtime_admission.user_text_claimed_id == 0) {
            const uint32_t authorization_tts_control_seq =
                    ctx->realtime_admission.user_text_authorization_tts_control_seq;
            ctx->realtime_admission.user_text_authorization_id = 0;
            ctx->realtime_admission.user_text_claimed_id = request_id;
            ctx->realtime_admission.user_text_claimed_control_seq = control_seq;
            *response_started_after_authorization =
                    ctx->realtime_admission.last_tts_start_control_seq !=
                    authorization_tts_control_seq;
            ctx->realtime_admission.user_text_authorization_tts_control_seq =
                    0;
            /* USER_TEXT enters its callback lease without publishing activity.
             * Commit activity only with the exact authorization so a rejected
             * duplicate cannot extend the realtime idle deadline. */
            atomic_fetch_add_explicit(
                    &ctx->requested_realtime_activity_seq, 1u,
                    memory_order_release);
            *authorization_id = request_id;
        } else {
            admitted = false;
            rejected = voice_publish_realtime_protocol_reject_locked(
                    ctx, audio_generation);
        }
    }
    portEXIT_CRITICAL(ctx->config.lock);
    if (rejected) ctx->config.wake_owner(ctx->config.owner_ctx);
    return admitted;
}

bool mosaico_voice_realtime_callback_enter(mosaico_voice_realtime_t *ctx,
                                          bool publish_activity,
                                          bool *tracked)
{
    if (ctx == NULL || tracked == NULL) {
        return false;
    }

    bool admitted = false;
    bool overflow = false;
    *tracked = false;
    portENTER_CRITICAL(ctx->config.lock);
    if (!atomic_load_explicit(&ctx->realtime_lease_closing,
                              memory_order_acquire) &&
            atomic_load_explicit(ctx->config.audio_generation,
                                 memory_order_acquire) != 0) {
        admitted = true;
        uint32_t inflight = atomic_load_explicit(
                &ctx->realtime_callback_inflight, memory_order_relaxed);
        if (inflight == UINT32_MAX) {
            admitted = false;
            overflow = true;
        } else {
            atomic_fetch_add_explicit(&ctx->realtime_callback_inflight, 1u,
                                      memory_order_acq_rel);
            if (publish_activity &&
                    atomic_load_explicit(&ctx->realtime_lease_active,
                                         memory_order_acquire)) {
                atomic_fetch_add_explicit(
                        &ctx->requested_realtime_activity_seq, 1u,
                        memory_order_release);
            }
            *tracked = true;
        }
    }
    portEXIT_CRITICAL(ctx->config.lock);
    if (overflow) {
        ESP_LOGE(TAG, "realtime callback lease overflow");
    }
    return admitted;
}

void mosaico_voice_realtime_callback_leave(mosaico_voice_realtime_t *ctx, bool tracked)
{
    if (!tracked) {
        return;
    }
    uint32_t previous = atomic_fetch_sub_explicit(
            &ctx->realtime_callback_inflight, 1u, memory_order_acq_rel);
    if (previous == 0) {
        atomic_store_explicit(&ctx->realtime_callback_inflight, 0,
                              memory_order_release);
        ESP_LOGE(TAG, "realtime callback lease underflow");
    }
    ctx->config.wake_owner(ctx->config.owner_ctx);
}

void mosaico_voice_realtime_reset(mosaico_voice_realtime_t *ctx)
{
    portENTER_CRITICAL(ctx->config.lock);
    mosaico_voice_realtime_guard_reset(&ctx->realtime_guard);
    atomic_store_explicit(&ctx->realtime_guard_epoch, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->published_realtime_barge_request_id, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->published_realtime_followup_token, 0,
                          memory_order_release);
    memset(&ctx->realtime_admission, 0, sizeof(ctx->realtime_admission));
    ctx->realtime_barge_request_id = 0;
    ctx->realtime_media_fail_closed = false;
    ctx->observed_realtime_barge_serial = atomic_load_explicit(
            &ctx->requested_realtime_barge_serial, memory_order_acquire);
    ctx->observed_realtime_barge_finish_serial = atomic_load_explicit(
            &ctx->requested_realtime_barge_finish_serial,
            memory_order_acquire);
    ctx->observed_realtime_followup_expire_serial = atomic_load_explicit(
            &ctx->requested_realtime_followup_expire_serial,
            memory_order_acquire);
    ctx->observed_realtime_protocol_reject_serial = atomic_load_explicit(
            &ctx->requested_realtime_protocol_reject_serial,
            memory_order_acquire);
    ctx->pending_realtime_protocol_reject_audio_generation = 0;
    portEXIT_CRITICAL(ctx->config.lock);
}

void mosaico_voice_realtime_reject_dropped_text(mosaico_voice_realtime_t *ctx, uint32_t audio_generation, uint32_t authorization_id, uint32_t control_seq)
{
    bool published = false;
    portENTER_CRITICAL(ctx->config.lock);
    if (
            ctx->realtime_admission.audio_generation ==
                    audio_generation &&
            ctx->realtime_admission.user_text_claimed_id ==
                    authorization_id &&
            ctx->realtime_admission.user_text_claimed_control_seq ==
                    control_seq) {
        /* No owner event exists for a failed queue publication. Revoke this
         * exact claim before rejection so close reconciliation cannot wait on
         * an authorization that can never be delivered. */
        ctx->realtime_admission.user_text_claimed_id = 0;
        ctx->realtime_admission.user_text_claimed_control_seq = 0;
    }
    {
        published = voice_publish_realtime_protocol_reject_locked(
                ctx, audio_generation);
    }
    portEXIT_CRITICAL(ctx->config.lock);
    if (published) ctx->config.wake_owner(ctx->config.owner_ctx);
}

bool mosaico_voice_realtime_consume_text(mosaico_voice_realtime_t *ctx, uint32_t audio_generation, uint32_t authorization_id, uint32_t control_seq)
{
    if (audio_generation == 0 || authorization_id == 0) return false;
    bool consumed = false;
    portENTER_CRITICAL(ctx->config.lock);
    if (ctx->realtime_admission.audio_generation ==
                    audio_generation &&
            ctx->realtime_admission.user_text_claimed_id ==
                    authorization_id &&
            ctx->realtime_admission.user_text_claimed_control_seq ==
                    control_seq) {
        ctx->realtime_admission.user_text_claimed_id = 0;
        ctx->realtime_admission.user_text_claimed_control_seq = 0;
        consumed = true;
    }
    portEXIT_CRITICAL(ctx->config.lock);
    return consumed;
}

uint32_t mosaico_voice_realtime_request_barge(mosaico_voice_realtime_t *ctx)
{
    uint32_t request_id = 0;
    portENTER_CRITICAL(ctx->config.lock);
    const uint32_t audio_generation = atomic_load_explicit(
            ctx->config.audio_generation,
            memory_order_acquire);
    const uint32_t tts_generation = atomic_load_explicit(
            &ctx->config.downlink_control->accepted_tts_generation, memory_order_acquire);
    const uint32_t guard_epoch = atomic_load_explicit(
            &ctx->realtime_guard_epoch, memory_order_acquire);
    const bool lease_current = audio_generation != 0 && tts_generation != 0 &&
            guard_epoch != 0 &&
            atomic_load_explicit(&ctx->realtime_lease_active,
                                 memory_order_acquire) &&
            !atomic_load_explicit(&ctx->realtime_lease_closing,
                                  memory_order_acquire) &&
            atomic_load_explicit(&ctx->published_realtime_barge_request_id,
                                 memory_order_acquire) == 0 &&
            ctx->realtime_guard.state ==
                    MOSAICO_VOICE_REALTIME_MEDIA_TTS_GUARDED &&
            ctx->realtime_guard.tts_generation == tts_generation &&
            ctx->realtime_guard.epoch == guard_epoch &&
            ctx->realtime_admission.audio_generation == audio_generation &&
            !ctx->realtime_media_fail_closed &&
            !ctx->realtime_admission.protocol_rejected &&
            ctx->realtime_admission.user_text_authorization_id == 0 &&
            ctx->realtime_admission.user_text_claimed_id == 0;
    if (lease_current && mosaico_voice_pcm_capacity(ctx->config.pcm) > VOICE_PCM_OVERWRITE_GUARD_SAMPLES) {
        request_id = voice_next_realtime_followup_token();
        const uint32_t write_seq = mosaico_voice_pcm_cursor(ctx->config.pcm);
        const uint32_t retained_samples =
                mosaico_voice_pcm_capacity(ctx->config.pcm) - VOICE_PCM_OVERWRITE_GUARD_SAMPLES;
        const uint32_t rewind_samples = VOICE_BARGE_PREROLL_SAMPLES < retained_samples
                ? VOICE_BARGE_PREROLL_SAMPLES : retained_samples;
        atomic_store_explicit(&ctx->published_realtime_barge_request_id, request_id,
                              memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_audio_generation,
                audio_generation, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_tts_generation,
                tts_generation, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_guard_epoch,
                guard_epoch, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_followup_token,
                0, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_rewind_seq,
                write_seq - rewind_samples, memory_order_relaxed);
        /* Commit last so the owner acquires a complete generation tuple. */
        atomic_store_explicit(&ctx->requested_realtime_barge_serial,
                              request_id, memory_order_release);
    }
    portEXIT_CRITICAL(ctx->config.lock);

    if (request_id != 0) ctx->config.wake_owner(ctx->config.owner_ctx);
    return request_id;
}

uint32_t mosaico_voice_realtime_followup_token(mosaico_voice_realtime_t *ctx)
{
    uint32_t token = 0;
    portENTER_CRITICAL(ctx->config.lock);
    const uint32_t published_token = atomic_load_explicit(
            &ctx->published_realtime_followup_token,
            memory_order_acquire);
    const voice_realtime_admission_snapshot_t *admission =
            &ctx->realtime_admission;
    const bool lease_current = admission->audio_generation != 0 &&
            atomic_load_explicit(&ctx->realtime_lease_active,
                                 memory_order_acquire) &&
            !atomic_load_explicit(&ctx->realtime_lease_closing,
                                  memory_order_acquire);
    if (lease_current && !ctx->realtime_media_fail_closed &&
            !admission->followup_expire_requested &&
            !admission->protocol_rejected &&
            published_token != 0 &&
            admission->published_followup_token == published_token &&
            admission->consumed_followup_token == 0 &&
            admission->followup_guard_epoch != 0 &&
            atomic_load_explicit(&ctx->config.downlink_control->pending_tts_generation,
                                 memory_order_acquire) == 0 &&
            atomic_load_explicit(&ctx->config.downlink_control->accepted_tts_generation,
                                 memory_order_acquire) == 0 &&
            atomic_load_explicit(&ctx->published_realtime_barge_request_id,
                                 memory_order_acquire) == 0 &&
            ctx->realtime_guard.state ==
                    MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED &&
            ctx->realtime_guard.epoch ==
                    admission->followup_guard_epoch) {
        token = published_token;
    }
    portEXIT_CRITICAL(ctx->config.lock);

    return token;
}

uint32_t mosaico_voice_realtime_request_followup(mosaico_voice_realtime_t *ctx, uint32_t token)
{
    if (token == 0) return 0;

    uint32_t request_id = 0;
    portENTER_CRITICAL(ctx->config.lock);
    const uint32_t audio_generation =
            ctx->realtime_admission.audio_generation;
    const uint32_t guard_epoch =
            ctx->realtime_admission.followup_guard_epoch;
    const bool lease_current = audio_generation != 0 && guard_epoch != 0 &&
            atomic_load_explicit(&ctx->realtime_lease_active,
                                 memory_order_acquire) &&
            !atomic_load_explicit(&ctx->realtime_lease_closing,
                                  memory_order_acquire);
    if (lease_current && !ctx->realtime_media_fail_closed &&
            !ctx->realtime_admission.followup_expire_requested &&
            !ctx->realtime_admission.protocol_rejected &&
            atomic_load_explicit(&ctx->published_realtime_followup_token,
                                 memory_order_acquire) == token &&
            ctx->realtime_admission.published_followup_token == token &&
            ctx->realtime_admission.consumed_followup_token == 0 &&
            ctx->realtime_admission.user_text_authorization_id == 0 &&
            ctx->realtime_admission.user_text_claimed_id == 0 &&
            ctx->realtime_guard.epoch == guard_epoch &&
            ctx->realtime_guard.state ==
                    MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED &&
            atomic_load_explicit(&ctx->config.downlink_control->pending_tts_generation,
                                 memory_order_acquire) == 0 &&
            atomic_load_explicit(&ctx->config.downlink_control->accepted_tts_generation,
                                 memory_order_acquire) == 0 &&
            atomic_load_explicit(&ctx->published_realtime_barge_request_id,
                                 memory_order_acquire) == 0 &&
            mosaico_voice_pcm_capacity(ctx->config.pcm) > VOICE_PCM_OVERWRITE_GUARD_SAMPLES) {
        request_id = voice_next_realtime_followup_token();
        const uint32_t write_seq = mosaico_voice_pcm_cursor(ctx->config.pcm);
        const uint32_t retained_samples =
                mosaico_voice_pcm_capacity(ctx->config.pcm) - VOICE_PCM_OVERWRITE_GUARD_SAMPLES;
        const uint32_t rewind_samples =
                VOICE_FOLLOWUP_PREROLL_SAMPLES < retained_samples
                ? VOICE_FOLLOWUP_PREROLL_SAMPLES : retained_samples;

        /* Consume the exact arm before publishing the owner boundary. Both
         * operations share s_turn_lock with TTS replacement and lease close. */
        atomic_store_explicit(&ctx->published_realtime_followup_token, 0,
                              memory_order_relaxed);
        ctx->realtime_admission.published_followup_token = 0;
        ctx->realtime_admission.consumed_followup_token = token;
        atomic_store_explicit(&ctx->published_realtime_barge_request_id,
                              request_id, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_audio_generation,
                audio_generation, memory_order_relaxed);
        /* Zero distinguishes a post-drain follow-up from an in-TTS barge. */
        atomic_store_explicit(
                &ctx->requested_realtime_barge_tts_generation,
                0, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_guard_epoch,
                guard_epoch, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_followup_token,
                token, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_rewind_seq,
                write_seq - rewind_samples, memory_order_relaxed);
        /* Commit last so the owner acquires the complete admission tuple. */
        atomic_store_explicit(&ctx->requested_realtime_barge_serial,
                              request_id, memory_order_release);
    }
    portEXIT_CRITICAL(ctx->config.lock);

    if (request_id != 0) ctx->config.wake_owner(ctx->config.owner_ctx);
    return request_id;
}

bool mosaico_voice_realtime_request_expire(mosaico_voice_realtime_t *ctx, uint32_t token)
{
    if (token == 0) return 0;

    bool published = false;
    portENTER_CRITICAL(ctx->config.lock);
    const uint32_t audio_generation =
            ctx->realtime_admission.audio_generation;
    const uint32_t guard_epoch =
            ctx->realtime_admission.followup_guard_epoch;
    const bool lease_current = audio_generation != 0 && guard_epoch != 0 &&
            atomic_load_explicit(&ctx->realtime_lease_active,
                                 memory_order_acquire) &&
            !atomic_load_explicit(&ctx->realtime_lease_closing,
                                  memory_order_acquire);
    if (lease_current && !ctx->realtime_media_fail_closed &&
            !ctx->realtime_admission.followup_expire_requested &&
            !ctx->realtime_admission.protocol_rejected &&
            atomic_load_explicit(&ctx->published_realtime_followup_token,
                                 memory_order_acquire) == token &&
            ctx->realtime_admission.published_followup_token == token &&
            ctx->realtime_admission.consumed_followup_token == 0 &&
            ctx->realtime_guard.epoch == guard_epoch &&
            ctx->realtime_guard.state ==
                    MOSAICO_VOICE_REALTIME_MEDIA_FOLLOWUP_GUARDED &&
            atomic_load_explicit(&ctx->config.downlink_control->pending_tts_generation,
                                 memory_order_acquire) == 0 &&
            atomic_load_explicit(&ctx->config.downlink_control->accepted_tts_generation,
                                 memory_order_acquire) == 0) {
        uint32_t serial = atomic_load_explicit(
                &ctx->requested_realtime_followup_expire_serial,
                memory_order_relaxed) + 1u;
        if (serial == 0) serial = 1;
        atomic_store_explicit(&ctx->published_realtime_followup_token, 0,
                              memory_order_relaxed);
        ctx->realtime_admission.published_followup_token = 0;
        ctx->realtime_admission.consumed_followup_token = token;
        ctx->realtime_admission.followup_expire_requested = true;
        atomic_store_explicit(
                &ctx->requested_realtime_followup_expire_token,
                token, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_followup_expire_audio_generation,
                audio_generation, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_followup_expire_guard_epoch,
                guard_epoch, memory_order_relaxed);
        /* Commit last: only the owner may alter guard state or realtime_read_seq. */
        atomic_store_explicit(
                &ctx->requested_realtime_followup_expire_serial,
                serial, memory_order_release);
        published = true;
    }
    portEXIT_CRITICAL(ctx->config.lock);

    if (published) ctx->config.wake_owner(ctx->config.owner_ctx);
    return published;
}

bool mosaico_voice_realtime_request_finish(mosaico_voice_realtime_t *ctx, uint32_t request_id, voice_realtime_barge_finish_t action)
{
    if (request_id == 0 || action == VOICE_REALTIME_BARGE_FINISH_NONE) return false;
    bool published = false;
    portENTER_CRITICAL(ctx->config.lock);
    if (!ctx->realtime_media_fail_closed &&
            !ctx->realtime_admission.protocol_rejected &&
            !ctx->realtime_admission.followup_expire_requested &&
            atomic_load_explicit(
                    &ctx->published_realtime_barge_request_id,
                    memory_order_acquire) == request_id) {
        const uint32_t write_seq = mosaico_voice_pcm_cursor(ctx->config.pcm);
        uint32_t serial = atomic_load_explicit(
                &ctx->requested_realtime_barge_finish_serial,
                memory_order_relaxed) + 1u;
        if (serial == 0) serial = 1;
        atomic_store_explicit(&ctx->published_realtime_barge_request_id, 0,
                              memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_finish_request_id,
                request_id, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_finish_release_seq,
                action == VOICE_REALTIME_BARGE_FINISH_END
                        ? write_seq + VOICE_POSTROLL_SAMPLES : write_seq,
                memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_finish_action,
                action, memory_order_relaxed);
        atomic_store_explicit(
                &ctx->requested_realtime_barge_finish_serial,
                serial, memory_order_release);
        published = true;
    }
    portEXIT_CRITICAL(ctx->config.lock);

    if (published) ctx->config.wake_owner(ctx->config.owner_ctx);
    return published;
}

mosaico_voice_realtime_begin_result_t mosaico_voice_realtime_consume_begin(mosaico_voice_realtime_t *ctx, mosaico_voice_realtime_phase_t phase, uint32_t *read_seq)
{
    portENTER_CRITICAL(ctx->config.lock);
    const uint32_t serial = atomic_load_explicit(
            &ctx->requested_realtime_barge_serial, memory_order_acquire);
    if (serial == ctx->observed_realtime_barge_serial) {
        portEXIT_CRITICAL(ctx->config.lock);
        return (mosaico_voice_realtime_begin_result_t){0};
    }

    const uint32_t requested_audio_generation = atomic_load_explicit(
            &ctx->requested_realtime_barge_audio_generation,
            memory_order_relaxed);
    const uint32_t requested_tts_generation = atomic_load_explicit(
            &ctx->requested_realtime_barge_tts_generation,
            memory_order_relaxed);
    const uint32_t requested_guard_epoch = atomic_load_explicit(
            &ctx->requested_realtime_barge_guard_epoch,
            memory_order_relaxed);
    const uint32_t requested_followup_token = atomic_load_explicit(
            &ctx->requested_realtime_barge_followup_token,
            memory_order_relaxed);
    const uint32_t requested_rewind_seq = atomic_load_explicit(
            &ctx->requested_realtime_barge_rewind_seq,
            memory_order_relaxed);
    ctx->observed_realtime_barge_serial = serial;

    const uint32_t write_seq = mosaico_voice_pcm_cursor(ctx->config.pcm);
    const uint32_t retained_samples =
            mosaico_voice_pcm_capacity(ctx->config.pcm) - VOICE_PCM_OVERWRITE_GUARD_SAMPLES;
    const uint32_t retained_floor_seq = write_seq - retained_samples;
    const bool followup_request = requested_tts_generation == 0;
    bool admitted = false;
    const uint32_t current_audio_generation = atomic_load_explicit(
            ctx->config.audio_generation, memory_order_acquire);
    const uint32_t current_tts_generation = atomic_load_explicit(
            &ctx->config.downlink_control->accepted_tts_generation, memory_order_acquire);
    const uint32_t current_guard_epoch = atomic_load_explicit(
            &ctx->realtime_guard_epoch, memory_order_acquire);
    const uint32_t pending_tts_generation = atomic_load_explicit(
            &ctx->config.downlink_control->pending_tts_generation, memory_order_acquire);
    const bool lease_current = phase.stream_ready &&
            atomic_load_explicit(&ctx->realtime_lease_active,
                                 memory_order_acquire) &&
            !atomic_load_explicit(&ctx->realtime_lease_closing,
                                  memory_order_acquire);
    const bool authorization_available =
            ctx->realtime_admission.audio_generation ==
                    current_audio_generation &&
            !ctx->realtime_admission.protocol_rejected &&
            ctx->realtime_admission.user_text_authorization_id == 0 &&
            ctx->realtime_admission.user_text_claimed_id == 0;
    if (lease_current && !ctx->realtime_media_fail_closed &&
            requested_audio_generation != 0 &&
            requested_audio_generation == current_audio_generation &&
            requested_guard_epoch != 0 &&
            requested_guard_epoch == current_guard_epoch &&
            pending_tts_generation == 0 && authorization_available) {
        if (followup_request && current_tts_generation == 0 &&
                requested_followup_token != 0 &&
                ctx->realtime_admission.consumed_followup_token ==
                        requested_followup_token &&
                ctx->realtime_admission.followup_guard_epoch ==
                        requested_guard_epoch &&
                !phase.speaking && !phase.awaiting_response &&
                !phase.settling) {
            admitted = mosaico_voice_realtime_guard_followup_begin(
                    &ctx->realtime_guard,
                    requested_guard_epoch,
                    serial,
                    requested_rewind_seq,
                    retained_floor_seq,
                    write_seq,
                    read_seq);
            if (admitted) {
                ctx->realtime_barge_request_id = serial;
            }
        } else if (!followup_request && requested_followup_token == 0 &&
                requested_tts_generation != 0 &&
                requested_tts_generation == current_tts_generation &&
                (phase.speaking || phase.settling)) {
            admitted = mosaico_voice_realtime_guard_confirm(
                    &ctx->realtime_guard,
                    requested_tts_generation,
                    requested_guard_epoch,
                    serial,
                    requested_rewind_seq,
                    retained_floor_seq,
                    write_seq,
                    read_seq);
            if (admitted) {
                ctx->realtime_barge_request_id = serial;
            }
        }
    }
    if (admitted) {
        /* This is the sole producer of cloud USER_TEXT authorization. Public
         * BEGIN publication alone never changes this snapshot. */
        ctx->realtime_admission.consumed_followup_token = 0;
        ctx->realtime_admission.followup_guard_epoch = 0;
        ctx->realtime_admission.user_text_requires_local_begin = true;
        ctx->realtime_admission.user_text_authorization_id = serial;
        ctx->realtime_admission.user_text_authorization_tts_control_seq =
                ctx->realtime_admission.last_tts_start_control_seq;
    }
    portEXIT_CRITICAL(ctx->config.lock);
    if (!admitted) {
        uint32_t active_request = serial;
        (void)atomic_compare_exchange_strong_explicit(
                &ctx->published_realtime_barge_request_id, &active_request, 0,
                memory_order_acq_rel, memory_order_acquire);
        ESP_LOGD(TAG, "rejected realtime %s guard serial=%" PRIu32,
                 followup_request ? "follow-up" : "barge", serial);
        return (mosaico_voice_realtime_begin_result_t){0};
    }

    return (mosaico_voice_realtime_begin_result_t){true, followup_request, serial, requested_tts_generation, requested_guard_epoch, requested_followup_token};
}

mosaico_voice_realtime_finish_result_t mosaico_voice_realtime_consume_finish(mosaico_voice_realtime_t *ctx, uint32_t *read_seq)
{
    portENTER_CRITICAL(ctx->config.lock);
    const uint32_t serial = atomic_load_explicit(
            &ctx->requested_realtime_barge_finish_serial,
            memory_order_acquire);
    if (serial == ctx->observed_realtime_barge_finish_serial) {
        portEXIT_CRITICAL(ctx->config.lock);
        return (mosaico_voice_realtime_finish_result_t){0};
    }
    const uint32_t request_id = atomic_load_explicit(
            &ctx->requested_realtime_barge_finish_request_id,
            memory_order_relaxed);
    const uint32_t release_seq = atomic_load_explicit(
            &ctx->requested_realtime_barge_finish_release_seq,
            memory_order_relaxed);
    const voice_realtime_barge_finish_t action =
            (voice_realtime_barge_finish_t)atomic_load_explicit(
                    &ctx->requested_realtime_barge_finish_action,
                    memory_order_relaxed);
    ctx->observed_realtime_barge_finish_serial = serial;

    bool applied = false;
    if (request_id != 0 && ctx->realtime_barge_request_id == request_id) {
        if (action == VOICE_REALTIME_BARGE_FINISH_END) {
            applied = mosaico_voice_realtime_guard_end(
                    &ctx->realtime_guard, request_id, release_seq);
        } else if (action == VOICE_REALTIME_BARGE_FINISH_CANCEL) {
            const uint32_t write_seq = mosaico_voice_pcm_cursor(ctx->config.pcm);
            applied = mosaico_voice_realtime_guard_cancel(
                    &ctx->realtime_guard, request_id, write_seq,
                    read_seq);
        }
        if (applied) {
            ctx->realtime_barge_request_id = 0;
            if (action == VOICE_REALTIME_BARGE_FINISH_CANCEL &&
                    ctx->realtime_admission.user_text_authorization_id ==
                            request_id &&
                    ctx->realtime_admission.user_text_claimed_id == 0) {
                ctx->realtime_admission.user_text_authorization_id = 0;
                ctx->realtime_admission.user_text_authorization_tts_control_seq =
                        0;
            }
        }
    }
    portEXIT_CRITICAL(ctx->config.lock);
    if (!applied) {
        ESP_LOGD(TAG, "ignored stale realtime barge finish request=%" PRIu32,
                 request_id);
        return (mosaico_voice_realtime_finish_result_t){0};
    }

    return (mosaico_voice_realtime_finish_result_t){true, action, request_id, release_seq};
}

uint32_t mosaico_voice_realtime_consume_expire(mosaico_voice_realtime_t *ctx, bool stream_ready, uint32_t *read_seq)
{
    portENTER_CRITICAL(ctx->config.lock);
    const uint32_t serial = atomic_load_explicit(
            &ctx->requested_realtime_followup_expire_serial,
            memory_order_acquire);
    if (serial == ctx->observed_realtime_followup_expire_serial) {
        portEXIT_CRITICAL(ctx->config.lock);
        return 0;
    }
    const uint32_t token = atomic_load_explicit(
            &ctx->requested_realtime_followup_expire_token,
            memory_order_relaxed);
    const uint32_t requested_audio_generation = atomic_load_explicit(
            &ctx->requested_realtime_followup_expire_audio_generation,
            memory_order_relaxed);
    const uint32_t requested_guard_epoch = atomic_load_explicit(
            &ctx->requested_realtime_followup_expire_guard_epoch,
            memory_order_relaxed);
    bool expired = false;
    /* TTS START reads this owner cursor under the same lock. Advance it only
     * inside the state-validation transaction so no callback can observe an
     * acknowledged-but-unapplied expiry. */
    ctx->observed_realtime_followup_expire_serial = serial;
    const uint32_t current_audio_generation = atomic_load_explicit(
            ctx->config.audio_generation, memory_order_acquire);
    const uint32_t current_guard_epoch = atomic_load_explicit(
            &ctx->realtime_guard_epoch, memory_order_acquire);
    const bool lease_current = stream_ready &&
            atomic_load_explicit(&ctx->realtime_lease_active,
                                 memory_order_acquire) &&
            !atomic_load_explicit(&ctx->realtime_lease_closing,
                                  memory_order_acquire);
    if (lease_current && !ctx->realtime_media_fail_closed && token != 0 &&
            requested_audio_generation != 0 &&
            requested_audio_generation == current_audio_generation &&
            requested_guard_epoch != 0 &&
            requested_guard_epoch == current_guard_epoch &&
            ctx->realtime_admission.audio_generation ==
                    current_audio_generation &&
            ctx->realtime_admission.consumed_followup_token == token &&
            ctx->realtime_admission.followup_guard_epoch ==
                    requested_guard_epoch &&
            !ctx->realtime_admission.protocol_rejected &&
            atomic_load_explicit(&ctx->config.downlink_control->pending_tts_generation,
                                 memory_order_acquire) == 0 &&
            atomic_load_explicit(&ctx->config.downlink_control->accepted_tts_generation,
                                 memory_order_acquire) == 0) {
        const uint32_t write_seq = mosaico_voice_pcm_cursor(ctx->config.pcm);
        expired = mosaico_voice_realtime_guard_followup_expire(
                &ctx->realtime_guard, requested_guard_epoch, write_seq,
                read_seq);
        if (expired) {
            ctx->realtime_admission.consumed_followup_token = 0;
            ctx->realtime_admission.followup_guard_epoch = 0;
        }
    }
    portEXIT_CRITICAL(ctx->config.lock);

    if (!expired) {
        ESP_LOGD(TAG, "ignored stale realtime follow-up expiry token=%" PRIu32,
                 token);
        return 0;
    }

    return token;
}

uint32_t mosaico_voice_realtime_rejection_ready(mosaico_voice_realtime_t *ctx, bool session_active)
{
    portENTER_CRITICAL(ctx->config.lock);
    const uint32_t serial = atomic_load_explicit(
            &ctx->requested_realtime_protocol_reject_serial,
            memory_order_acquire);
    if (serial != ctx->observed_realtime_protocol_reject_serial) {
        ctx->observed_realtime_protocol_reject_serial = serial;
        ctx->pending_realtime_protocol_reject_audio_generation =
                atomic_load_explicit(
                        &ctx->requested_realtime_protocol_reject_audio_generation,
                        memory_order_relaxed);
    }

    const uint32_t rejected_audio_generation =
            ctx->pending_realtime_protocol_reject_audio_generation;
    if (rejected_audio_generation == 0) {
        portEXIT_CRITICAL(ctx->config.lock);
        return 0;
    }

    const uint32_t current_audio_generation = atomic_load_explicit(
            ctx->config.audio_generation, memory_order_acquire);
    if (!session_active || rejected_audio_generation !=
            current_audio_generation) {
        ctx->pending_realtime_protocol_reject_audio_generation = 0;
        portEXIT_CRITICAL(ctx->config.lock);
        return 0;
    }

    /* A duplicate may reject the lease after the first authorized USER_TEXT
     * was already queued. Preserve exact-once delivery of that earlier claim;
     * media is already closed and the next owner pass retires the lease after
     * voice_drain_protocol() consumes it. */
    const bool authorized_transcript_pending =
            ctx->realtime_admission.audio_generation ==
                    rejected_audio_generation &&
            ctx->realtime_admission.user_text_claimed_id != 0;
    portEXIT_CRITICAL(ctx->config.lock);
    if (authorized_transcript_pending) return 0;

    return rejected_audio_generation;
}

void mosaico_voice_realtime_rejection_retired(mosaico_voice_realtime_t *ctx)
{
    ctx->pending_realtime_protocol_reject_audio_generation = 0;
}

const _Atomic bool *mosaico_voice_realtime_closing_sequence(const mosaico_voice_realtime_t *ctx)
{
    return &ctx->realtime_lease_closing;
}

bool mosaico_voice_realtime_active(const mosaico_voice_realtime_t *ctx)
{
    return atomic_load_explicit(&ctx->realtime_lease_active, memory_order_acquire);
}

bool mosaico_voice_realtime_closing(const mosaico_voice_realtime_t *ctx)
{
    return atomic_load_explicit(&ctx->realtime_lease_closing, memory_order_acquire);
}

uint32_t mosaico_voice_realtime_epoch(const mosaico_voice_realtime_t *ctx)
{
    return atomic_load_explicit(&ctx->realtime_guard_epoch, memory_order_acquire);
}

uint32_t mosaico_voice_realtime_inflight(const mosaico_voice_realtime_t *ctx)
{
    return atomic_load_explicit(&ctx->realtime_callback_inflight, memory_order_acquire);
}

uint32_t mosaico_voice_realtime_published_request(const mosaico_voice_realtime_t *ctx)
{
    return atomic_load_explicit(&ctx->published_realtime_barge_request_id, memory_order_acquire);
}

void mosaico_voice_realtime_close_admission_locked(mosaico_voice_realtime_t *ctx)
{
    atomic_store_explicit(&ctx->realtime_lease_closing, true, memory_order_release);
}

void mosaico_voice_realtime_open_admission_locked(mosaico_voice_realtime_t *ctx)
{
    atomic_store_explicit(&ctx->realtime_lease_closing, false, memory_order_release);
}

bool mosaico_voice_realtime_deactivate_locked(mosaico_voice_realtime_t *ctx)
{
    return atomic_exchange_explicit(&ctx->realtime_lease_active, false, memory_order_acq_rel);
}

void mosaico_voice_realtime_hold_media_locked(mosaico_voice_realtime_t *ctx)
{
    ctx->realtime_media_fail_closed = true;
}

bool mosaico_voice_realtime_media_held_locked(const mosaico_voice_realtime_t *ctx)
{
    return ctx->realtime_media_fail_closed;
}

bool mosaico_voice_realtime_start_blocked_locked(const mosaico_voice_realtime_t *ctx, uint32_t audio_generation)
{
    return voice_realtime_tts_start_blocked_locked(ctx, audio_generation);
}

void mosaico_voice_realtime_tts_committed_locked(mosaico_voice_realtime_t *ctx, uint32_t generation, uint32_t *start_pcm_seq, uint32_t *guard_epoch)
{
    if (!atomic_load_explicit(&ctx->realtime_lease_active,
                              memory_order_acquire)) return;
    *start_pcm_seq = mosaico_voice_pcm_cursor(ctx->config.pcm);
    *guard_epoch = mosaico_voice_realtime_guard_start(
            &ctx->realtime_guard, generation, *start_pcm_seq);
    atomic_store_explicit(&ctx->realtime_guard_epoch, *guard_epoch,
                          memory_order_release);
    ctx->realtime_media_fail_closed = false;
    /* A replacement response invalidates local END and follow-up operations
     * still in flight for the preceding response generation. */
    atomic_store_explicit(&ctx->published_realtime_barge_request_id, 0,
                          memory_order_release);
    atomic_store_explicit(&ctx->published_realtime_followup_token, 0,
                          memory_order_release);
    ctx->realtime_admission.published_followup_token = 0;
    ctx->realtime_admission.consumed_followup_token = 0;
    ctx->realtime_admission.followup_guard_epoch = 0;
    ctx->realtime_barge_request_id = 0;
}

bool mosaico_voice_realtime_tts_ingress_locked(mosaico_voice_realtime_t *ctx, uint32_t audio_generation, uint32_t control_seq, bool *protocol_blocked)
{
    /* Fail closed at callback admission, before the ordered wire mutex or FIFO
     * can fail. Closing playback-ready here also pauses the preceding decoder
     * generation while this START is waiting for owner publication. The normal
     * generation guard supersedes the media hold below; an overflow leaves both
     * uplink and downlink closed until owner resync retires the affected lease. */
    if (protocol_blocked != NULL) *protocol_blocked = false;
    const bool start_is_current = audio_generation != 0 &&
            audio_generation == atomic_load_explicit(
                    ctx->config.audio_generation,
                    memory_order_acquire) &&
            !atomic_load_explicit(&ctx->realtime_lease_closing,
                                  memory_order_acquire);
    const bool realtime_lease_current = start_is_current &&
            atomic_load_explicit(&ctx->realtime_lease_active,
                                 memory_order_acquire);
    const bool callback_fence_blocked = realtime_lease_current &&
            voice_realtime_tts_start_blocked_locked(
                    ctx, audio_generation);
    if (callback_fence_blocked) {
        ctx->realtime_media_fail_closed = true;
        if (protocol_blocked != NULL) *protocol_blocked = true;
        return false;
    }
    if (realtime_lease_current) {
        /* From the first response START onward, every later USER_TEXT on this
         * lease needs a fresh owner-admitted local BEGIN. Publish this at
         * callback ingress so a transcript racing owner drain sees the gate. */
        ctx->realtime_admission.user_text_requires_local_begin = true;
        ctx->realtime_admission.last_tts_start_control_seq = control_seq;
        /* This first admission lock linearizes START against public follow-up
         * BEGIN/EXPIRE. START-first makes the old arm unclaimable before the
         * wire mutex can block; BEGIN/EXPIRE-first either publishes a request
         * that owner fencing will supersede or leaves the terminal expiry bit
         * that vetoes this START. A queue failure remains media fail-closed. */
        atomic_store_explicit(&ctx->published_realtime_followup_token, 0,
                              memory_order_relaxed);
        ctx->realtime_admission.published_followup_token = 0;
        ctx->realtime_admission.consumed_followup_token = 0;
        ctx->realtime_admission.followup_guard_epoch = 0;
    }
    if (start_is_current) {
        atomic_store_explicit(&ctx->config.downlink_control->playback_ready_tts_generation, 0,
                              memory_order_release);
    }
    if (start_is_current &&
            atomic_load_explicit(&ctx->realtime_lease_active,
                                 memory_order_acquire)) {
        ctx->realtime_media_fail_closed = true;
    }

    return true;
}

bool mosaico_voice_realtime_boundary_waiting_locked(const mosaico_voice_realtime_t *ctx)
{
    return
           atomic_load_explicit(&ctx->requested_realtime_barge_serial,
                                memory_order_acquire) !=
                   ctx->observed_realtime_barge_serial ||
           atomic_load_explicit(&ctx->requested_realtime_barge_finish_serial,
                                memory_order_acquire) !=
                   ctx->observed_realtime_barge_finish_serial ||
           atomic_load_explicit(
                   &ctx->requested_realtime_followup_expire_serial,
                   memory_order_acquire) !=
                   ctx->observed_realtime_followup_expire_serial ||
           atomic_load_explicit(
                   &ctx->requested_realtime_protocol_reject_serial,
                   memory_order_acquire) !=
                   ctx->observed_realtime_protocol_reject_serial ||
           ctx->pending_realtime_protocol_reject_audio_generation != 0 ||
           atomic_load_explicit(&ctx->published_realtime_barge_request_id,
                                memory_order_acquire) != 0 ||
           ctx->realtime_barge_request_id != 0;
}

bool mosaico_voice_realtime_take_activity(mosaico_voice_realtime_t *ctx)
{
    uint32_t serial = atomic_load_explicit(&ctx->requested_realtime_activity_seq, memory_order_acquire);
    if (serial == ctx->observed_realtime_activity_seq) return false;
    ctx->observed_realtime_activity_seq = serial;
    return true;
}

void mosaico_voice_realtime_note_activity(mosaico_voice_realtime_t *ctx)
{
    atomic_fetch_add_explicit(&ctx->requested_realtime_activity_seq, 1u, memory_order_release);
}

void mosaico_voice_realtime_prepare_listen_locked(mosaico_voice_realtime_t *ctx, bool realtime_requested)
{
    atomic_store_explicit(&ctx->realtime_lease_closing, false,
                          memory_order_release);
    atomic_store_explicit(&ctx->realtime_lease_active,
                          realtime_requested, memory_order_release);
    if (realtime_requested) {
        ctx->realtime_admission.audio_generation =
                atomic_load_explicit(
                        ctx->config.audio_generation,
                        memory_order_acquire);
        ctx->realtime_admission.user_text_requires_local_begin = true;
        ctx->realtime_admission.user_text_authorization_id =
                voice_next_realtime_followup_token();
        ctx->realtime_admission.user_text_authorization_tts_control_seq =
                ctx->realtime_admission.last_tts_start_control_seq;
    }
    ctx->observed_realtime_activity_seq = atomic_load_explicit(
            &ctx->requested_realtime_activity_seq, memory_order_acquire);
}

void mosaico_voice_realtime_rollback_listen_locked(mosaico_voice_realtime_t *ctx)
{
    atomic_store_explicit(&ctx->realtime_lease_closing, true,
                          memory_order_release);
    atomic_store_explicit(&ctx->realtime_lease_active, false,
                          memory_order_release);
    memset(&ctx->realtime_admission, 0,
           sizeof(ctx->realtime_admission));
}

void mosaico_voice_realtime_accept_tts_locked(mosaico_voice_realtime_t *ctx, uint32_t generation, uint32_t start_pcm_seq, uint32_t published_guard_epoch)
{
    uint32_t guard_epoch = 0;
        if (published_guard_epoch != 0 &&
                ctx->realtime_guard.tts_generation == generation &&
                ctx->realtime_guard.epoch == published_guard_epoch) {
            guard_epoch = published_guard_epoch;
        } else {
            const uint32_t capture_seq = start_pcm_seq != 0
                    ? start_pcm_seq
                    : mosaico_voice_pcm_cursor(ctx->config.pcm);
            guard_epoch = mosaico_voice_realtime_guard_start(
                    &ctx->realtime_guard, generation, capture_seq);
        }
        atomic_store_explicit(&ctx->realtime_guard_epoch, guard_epoch,
                              memory_order_release);
}

mosaico_voice_realtime_drain_result_t mosaico_voice_realtime_response_drained_locked(mosaico_voice_realtime_t *ctx, bool turn_waiting, uint32_t write_seq, uint32_t *read_seq)
{
    uint32_t followup_guard_epoch = 0;
                    uint32_t followup_token = 0;
                    bool transcript_boundary_rejected = false;
                    /* A producer may publish BEGIN/END after this owner pass
                     * reconciled its mailboxes. Bind the drained response to its
                     * exact TTS generation/epoch and keep zero media until the
                     * local follow-up gate publishes BEGIN. */
                    if (ctx->realtime_admission.user_text_authorization_id != 0 ||
                            ctx->realtime_admission.user_text_claimed_id != 0) {
                        /* A response that completed without consuming its exact
                         * transcript authorization cannot safely open another
                         * follow-up boundary on the same lease. */
                        transcript_boundary_rejected =
                                voice_publish_realtime_protocol_reject_locked(
                                        ctx,
                                        ctx->realtime_admission.audio_generation);
                    } else if (!ctx->realtime_media_fail_closed &&
                            !ctx->realtime_admission.protocol_rejected &&
                            !turn_waiting) {
                        const uint32_t tts_generation = atomic_load_explicit(
                                &ctx->config.downlink_control->accepted_tts_generation,
                                memory_order_acquire);
                        const uint32_t tts_epoch = atomic_load_explicit(
                                &ctx->realtime_guard_epoch,
                                memory_order_acquire);
                        followup_guard_epoch =
                                mosaico_voice_realtime_guard_followup_arm(
                                        &ctx->realtime_guard,
                                        tts_generation,
                                        tts_epoch,
                                        write_seq,
                                        read_seq);
                    }
                    if (followup_guard_epoch != 0) {
                        followup_token =
                                voice_next_realtime_followup_token();
                        atomic_store_explicit(&ctx->realtime_guard_epoch,
                                              followup_guard_epoch,
                                              memory_order_release);
                        ctx->realtime_admission.audio_generation =
                                atomic_load_explicit(
                                        ctx->config.audio_generation,
                                        memory_order_acquire);
                        ctx->realtime_admission.published_followup_token =
                                followup_token;
                        ctx->realtime_admission.consumed_followup_token = 0;
                        ctx->realtime_admission.followup_guard_epoch =
                                followup_guard_epoch;
                        ctx->realtime_admission.followup_expire_requested =
                                false;
                        ctx->realtime_admission.user_text_requires_local_begin =
                                true;
                        /* Publish last so an external arm observes the complete
                         * zero-media guard and its exact audio-session binding. */
                        atomic_store_explicit(
                                &ctx->published_realtime_followup_token,
                                followup_token, memory_order_release);
                    }

    return (mosaico_voice_realtime_drain_result_t){followup_token, transcript_boundary_rejected};
}

mosaico_voice_realtime_guard_plan_t mosaico_voice_realtime_plan_locked(mosaico_voice_realtime_t *ctx, uint32_t read_seq, uint32_t samples)
{
    mosaico_voice_realtime_guard_plan_t plan = mosaico_voice_realtime_guard_plan(&ctx->realtime_guard, read_seq, samples);
    if (ctx->realtime_media_fail_closed) {
        plan.live_samples = 0;
        plan.catch_up_after_send = false;
    }
    return plan;
}

void mosaico_voice_realtime_finish_frame_locked(mosaico_voice_realtime_t *ctx, const mosaico_voice_realtime_guard_plan_t *plan, uint32_t write_seq, uint32_t *read_seq)
{
    mosaico_voice_realtime_guard_finish_frame(&ctx->realtime_guard, plan, write_seq, read_seq);
}

bool mosaico_voice_realtime_activity_pending_locked(const mosaico_voice_realtime_t *ctx)
{
    return atomic_load_explicit(&ctx->requested_realtime_activity_seq, memory_order_acquire) != ctx->observed_realtime_activity_seq;
}

#endif
