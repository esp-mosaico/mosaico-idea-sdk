/* Owns: the ES8311 codec: capture into the ESP-SR AFE, playback and volume.
 * Tested by: board_source_contracts, voice_source_contracts, device_preferences
 * (its source); the board_audio_* host tests (its private headers); hardware. */
/**
 * ES8311 capture and playback owner.
 *
 * [MOSAICO] One ES8311 codec serves both directions. Capture arrives as an
 * interleaved 16-bit MR pair: M = the single microphone, R = the AEC playback
 * reference. The capture owner feeds that stream to ESP-SR AFE; the AFE fetch
 * callback is the only enhanced-mono writer to mosaico_voice.
 */
#include "board_internal.h"
#include "board_audio_output_gate.h"
#include "board_audio_volume_mailbox.h"
#include "board_audio_playback_tail.h"
#include "board_audio_playback_epoch.h"
#include "board_microphone_features.h"

#include <stdatomic.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mosaico_task_reaper.h"
#include "mosaico_voice.h"
#include "mosaico_wake.h"

static const char *TAG = "board_audio";

#define SAMPLE_RATE_HZ 16000u
#define CHUNK_MS 20u
#define CHUNK_SAMPLES ((SAMPLE_RATE_HZ * CHUNK_MS) / 1000u)
#define VOICE_FRAME_SAMPLES ((SAMPLE_RATE_HZ * 60u) / 1000u)
#define FRESH_PREROLL_SAMPLES SAMPLE_RATE_HZ
#define CAPTURE_RETRY_MS 100u
#define CAPTURE_TASK_STACK_BYTES 8192u
/* The default RX channel owns 6 x 240-sample DMA descriptors (90 ms at
 * 16 kHz). After a phase edge, quarantine 100 ms of reads so queued samples
 * captured before that edge cannot be labeled as fresh playback metadata. */
#define CAPTURE_PHASE_DRAIN_CHUNKS 5u
/* [MOSAICO] Single ES8311 codec: the 32-bit stereo capture stream carries the
 * analog microphone in the left slot and the DAC loopback (AEC reference) in
 * the right slot, each MSB-justified. After in-place compaction the frame
 * layout is interleaved 16-bit "MR" — matching the AFE input format. */
#define AFE_INPUT_CHANNELS 2u
#define CAPTURE_RAW_INT16_PER_FRAME 4u  /* 2 x 32-bit slots viewed as int16 */
/* ES8311 register 0x44 selects what the ADC data carries: 0x58 the ADC (the
 * microphone) in the left slot and the DAC loopback in the right one, the
 * layout above; 0x08 the microphone in both. */
#define ES8311_REG_ADC_DATA_SEL 0x44
#define ES8311_ADC_DATA_ADCL_DACR 0x58
#define ES8311_REG_DAC_RAMPRATE 0x37
#define ES8311_REG_SDP_IN 0x09
#define ES8311_REG_SDP_OUT 0x0A
#define PA_IDLE_OFF_MS 380u
/* The one-time check that the right slot is the loopback: one second of
 * capture after start. */
#define REFERENCE_CHECK_SAMPLES SAMPLE_RATE_HZ
#define MIC_GAIN_DB 21.0f
#define PLAY_WRITE_CHUNK_SAMPLES CHUNK_SAMPLES
#define SPEAKER_DMA_DRAIN_MS 90u
#define VOLUME_RETRY_MS 250u

/* Keep the established 0 dB ceiling, but give the compact speaker a more
 * useful midrange than esp_codec_dev's linear -50..0 dB default curve. */
static esp_codec_dev_vol_map_t s_speaker_volume_map[] = {
    { .vol = 0,   .db_value = -95.5f },
    { .vol = 10,  .db_value = -35.0f },
    { .vol = 20,  .db_value = -26.0f },
    { .vol = 40,  .db_value = -17.0f },
    { .vol = 60,  .db_value = -11.5f },
    { .vol = 80,  .db_value = -7.2f },
    { .vol = 100, .db_value = -3.8f },
};

static esp_codec_dev_handle_t s_spk;
static esp_codec_dev_handle_t s_mic;
static int32_t *s_play_stereo;
static int16_t *s_capture_pcm;
static SemaphoreHandle_t s_speaker_lock;
static SemaphoreHandle_t s_capture_lock;
static _Atomic(TaskHandle_t) s_audio_task;
static _Atomic bool s_audio_task_running;
static _Atomic bool s_capture_available;
static board_audio_volume_mailbox_t s_pending_volume =
        BOARD_AUDIO_VOLUME_MAILBOX_INITIALIZER;
/* Retry state is protected by s_speaker_lock. */
static board_audio_volume_retry_t s_volume_retry =
        BOARD_AUDIO_VOLUME_RETRY_INITIALIZER;
static bool s_volume_failure_reported;
/* Logical volume zero is enforced in PCM as well as through codec I2C. */
static _Atomic bool s_master_output_muted;
static _Atomic bool s_ptt_active;
static board_audio_playback_epoch_state_t s_playback_epoch;
static _Atomic bool s_speaker_muted;
static _Atomic bool s_mute_tick_valid;
static _Atomic uint32_t s_mute_tick;
static _Atomic bool s_pa_enabled;
static _Atomic uint32_t s_last_play_tick;
static _Atomic bool s_afe_active;
static _Atomic uint32_t s_afe_pcm_generation;
static _Atomic bool s_voice_processing_allowed;
static _Atomic bool s_capture_faulted;
static _Atomic uint32_t s_processed_fresh_samples;
static _Atomic bool s_cleanup_pending;
static portMUX_TYPE s_playback_tail_lock = portMUX_INITIALIZER_UNLOCKED;
static board_audio_playback_tail_state_t s_product_effect_reference_tail;
static portMUX_TYPE s_meter_lock = portMUX_INITIALIZER_UNLOCKED;
static mosaico_board_audio_meter_snapshot_t s_meter;
static portMUX_TYPE s_microphone_features_lock = portMUX_INITIALIZER_UNLOCKED;
static mosaico_board_microphone_features_snapshot_t s_microphone_features;
static portMUX_TYPE s_mic_tap_lock = portMUX_INITIALIZER_UNLOCKED;
static mosaico_board_mic_tap_fn s_mic_tap_cb;
static void *s_mic_tap_ctx;
static uint32_t s_mic_tap_in_flight;
static portMUX_TYPE s_afe_state_lock = portMUX_INITIALIZER_UNLOCKED;
/* Process-lifetime static mutex: cleanup can overlap the capture task's final
 * loop, so this object must remain valid until that task reaches the reaper. */
static StaticSemaphore_t s_pcm_path_lock_storage;
static SemaphoreHandle_t s_pcm_path_lock;

