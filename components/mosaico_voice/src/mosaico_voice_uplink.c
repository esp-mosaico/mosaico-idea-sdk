#include "mosaico_voice_uplink.h"
#include <inttypes.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE
static const char *TAG = "mosaico_voice";
#define VOICE_FRAME_MS MOSAICO_VOICE_UPLINK_FRAME_MS
#define VOICE_FRAME_SAMPLES MOSAICO_VOICE_UPLINK_FRAME_SAMPLES
#define VOICE_TX_PACE_US ((int64_t)VOICE_FRAME_MS * 1000LL)
#define VOICE_PCM_OVERWRITE_GUARD_SAMPLES (VOICE_FRAME_SAMPLES + MOSAICO_VOICE_PCM_INGRESS_CHUNK_SAMPLES)
/* UDP has no transport backpressure. Bound cumulative loss for each turn so
 * alternating success/failure cannot silently submit badly damaged speech.
 * Eight 60 ms frames cap tolerated loss at 480 ms. */
#define VOICE_TX_MAX_TURN_DROPS 8u
/* A long-lived REALTIME lease cannot use a lifetime drop budget: isolated
 * Wi-Fi pressure must age out after successful media. Keep a 24-slot (1.44 s)
 * rolling history instead, and retire only a sustained eight-slot outage or
 * eight failed sends anywhere in that window. The SDK performs its bounded
 * same-payload retry before reporting a slot as dropped. */
#define VOICE_REALTIME_PRESSURE_WINDOW_FRAMES 24u
#define VOICE_REALTIME_PRESSURE_DROP_LIMIT 8u
#define VOICE_REALTIME_CONSECUTIVE_DROP_LIMIT 8u
#define VOICE_REALTIME_PRESSURE_HISTORY_MASK \
        ((UINT32_C(1) << VOICE_REALTIME_PRESSURE_WINDOW_FRAMES) - UINT32_C(1))
_Static_assert(VOICE_REALTIME_PRESSURE_WINDOW_FRAMES > 0u &&
               VOICE_REALTIME_PRESSURE_WINDOW_FRAMES < 32u,
               "realtime pressure history must fit one uint32_t");
#if VOICE_REALTIME_PRESSURE_DROP_LIMIT > VOICE_REALTIME_PRESSURE_WINDOW_FRAMES
#error "realtime pressure drop limit exceeds its rolling window"
#endif

struct mosaico_voice_uplink {
    mosaico_voice_pcm_t *pcm;
    mosaico_voice_codec_t *codec;
    mosaico_voice_uplink_send_fn send;
    void *send_ctx;
    int16_t *tx_frame;
    bool tx_uplink_degraded;
    int64_t tx_next_send_us, realtime_next_send_us;
    uint32_t tx_drop_accum, tx_turn_attempts, tx_turn_sent, tx_turn_drops;
    int64_t tx_drop_log_due_us;
    uint32_t realtime_attempts, realtime_sent, realtime_drops, realtime_guarded_frames;
    uint32_t realtime_pressure_history, realtime_pressure_frames;
    uint32_t realtime_pressure_drops, realtime_consecutive_drops;
};

esp_err_t mosaico_voice_uplink_create(mosaico_voice_pcm_t *pcm,
        mosaico_voice_codec_t *codec, mosaico_voice_uplink_send_fn send,
        void *send_ctx, mosaico_voice_uplink_t **out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (pcm == NULL || codec == NULL || send == NULL ||
            mosaico_voice_pcm_capacity(pcm) <= VOICE_PCM_OVERWRITE_GUARD_SAMPLES) {
        return ESP_ERR_INVALID_ARG;
    }
    mosaico_voice_uplink_t *ctx = heap_caps_calloc(1, sizeof(*ctx),
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (ctx == NULL) return ESP_ERR_NO_MEM;
    /* The encoder's PCM input is task-owned, not an I2S DMA buffer. */
    ctx->tx_frame = heap_caps_calloc(VOICE_FRAME_SAMPLES, sizeof(*ctx->tx_frame),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ctx->tx_frame == NULL) {
        heap_caps_free(ctx);
        return ESP_ERR_NO_MEM;
    }
    ctx->pcm = pcm;
    ctx->codec = codec;
    ctx->send = send;
    ctx->send_ctx = send_ctx;
    *out = ctx;
    return ESP_OK;
}

void mosaico_voice_uplink_destroy(mosaico_voice_uplink_t *ctx)
{
    if (ctx == NULL) return;
    heap_caps_free(ctx->tx_frame);
    heap_caps_free(ctx);
}

void mosaico_voice_uplink_reset(mosaico_voice_uplink_t *ctx, bool reset_log)
{
    ctx->tx_uplink_degraded = false;
    ctx->tx_next_send_us = 0;
    ctx->realtime_next_send_us = 0;
    ctx->tx_turn_attempts = ctx->tx_turn_sent = ctx->tx_turn_drops = 0;
    ctx->realtime_attempts = ctx->realtime_sent = ctx->realtime_drops = 0;
    ctx->realtime_guarded_frames = 0;
    ctx->realtime_pressure_history = ctx->realtime_pressure_frames = 0;
    ctx->realtime_pressure_drops = ctx->realtime_consecutive_drops = 0;
    if (reset_log) {
        ctx->tx_drop_accum = 0;
        ctx->tx_drop_log_due_us = 0;
    }
}

void mosaico_voice_uplink_start(mosaico_voice_uplink_t *ctx, int64_t now)
{ ctx->tx_next_send_us = now; }
void mosaico_voice_uplink_promote(mosaico_voice_uplink_t *ctx)
{
    ctx->realtime_next_send_us = ctx->tx_next_send_us != 0
            ? ctx->tx_next_send_us : esp_timer_get_time();
    ctx->tx_next_send_us = 0;
}
void mosaico_voice_uplink_stop_manual(mosaico_voice_uplink_t *ctx)
{ ctx->tx_next_send_us = 0; }
void mosaico_voice_uplink_response_seen(mosaico_voice_uplink_t *ctx)
{ ctx->tx_uplink_degraded = false; }
bool mosaico_voice_uplink_degraded(const mosaico_voice_uplink_t *ctx)
{ return ctx->tx_uplink_degraded; }
mosaico_voice_uplink_stats_t mosaico_voice_uplink_stats(const mosaico_voice_uplink_t *ctx, bool realtime)
{
    return realtime ? (mosaico_voice_uplink_stats_t){ctx->realtime_attempts,
            ctx->realtime_sent, ctx->realtime_drops, ctx->realtime_guarded_frames}
        : (mosaico_voice_uplink_stats_t){ctx->tx_turn_attempts,
            ctx->tx_turn_sent, ctx->tx_turn_drops, 0};
}

static esp_err_t voice_send_pcm_frame(mosaico_voice_uplink_t *ctx, const int16_t *pcm)
{
    const uint8_t *encoded = NULL;
    size_t encoded_size = 0;
    esp_err_t err = mosaico_voice_codec_encode(ctx->codec,
                                             pcm,
                                             VOICE_FRAME_SAMPLES,
                                             &encoded,
                                             &encoded_size);
    if (err != ESP_OK) {
        return err;
    }
    if (encoded_size > 1400) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ctx->send(encoded, encoded_size, ctx->send_ctx);
}

esp_err_t mosaico_voice_uplink_prime(mosaico_voice_uplink_t *ctx)
{
    if (ctx == NULL) return ESP_ERR_INVALID_ARG;
    /* A fresh encoder prevents prediction history from carrying speech into
     * the silent primer. MQTT's server learns the client's UDP address only
     * after an authenticated media packet; DETECT alone cannot bind it. */
    esp_err_t err = mosaico_voice_codec_reset_encoder(ctx->codec);
    if (err != ESP_OK) return err;
    memset(ctx->tx_frame, 0, VOICE_FRAME_SAMPLES * sizeof(*ctx->tx_frame));
    return voice_send_pcm_frame(ctx, ctx->tx_frame);
}

static bool voice_uplink_transient_drop(esp_err_t err)
{
    /* The managed XiaoZhi compatibility patch maps a disposable frame
     * boundary to NOT_FINISHED. Pressure/admission failures are unsent, while
     * delivery can be indeterminate after generation reconciliation. Never
     * retry the frame. Allocation, encryption, short-send and non-transient
     * transport failures remain fatal. */
    return err == ESP_ERR_NOT_FINISHED;
}

static bool voice_record_realtime_uplink_pressure(mosaico_voice_uplink_t *ctx,
                                                  bool dropped)
{
    const uint32_t oldest_drop = UINT32_C(1) <<
            (VOICE_REALTIME_PRESSURE_WINDOW_FRAMES - 1u);
    if (ctx->realtime_pressure_frames ==
            VOICE_REALTIME_PRESSURE_WINDOW_FRAMES) {
        if ((ctx->realtime_pressure_history & oldest_drop) != 0 &&
                ctx->realtime_pressure_drops > 0) {
            ctx->realtime_pressure_drops--;
        }
    } else {
        ctx->realtime_pressure_frames++;
    }

    ctx->realtime_pressure_history =
            ((ctx->realtime_pressure_history << 1u) |
             (dropped ? UINT32_C(1) : UINT32_C(0))) &
            VOICE_REALTIME_PRESSURE_HISTORY_MASK;
    if (dropped) {
        ctx->realtime_pressure_drops++;
        ctx->realtime_consecutive_drops++;
    } else {
        ctx->realtime_consecutive_drops = 0;
    }

    /* Evaluate the rolling budget only on a failed slot. Successful slots
     * still shift old failures out, but can never turn recovery into a late
     * trip merely by filling the observation window. */
    return dropped &&
            (ctx->realtime_consecutive_drops >=
                     VOICE_REALTIME_CONSECUTIVE_DROP_LIMIT ||
             ctx->realtime_pressure_drops >=
                     VOICE_REALTIME_PRESSURE_DROP_LIMIT);
}

static bool voice_record_uplink_drop(mosaico_voice_uplink_t *ctx, esp_err_t err)
{
    ctx->tx_uplink_degraded = true;
    ctx->tx_turn_drops++;
    ctx->tx_drop_accum++;
    int64_t now = esp_timer_get_time();
    if (ctx->tx_drop_log_due_us == 0 || now >= ctx->tx_drop_log_due_us) {
        ESP_LOGW(TAG, "dropped %u transient uplink packet(s): %s",
                 (unsigned)ctx->tx_drop_accum, esp_err_to_name(err));
        ctx->tx_drop_accum = 0;
        ctx->tx_drop_log_due_us = now + 1000LL * 1000LL;
    }
    return ctx->tx_turn_drops <= VOICE_TX_MAX_TURN_DROPS;
}

static void voice_advance_uplink_deadline(mosaico_voice_uplink_t *ctx)
{
    int64_t now = esp_timer_get_time();
    int64_t next = ctx->tx_next_send_us + VOICE_TX_PACE_US;
    /* Keep the 60 ms media clock absolute so encode time and the owner's 10 ms
     * poll do not accumulate into long-turn backlog. If a send itself misses
     * an entire slot, restart from now instead of bursting to catch up. */
    ctx->tx_next_send_us = next > now ? next : now + VOICE_TX_PACE_US;
}

void mosaico_voice_uplink_log_abort(const mosaico_voice_uplink_t *ctx,
                                   bool local_wake, uint32_t captured_samples,
                                   const char *stage,
                                   esp_err_t err)
{
    if (ctx->tx_turn_attempts == 0) {
        return;
    }
    ESP_LOGW(TAG, "%s uplink aborted captured_samples=%" PRIu32
             " frames=%" PRIu32 "/%" PRIu32 " dropped=%" PRIu32
             " stage=%s error=%s",
             local_wake ? "wake" : "PTT",
             captured_samples,
             ctx->tx_turn_sent, ctx->tx_turn_attempts,
             ctx->tx_turn_drops, stage, esp_err_to_name(err));
}

mosaico_voice_uplink_result_t mosaico_voice_uplink_step(mosaico_voice_uplink_t *ctx,
        mosaico_voice_uplink_capture_t *capture)
{
    mosaico_voice_uplink_result_t result = {.action = MOSAICO_UPLINK_WAIT};

    int64_t pump_now = esp_timer_get_time();
    if (ctx->tx_next_send_us != 0 && pump_now < ctx->tx_next_send_us) {
        return result;
    }

    uint32_t write_seq = mosaico_voice_pcm_cursor(ctx->pcm);
    if (!capture->stop_pending && capture->duration_deadline_us != 0 &&
            esp_timer_get_time() >= capture->duration_deadline_us) {
        capture->stop_pending = true;
        capture->release_seq = write_seq;
        capture->release_deadline_us = esp_timer_get_time();
        result.duration_limited = true;
        ESP_LOGW(TAG, "PTT duration limit reached");
    }

    const uint32_t retained_samples = mosaico_voice_pcm_capacity(ctx->pcm) - VOICE_PCM_OVERWRITE_GUARD_SAMPLES;
    bool release_ready = !capture->stop_pending ||
                         (int32_t)(write_seq - capture->release_seq) >= 0;
    if (capture->stop_pending && release_ready &&
            (uint32_t)(write_seq - capture->release_seq) > retained_samples) {
        result.action = MOSAICO_UPLINK_FAILED;
        result.stage = "语音尾帧过期";
        result.error = ESP_ERR_TIMEOUT;
        return result;
    }
    int32_t write_distance = (int32_t)(write_seq - capture->read_seq);
    if (write_distance < 0) {
        result.action = MOSAICO_UPLINK_FAILED;
        result.stage = "语音采样区间反转";
        result.error = ESP_ERR_INVALID_SIZE;
        return result;
    }
    if ((uint32_t)write_distance > retained_samples) {
        ESP_LOGW(TAG, "PCM uplink fell behind; dropping oldest audio");
        capture->read_seq = write_seq - retained_samples;
    }

    if (capture->stop_pending && !release_ready && capture->release_deadline_us != 0 &&
            esp_timer_get_time() >= capture->release_deadline_us) {
        capture->release_seq = write_seq;
        release_ready = true;
    }
    uint32_t limit = capture->stop_pending && release_ready ? capture->release_seq : write_seq;
    for (unsigned sent = 0; sent < 1; sent++) {
        int32_t remaining = (int32_t)(limit - capture->read_seq);
        if (remaining < 0) {
            result.action = MOSAICO_UPLINK_FAILED;
            result.stage = "语音结束边界反转";
            result.error = ESP_ERR_INVALID_SIZE;
            return result;
        }
        if (remaining == 0 && capture->stop_pending && release_ready) {
            result.action = MOSAICO_UPLINK_FINISHED;
            break;
        }
        uint32_t available = (uint32_t)remaining;
        if (available >= VOICE_FRAME_SAMPLES) {
            const bool final_full_frame = capture->stop_pending &&
                    release_ready && available == VOICE_FRAME_SAMPLES;
            mosaico_voice_pcm_copy(ctx->pcm, capture->read_seq, ctx->tx_frame, VOICE_FRAME_SAMPLES);
            ctx->tx_turn_attempts++;
            esp_err_t err = voice_send_pcm_frame(ctx, ctx->tx_frame);
            if (err != ESP_OK) {
                bool tolerate_drop = false;
                if (voice_uplink_transient_drop(err)) {
                    tolerate_drop = voice_record_uplink_drop(ctx, err);
                }
                if ((!final_full_frame || capture->realtime) &&
                        tolerate_drop) {
                    capture->read_seq += VOICE_FRAME_SAMPLES;
                    voice_advance_uplink_deadline(ctx);
                    result.action = MOSAICO_UPLINK_ADVANCED;
                    continue;
                }
                /* A release boundary can land exactly on a full Opus frame.
                 * Treat its loss like the padded tail below: never submit a
                 * turn whose final 60 ms was not delivered. */
                result.action = MOSAICO_UPLINK_FAILED;
                result.stage = final_full_frame ? "发送尾帧" : "发送语音";
                result.error = err;
                return result;
            }
            ctx->tx_turn_sent++;
            capture->read_seq += VOICE_FRAME_SAMPLES;
            voice_advance_uplink_deadline(ctx);
            result.action = MOSAICO_UPLINK_ADVANCED;
            continue;
        }

        if (capture->stop_pending && release_ready) {
            if (capture->realtime) {
                /* Do not zero-pad an artificial local endpoint into the
                 * server realtime stream. The next samples complete this
                 * frame naturally while capture continues through TTS. */
                result.action = MOSAICO_UPLINK_FINISHED;
                break;
            }
            if (available > 0) {
                mosaico_voice_pcm_copy(ctx->pcm, capture->read_seq, ctx->tx_frame, available);
                memset(ctx->tx_frame + available, 0,
                       (VOICE_FRAME_SAMPLES - available) * sizeof(*ctx->tx_frame));
                ctx->tx_turn_attempts++;
                esp_err_t err = voice_send_pcm_frame(ctx, ctx->tx_frame);
                if (err != ESP_OK) {
                    if (voice_uplink_transient_drop(err)) {
                        (void)voice_record_uplink_drop(ctx, err);
                    }
                    /* The tail carries the utterance boundary. Never send
                     * STOP and submit a turn after losing that final frame. */
                    result.action = MOSAICO_UPLINK_FAILED;
                    result.stage = "发送尾帧";
                    result.error = err;
                    return result;
                }
                ctx->tx_turn_sent++;
                capture->read_seq += available;
            }
            result.action = MOSAICO_UPLINK_FINISHED;
        }
        break;
    }
    return result;
}

mosaico_voice_uplink_action_t mosaico_voice_uplink_prepare_realtime(
        mosaico_voice_uplink_t *ctx, uint32_t *read_seq)
{
    int64_t now = esp_timer_get_time();
    if (ctx->realtime_next_send_us != 0 &&
            now < ctx->realtime_next_send_us) {
        return MOSAICO_UPLINK_WAIT;
    }

    uint32_t write_seq = mosaico_voice_pcm_cursor(ctx->pcm);
    const uint32_t retained_samples =
            mosaico_voice_pcm_capacity(ctx->pcm) - VOICE_PCM_OVERWRITE_GUARD_SAMPLES;
    int32_t distance = (int32_t)(write_seq - *read_seq);
    if (distance < 0) {
        return MOSAICO_UPLINK_FAILED;
    }
    if ((uint32_t)distance > retained_samples) {
        uint32_t dropped_samples = (uint32_t)distance - retained_samples;
        *read_seq = write_seq - retained_samples;
        ctx->realtime_drops +=
                (dropped_samples + VOICE_FRAME_SAMPLES - 1u) /
                VOICE_FRAME_SAMPLES;
        ESP_LOGW(TAG, "realtime PCM fell behind; dropped %" PRIu32
                 " sample(s)", dropped_samples);
        distance = (int32_t)retained_samples;
    }
    if ((uint32_t)distance < VOICE_FRAME_SAMPLES) {
        return MOSAICO_UPLINK_WAIT;
    }

    return MOSAICO_UPLINK_ADVANCED;
}

mosaico_voice_uplink_result_t mosaico_voice_uplink_send_realtime(
        mosaico_voice_uplink_t *ctx, uint32_t read_seq, uint32_t live_samples)
{
    if (live_samples > VOICE_FRAME_SAMPLES) {
        return (mosaico_voice_uplink_result_t){
            .action = MOSAICO_UPLINK_FAILED, .error = ESP_ERR_INVALID_SIZE,
            .stage = "实时语音帧边界无效"};
    }
    const int64_t now = esp_timer_get_time();
    if (live_samples > 0) {
        mosaico_voice_pcm_copy(ctx->pcm, read_seq, ctx->tx_frame,
                       live_samples);
    }
    if (live_samples < VOICE_FRAME_SAMPLES) {
        memset(ctx->tx_frame + live_samples, 0,
               (VOICE_FRAME_SAMPLES - live_samples) *
                       sizeof(*ctx->tx_frame));
        ctx->realtime_guarded_frames++;
    }
    /* Bound the receipt grace for long initial commands without admitting
     * speech, changing the PCM, or counting any guarded frame as activity. */
    bool live_audio = false;
    if (live_samples == VOICE_FRAME_SAMPLES) {
        uint32_t magnitude = 0;
        for (size_t i = 0; i < VOICE_FRAME_SAMPLES; ++i) {
            int sample = ctx->tx_frame[i];
            magnitude += (uint32_t)(sample < 0 ? -sample : sample);
        }
        live_audio = magnitude >= 128u * VOICE_FRAME_SAMPLES;
    }
    ctx->realtime_attempts++;
    esp_err_t err = voice_send_pcm_frame(ctx, ctx->tx_frame);
    if (err == ESP_OK) {
        ctx->realtime_sent++;
        (void)voice_record_realtime_uplink_pressure(ctx, false);
    } else if (voice_uplink_transient_drop(err)) {
        /* A continuous realtime lease must not accumulate a lifetime fatal
         * drop budget. A transient boundary drops this 60 ms slot without a
         * retry and the absolute media clock moves on; fatal encode/transport
         * errors still retire the session. */
        ctx->realtime_drops++;
        const bool pressure_limit_reached =
                voice_record_realtime_uplink_pressure(ctx, true);
        ctx->tx_drop_accum++;
        if (ctx->tx_drop_log_due_us == 0 || now >= ctx->tx_drop_log_due_us) {
            ESP_LOGW(TAG, "dropped %u realtime uplink packet(s): %s",
                     (unsigned)ctx->tx_drop_accum, esp_err_to_name(err));
            ctx->tx_drop_accum = 0;
            ctx->tx_drop_log_due_us = now + 1000LL * 1000LL;
        }
        if (pressure_limit_reached) {
            ESP_LOGW(TAG,
                     "realtime transient-uplink limit reached "
                     "window=%" PRIu32 "/%u consecutive=%" PRIu32,
                     ctx->realtime_pressure_drops,
                     VOICE_REALTIME_PRESSURE_WINDOW_FRAMES,
                     ctx->realtime_consecutive_drops);
            return (mosaico_voice_uplink_result_t){
                .action = MOSAICO_UPLINK_FAILED, .error = ESP_ERR_TIMEOUT,
                .stage = "实时语音网络拥塞", .pressure_limit = true};
        }
    } else {
        return (mosaico_voice_uplink_result_t){
            .action = MOSAICO_UPLINK_FAILED, .error = err,
            .stage = "发送实时语音"};
    }
    return (mosaico_voice_uplink_result_t){
        .action = MOSAICO_UPLINK_ADVANCED, .live_audio = err == ESP_OK && live_audio};
}

void mosaico_voice_uplink_advance_realtime(mosaico_voice_uplink_t *ctx)
{
    int64_t next = ctx->realtime_next_send_us + VOICE_TX_PACE_US;
    const int64_t now = esp_timer_get_time();
    ctx->realtime_next_send_us = next > now
            ? next : now + VOICE_TX_PACE_US;
}
#endif