static bool afe_pcm_set_active(bool active)
{
    portENTER_CRITICAL(&s_afe_state_lock);
    bool previous = atomic_load_explicit(&s_afe_active,
                                         memory_order_relaxed);
    if (previous != active) {
        /* Disable before retiring the generation; enable only after the new
         * generation is visible. A callback rechecks both under path lock. */
        if (!active) {
            atomic_store_explicit(&s_afe_active, false,
                                  memory_order_release);
        }
        atomic_fetch_add_explicit(&s_afe_pcm_generation, 1u,
                                  memory_order_release);
        if (active) {
            atomic_store_explicit(&s_afe_active, true,
                                  memory_order_release);
        }
    }
    portEXIT_CRITICAL(&s_afe_state_lock);
    return previous;
}

bool mosaico_board_audio_meter_snapshot(mosaico_board_audio_meter_snapshot_t *out)
{
    if (out == NULL) return false;
    portENTER_CRITICAL(&s_meter_lock);
    *out = s_meter;
    portEXIT_CRITICAL(&s_meter_lock);
    return out->valid;
}

bool mosaico_board_microphone_features_snapshot(
        mosaico_board_microphone_features_snapshot_t *out)
{
    if (out == NULL) return false;
    portENTER_CRITICAL(&s_microphone_features_lock);
    *out = s_microphone_features;
    portEXIT_CRITICAL(&s_microphone_features_lock);
    return out->valid;
}

void mosaico_board_product_mic_tap_set(
        mosaico_board_mic_tap_fn callback,
        void *user_context)
{
    portENTER_CRITICAL(&s_mic_tap_lock);
    s_mic_tap_cb = callback;
    s_mic_tap_ctx = callback != NULL ? user_context : NULL;
    portEXIT_CRITICAL(&s_mic_tap_lock);

    if (callback == NULL) {
        /* Quiesce any in-flight capture-task callback before caller frees ctx. */
        for (int wait = 0; wait < 100; ++wait) {
            portENTER_CRITICAL(&s_mic_tap_lock);
            uint32_t busy = s_mic_tap_in_flight;
            portEXIT_CRITICAL(&s_mic_tap_lock);
            if (busy == 0u) {
                break;
            }
            vTaskDelay(1);
        }
    }
}

static void mic_tap_dispatch(const int16_t *rmnm, int16_t *mono_scratch,
                             size_t sample_count)
{
    if (atomic_load_explicit(&s_ptt_active, memory_order_acquire)) {
        return;
    }
    mosaico_board_mic_tap_fn cb = NULL;
    void *ctx = NULL;
    portENTER_CRITICAL(&s_mic_tap_lock);
    cb = s_mic_tap_cb;
    ctx = s_mic_tap_ctx;
    if (cb != NULL) {
        s_mic_tap_in_flight++;
    }
    portEXIT_CRITICAL(&s_mic_tap_lock);
    if (cb == NULL) {
        return;
    }
    for (size_t i = 0; i < sample_count; i++) {
        mono_scratch[i] = rmnm[2u * i];
    }
    cb(mono_scratch, sample_count, ctx);
    portENTER_CRITICAL(&s_mic_tap_lock);
    if (s_mic_tap_in_flight > 0u) {
        s_mic_tap_in_flight--;
    }
    portEXIT_CRITICAL(&s_mic_tap_lock);
}

static void microphone_features_update(const int16_t *rmnm,
                                       size_t sample_count)
{
    board_microphone_features_t features;
    if (!board_microphone_features_calculate(rmnm, sample_count, &features)) {
        return;
    }
    mosaico_board_microphone_features_snapshot_t snapshot = {
        .valid = true,
        .channel_count = MOSAICO_BOARD_MICROPHONE_CHANNELS,
        .timestamp_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS),
        .microphone_rms_pcm = {
            features.microphone_rms_pcm[0],
            features.microphone_rms_pcm[1],
        },
        .microphone_peak_pcm = {
            features.microphone_peak_pcm[0],
            features.microphone_peak_pcm[1],
        },
        .reference_rms_pcm = features.reference_rms_pcm,
    };

    portENTER_CRITICAL(&s_microphone_features_lock);
    snapshot.sequence = s_microphone_features.sequence + 1u;
    if (snapshot.sequence == 0) snapshot.sequence = 1;
    s_microphone_features = snapshot;
    portEXIT_CRITICAL(&s_microphone_features_lock);
}

static void microphone_features_invalidate(void)
{
    portENTER_CRITICAL(&s_microphone_features_lock);
    s_microphone_features.valid = false;
    portEXIT_CRITICAL(&s_microphone_features_lock);
}

static void audio_meter_update(const int16_t *samples, size_t sample_count)
{
    if (samples == NULL || sample_count == 0) return;
    uint64_t absolute_sum = 0;
    uint32_t peak = 0;
    for (size_t index = 0; index < sample_count; index++) {
        int32_t value = samples[index];
        uint32_t absolute = (uint32_t)(value < 0 ? -value : value);
        absolute_sum += absolute;
        if (absolute > peak) peak = absolute;
    }
    mosaico_board_audio_meter_snapshot_t snapshot = {
        .valid = true,
        .timestamp_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS),
        .mean_absolute_pcm = (uint16_t)(absolute_sum / sample_count),
        .peak_absolute_pcm = (uint16_t)peak,
    };
    portENTER_CRITICAL(&s_meter_lock);
    s_meter = snapshot;
    portEXIT_CRITICAL(&s_meter_lock);
}

static void audio_cleanup(void)
{
    board_audio_cancel_product_effect_reference_tail();
    (void)afe_pcm_set_active(false);
    atomic_store_explicit(&s_audio_task_running, false, memory_order_release);
    const esp_err_t wake_deinit_err = mosaico_wake_deinit();
    if (wake_deinit_err != ESP_OK) {
        /* Wake callbacks and feed may still own the codec-backed capture
         * buffers. Retain every shared dependency so a later cleanup retry can
         * finish without turning a bounded AFE stop timeout into a UAF. */
        ESP_LOGE(TAG, "wake deinit incomplete; audio resources retained: %s",
                 esp_err_to_name(wake_deinit_err));
        atomic_store_explicit(&s_cleanup_pending, true, memory_order_release);
        return;
    }
    atomic_store_explicit(&s_cleanup_pending, false, memory_order_release);
    heap_caps_free(s_play_stereo);
    s_play_stereo = NULL;
    heap_caps_free(s_capture_pcm);
    s_capture_pcm = NULL;
    if (s_mic != NULL) {
        esp_codec_dev_delete(s_mic);
        s_mic = NULL;
    }
    gpio_set_level(BSP_AUDIO_PA_CTRL, 0);
    atomic_store_explicit(&s_pa_enabled, false, memory_order_release);
    if (s_spk != NULL) {
        esp_codec_dev_delete(s_spk);
        s_spk = NULL;
    }
    if (s_speaker_lock != NULL) {
        vSemaphoreDelete(s_speaker_lock);
        s_speaker_lock = NULL;
    }
    if (s_capture_lock != NULL) {
        vSemaphoreDelete(s_capture_lock);
        s_capture_lock = NULL;
    }
    atomic_store(&s_audio_task, NULL);
    atomic_store(&s_audio_task_running, false);
    atomic_store(&s_capture_available, false);
    board_audio_volume_mailbox_reset(&s_pending_volume);
    board_audio_volume_retry_reset(&s_volume_retry);
    s_volume_failure_reported = false;
    atomic_store(&s_ptt_active, false);
    atomic_store(&s_playback_epoch.state, 0);
    atomic_store(&s_speaker_muted, false);
    atomic_store(&s_mute_tick_valid, false);
    atomic_store(&s_mute_tick, 0);
    atomic_store(&s_pa_enabled, false);
    atomic_store(&s_last_play_tick, 0);
    atomic_store(&s_capture_faulted, false);
    atomic_store(&s_processed_fresh_samples, 0);
    portENTER_CRITICAL(&s_meter_lock);
    memset(&s_meter, 0, sizeof(s_meter));
    portEXIT_CRITICAL(&s_meter_lock);
    portENTER_CRITICAL(&s_microphone_features_lock);
    memset(&s_microphone_features, 0, sizeof(s_microphone_features));
    portEXIT_CRITICAL(&s_microphone_features_lock);
    portENTER_CRITICAL(&s_mic_tap_lock);
    s_mic_tap_cb = NULL;
    s_mic_tap_ctx = NULL;
    portEXIT_CRITICAL(&s_mic_tap_lock);
}

static bool set_speaker_mute_locked(bool mute)
{
    if (atomic_load_explicit(&s_speaker_muted, memory_order_acquire) == mute) {
        return true;
    }
    int result = ESP_CODEC_DEV_DRV_ERR;
    for (int attempt = 0; attempt < 5; ++attempt) {
        result = esp_codec_dev_set_out_mute(s_spk, mute);
        if (result == ESP_CODEC_DEV_OK) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (result != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "speaker %s failed: %d", mute ? "mute" : "unmute", result);
        return false;
    }
    if (mute) {
        atomic_store_explicit(&s_mute_tick, (uint32_t)xTaskGetTickCount(),
                              memory_order_relaxed);
    }
    atomic_store_explicit(&s_mute_tick_valid, mute, memory_order_release);
    atomic_store_explicit(&s_speaker_muted, mute, memory_order_release);
    return true;
}

/* Caller owns s_speaker_lock. Flushes I2S DMA with zeros, mutes the DAC, and
 * shuts down the 5V Class-D PA to eliminate idle hiss and turn-off pop. */
static void pa_gate_off_locked(bool flush_zeros)
{
    if (!atomic_load_explicit(&s_pa_enabled, memory_order_acquire)) {
        return;
    }
    if (flush_zeros && s_spk != NULL && s_play_stereo != NULL) {
        memset(s_play_stereo, 0,
               PLAY_WRITE_CHUNK_SAMPLES * 2u * sizeof(*s_play_stereo));
        for (unsigned i = 0; i < 2u; ++i) {
            (void)esp_codec_dev_write(
                    s_spk, s_play_stereo,
                    (int)(PLAY_WRITE_CHUNK_SAMPLES * 2u *
                          sizeof(*s_play_stereo)));
        }
    }
    (void)set_speaker_mute_locked(true);
    vTaskDelay(pdMS_TO_TICKS(8));
    gpio_set_level(BSP_AUDIO_PA_CTRL, 0);
    atomic_store_explicit(&s_pa_enabled, false, memory_order_release);
}

/* Caller owns s_speaker_lock. Primes I2S DMA with zeros, enables the 5V PA,
 * and waits for bias settle before DAC unmute. */
static void pa_gate_on_locked(void)
{
    if (atomic_load_explicit(&s_pa_enabled, memory_order_acquire)) {
        return;
    }
    if (s_spk != NULL && s_play_stereo != NULL) {
        memset(s_play_stereo, 0,
               PLAY_WRITE_CHUNK_SAMPLES * 2u * sizeof(*s_play_stereo));
        (void)esp_codec_dev_write(
                s_spk, s_play_stereo,
                (int)(PLAY_WRITE_CHUNK_SAMPLES * 2u * sizeof(*s_play_stereo)));
    }
    gpio_set_level(BSP_AUDIO_PA_CTRL, 1);
    vTaskDelay(pdMS_TO_TICKS(12));
    atomic_store_explicit(&s_pa_enabled, true, memory_order_release);
}

static void pa_idle_check(void)
{
    if (s_spk == NULL || s_speaker_lock == NULL ||
            !atomic_load_explicit(&s_pa_enabled, memory_order_acquire)) {
        return;
    }
    const bool muted = atomic_load_explicit(
            &s_master_output_muted, memory_order_acquire);
    const TickType_t last_tick = (TickType_t)atomic_load_explicit(
            &s_last_play_tick, memory_order_acquire);
    const bool idle = (TickType_t)(xTaskGetTickCount() - last_tick) >=
                      pdMS_TO_TICKS(PA_IDLE_OFF_MS);
    if (!muted && !idle) {
        return;
    }
    if (xSemaphoreTake(s_speaker_lock, 0) != pdTRUE) {
        return;
    }
    const bool still_muted = atomic_load_explicit(
            &s_master_output_muted, memory_order_acquire);
    const TickType_t cur_last_tick = (TickType_t)atomic_load_explicit(
            &s_last_play_tick, memory_order_acquire);
    const bool still_idle =
            (TickType_t)(xTaskGetTickCount() - cur_last_tick) >=
            pdMS_TO_TICKS(PA_IDLE_OFF_MS);
    if (still_muted || still_idle) {
        pa_gate_off_locked(true);
    }
    xSemaphoreGive(s_speaker_lock);
}

/* Caller owns s_speaker_lock. A request is consumed before touching I2C so a
 * newer concurrent barge-in remains published for the next boundary. */
static bool apply_requested_speaker_mute_locked(bool *requested)
{
    *requested = board_audio_playback_epoch_take_mute_request(
            &s_playback_epoch);
    if (!*requested) return true;
    if (set_speaker_mute_locked(true)) return true;
    board_audio_playback_epoch_restore_mute_request(&s_playback_epoch);
    return false;
}

static void apply_pending_speaker_mute(void)
{
    if (s_spk == NULL || s_speaker_lock == NULL ||
            !board_audio_playback_epoch_mute_requested(&s_playback_epoch) ||
            xSemaphoreTake(s_speaker_lock, 0) != pdTRUE) {
        return;
    }
    bool requested = false;
    (void)apply_requested_speaker_mute_locked(&requested);
    xSemaphoreGive(s_speaker_lock);
}

static void apply_pending_volume(void)
{
    if (s_spk == NULL || s_speaker_lock == NULL ||
            board_audio_volume_mailbox_peek(&s_pending_volume) < 0 ||
            xSemaphoreTake(s_speaker_lock, 0) != pdTRUE) {
        return;
    }
    const int pending = board_audio_volume_mailbox_peek(&s_pending_volume);
    if (pending >= 0) {
        const uint32_t now = (uint32_t)xTaskGetTickCount();
        /* Back off only the value that failed. A newer value, especially an
         * urgent mute=0 publication, must bypass the old retry delay. */
        if (board_audio_volume_retry_deferred(
                &s_volume_retry, pending, now)) {
            xSemaphoreGive(s_speaker_lock);
            return;
        }
        const bool applied =
                esp_codec_dev_set_out_vol(s_spk, pending) == ESP_CODEC_DEV_OK;
        (void)board_audio_volume_mailbox_complete(
                &s_pending_volume, pending, applied);
        if (applied) {
            board_audio_volume_retry_reset(&s_volume_retry);
            s_volume_failure_reported = false;
        } else {
            TickType_t retry_ticks = pdMS_TO_TICKS(VOLUME_RETRY_MS);
            if (retry_ticks == 0) retry_ticks = 1;
            board_audio_volume_retry_failed(
                    &s_volume_retry, pending, now + (uint32_t)retry_ticks);
            if (!s_volume_failure_reported) {
                s_volume_failure_reported = true;
                ESP_LOGW(TAG, "speaker volume update failed; will retry");
            }
        }
    }
    xSemaphoreGive(s_speaker_lock);
}

void board_audio_schedule_product_effect_reference_tail(uint64_t token)
{
    if (token == 0) return;
    TickType_t drain_ticks = pdMS_TO_TICKS(SPEAKER_DMA_DRAIN_MS);
    if (drain_ticks == 0) drain_ticks = 1;
    uint32_t now_tick = (uint32_t)xTaskGetTickCount();
    portENTER_CRITICAL(&s_playback_tail_lock);
    board_audio_playback_tail_schedule(
            &s_product_effect_reference_tail, token, now_tick,
            (uint32_t)drain_ticks);
    portEXIT_CRITICAL(&s_playback_tail_lock);

    TaskHandle_t task = atomic_load_explicit(&s_audio_task,
                                             memory_order_acquire);
    if (task != NULL) xTaskNotifyGive(task);
}

void board_audio_cancel_product_effect_reference_tail(void)
{
    portENTER_CRITICAL(&s_playback_tail_lock);
    board_audio_playback_tail_cancel(&s_product_effect_reference_tail);
    portEXIT_CRITICAL(&s_playback_tail_lock);
}

static void apply_product_effect_reference_tail(void)
{
    uint64_t token = 0;
    uint32_t now_tick = (uint32_t)xTaskGetTickCount();
    portENTER_CRITICAL(&s_playback_tail_lock);
    bool due = board_audio_playback_tail_take_due(
            &s_product_effect_reference_tail, now_tick, &token);
    portEXIT_CRITICAL(&s_playback_tail_lock);
    if (due) board_voice_product_effect_reference_drained(token);
}

static void capture_set_available(bool available)
{
    if (s_capture_lock == NULL || xSemaphoreTake(s_capture_lock, portMAX_DELAY) != pdTRUE) {
        atomic_store_explicit(&s_capture_available, false, memory_order_release);
        return;
    }

    bool was_available = atomic_exchange_explicit(&s_capture_available, available,
                                                  memory_order_acq_rel);
    bool stopped_active = false;
    if (!available) {
        stopped_active = atomic_exchange_explicit(&s_ptt_active, false,
                                                  memory_order_acq_rel);
    }
    xSemaphoreGive(s_capture_lock);

    if (!available && (was_available || stopped_active)) {
        /* Never take the board turn-owner lock while capture_lock is held:
         * normal PTT transitions acquire those locks in the opposite order.
         * A forced capture loss is cancellation, not a normal endpoint: the
         * board drops partial audio and settles all local ownership. */
        board_voice_capture_lost();
    }
}

void board_audio_set_voice_processing_allowed(bool allowed)
{
    bool previous = atomic_exchange_explicit(&s_voice_processing_allowed,
                                             allowed,
                                             memory_order_acq_rel);
    if (previous == allowed || s_capture_lock == NULL) return;

    if (!allowed) {
        (void)afe_pcm_set_active(false);
        atomic_store_explicit(&s_processed_fresh_samples, 0,
                              memory_order_release);
        capture_set_available(false);
        mosaico_wake_set_processing_enabled(false);
        ESP_LOGI(TAG, "voice AFE processing suspended; microphone features remain active");
        return;
    }

    mosaico_wake_set_processing_enabled(true);
    mosaico_wake_status_t status = { 0 };
    mosaico_wake_get_status(&status);
    (void)afe_pcm_set_active(status.initialized);
    atomic_store_explicit(&s_processed_fresh_samples, 0,
                          memory_order_release);
    capture_set_available(false);
    ESP_LOGI(TAG, "voice AFE processing resumed%s",
             status.initialized ? "" : " in raw fallback mode");
}

static void processed_pcm_ready(const int16_t *samples,
                                size_t sample_count,
                                void *context)
{
    (void)context;
    const uint32_t generation = atomic_load_explicit(
            &s_afe_pcm_generation, memory_order_acquire);
    if (!atomic_load_explicit(&s_afe_active, memory_order_acquire)) {
        return;
    }
    audio_meter_update(samples, sample_count);
    if (!mosaico_voice_is_initialized()) {
        atomic_store_explicit(&s_processed_fresh_samples, 0,
                              memory_order_release);
        if (atomic_load_explicit(&s_capture_available, memory_order_acquire)) {
            capture_set_available(false);
        }
        return;
    }

    if (s_pcm_path_lock == NULL ||
            xSemaphoreTake(s_pcm_path_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (!atomic_load_explicit(&s_afe_active, memory_order_acquire) ||
            atomic_load_explicit(&s_afe_pcm_generation,
                                 memory_order_acquire) != generation) {
        xSemaphoreGive(s_pcm_path_lock);
        return;
    }
    mosaico_voice_push_pcm(samples, sample_count);
    xSemaphoreGive(s_pcm_path_lock);
    if (!atomic_load_explicit(&s_afe_active, memory_order_acquire) ||
            atomic_load_explicit(&s_afe_pcm_generation,
                                 memory_order_acquire) != generation) {
        atomic_store_explicit(&s_processed_fresh_samples, 0,
                              memory_order_release);
        return;
    }
    uint32_t fresh = atomic_load_explicit(&s_processed_fresh_samples,
                                          memory_order_relaxed);
    if (fresh < FRESH_PREROLL_SAMPLES) {
        size_t remaining = FRESH_PREROLL_SAMPLES - fresh;
        fresh += (uint32_t)(sample_count < remaining ? sample_count : remaining);
        atomic_store_explicit(&s_processed_fresh_samples, fresh,
                              memory_order_release);
    }
    if (fresh >= FRESH_PREROLL_SAMPLES &&
            !atomic_load_explicit(&s_capture_available, memory_order_acquire)) {
        capture_set_available(true);
        bool recovered = atomic_exchange_explicit(&s_capture_faulted, false,
                                                   memory_order_acq_rel);
        ESP_LOGI(TAG, "%s", recovered ?
                 "microphone capture recovered through AFE with fresh pre-roll" :
                 "single-mic MR AFE ready with fresh pre-roll");
    }
}

static void afe_event(mosaico_wake_event_t event, void *context)
{
    (void)context;
    switch (event) {
    case MOSAICO_WAKE_EVENT_DETECTED:
        if (!board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_KEYWORD)) {
            mosaico_wake_cancel_turn();
        }
        break;
    case MOSAICO_WAKE_EVENT_BARGE_SPEECH:
        if (!board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_SPEECH_BARGE)) {
            mosaico_wake_cancel_turn();
        }
        break;
    case MOSAICO_WAKE_EVENT_MANUAL_TURN:
        /* The lock-key hold. It is served under the product's manual
         * permission, so it still works where the wake word is denied. */
        if (!board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_MANUAL)) {
            mosaico_wake_cancel_turn();
        }
        break;
    case MOSAICO_WAKE_EVENT_SPEECH_END:
    case MOSAICO_WAKE_EVENT_MAX_DURATION:
        board_voice_wake_stop();
        break;
    case MOSAICO_WAKE_EVENT_NO_SPEECH:
        /* Silence after a wake word is not a question. Do not upload an empty
         * MANUAL turn or leave the hands-free card waiting for a reply. */
        ESP_LOGI(TAG, "wake turn ended: no speech after wake word");
        board_voice_cancel_turn();
        break;
    case MOSAICO_WAKE_EVENT_PIPELINE_ERROR:
        if (afe_pcm_set_active(false)) {
            atomic_store_explicit(&s_processed_fresh_samples, 0,
                                  memory_order_release);
            capture_set_available(false);
            ESP_LOGE(TAG, "AFE failed; falling back to unprocessed MR audio");
            board_post_voice(MOSAICO_RT_VOICE_ERROR,
                             "Audio front end unavailable");
        }
        break;
    default:
        break;
    }
}

static void afe_followup_event(mosaico_wake_followup_event_t event,
                               uint32_t generation,
                               void *context)
{
    (void)context;
    switch (event) {
    case MOSAICO_WAKE_FOLLOWUP_SPEECH:
        board_voice_followup_speech(generation);
        break;
    case MOSAICO_WAKE_FOLLOWUP_TIMEOUT:
        board_voice_followup_timeout(generation);
        break;
    default:
        break;
    }
}

/* The AEC needs the DAC loopback in the right slot. The bundled BSP creates
 * the ES8311 with esp_codec_dev's no_dac_ref set, which writes 0x44 = 0x08:
 * both slots then carry the microphone, the AEC removes the user's voice as
 * its own echo and XiaoZhi hears silence. The driver writes the register only
 * when the first codec handle is created (es8311_codec_new), before this
 * runs; enabling the codec and changing its format leave it alone. */
static bool enable_aec_reference(void)
{
    int value = -1;
    if (esp_codec_dev_write_reg(s_mic, ES8311_REG_ADC_DATA_SEL,
                                ES8311_ADC_DATA_ADCL_DACR) != ESP_CODEC_DEV_OK ||
            esp_codec_dev_read_reg(s_mic, ES8311_REG_ADC_DATA_SEL, &value) !=
                    ESP_CODEC_DEV_OK ||
            value != ES8311_ADC_DATA_ADCL_DACR) {
        ESP_LOGE(TAG, "AEC reference not enabled (ES8311 0x44 = 0x%02x)", value & 0xff);
        return false;
    }
    return true;
}

/* A right slot that repeats the microphone sample for sample is not a
 * loopback: report it once, so a codec setup that loses the reference shows
 * in the log instead of as a voice assistant that hears nothing. */
static void check_aec_reference(const int16_t *mr, size_t samples)
{
    static uint32_t checked, differ;
    static uint64_t mic_level;
    if (checked >= REFERENCE_CHECK_SAMPLES) return;
    for (size_t i = 0; i < samples; i++) {
        const int32_t m = mr[2u * i], r = mr[2u * i + 1u];
        differ += m != r;
        mic_level += (uint64_t)(m < 0 ? -m : m);
    }
    checked += (uint32_t)samples;
    if (checked < REFERENCE_CHECK_SAMPLES) return;
    if (differ == 0 && mic_level != 0)
        ESP_LOGE(TAG, "AEC reference repeats the microphone: the codec does not loop the DAC back");
    else
        ESP_LOGI(TAG, "AEC reference: %u of %u samples differ from the microphone",
                 (unsigned)differ, (unsigned)checked);
}

static void capture_task(void *arg)
{
    (void)arg;
    int16_t *rmnm = s_capture_pcm;
    int16_t *mono = s_capture_pcm + CHUNK_SAMPLES * CAPTURE_RAW_INT16_PER_FRAME;
    size_t fresh_samples = 0;
    bool afe_fault_reported = false;
    uint32_t capture_phase_boundary = 0;
    size_t capture_phase_drain_chunks = 0;

    while (atomic_load_explicit(&s_audio_task_running, memory_order_acquire)) {
        const bool guard_capture_phase = atomic_load_explicit(
                &s_afe_active, memory_order_acquire);
        const uint32_t capture_phase_before = guard_capture_phase
                ? capture_phase_boundary : 0;
        int err = esp_codec_dev_read(s_mic, rmnm,
                                     CHUNK_SAMPLES * CAPTURE_RAW_INT16_PER_FRAME *
                                     sizeof(*rmnm));
        const uint32_t capture_phase_after = guard_capture_phase
                ? mosaico_wake_capture_phase_serial() : 0;
        if (err != ESP_CODEC_DEV_OK) {
            capture_phase_boundary = 0;
            capture_phase_drain_chunks = 0;
            microphone_features_invalidate();
            fresh_samples = 0;
            atomic_store_explicit(&s_processed_fresh_samples, 0,
                                  memory_order_release);
            capture_set_available(false);
            if (atomic_load_explicit(&s_afe_active, memory_order_acquire)) {
                mosaico_wake_capture_discontinuity();
            }
            if (!atomic_exchange_explicit(&s_capture_faulted, true,
                                          memory_order_acq_rel)) {
                ESP_LOGE(TAG, "microphone capture unavailable: %d", err);
                board_post_voice(MOSAICO_RT_VOICE_ERROR, "Microphone capture unavailable");
            }

            /* Keep this existing task as the audio-control owner. A notification
             * applies volume immediately; the timeout performs a bounded capture
             * retry without a busy loop or a new control-task stack. */
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(CAPTURE_RETRY_MS));
            apply_pending_speaker_mute();
            apply_pending_volume();
            pa_idle_check();
            apply_product_effect_reference_tail();
            continue;
        }
        /* Compact the MSB-justified 32-bit slots to interleaved 16-bit MR in
         * place (forward walk: 2i < 4i+1, so the source is never clobbered). */
        for (size_t i = 0; i < CHUNK_SAMPLES; i++) {
            rmnm[2u * i]      = rmnm[4u * i + 1u];   /* M: left slot high half */
            rmnm[2u * i + 1u] = rmnm[4u * i + 3u];   /* R: right slot high half */
        }
        check_aec_reference(rmnm, CHUNK_SAMPLES);
        microphone_features_update(rmnm, CHUNK_SAMPLES);
        mic_tap_dispatch(rmnm, mono, CHUNK_SAMPLES);
        apply_pending_speaker_mute();
        apply_pending_volume();
        pa_idle_check();
        apply_product_effect_reference_tail();

        if (!atomic_load_explicit(&s_voice_processing_allowed,
                                  memory_order_acquire)) {
            capture_phase_boundary = 0;
            capture_phase_drain_chunks = 0;
            fresh_samples = 0;
            continue;
        }

        bool afe_active = atomic_load_explicit(&s_afe_active,
                                               memory_order_acquire);
        if (afe_active) {
            if (!guard_capture_phase || capture_phase_before == 0 ||
                    capture_phase_after == 0 ||
                    capture_phase_before != capture_phase_after) {
                capture_phase_drain_chunks = CAPTURE_PHASE_DRAIN_CHUNKS;
            }
            const bool capture_phase_clean =
                    capture_phase_drain_chunks == 0;
            mosaico_wake_feed_phase_guard(
                    capture_phase_clean ? capture_phase_before : 0,
                    capture_phase_after);
            capture_phase_boundary = capture_phase_after;
            if (capture_phase_drain_chunks != 0) {
                capture_phase_drain_chunks--;
            }
        } else {
            capture_phase_boundary = 0;
            capture_phase_drain_chunks = 0;
        }
        if (afe_active && mosaico_wake_feed_rmnm(rmnm, CHUNK_SAMPLES) != ESP_OK) {
            capture_phase_boundary = 0;
            capture_phase_drain_chunks = 0;
            (void)afe_pcm_set_active(false);
            atomic_store_explicit(&s_processed_fresh_samples, 0,
                                  memory_order_release);
            capture_set_available(false);
            afe_active = false;
            if (!afe_fault_reported) {
                afe_fault_reported = true;
                ESP_LOGE(TAG, "AFE feed failed; falling back to raw microphone audio");
                board_post_voice(MOSAICO_RT_VOICE_ERROR,
                                 "Audio front end unavailable");
            }
        }
        if (afe_active) {
            fresh_samples = 0;
            continue;
        }

        /* Degraded mode preserves physical PTT if AFE/model startup fails.
         * In the compacted MR layout the microphone is channel 0; the DAC
         * reference is never mixed into speech. */
        for (size_t i = 0; i < CHUNK_SAMPLES; i++) {
            mono[i] = rmnm[AFE_INPUT_CHANNELS * i];
        }
        audio_meter_update(mono, CHUNK_SAMPLES);
        bool voice_ready = mosaico_voice_is_initialized();
        bool pcm_pushed = false;
        const uint32_t fallback_generation = atomic_load_explicit(
                &s_afe_pcm_generation, memory_order_acquire);
        if (voice_ready && s_pcm_path_lock != NULL &&
                xSemaphoreTake(s_pcm_path_lock, portMAX_DELAY) == pdTRUE) {
            /* A delayed enhanced callback finishes before fallback obtains
             * this lock. Conversely, an enhanced callback admitted after a
             * re-enable waits behind this raw chunk, preserving capture time
             * order across the handoff. */
            if (!atomic_load_explicit(&s_afe_active, memory_order_acquire) &&
                    atomic_load_explicit(&s_afe_pcm_generation,
                                         memory_order_acquire) ==
                            fallback_generation) {
                mosaico_voice_push_pcm(mono, CHUNK_SAMPLES);
                pcm_pushed = true;
            }
            xSemaphoreGive(s_pcm_path_lock);
        }

        /* PTT remains gated until the voice ring contains a complete second of
         * newly captured audio. This is what makes automatic recovery safe: no
         * pre-fault samples can survive the fresh-capture readiness window. */
        if (voice_ready && pcm_pushed) {
            if (fresh_samples < FRESH_PREROLL_SAMPLES) {
                fresh_samples += CHUNK_SAMPLES;
            }
            if (fresh_samples >= FRESH_PREROLL_SAMPLES &&
                    !atomic_load_explicit(&s_capture_available, memory_order_acquire)) {
                capture_set_available(true);
                bool recovered = atomic_exchange_explicit(&s_capture_faulted,
                                                           false,
                                                           memory_order_acq_rel);
                ESP_LOGI(TAG, "%s", recovered ?
                         "microphone capture recovered in fallback mode" :
                         "microphone fallback ready with fresh pre-roll");
            }
        } else {
            fresh_samples = 0;
            if (!voice_ready && atomic_load_explicit(
                    &s_capture_available, memory_order_acquire)) {
                capture_set_available(false);
            }
        }
    }

    capture_set_available(false);
    atomic_store_explicit(&s_audio_task_running, false, memory_order_release);
    atomic_store_explicit(&s_audio_task, NULL, memory_order_release);
    /* The internal-stack reaper must free WithCaps task storage. A task cannot
     * safely free the PSRAM stack on which its delete call is still running. */
    mosaico_task_reap_current_with_caps();
}

bool board_audio_init(void)
{
    if (atomic_load_explicit(&s_cleanup_pending, memory_order_acquire)) {
        ESP_LOGW(TAG, "retrying retained audio-resource cleanup");
        audio_cleanup();
        if (atomic_load_explicit(&s_cleanup_pending, memory_order_acquire)) {
            return false;
        }
    }
    if (s_pcm_path_lock == NULL) {
        s_pcm_path_lock = xSemaphoreCreateMutexStatic(
                &s_pcm_path_lock_storage);
        if (s_pcm_path_lock == NULL) {
            ESP_LOGW(TAG, "PCM path lock unavailable");
            return false;
        }
    }
    board_audio_cancel_product_effect_reference_tail();
    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIP_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                       I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = BSP_I2S_MCLK,
            .bclk = BSP_I2S_SCLK,
            .ws = BSP_I2S_LCLK,
            .dout = BSP_I2S_DOUT,
            .din = BSP_I2S_DSIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    config.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
    config.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    if (bsp_audio_init(&config) != ESP_OK) {
        ESP_LOGW(TAG, "I2S initialization failed");
        return false;
    }

    s_spk = bsp_audio_codec_speaker_init();
    s_mic = bsp_audio_codec_microphone_init();
    if (s_spk == NULL || s_mic == NULL) {
        ESP_LOGW(TAG, "codec initialization failed spk=%p mic=%p", s_spk, s_mic);
        audio_cleanup();
        return false;
    }

    esp_codec_dev_sample_info_t format = {
        .bits_per_sample = 32,
        .channel = 2,
        .sample_rate = SAMPLE_RATE_HZ,
    };
    /* Warm-reboot guard: clear stale bitwidth bits in REG09/REG0A before
     * es8311_set_bits_per_sample() ORs the 32-bit mask during open. */
    (void)esp_codec_dev_write_reg(s_spk, ES8311_REG_SDP_IN, 0x00);
    (void)esp_codec_dev_write_reg(s_spk, ES8311_REG_SDP_OUT, 0x00);
    if (esp_codec_dev_open(s_spk, &format) != ESP_CODEC_DEV_OK ||
            esp_codec_dev_open(s_mic, &format) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "codec open failed");
        audio_cleanup();
        return false;
    }
    /* Enable ES8311 DAC soft-ramp after both opens (es8311_start resets REG37). */
    (void)esp_codec_dev_write_reg(s_spk, ES8311_REG_DAC_RAMPRATE, 0x48);
    esp_codec_dev_vol_curve_t volume_curve = {
        .vol_map = s_speaker_volume_map,
        .count = sizeof(s_speaker_volume_map) /
                 sizeof(s_speaker_volume_map[0]),
    };
    if (esp_codec_dev_set_vol_curve(s_spk, &volume_curve) !=
            ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "speaker volume curve update failed");
        audio_cleanup();
        return false;
    }
    if (esp_codec_dev_set_in_gain(s_mic, MIC_GAIN_DB) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "microphone gain update failed");
    }
    (void)enable_aec_reference();

    /* Keep the 2.5 KiB I2S TX stereo staging buffer in zero-wait internal RAM
     * (PSRAM fallback) so Octal PSRAM display/Wi-Fi bursts cannot stall I2S DMA. */
    s_play_stereo = heap_caps_malloc(PLAY_WRITE_CHUNK_SAMPLES * 2u *
                                    sizeof(*s_play_stereo),
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (s_play_stereo == NULL) {
        s_play_stereo = heap_caps_malloc(PLAY_WRITE_CHUNK_SAMPLES * 2u *
                                        sizeof(*s_play_stereo),
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    s_capture_pcm = heap_caps_malloc(
                                     CHUNK_SAMPLES *
                                     (CAPTURE_RAW_INT16_PER_FRAME + 1u) *
                                     sizeof(*s_capture_pcm),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_speaker_lock = xSemaphoreCreateMutex();
    s_capture_lock = xSemaphoreCreateMutex();
    if (s_play_stereo == NULL || s_capture_pcm == NULL ||
            s_speaker_lock == NULL || s_capture_lock == NULL) {
        ESP_LOGW(TAG, "audio playback resources unavailable");
        audio_cleanup();
        return false;
    }

    atomic_store_explicit(&s_playback_epoch.state, 0, memory_order_release);
    bool initially_muted = false;
    if (xSemaphoreTake(s_speaker_lock, portMAX_DELAY) == pdTRUE) {
        initially_muted = set_speaker_mute_locked(true);
        gpio_set_level(BSP_AUDIO_PA_CTRL, 0);
        atomic_store_explicit(&s_pa_enabled, false, memory_order_release);
        atomic_store_explicit(&s_last_play_tick, (uint32_t)xTaskGetTickCount(),
                              memory_order_release);
        xSemaphoreGive(s_speaker_lock);
    }
    if (!initially_muted) {
        ESP_LOGW(TAG, "initial speaker mute failed");
        audio_cleanup();
        return false;
    }

    const mosaico_wake_config_t wake_config = {
        .pcm_ready = processed_pcm_ready,
        .event = afe_event,
        .followup = afe_followup_event,
    };
    esp_err_t wake_err = mosaico_wake_init(&wake_config);
    const bool voice_processing_allowed = atomic_load_explicit(
            &s_voice_processing_allowed, memory_order_acquire);
    if (wake_err == ESP_OK) {
        mosaico_wake_set_processing_enabled(voice_processing_allowed);
    }
    (void)afe_pcm_set_active(
            wake_err == ESP_OK && voice_processing_allowed);
    if (wake_err != ESP_OK && wake_err != ESP_ERR_NOT_SUPPORTED) {
        /* Manual PTT remains available when the model partition is missing or
         * WakeNet cannot reserve its PSRAM workspace. */
        ESP_LOGW(TAG, "local wake unavailable: %s", esp_err_to_name(wake_err));
    }

    atomic_store_explicit(&s_capture_available, false, memory_order_release);
    atomic_store_explicit(&s_audio_task_running, true, memory_order_release);
    TaskHandle_t audio_task = NULL;
    if (xTaskCreatePinnedToCoreWithCaps(
                capture_task, "mosaico_mic", CAPTURE_TASK_STACK_BYTES,
                NULL, 5, &audio_task, 0,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(TAG, "capture task creation failed");
        audio_cleanup();
        return false;
    }
    atomic_store_explicit(&s_audio_task, audio_task, memory_order_release);
    ESP_LOGI(TAG,
             "audio ready: full-duplex 16 kHz, 32-bit stereo slots, "
             "capture=%uB PSRAM, MR AFE=%s",
             (unsigned)CAPTURE_TASK_STACK_BYTES,
             wake_err != ESP_OK ? "fallback" :
             voice_processing_allowed ? "on" : "suspended");
    return true;
}

esp_codec_dev_handle_t board_audio_speaker(void)
{
    return s_spk;
}

void board_audio_set_volume(uint8_t percent)
{
    /* Publish the software gate first. If codec I2C is unavailable, every
     * subsequently admitted playback chunk is still rendered as silence. */
    atomic_store_explicit(&s_master_output_muted, percent == 0u,
                          memory_order_release);
    /* Runtime restores volume before the audio service is started. Preserve
     * that value in the mailbox; the capture owner applies it after init. */
    board_audio_volume_mailbox_publish(&s_pending_volume, (int)percent);
    TaskHandle_t task = atomic_load_explicit(&s_audio_task, memory_order_acquire);
    if (task != NULL) {
        xTaskNotifyGive(task);
    }
}

bool board_audio_capture_available(void)
{
    return atomic_load_explicit(&s_capture_available, memory_order_acquire);
}

uint32_t board_audio_stack_min_free_bytes(void)
{
    TaskHandle_t task = atomic_load_explicit(&s_audio_task, memory_order_acquire);
    return task != NULL ? (uint32_t)uxTaskGetStackHighWaterMark(task) : 0;
}

void board_audio_barge_in(void)
{
    /* Codec I2C is intentionally not touched from the UI/key callback. The
     * capture task and 20 ms playback write boundaries apply the sticky mute
     * request encoded in this same atomic cancel transition. */
    board_audio_playback_epoch_cancel(&s_playback_epoch);
    TaskHandle_t task = atomic_load_explicit(&s_audio_task, memory_order_acquire);
    if (task != NULL) {
        xTaskNotifyGive(task);
    }
}

board_audio_playback_epoch_t board_audio_prepare_response(void)
{
    /* Do not unmute here: the muted I2S queue must drain first. The first
     * accepted PCM block performs the timed unmute under the codec mutex. */
    return board_audio_playback_epoch_begin(&s_playback_epoch);
}

bool board_audio_playback_epoch_is_current(
        board_audio_playback_epoch_t epoch)
{
    return board_audio_playback_epoch_matches(&s_playback_epoch, epoch);
}

bool board_audio_cancel_playback_epoch(
        board_audio_playback_epoch_t epoch)
{
    if (!board_audio_playback_epoch_cancel_if_matches(&s_playback_epoch,
                                                       epoch)) {
        return false;
    }
    TaskHandle_t task = atomic_load_explicit(&s_audio_task,
                                             memory_order_acquire);
    if (task != NULL) {
        xTaskNotifyGive(task);
    }
    return true;
}

bool board_audio_ptt_start(void)
{
    /* The UI hook must remain non-blocking. Contention only occurs during a
     * health transition, where refusing this press is the safe outcome. */
    if (s_capture_lock == NULL || xSemaphoreTake(s_capture_lock, 0) != pdTRUE) {
        return false;
    }
    bool available = atomic_load_explicit(&s_capture_available, memory_order_acquire);
    bool accepted = true;
    if (available && !atomic_load_explicit(&s_ptt_active, memory_order_acquire)) {
        accepted = mosaico_voice_ptt_start_checked();
        if (accepted) {
            atomic_store_explicit(&s_ptt_active, true, memory_order_release);
        }
    }
    xSemaphoreGive(s_capture_lock);
    return available && accepted;
}

void board_audio_ptt_stop(void)
{
    if (s_capture_lock == NULL) {
        return;
    }
    if (xSemaphoreTake(s_capture_lock, 0) != pdTRUE) {
        /* Release must never be dropped. The atomic exchange composes with the
         * fault path even when that path currently owns the transition mutex. */
        if (atomic_exchange_explicit(&s_ptt_active, false, memory_order_acq_rel)) {
            mosaico_voice_ptt_stop();
        }
        return;
    }
    if (atomic_exchange_explicit(&s_ptt_active, false, memory_order_acq_rel)) {
        mosaico_voice_ptt_stop();
    }
    xSemaphoreGive(s_capture_lock);
}

esp_err_t board_audio_play_mono_admitted(
        const int16_t *samples,
        size_t sample_count,
        uint32_t sample_rate_hz,
        board_audio_playback_epoch_t epoch)
{
    if (samples == NULL || sample_count == 0 || sample_count > VOICE_FRAME_SAMPLES ||
            sample_rate_hz != SAMPLE_RATE_HZ || s_spk == NULL || s_play_stereo == NULL ||
            s_speaker_lock == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    int result = ESP_CODEC_DEV_OK;
    size_t offset = 0;
    while (offset < sample_count) {
        if (!board_audio_playback_epoch_matches(&s_playback_epoch, epoch)) {
            apply_pending_speaker_mute();
            return ESP_OK;
        }
        if (xSemaphoreTake(s_speaker_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
            return ESP_ERR_TIMEOUT;
        }
        bool mute_requested = false;
        if (!apply_requested_speaker_mute_locked(&mute_requested)) {
            xSemaphoreGive(s_speaker_lock);
            return ESP_FAIL;
        }
        if (!board_audio_playback_epoch_matches(&s_playback_epoch, epoch)) {
            bool muted = set_speaker_mute_locked(true);
            xSemaphoreGive(s_speaker_lock);
            return muted ? ESP_OK : ESP_FAIL;
        }

        if (atomic_load_explicit(&s_speaker_muted, memory_order_acquire)) {
            TickType_t wait_ticks = 0;
            if (atomic_load_explicit(&s_mute_tick_valid, memory_order_acquire)) {
                TickType_t muted_at = (TickType_t)atomic_load_explicit(
                        &s_mute_tick, memory_order_acquire);
                TickType_t elapsed = xTaskGetTickCount() - muted_at;
                TickType_t drain = pdMS_TO_TICKS(SPEAKER_DMA_DRAIN_MS);
                wait_ticks = elapsed < drain ? drain - elapsed : 0;
            }
            if (wait_ticks > 0) {
                xSemaphoreGive(s_speaker_lock);
                vTaskDelay(wait_ticks);
                continue;
            }
            /* Master mute does not need a codec-unmute transaction. Keeping
             * the transient codec mute in place also lets a later non-zero
             * volume resume through the existing first-chunk path. */
            if (!atomic_load_explicit(&s_master_output_muted,
                                      memory_order_acquire)) {
                pa_gate_on_locked();
                if (!set_speaker_mute_locked(false)) {
                    xSemaphoreGive(s_speaker_lock);
                    return ESP_FAIL;
                }
            }
            /* Close the arm-vs-unmute race before any samples are queued. */
            if (!board_audio_playback_epoch_matches(&s_playback_epoch, epoch)) {
                bool muted = set_speaker_mute_locked(true);
                xSemaphoreGive(s_speaker_lock);
                return muted ? ESP_OK : ESP_FAIL;
            }
        } else if (!atomic_load_explicit(&s_master_output_muted,
                                         memory_order_acquire) &&
                   !atomic_load_explicit(&s_pa_enabled,
                                         memory_order_acquire)) {
            pa_gate_on_locked();
        }

        size_t chunk = sample_count - offset;
        if (chunk > PLAY_WRITE_CHUNK_SAMPLES) {
            chunk = PLAY_WRITE_CHUNK_SAMPLES;
        }
        /* Product playback may be preempted by the voice owner between chunks.
         * Convert only the chunk protected by the speaker mutex so the old
         * caller and the new voice caller can never overwrite the shared
         * conversion buffer concurrently. */
        board_audio_output_render_stereo(
                s_play_stereo, &samples[offset], chunk,
                atomic_load_explicit(&s_master_output_muted,
                                     memory_order_acquire));
        mute_requested = false;
        if (!apply_requested_speaker_mute_locked(&mute_requested)) {
            xSemaphoreGive(s_speaker_lock);
            return ESP_FAIL;
        }
        if (mute_requested ||
                !board_audio_playback_epoch_matches(&s_playback_epoch, epoch)) {
            bool muted = set_speaker_mute_locked(true);
            xSemaphoreGive(s_speaker_lock);
            return muted ? ESP_OK : ESP_FAIL;
        }
        /* Re-check after conversion so a mute published while this chunk was
         * being rendered cannot leave non-zero samples in the DMA buffer. */
        const bool chunk_muted = atomic_load_explicit(
                &s_master_output_muted, memory_order_acquire);
        if (chunk_muted) {
            board_audio_output_force_silence(s_play_stereo, chunk);
        }
        result = esp_codec_dev_write(s_spk, s_play_stereo,
                                     (int)(chunk * 2u * sizeof(*s_play_stereo)));
        if (result == ESP_CODEC_DEV_OK && !chunk_muted) {
            atomic_store_explicit(&s_last_play_tick,
                                  (uint32_t)xTaskGetTickCount(),
                                  memory_order_release);
        }
        offset += chunk;
        mute_requested = false;
        bool mute_ok = apply_requested_speaker_mute_locked(&mute_requested);
        bool interrupted = mute_requested ||
                !board_audio_playback_epoch_matches(&s_playback_epoch, epoch);
        mute_ok = mute_ok && (!interrupted || set_speaker_mute_locked(true));
        xSemaphoreGive(s_speaker_lock);
        if (result != ESP_CODEC_DEV_OK) {
            break;
        }
        if (interrupted) {
            return mute_ok ? ESP_OK : ESP_FAIL;
        }
    }
    /* If the capture path is retrying, it may have lost a try-lock race with
     * this write. Apply the latest coalesced volume after playback releases the
     * codec so volume remains independent from capture health. */
    apply_pending_volume();
    return result == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}
