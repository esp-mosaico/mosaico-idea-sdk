/**
 * ESP-SR AFE owner: lifecycle, capture feed, fetch task and voice turns.
 *
 * The board capture task is the only feed_rmnm() caller: it assembles
 * interleaved "MR" frames for the AFE, which runs the AEC inline. The
 * PSRAM-stack fetch task pulls post-AEC mono from the AFE ring, publishes
 * it as PCM and runs, on the same frames, WakeNet, the lock-key turn
 * request and the local VAD endpoint of an open turn. Every cross-task
 * input is an atomic mailbox the fetch task consumes; public setters only
 * publish. Deinit closes the admission guards, waits for their users and
 * reaps the fetch task before it frees the AFE.
 *
 * The passive follow-up wait is in mosaico_wake_followup.c, experimental
 * speech barge-in in mosaico_wake_barge.c, and the state they share with
 * this file in private/mosaico_wake_internal.h.
 */
#include "mosaico_wake.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_afe_config.h"
#include "esp_afe_sr_iface.h"
#include "esp_afe_sr_models.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "model_path.h"
#include "sdkconfig.h"
#include "mosaico_wake_barge_gate.h"
#include "mosaico_wake_echo_correlation.h"
#include "mosaico_wake_followup_gate.h"
#include "mosaico_wake_reference_envelope.h"
#include "mosaico_wake_reference_queue.h"
#include "mosaico_wake_turn_gate.h"
#include "mosaico_wake_internal.h"
#include "mosaico_wake_model_image.h"

#if CONFIG_MOSAICO_WAKE_WORD_ENABLE

#include "mosaico_wake_model_seal.h"

static const char *TAG = "mosaico_afe";

#define AFE_FETCH_WAIT_MS 500u
#define AFE_FETCH_FAILURE_LIMIT 3u
#define AFE_STOP_WAIT_MS 1000u
#define FETCH_NOTIFY_CLOSED (1u << 31)
#define FETCH_NOTIFY_USERS_MASK (FETCH_NOTIFY_CLOSED - 1u)
#define RESOURCE_USER_CLOSED (1u << 31)
#define RESOURCE_USER_COUNT_MASK (RESOURCE_USER_CLOSED - 1u)

typedef enum {
    WAKE_LIFECYCLE_STOPPED = 0,
    WAKE_LIFECYCLE_INITIALIZING,
    WAKE_LIFECYCLE_RUNNING,
    WAKE_LIFECYCLE_STOPPING,
    WAKE_LIFECYCLE_CLEANING,
} wake_lifecycle_t;

wake_context_t s_wake;
static _Atomic wake_lifecycle_t s_lifecycle = WAKE_LIFECYCLE_STOPPED;
static _Atomic bool s_deinit_active;
static _Atomic uint32_t s_fetch_notify_guard = FETCH_NOTIFY_CLOSED;
static _Atomic uint32_t s_resource_user_guard = RESOURCE_USER_CLOSED;
static _Atomic uint32_t s_resource_instance_epoch;
/* Kept outside s_wake so deinit can reject a fetch-callback self-join before
 * lifecycle ownership arbitration, without racing the context memset. */
static _Atomic(TaskHandle_t) s_fetch_task_identity;

bool resource_user_enter(void)
{
    const uint32_t instance_epoch = atomic_load_explicit(
            &s_resource_instance_epoch, memory_order_acquire);
    if (atomic_load_explicit(&s_lifecycle, memory_order_acquire) !=
            WAKE_LIFECYCLE_RUNNING) {
        return false;
    }
    uint32_t guard = atomic_load_explicit(&s_resource_user_guard,
                                          memory_order_acquire);
    for (;;) {
        if ((guard & RESOURCE_USER_CLOSED) != 0 ||
                (guard & RESOURCE_USER_COUNT_MASK) ==
                        RESOURCE_USER_COUNT_MASK) {
            return false;
        }
        if (atomic_compare_exchange_weak_explicit(
                    &s_resource_user_guard, &guard, guard + 1u,
                    memory_order_acq_rel, memory_order_acquire)) {
            /* Lifecycle and the admission gate are separate atomics. Recheck
             * both the lifecycle and instance epoch after claiming a slot so
             * a delayed caller cannot cross a complete deinit/reinit cycle and
             * mutate the replacement instance. */
            if (atomic_load_explicit(&s_lifecycle, memory_order_acquire) ==
                        WAKE_LIFECYCLE_RUNNING &&
                    atomic_load_explicit(&s_resource_instance_epoch,
                                         memory_order_acquire) ==
                        instance_epoch) {
                return true;
            }
            resource_user_exit();
            return false;
        }
    }
}

void resource_user_exit(void)
{
    atomic_fetch_sub_explicit(&s_resource_user_guard, 1u,
                              memory_order_acq_rel);
}

static bool fetch_notifier_enter(void)
{
    uint32_t guard = atomic_load_explicit(&s_fetch_notify_guard,
                                          memory_order_acquire);
    for (;;) {
        if ((guard & FETCH_NOTIFY_CLOSED) != 0) {
            return false;
        }
        if ((guard & FETCH_NOTIFY_USERS_MASK) == FETCH_NOTIFY_USERS_MASK) {
            return false;
        }
        if (atomic_compare_exchange_weak_explicit(
                    &s_fetch_notify_guard, &guard, guard + 1u,
                    memory_order_acq_rel, memory_order_acquire)) {
            return true;
        }
    }
}

void notify_fetch_task_if_running(void)
{
    if (!fetch_notifier_enter()) {
        return;
    }
    if (atomic_load_explicit(&s_lifecycle, memory_order_acquire) ==
            WAKE_LIFECYCLE_RUNNING) {
        TaskHandle_t task = atomic_load_explicit(&s_wake.fetch_task,
                                                 memory_order_acquire);
        if (task != NULL) xTaskNotifyGive(task);
    }
    atomic_fetch_sub_explicit(&s_fetch_notify_guard, 1u,
                              memory_order_acq_rel);
}

static bool reap_fetch_task_if_suspended(void)
{
    TaskHandle_t task = atomic_load_explicit(&s_wake.fetch_task,
                                             memory_order_acquire);
    if (task == NULL) return true;
    if (!atomic_load_explicit(&s_wake.fetch_task_exited,
                              memory_order_acquire) ||
            (atomic_load_explicit(&s_fetch_notify_guard,
                                  memory_order_acquire) &
             FETCH_NOTIFY_USERS_MASK) != 0 ||
            eTaskGetState(task) != eSuspended) {
        return false;
    }

    TaskHandle_t expected = task;
    if (!atomic_compare_exchange_strong_explicit(
                &s_wake.fetch_task, &expected, NULL,
                memory_order_acq_rel, memory_order_acquire)) {
        return expected == NULL;
    }
    vTaskDeleteWithCaps(task);
    atomic_store_explicit(&s_fetch_task_identity, NULL, memory_order_release);
    atomic_store_explicit(&s_wake.fetch_handle_published, false,
                          memory_order_release);
    atomic_store_explicit(&s_wake.fetch_task_exited, false,
                          memory_order_release);
    return true;
}

static void release_resources(void)
{
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    mosaico_wake_reference_queue_invalidate(&s_wake.reference_queue);
#endif
    if (s_wake.interface != NULL && s_wake.afe != NULL) {
        s_wake.interface->destroy(s_wake.afe);
    }
    s_wake.afe = NULL;
    s_wake.interface = NULL;
    heap_caps_free(s_wake.feed_frame);
    s_wake.feed_frame = NULL;
    s_wake.feed_samples_per_channel = 0;
    s_wake.feed_used_per_channel = 0;
    s_wake.fetch_samples = 0;
    if (s_wake.afe_config != NULL) {
        afe_config_free(s_wake.afe_config);
        s_wake.afe_config = NULL;
    }
    if (s_wake.models != NULL) {
        esp_srmodel_deinit(s_wake.models);
        s_wake.models = NULL;
    }
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    if (s_wake.reference_commit_semaphore != NULL) {
        vSemaphoreDelete(s_wake.reference_commit_semaphore);
        s_wake.reference_commit_semaphore = NULL;
    }
#endif
}

static esp_err_t fail_init(esp_err_t err)
{
    release_resources();
    memset(&s_wake, 0, sizeof(s_wake));
    atomic_store_explicit(&s_lifecycle, WAKE_LIFECYCLE_STOPPED,
                          memory_order_release);
    return err;
}

static void publish_event(mosaico_wake_event_t event)
{
    if (!resource_user_enter()) return;
    if (s_wake.callbacks.event != NULL) {
        s_wake.callbacks.event(event, s_wake.callbacks.context);
    }
    resource_user_exit();
}

void publish_followup_event(mosaico_wake_followup_event_t event,
                            uint32_t generation)
{
    if (!resource_user_enter()) return;
    if (s_wake.callbacks.followup != NULL) {
        s_wake.callbacks.followup(event, generation,
                                  s_wake.callbacks.context);
    }
    resource_user_exit();
}

static void reset_turn_state(void)
{
    atomic_store_explicit(&s_wake.turn_active, false, memory_order_release);
    s_wake.speech_seen = false;
    s_wake.post_wake_silence_seen = false;
    s_wake.turn_samples = 0;
}

uint32_t mean_absolute_level(const int16_t *samples,
                             size_t sample_count,
                             size_t stride)
{
    if (samples == NULL || sample_count == 0 || stride == 0) return 0;
    uint64_t sum = 0;
    for (size_t index = 0; index < sample_count; index++) {
        int32_t sample = samples[index * stride];
        sum += (uint32_t)(sample < 0 ? -sample : sample);
    }
    return (uint32_t)(sum / sample_count);
}

void apply_cancel_request(void)
{
    const uint32_t cancel_state = atomic_load_explicit(
            &s_wake.followup_requested_generation, memory_order_acquire);
    if ((cancel_state & FOLLOWUP_REQUEST_CANCEL_MASK) == 0) {
        return;
    }
    atomic_store_explicit(&s_wake.manual_turn_deadline_us, 0,
                          memory_order_release);
    const uint32_t canceled_followup =
            cancel_state & FOLLOWUP_REQUEST_GENERATION_MASK;
    if (atomic_load_explicit(&s_wake.turn_active, memory_order_acquire)) {
        atomic_fetch_add_explicit(&s_wake.canceled_turns, 1,
                                  memory_order_relaxed);
    }
    reset_turn_state();
    reset_followup_state();
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    reset_barge_probe();
#endif
    s_wake.rearm_blocked = false;
    if (s_wake.interface != NULL && s_wake.afe != NULL) {
        (void)s_wake.interface->reset_vad(s_wake.afe);
    }
    uint32_t expected = cancel_state;
    const bool cleared = atomic_compare_exchange_strong_explicit(
            &s_wake.followup_requested_generation, &expected, 0,
            memory_order_release, memory_order_acquire);
    if (cleared && canceled_followup != 0) {
        /* A capture discontinuity or global automatic-turn cancellation has
         * no cloud status to close a passive wait. Report it asynchronously
         * from the fetch owner; the board's generation check makes this a
         * no-op if an explicit cancellation already replaced the session. */
        publish_followup_event(MOSAICO_WAKE_FOLLOWUP_TIMEOUT,
                               canceled_followup);
    }
}

static void set_aec_processing(bool enable)
{
    if (s_wake.interface == NULL || s_wake.afe == NULL) {
        return;
    }
    if (enable == s_wake.aec_applied) return;
    int result = enable ? s_wake.interface->enable_aec(s_wake.afe)
                        : s_wake.interface->disable_aec(s_wake.afe);
    if (result < 0) {
        ESP_LOGW(TAG, "AEC %s failed", enable ? "enable" : "disable");
    } else {
        s_wake.aec_applied = enable;
    }
}

static void set_vad_processing(bool enable)
{
    if (s_wake.interface == NULL || s_wake.afe == NULL) {
        return;
    }
    if (enable == s_wake.vad_applied) return;
    int result = enable ? s_wake.interface->enable_vad(s_wake.afe)
                        : s_wake.interface->disable_vad(s_wake.afe);
    if (result < 0) {
        ESP_LOGW(TAG, "VAD %s failed", enable ? "enable" : "disable");
    } else {
        s_wake.vad_applied = enable;
        if (enable) {
            (void)s_wake.interface->reset_vad(s_wake.afe);
        }
    }
}

static void set_endpoint_processing(bool enable)
{
    set_aec_processing(enable);
    set_vad_processing(enable);
}

void set_wakenet_enabled(bool enable)
{
    if (s_wake.interface == NULL || s_wake.afe == NULL) {
        return;
    }
    if (enable) {
        /* Keep VAD running while WakeNet is armed: the WebRTC noise floor
         * adapts continuously, so the first turn after a long idle endpoints
         * as fast as any other (a cold-started VAD held "speech" for ~5 s of
         * silence on hardware). Its state is simply ignored until a turn is
         * active. Only an explicitly enabled and authorized experimental
         * speech-barge build runs VAD with the full-duplex AEC and calibrated
         * energy gate during a XiaoZhi reply; the release profile and product
         * audio keep plain playback-time VAD disabled. */
        const bool playback = atomic_load_explicit(
                &s_wake.playback_reference_active, memory_order_acquire);
        bool speech_barge = false;
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        speech_barge = atomic_load_explicit(&s_wake.speech_barge_allowed,
                                            memory_order_acquire);
#endif
        set_vad_processing(!playback || speech_barge);
        set_aec_processing(playback);
    }
    if (enable != s_wake.wakenet_applied) {
        int result = enable ? s_wake.interface->enable_wakenet(s_wake.afe)
                            : s_wake.interface->disable_wakenet(s_wake.afe);
        if (result < 0) {
            /* A silently disabled WakeNet is field-indistinguishable from a
             * closed policy gate; this is an error, not a warning. */
            ESP_LOGE(TAG, "WakeNet %s failed", enable ? "enable" : "disable");
        } else {
            s_wake.wakenet_applied = enable;
            atomic_store_explicit(&s_wake.wakenet_enabled, enable,
                                  memory_order_release);
        }
    }
    if (!enable) {
        set_endpoint_processing(true);
    }
}

static void update_wakenet_state(void)
{
    bool ready = atomic_load_explicit(&s_wake.voice_ready, memory_order_acquire);
    bool active = atomic_load_explicit(&s_wake.turn_active, memory_order_acquire);
    bool followup = atomic_load_explicit(
            &s_wake.followup_requested_generation, memory_order_acquire) != 0 ||
            s_wake.followup_active_generation != 0;
    /* Consume the mailbox only when no turn is active: an unconditional
     * exchange discarded the acknowledgement when a SPEAKING status beat
     * local endpointing, leaving recovery to the !ready fallback below —
     * whose failure shape is "wake dead after turn 1, hold still works". */
    if (!active &&
        atomic_exchange_explicit(&s_wake.rearm_allow_request, false,
                                 memory_order_acq_rel)) {
        /* The server acknowledged the previous turn; a new wake turn (the
         * barge-in into its reply) is safe from here. */
        s_wake.rearm_blocked = false;
    }
    if (!ready && s_wake.rearm_blocked) {
        /* A complete XiaoZhi status cycle must pass before a new wake turn. */
        s_wake.rearm_blocked = false;
    }
    set_wakenet_enabled(mosaico_wake_wakenet_armed(
            ready, active, followup, s_wake.rearm_blocked));
    if (followup && atomic_load_explicit(
            &s_wake.playback_reference_active, memory_order_acquire)) {
        /* Never classify response echo as a spoken follow-up. Keep only AEC
         * alive until playback is fully drained. */
        set_vad_processing(false);
        set_aec_processing(true);
    }
}

bool speech_barge_phase_current(void)
{
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    return atomic_load_explicit(&s_wake.speech_barge_allowed,
                                memory_order_acquire) &&
            atomic_load_explicit(&s_wake.playback_reference_active,
                                 memory_order_acquire);
#else
    return false;
#endif
}

/* A lock-key request passes the manual-turn gate; WakeNet detections and
 * speech barge pass the wake-word gate. */
static bool turn_gate_open(mosaico_wake_event_t event)
{
    return mosaico_wake_turn_gate_open(
            event == MOSAICO_WAKE_EVENT_MANUAL_TURN,
            atomic_load_explicit(&s_wake.voice_ready, memory_order_acquire),
            atomic_load_explicit(&s_wake.manual_turn_ready,
                                 memory_order_acquire));
}

bool begin_wake_turn(mosaico_wake_event_t event, const char *cause)
{
    const bool speech_barge = event == MOSAICO_WAKE_EVENT_BARGE_SPEECH;
    if (!turn_gate_open(event) ||
            atomic_load_explicit(&s_wake.followup_requested_generation,
                                 memory_order_acquire) != 0 ||
            (speech_barge && !speech_barge_phase_current())) {
        return false;
    }
    bool inactive = false;
    if (!atomic_compare_exchange_strong_explicit(
                &s_wake.turn_active, &inactive, true,
                memory_order_acq_rel, memory_order_acquire)) {
        return false;
    }
    /* Close the detection-vs-follow-up-arm race. If the board published a
     * passive wait after the first check, yield this frame to that generation. */
    if (!turn_gate_open(event) ||
            atomic_load_explicit(&s_wake.followup_requested_generation,
                                 memory_order_acquire) != 0 ||
            (speech_barge && !speech_barge_phase_current())) {
        atomic_store_explicit(&s_wake.turn_active, false,
                              memory_order_release);
        return false;
    }
    s_wake.turn_samples = 0;
    const bool qualified_speech = speech_barge;
    /* A speech-barge detector has already observed sustained near-end speech.
     * Seed endpointing so a short command that ends inside the derived barge
     * pre-roll is submitted instead of timing out locally as NO_SPEECH. */
    s_wake.speech_seen = qualified_speech;
    s_wake.post_wake_silence_seen = qualified_speech;
    s_wake.rearm_blocked = true;
    atomic_fetch_add_explicit(&s_wake.detections, 1, memory_order_relaxed);
    set_wakenet_enabled(false);
    ESP_LOGI(TAG, "%s: opening voice turn", cause);
    publish_event(event);
    return true;
}

static void invalidate_playback_reference_publication(bool clear_microphone)
{
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    begin_capture_phase_transition();
#endif
    atomic_store_explicit(&s_wake.playback_reference_active, false,
                          memory_order_release);
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    atomic_fetch_add_explicit(&s_wake.playback_reference_epoch, 1,
                              memory_order_acq_rel);
    end_capture_phase_transition();
#endif
    if (clear_microphone) {
        atomic_store_explicit(&s_wake.microphone_level, 0,
                              memory_order_release);
    }
}

/* TTL 过期判定单独成函数：fetch 循环头每轮都跑一次，这样即使采集停滞、
 * fetch_with_delay() 一直超时无帧，长按请求也能按时过期并留下日志。 */
static bool expire_manual_turn_if_due(void)
{
    int64_t deadline = atomic_load_explicit(&s_wake.manual_turn_deadline_us,
                                            memory_order_acquire);
    if (deadline == 0 || esp_timer_get_time() <= deadline) {
        return false;
    }
    atomic_store_explicit(&s_wake.manual_turn_deadline_us, 0,
                          memory_order_release);
    ESP_LOGW(TAG, "manual turn request expired unserved");
    return true;
}

/* Consume a pending lock-key turn request on the fetch task. Keep it pending
 * (within its TTL) while begin_wake_turn() loses to a closed manual-turn gate
 * (a settling cancel) or an armed follow-up, so a hold that just interrupted a
 * conversation still opens its own turn once the previous owner finishes
 * releasing. */
static bool apply_manual_turn_request(void)
{
    /* 循环头之后、本帧到达之前也可能过期，这里保留同一份判定。 */
    if (expire_manual_turn_if_due()) {
        return false;
    }
    if (atomic_load_explicit(&s_wake.manual_turn_deadline_us,
                             memory_order_acquire) == 0) {
        return false;
    }
    if (!begin_wake_turn(MOSAICO_WAKE_EVENT_MANUAL_TURN,
                         "manual turn (lock key)")) {
        return false;
    }
    atomic_store_explicit(&s_wake.manual_turn_deadline_us, 0,
                          memory_order_release);
    return true;
}

static void finish_turn(mosaico_wake_event_t event)
{
    ESP_LOGI(TAG, "turn closed: %s after %u ms of audio",
             event == MOSAICO_WAKE_EVENT_SPEECH_END ? "speech end"
             : event == MOSAICO_WAKE_EVENT_NO_SPEECH ? "no speech"
                                                   : "max duration",
             (unsigned)(s_wake.turn_samples / (AFE_SAMPLE_RATE_HZ / 1000u)));
    reset_turn_state();
    s_wake.rearm_blocked = true;
    atomic_fetch_add_explicit(&s_wake.completed_turns, 1, memory_order_relaxed);
    publish_event(event);
}

static void process_endpoint(const afe_fetch_result_t *result, size_t sample_count)
{
    if (!atomic_load_explicit(&s_wake.turn_active, memory_order_acquire)) {
        return;
    }
    s_wake.turn_samples += sample_count;
    const size_t guard_samples = (AFE_SAMPLE_RATE_HZ *
            CONFIG_MOSAICO_WAKE_ENDPOINT_GUARD_MS) / 1000u;
    const size_t continuous_speech_samples = guard_samples + AFE_SAMPLE_RATE_HZ / 2u;
    const size_t no_speech_samples = (AFE_SAMPLE_RATE_HZ *
            CONFIG_MOSAICO_WAKE_ENDPOINT_NO_SPEECH_MS) / 1000u;
    const size_t max_samples = (AFE_SAMPLE_RATE_HZ *
            CONFIG_MOSAICO_WAKE_ENDPOINT_MAX_TURN_MS) / 1000u;

    if (s_wake.turn_samples >= guard_samples) {
        if (result->vad_state == VAD_SILENCE) {
            if (s_wake.speech_seen) {
                finish_turn(MOSAICO_WAKE_EVENT_SPEECH_END);
                return;
            }
            s_wake.post_wake_silence_seen = true;
        } else if (atomic_load_explicit(&s_wake.playback_reference_active,
                                        memory_order_acquire)) {
            /* 打断后的回合在扬声器仍在排空时开始。残余回声呈语音形态，
             * VAD 的"语音"判定此刻不可信（与跟随门同一条规则）——不计入
             * speech_seen。真实抢话会越过参考静默继续，届时正常计入；
             * 而"喊停后不再说话"则落入 NO_SPEECH 本地取消，不再上传一段
             * 静音让服务器沉默、用户干等。 */
        } else if (s_wake.post_wake_silence_seen ||
                   s_wake.turn_samples >= continuous_speech_samples) {
            s_wake.speech_seen = true;
        }
    }
    if (!s_wake.speech_seen && s_wake.turn_samples >= no_speech_samples) {
        finish_turn(MOSAICO_WAKE_EVENT_NO_SPEECH);
    } else if (s_wake.turn_samples >= max_samples) {
        finish_turn(MOSAICO_WAKE_EVENT_MAX_DURATION);
    }
}

static bool process_fetch_result(afe_fetch_result_t *result
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
                                 , uint32_t fetch_reference_reset_serial
#endif
                                 )
{
    if (result == NULL || result->ret_value == ESP_FAIL || result->data == NULL ||
            result->data_size <= 0 ||
            result->data_size % (int)sizeof(*result->data) != 0) {
        atomic_fetch_add_explicit(&s_wake.fetch_failures, 1,
                                  memory_order_relaxed);
        return false;
    }

    size_t sample_count = (size_t)result->data_size / sizeof(*result->data);
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    mosaico_wake_reference_metadata_t reference_metadata = {0};
    mosaico_wake_reference_queue_status_t reference_status =
            MOSAICO_WAKE_REFERENCE_QUEUE_INVALID_ARGUMENT;
    reference_status = mosaico_wake_reference_queue_consume(
            &s_wake.reference_queue,
            fetch_reference_reset_serial,
            atomic_load_explicit(&s_wake.reset_generation,
                                 memory_order_acquire),
            sample_count,
            &reference_metadata);
    if (reference_status == MOSAICO_WAKE_REFERENCE_QUEUE_STALE_FETCH) {
        /* The blocked fetch may have removed either pre-reset data or the
         * first post-reset DSP frame. Do not guess its epoch or publish its
         * PCM. Schedule one more producer-owned AFE reset so the next fetch
         * and sidecar boundary start from the same unambiguous sample. */
        ESP_LOGD(TAG, "discarding stale AFE fetch and requesting resync");
        mosaico_wake_capture_discontinuity();
        return true;
    }
#endif
    if (resource_user_enter()) {
        if (s_wake.callbacks.pcm_ready != NULL) {
            s_wake.callbacks.pcm_ready(result->data, sample_count,
                                       s_wake.callbacks.context);
        }
        resource_user_exit();
    }

    /* A cancel can arrive while fetch_with_delay() owns the task. Consume its
     * sentinel before interpreting this frame as endpoint or follow-up data. */
    if ((atomic_load_explicit(&s_wake.followup_requested_generation,
                              memory_order_acquire) &
            FOLLOWUP_REQUEST_CANCEL_MASK) != 0) {
        apply_cancel_request();
        return true;
    }

    /* The gate itself requires the explicit SPEAKING authorization and live
     * playback reference. Running it before the other owners also guarantees
     * that a phase transition resets reply-local calibration promptly. */
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    if (process_speech_barge(result, sample_count, reference_status,
                             &reference_metadata)) {
        return true;
    }
#endif

    /* Follow-up VAD runs only after response playback is fully drained. It
     * owns this frame while armed so WakeNet cannot open a competing turn. */
    if (process_followup(result, sample_count)) {
        return true;
    }

    if (apply_manual_turn_request()) {
        return true;
    }

    if (result->wakeup_state == WAKENET_DETECTED &&
            atomic_load_explicit(&s_wake.voice_ready, memory_order_acquire) &&
            !atomic_load_explicit(&s_wake.turn_active, memory_order_acquire)) {
        ESP_LOGI(TAG, "wake word detected: %s channel=%d",
                 CONFIG_MOSAICO_WAKE_WORD_LABEL, result->trigger_channel_id);
        (void)begin_wake_turn(MOSAICO_WAKE_EVENT_DETECTED, "wake word");
        return true;
    }

    process_endpoint(result, sample_count);
    return true;
}

static void fetch_task(void *arg)
{
    (void)arg;
    /* xTaskCreatePinnedToCoreWithCaps() may schedule this task before it
     * returns to the creator. Do not let the task clear fetch_task until the
     * creator has published the handle, or a fast failure can resurrect a
     * stale handle and make deinit wait forever. */
    while (!atomic_load_explicit(&s_wake.fetch_handle_published,
                                 memory_order_acquire)) {
        vTaskDelay(1);
    }
    /* The handle is published before init commits so deinit can always reap
     * this task. Do not enter AFE code or publish callbacks until every public
     * admission gate is open and RUNNING has been published as init's final
     * release operation. */
    while (atomic_load_explicit(&s_lifecycle, memory_order_acquire) ==
            WAKE_LIFECYCLE_INITIALIZING) {
        vTaskDelay(1);
    }
    unsigned consecutive_failures = 0;
    bool processing_applied = true;
    while (atomic_load_explicit(&s_wake.fetch_running, memory_order_acquire)) {
        if (atomic_load_explicit(&s_lifecycle, memory_order_acquire) !=
                WAKE_LIFECYCLE_RUNNING) {
            /* Deinit closes callback/public admission first, then wakes this
             * task. Keep consuming AFE output while admitted feed() callers
             * drain; otherwise a producer blocked on a full ring could
             * deadlock teardown, especially when processing was parked. */
            (void)s_wake.interface->fetch_with_delay(
                    s_wake.afe, pdMS_TO_TICKS(AFE_FETCH_WAIT_MS));
            continue;
        }
        apply_cancel_request();
        (void)expire_manual_turn_if_due();
        apply_followup_request();
        if (!atomic_load_explicit(&s_wake.processing_enabled,
                                  memory_order_acquire)) {
            if (processing_applied) {
                set_wakenet_enabled(false);
                consecutive_failures = 0;
                processing_applied = false;
            }
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        processing_applied = true;
        (void)expire_followup_if_due();
        update_wakenet_state();
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        const uint32_t reference_reset_serial =
                mosaico_wake_reference_queue_reset_serial(
                        &s_wake.reference_queue);
#endif
        afe_fetch_result_t *result = s_wake.interface->fetch_with_delay(
                s_wake.afe, pdMS_TO_TICKS(AFE_FETCH_WAIT_MS));
        if (!atomic_load_explicit(&s_wake.fetch_running, memory_order_acquire)) {
            break;
        }
        if (atomic_load_explicit(&s_lifecycle, memory_order_acquire) !=
                WAKE_LIFECYCLE_RUNNING) {
            /* The stop began while fetch owned the AFE. Discard this frame;
             * callbacks are closed and the next iteration is drain-only. */
            continue;
        }
        if (!atomic_load_explicit(&s_wake.processing_enabled,
                                  memory_order_acquire)) {
            /* The policy changed while fetch was blocked. Ignore the empty or
             * stale result and park instead of treating suspension as a DSP
             * pipeline failure. */
            continue;
        }
        if (result == NULL) {
            /* No input is expected between AFE creation and capture-task
             * startup, and reset_buffer() may also wake fetch without data.
             * A timeout is not evidence that the DSP pipeline is corrupt. */
            continue;
        }
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        if (!process_fetch_result(result, reference_reset_serial)) {
#else
        if (!process_fetch_result(result)) {
#endif
            consecutive_failures++;
            if (consecutive_failures >= AFE_FETCH_FAILURE_LIMIT) {
                ESP_LOGE(TAG, "AFE fetch pipeline failed %u consecutive times",
                         consecutive_failures);
                publish_event(MOSAICO_WAKE_EVENT_PIPELINE_ERROR);
                break;
            }
            ESP_LOGW(TAG, "AFE fetch produced no frame (%u/%u)",
                     consecutive_failures, AFE_FETCH_FAILURE_LIMIT);
            continue;
        }
        consecutive_failures = 0;
        uint32_t free_bytes = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
        uint32_t observed = atomic_load_explicit(&s_wake.fetch_stack_min_free_bytes,
                                                 memory_order_relaxed);
        while ((observed == 0 || free_bytes < observed) &&
                !atomic_compare_exchange_weak_explicit(
                        &s_wake.fetch_stack_min_free_bytes, &observed, free_bytes,
                        memory_order_relaxed, memory_order_relaxed)) {
        }
    }
    set_wakenet_enabled(false);
    reset_turn_state();
    atomic_store_explicit(&s_wake.followup_requested_generation, 0,
                          memory_order_release);
    reset_followup_state();
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    mosaico_wake_reference_queue_invalidate(&s_wake.reference_queue);
#endif
    invalidate_playback_reference_publication(true);
    atomic_store_explicit(&s_wake.fetch_running, false, memory_order_release);
    atomic_store_explicit(&s_wake.fetch_task_exited, true,
                          memory_order_release);
    /* mosaico_wake_deinit() owns the published handle and deletes this WithCaps
     * task only after all notifiers drain and the task is suspended. */
    vTaskSuspend(NULL);
    abort();
}

static bool wake_model_read(const void *context, size_t offset, void *out, size_t bytes)
{
    return esp_partition_read(context, offset, out, bytes) == ESP_OK;
}

static bool wake_model_digest(const void *context, size_t bytes, uint8_t sha256[32])
{
    /* Use a bounded view so erased padding in the partition is outside the seal. */
    esp_partition_t image = *(const esp_partition_t *)context;
    image.size = bytes;
    return esp_partition_get_sha256(&image, sha256) == ESP_OK;
}

esp_err_t mosaico_wake_init(const mosaico_wake_config_t *config)
{
    if (config == NULL || config->pcm_ready == NULL || config->event == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    wake_lifecycle_t expected = WAKE_LIFECYCLE_STOPPED;
    if (!atomic_compare_exchange_strong_explicit(
            &s_lifecycle, &expected, WAKE_LIFECYCLE_INITIALIZING,
            memory_order_acq_rel, memory_order_acquire)) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_fetch_add_explicit(&s_resource_instance_epoch, 1u,
                              memory_order_acq_rel);
    atomic_store_explicit(&s_resource_user_guard, RESOURCE_USER_CLOSED,
                          memory_order_release);
    atomic_store_explicit(&s_fetch_notify_guard, FETCH_NOTIFY_CLOSED,
                          memory_order_release);
    memset(&s_wake, 0, sizeof(s_wake));
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    atomic_store_explicit(&s_wake.capture_phase_serial, 1u,
                          memory_order_relaxed);
#endif
    s_wake.callbacks = *config;

    size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                                     MALLOC_CAP_8BIT);
    size_t psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM |
                                                  MALLOC_CAP_8BIT);
    const esp_partition_t *model_partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "model");
    if (!model_partition) {
        ESP_LOGE(TAG, "ESP-SR model partition is unavailable");
        return fail_init(ESP_ERR_NOT_FOUND);
    }
    if (!mosaico_wake_model_image_verified(wake_model_read, wake_model_digest,
            model_partition, model_partition->size,
            mosaico_wake_model_seal + MOSAICO_WAKE_MODEL_SEAL_OFFSET)) {
        ESP_LOGE(TAG, "WakeNet model is invalid or does not match this application.");
        return fail_init(ESP_ERR_INVALID_RESPONSE);
    }
    s_wake.models = esp_srmodel_init("model");
    if (s_wake.models == NULL) {
        ESP_LOGE(TAG, "ESP-SR model partition is unavailable");
        return fail_init(ESP_ERR_NOT_FOUND);
    }
    char *model_name = esp_srmodel_filter(s_wake.models, ESP_WN_PREFIX,
                                          CONFIG_MOSAICO_WAKE_WORD_KEYWORD);
    if (model_name == NULL) {
        ESP_LOGE(TAG, "WakeNet model containing '%s' is unavailable",
                 CONFIG_MOSAICO_WAKE_WORD_KEYWORD);
        return fail_init(ESP_ERR_NOT_FOUND);
    }

#ifdef CONFIG_MOSAICO_AFE_HIGH_PERF
    const afe_mode_t afe_mode = AFE_MODE_HIGH_PERF;
#else
    const afe_mode_t afe_mode = AFE_MODE_LOW_COST;
#endif
    s_wake.afe_config = afe_config_init(
            AFE_INPUT_FORMAT, s_wake.models, AFE_TYPE_FD, afe_mode);
    if (s_wake.afe_config == NULL) {
        return fail_init(ESP_ERR_NO_MEM);
    }
    s_wake.afe_config->aec_init = true;
    /* Keep full-duplex AEC on the live codec-loopback reference while the
     * device is speaking. The bounded-cost implementation avoids the startup
     * watchdog exposure seen in high-performance first-feed paths on S31. */
    s_wake.afe_config->aec_mode = AEC_MODE_FD_LOW_COST;
    /* AGGR is the release profile: lowering NLP to NORMAL did not produce a
     * safely separable double-talk signal in enclosure testing and weakened
     * residual-echo suppression. Arbitrary-speech playback admission remains
     * an opt-in experiment; normal realtime follow-up stays zero-filled until
     * this local quiet-then-speech gate qualifies the next utterance. */
    s_wake.afe_config->aec_nlp_level = AEC_NLP_LEVEL_AGGR;
    s_wake.afe_config->se_init = false;
    s_wake.afe_config->ns_init = false;
    s_wake.afe_config->vad_init = true;
    /* Unlike upstream realtime mode, this VAD owns the initial local endpoint
     * and, only in an opt-in experimental build, speech-barge admission. Keep
     * the hardware-tested middle sensitivity and longer endpoint hangover
     * instead of copying upstream's server-gated VAD_MODE_0/100 ms policy. */
    s_wake.afe_config->vad_mode = VAD_MODE_1;
    s_wake.afe_config->vad_min_speech_ms =
            CONFIG_MOSAICO_WAKE_ENDPOINT_MIN_SPEECH_MS;
    s_wake.afe_config->vad_min_noise_ms =
            CONFIG_MOSAICO_WAKE_ENDPOINT_SILENCE_MS;
    s_wake.afe_config->vad_delay_ms = 128;
    s_wake.afe_config->wakenet_init = true;
    s_wake.afe_config->wakenet_model_name = model_name;
    s_wake.afe_config->agc_init = false;
    s_wake.afe_config->afe_perferred_core = 0;
    s_wake.afe_config->afe_perferred_priority = 5;
    /* [S31] The S31 esp-sr build has no internal AFE task: feed() runs the
     * enabled AEC front half inline and fetch() pulls the ring and runs
     * VAD/WakeNet inline. Fifty chunks give this pull model enough working
     * depth to avoid a feed-full/fetch-empty deadlock. */
    s_wake.afe_config->afe_ringbuf_size = AFE_RINGBUF_FRAMES;
    s_wake.afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    s_wake.afe_config = afe_config_check(s_wake.afe_config);
    if (s_wake.afe_config == NULL || s_wake.afe_config->pcm_config.total_ch_num !=
            AFE_INPUT_CHANNELS || s_wake.afe_config->pcm_config.mic_num != 1 ||
            s_wake.afe_config->pcm_config.ref_num != 1) {
        ESP_LOGE(TAG, "invalid %s AFE channel configuration", AFE_INPUT_FORMAT);
        return fail_init(ESP_ERR_INVALID_STATE);
    }
    /* afe_config_check() may modify parameters (its header says so). A
     * config that lost WakeNet here would produce a fetch loop that simply
     * never detects — armed but deaf, with nothing logged. */
    if (!s_wake.afe_config->wakenet_init ||
        s_wake.afe_config->wakenet_model_name == NULL) {
        ESP_LOGE(TAG, "WakeNet dropped by afe_config_check");
        return fail_init(ESP_ERR_INVALID_STATE);
    }
    if (!s_wake.afe_config->aec_init || !s_wake.afe_config->vad_init ||
            s_wake.afe_config->afe_type != AFE_TYPE_FD ||
            s_wake.afe_config->aec_mode != AEC_MODE_FD_LOW_COST ||
            s_wake.afe_config->aec_nlp_level != AEC_NLP_LEVEL_AGGR ||
            s_wake.afe_config->se_init || s_wake.afe_config->ns_init ||
            s_wake.afe_config->agc_init) {
        ESP_LOGE(TAG, "full-duplex AEC configuration was rejected");
        return fail_init(ESP_ERR_INVALID_STATE);
    }
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    if (s_wake.afe_config->afe_ringbuf_size <= 0 ||
            (size_t)s_wake.afe_config->afe_ringbuf_size + 2u >
                    MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY) {
        ESP_LOGE(TAG,
                 "AFE ring size %d exceeds reference sidecar capacity %u",
                 s_wake.afe_config->afe_ringbuf_size,
                 (unsigned)MOSAICO_WAKE_REFERENCE_QUEUE_CAPACITY);
        return fail_init(ESP_ERR_INVALID_STATE);
    }
#endif

#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    const mosaico_wake_barge_gate_config_t barge_gate_config = {
        .required_warmup_samples = (AFE_SAMPLE_RATE_HZ *
                CONFIG_MOSAICO_WAKE_BARGE_WARMUP_MS) / 1000u,
        .required_speech_samples = (AFE_SAMPLE_RATE_HZ *
                CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS) / 1000u,
        .absolute_level = CONFIG_MOSAICO_WAKE_BARGE_ABS_LEVEL,
        .echo_margin = CONFIG_MOSAICO_WAKE_BARGE_ECHO_MARGIN,
        .minimum_calibration_reference_level =
                MOSAICO_WAKE_BARGE_DEFAULT_MIN_CALIBRATION_REFERENCE_LEVEL,
        .minimum_reference_level =
                MOSAICO_WAKE_BARGE_DEFAULT_MIN_REFERENCE_LEVEL,
        .maximum_residual_ratio_q8 =
                MOSAICO_WAKE_BARGE_DEFAULT_MAX_RESIDUAL_RATIO_Q8,
        .maximum_speech_gap_samples = (AFE_SAMPLE_RATE_HZ *
                CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS) / 1000u,
        .maximum_candidate_samples = (AFE_SAMPLE_RATE_HZ *
                (CONFIG_MOSAICO_WAKE_BARGE_MIN_SPEECH_MS +
                 2u * CONFIG_MOSAICO_WAKE_BARGE_MAX_GAP_MS)) / 1000u,
    };
    if (!mosaico_wake_barge_gate_init(&s_wake.barge_gate,
                                      &barge_gate_config)) {
        ESP_LOGE(TAG, "invalid speech barge-in gate configuration");
        return fail_init(ESP_ERR_INVALID_ARG);
    }
#endif

    s_wake.interface = esp_afe_handle_from_config(s_wake.afe_config);
    if (s_wake.interface == NULL) {
        return fail_init(ESP_ERR_NOT_SUPPORTED);
    }
    s_wake.afe = s_wake.interface->create_from_config(s_wake.afe_config);
    if (s_wake.afe == NULL) {
        return fail_init(ESP_ERR_NO_MEM);
    }

    int feed_samples = s_wake.interface->get_feed_chunksize(s_wake.afe);
    int fetch_samples = s_wake.interface->get_fetch_chunksize(s_wake.afe);
    int input_channels = s_wake.interface->get_feed_channel_num(s_wake.afe);
    int output_channels = s_wake.interface->get_fetch_channel_num(s_wake.afe);
    int sample_rate = s_wake.interface->get_samp_rate(s_wake.afe);
    if (feed_samples <= 0 || fetch_samples <= 0 ||
            feed_samples > INT_MAX / (int)sizeof(int16_t) ||
            input_channels != AFE_INPUT_CHANNELS || output_channels != 1 ||
            sample_rate != AFE_SAMPLE_RATE_HZ) {
        ESP_LOGE(TAG, "unsupported AFE format rate=%d input=%d output=%d feed=%d fetch=%d",
                 sample_rate, input_channels, output_channels,
                 feed_samples, fetch_samples);
        return fail_init(ESP_ERR_NOT_SUPPORTED);
    }
    s_wake.feed_samples_per_channel = (size_t)feed_samples;
    s_wake.fetch_samples = (size_t)fetch_samples;
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    const size_t maximum_reference_frame_samples =
            s_wake.feed_samples_per_channel > s_wake.fetch_samples
            ? s_wake.feed_samples_per_channel : s_wake.fetch_samples;
    if (!mosaico_wake_reference_queue_init(
                    &s_wake.reference_queue,
                    maximum_reference_frame_samples,
                    atomic_load_explicit(&s_wake.reset_generation,
                                         memory_order_acquire))) {
        ESP_LOGE(TAG, "invalid reference sidecar configuration");
        return fail_init(ESP_ERR_INVALID_STATE);
    }
    s_wake.reference_commit_semaphore = xSemaphoreCreateBinaryStatic(
            &s_wake.reference_commit_semaphore_storage);
    if (s_wake.reference_commit_semaphore == NULL) {
        ESP_LOGE(TAG, "reference sidecar synchronization unavailable");
        return fail_init(ESP_ERR_NO_MEM);
    }
    mosaico_wake_reference_queue_set_pending_sync(
                &s_wake.reference_queue,
                wait_for_reference_commit,
                signal_reference_commit,
                s_wake.reference_commit_semaphore);
#endif
    s_wake.feed_frame = heap_caps_malloc(
            s_wake.feed_samples_per_channel * AFE_INPUT_CHANNELS *
                    sizeof(*s_wake.feed_frame),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_wake.feed_frame == NULL) {
        return fail_init(ESP_ERR_NO_MEM);
    }

    s_wake.wakenet_applied = true;
    s_wake.aec_applied = true;
    s_wake.vad_applied = true;
    atomic_store_explicit(&s_wake.wakenet_enabled, true, memory_order_release);
    atomic_store_explicit(&s_wake.fetch_running, true, memory_order_release);
    atomic_store_explicit(&s_wake.processing_enabled, true,
                          memory_order_release);
    atomic_store_explicit(&s_wake.fetch_task_exited, false,
                          memory_order_release);
    TaskHandle_t task = NULL;
    if (xTaskCreatePinnedToCoreWithCaps(
                fetch_task, "mosaico_afe",
                CONFIG_MOSAICO_AFE_FETCH_TASK_STACK_SIZE, NULL,
                CONFIG_MOSAICO_AFE_FETCH_TASK_PRIORITY, &task,
                CONFIG_MOSAICO_AFE_FETCH_TASK_CORE,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        atomic_store_explicit(&s_wake.fetch_running, false, memory_order_release);
        return fail_init(ESP_ERR_NO_MEM);
    }
    atomic_store_explicit(&s_wake.fetch_task, task, memory_order_release);
    atomic_store_explicit(&s_fetch_task_identity, task, memory_order_release);

    size_t internal_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                                    MALLOC_CAP_8BIT);
    size_t psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM |
                                                 MALLOC_CAP_8BIT);
    ESP_LOGI(TAG,
             "MR AFE ready phrase='%s' model=%s format=%s feed=%u fetch=%u internal=%uB psram=%uB",
             CONFIG_MOSAICO_WAKE_WORD_LABEL, model_name, AFE_INPUT_FORMAT,
             (unsigned)s_wake.feed_samples_per_channel,
             (unsigned)s_wake.fetch_samples,
             (unsigned)(internal_before > internal_after ?
                        internal_before - internal_after : 0),
             (unsigned)(psram_before > psram_after ? psram_before - psram_after : 0));
    s_wake.interface->print_pipeline(s_wake.afe);
    atomic_store_explicit(&s_wake.fetch_handle_published, true,
                          memory_order_release);
    atomic_store_explicit(&s_resource_user_guard, 0, memory_order_release);
    atomic_store_explicit(&s_fetch_notify_guard, 0, memory_order_release);
    /* RUNNING is the commit record. Public callers and the fetch task acquire
     * it only after both admission gates and every s_wake resource are ready. */
    atomic_store_explicit(&s_lifecycle, WAKE_LIFECYCLE_RUNNING,
                          memory_order_release);
    return ESP_OK;
}

static esp_err_t finish_deinit_call(esp_err_t result)
{
    atomic_store_explicit(&s_deinit_active, false, memory_order_release);
    return result;
}

static bool deinit_wait_before(int64_t deadline_us)
{
    if (esp_timer_get_time() >= deadline_us) return false;
    vTaskDelay(pdMS_TO_TICKS(10));
    return true;
}

esp_err_t mosaico_wake_deinit(void)
{
    const TaskHandle_t fetch_task_identity = atomic_load_explicit(
            &s_fetch_task_identity, memory_order_acquire);
    if (fetch_task_identity != NULL &&
            fetch_task_identity == xTaskGetCurrentTaskHandle()) {
        ESP_LOGE(TAG, "AFE fetch task cannot deinitialize itself");
        return ESP_ERR_INVALID_STATE;
    }
    const int64_t ownership_deadline = esp_timer_get_time() +
            (int64_t)AFE_STOP_WAIT_MS * 1000;

    /* A second caller joins the in-progress stop instead of returning as if
     * teardown had completed. If the first owner retained resources after a
     * timeout, this caller can acquire ownership and retry the same STOPPING
     * instance. */
    for (;;) {
        if (atomic_load_explicit(&s_lifecycle, memory_order_acquire) ==
                WAKE_LIFECYCLE_STOPPED) {
            return ESP_OK;
        }
        bool deinit_expected = false;
        if (atomic_compare_exchange_weak_explicit(
                    &s_deinit_active, &deinit_expected, true,
                    memory_order_acq_rel, memory_order_acquire)) {
            break;
        }
        if (!deinit_wait_before(ownership_deadline)) {
            ESP_LOGE(TAG, "concurrent AFE deinit did not complete");
            return ESP_ERR_TIMEOUT;
        }
    }

    wake_lifecycle_t state = atomic_load_explicit(&s_lifecycle,
                                                  memory_order_acquire);
    /* Init owns s_wake until it either fails back to STOPPED or commits
     * RUNNING. Waiting here prevents cleanup from racing model/AFE creation;
     * the bounded error is explicit and leaves init ownership untouched. */
    const int64_t init_deadline = esp_timer_get_time() +
            (int64_t)AFE_STOP_WAIT_MS * 1000;
    while (state == WAKE_LIFECYCLE_INITIALIZING ||
            state == WAKE_LIFECYCLE_CLEANING) {
        if (!deinit_wait_before(init_deadline)) {
            ESP_LOGE(TAG, "AFE lifecycle transition did not complete");
            return finish_deinit_call(ESP_ERR_TIMEOUT);
        }
        state = atomic_load_explicit(&s_lifecycle, memory_order_acquire);
    }
    if (state == WAKE_LIFECYCLE_STOPPED) {
        return finish_deinit_call(ESP_OK);
    }
    for (;;) {
        if (state == WAKE_LIFECYCLE_STOPPING) break;
        if (state != WAKE_LIFECYCLE_RUNNING) {
            ESP_LOGE(TAG, "invalid AFE lifecycle state during deinit: %d",
                     (int)state);
            return finish_deinit_call(ESP_ERR_INVALID_STATE);
        }
        if (atomic_compare_exchange_weak_explicit(
                    &s_lifecycle, &state, WAKE_LIFECYCLE_STOPPING,
                    memory_order_acq_rel, memory_order_acquire)) {
            break;
        }
    }
    atomic_fetch_or_explicit(&s_resource_user_guard, RESOURCE_USER_CLOSED,
                             memory_order_acq_rel);
    atomic_fetch_or_explicit(&s_fetch_notify_guard, FETCH_NOTIFY_CLOSED,
                             memory_order_acq_rel);
    TaskHandle_t fetch_task_handle = atomic_load_explicit(
            &s_wake.fetch_task, memory_order_acquire);
    if (fetch_task_handle != NULL) {
        /* Direct notification is safe after notifier admission closes: this
         * deinit owner also owns handle retirement. It releases a task parked
         * for processing_enabled=false into its STOPPING drain-only path. */
        xTaskNotifyGive(fetch_task_handle);
    }

    int64_t resource_deadline = esp_timer_get_time() +
            (int64_t)AFE_STOP_WAIT_MS * 1000;
    while ((atomic_load_explicit(&s_resource_user_guard,
                                 memory_order_acquire) &
            RESOURCE_USER_COUNT_MASK) != 0 &&
            esp_timer_get_time() < resource_deadline) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    const uint32_t resource_users = atomic_load_explicit(
            &s_resource_user_guard, memory_order_acquire) &
            RESOURCE_USER_COUNT_MASK;
    if (resource_users != 0) {
        /* Keep STOPPING and every AFE/semaphore resource intact. A later
         * deinit can finish after the admitted producer leaves feed(). */
        ESP_LOGE(TAG,
                 "AFE resource users did not stop; resources retained count=%u",
                 (unsigned)resource_users);
        return finish_deinit_call(ESP_ERR_TIMEOUT);
    }

    atomic_store_explicit(&s_wake.fetch_running, false, memory_order_release);
    if (fetch_task_handle != NULL) xTaskNotifyGive(fetch_task_handle);
    /* fetch_with_delay() is already bounded. Do not call reset_buffer() from
     * this task: the fetch owner may be processing the returned AFE frame, and
     * the vendor interface does not promise those control/data paths are
     * cross-task safe. A late fetch keeps resources retained via the timeout. */
    int64_t deadline = esp_timer_get_time() + (int64_t)AFE_STOP_WAIT_MS * 1000;
    while (!reap_fetch_task_if_suspended() &&
            esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!reap_fetch_task_if_suspended()) {
        /* Keep STOPPING set. A later deinit may finish cleanup after the task
         * exits, while init remains rejected and cannot overwrite live AFE
         * resources. */
        ESP_LOGE(TAG, "AFE fetch task did not stop; resources retained for safety");
        return finish_deinit_call(ESP_ERR_TIMEOUT);
    }

    wake_lifecycle_t expected = WAKE_LIFECYCLE_STOPPING;
    if (!atomic_compare_exchange_strong_explicit(
            &s_lifecycle, &expected, WAKE_LIFECYCLE_CLEANING,
            memory_order_acq_rel, memory_order_acquire)) {
        return finish_deinit_call(ESP_ERR_INVALID_STATE);
    }
    release_resources();
    memset(&s_wake, 0, sizeof(s_wake));
    atomic_store_explicit(&s_lifecycle, WAKE_LIFECYCLE_STOPPED,
                          memory_order_release);
    return finish_deinit_call(ESP_OK);
}

static esp_err_t finish_feed_call(esp_err_t result)
{
    resource_user_exit();
    return result;
}

uint32_t mosaico_wake_capture_phase_serial(void)
{
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    if (!resource_user_enter()) return 0;
    const uint32_t serial = snapshot_capture_phase_serial();
    resource_user_exit();
    return serial;
#else
    return 0;
#endif
}

void mosaico_wake_feed_phase_guard(uint32_t before, uint32_t after)
{
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    if (!resource_user_enter()) return;
    s_wake.feed_phase_guard_before = before;
    s_wake.feed_phase_guard_after = after;
    s_wake.feed_phase_guard_pending = true;
    resource_user_exit();
#else
    (void)before;
    (void)after;
#endif
}

esp_err_t mosaico_wake_feed_rmnm(const int16_t *interleaved,
                               size_t samples_per_channel)
{
    if (interleaved == NULL || samples_per_channel == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!resource_user_enter()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!atomic_load_explicit(&s_wake.fetch_running, memory_order_acquire)) {
        return finish_feed_call(ESP_FAIL);
    }

#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    const uint32_t capture_phase_serial = snapshot_capture_phase_serial();
    const uint32_t chunk_phase_serial = s_wake.feed_phase_guard_after;
    bool chunk_phase_clean = s_wake.feed_phase_guard_pending &&
            s_wake.feed_phase_guard_before != 0 &&
            s_wake.feed_phase_guard_before == chunk_phase_serial &&
            chunk_phase_serial == capture_phase_serial;
    s_wake.feed_phase_guard_pending = false;
#endif

    uint32_t reset_generation = atomic_load_explicit(&s_wake.reset_generation,
                                                      memory_order_acquire);
    if (reset_generation != s_wake.feed_reset_generation) {
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        mosaico_wake_reference_queue_invalidate(&s_wake.reference_queue);
#endif
        s_wake.feed_used_per_channel = 0;
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        s_wake.feed_reference_phase.valid = false;
        s_wake.feed_frame_phase_clean = false;
        mosaico_wake_echo_correlation_reset(&s_wake.echo_correlation);
#endif
        if (s_wake.interface->reset_buffer(s_wake.afe) < 0) {
            atomic_fetch_add_explicit(&s_wake.feed_failures, 1,
                                      memory_order_relaxed);
            return finish_feed_call(ESP_FAIL);
        }
        s_wake.feed_reset_generation = reset_generation;
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        mosaico_wake_reference_queue_producer_reset(
                &s_wake.reference_queue, reset_generation);
#endif
    }

#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE || \
        CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE
        const uint32_t microphone_level = mean_absolute_level(
                interleaved, samples_per_channel, AFE_INPUT_CHANNELS);
        atomic_store_explicit(&s_wake.microphone_level, microphone_level,
                              memory_order_release);
#endif

    size_t offset = 0;
    while (offset < samples_per_channel) {
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        if (snapshot_capture_phase_serial() != chunk_phase_serial) {
            chunk_phase_clean = false;
        }
        if (s_wake.feed_used_per_channel == 0) {
            s_wake.feed_reference_phase =
                    snapshot_feed_reference_phase();
            s_wake.feed_frame_phase_clean = chunk_phase_clean;
            if (s_wake.feed_reference_phase.capture_reset_generation !=
                    s_wake.feed_reset_generation) {
                s_wake.feed_reference_phase.valid = false;
            }
        } else {
            s_wake.feed_frame_phase_clean &= chunk_phase_clean;
        }
#endif
        size_t available = s_wake.feed_samples_per_channel -
                           s_wake.feed_used_per_channel;
        size_t copy_samples = samples_per_channel - offset;
        if (copy_samples > available) {
            copy_samples = available;
        }
        memcpy(s_wake.feed_frame + s_wake.feed_used_per_channel *
                       AFE_INPUT_CHANNELS,
               interleaved + offset * AFE_INPUT_CHANNELS,
               copy_samples * AFE_INPUT_CHANNELS * sizeof(*interleaved));
        s_wake.feed_used_per_channel += copy_samples;
        offset += copy_samples;
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        if (snapshot_capture_phase_serial() != chunk_phase_serial) {
            chunk_phase_clean = false;
            s_wake.feed_frame_phase_clean = false;
        }
#endif
        if (s_wake.feed_used_per_channel != s_wake.feed_samples_per_channel) {
            continue;
        }
        s_wake.feed_used_per_channel = 0;
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        mosaico_wake_reference_queue_token_t reference_token = {0};
        const mosaico_wake_reference_metadata_t reference_metadata =
                capture_reference_metadata();
        (void)mosaico_wake_reference_queue_reserve(
                &s_wake.reference_queue,
                &reference_metadata,
                &reference_token);
        s_wake.feed_frame_phase_clean = false;
#endif
        const int feed_result =
                s_wake.interface->feed(s_wake.afe, s_wake.feed_frame);
        const int expected_feed_bytes = (int)(
                s_wake.feed_samples_per_channel * sizeof(int16_t));
        const bool feed_complete = feed_result == expected_feed_bytes;
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        if (reference_token.valid) {
            mosaico_wake_reference_queue_commit(
                    &s_wake.reference_queue,
                    &reference_token,
                    feed_complete);
        }
#endif
        if (!feed_complete) {
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
            mosaico_wake_reference_queue_invalidate(&s_wake.reference_queue);
            mosaico_wake_echo_correlation_reset(&s_wake.echo_correlation);
#endif
            atomic_fetch_add_explicit(&s_wake.feed_failures, 1,
                                      memory_order_relaxed);
            ESP_LOGW(TAG, "AFE feed incomplete result=%d expected=%d",
                     feed_result, expected_feed_bytes);
            return finish_feed_call(ESP_FAIL);
        }
    }
    return finish_feed_call(ESP_OK);
}

void mosaico_wake_set_voice_ready(bool ready)
{
    if (!resource_user_enter()) return;
    atomic_store_explicit(&s_wake.voice_ready, ready, memory_order_release);
    resource_user_exit();
}

void mosaico_wake_set_manual_turn_ready(bool ready)
{
    if (!resource_user_enter()) return;
    atomic_store_explicit(&s_wake.manual_turn_ready, ready,
                          memory_order_release);
    resource_user_exit();
}

static void cancel_turn_internal(void)
{
    uint32_t state = atomic_load_explicit(
            &s_wake.followup_requested_generation, memory_order_acquire);
    while ((state & FOLLOWUP_REQUEST_CANCEL_MASK) == 0) {
        const uint32_t cancel_state = FOLLOWUP_REQUEST_CANCEL_MASK |
                (state & FOLLOWUP_REQUEST_GENERATION_MASK);
        if (atomic_compare_exchange_weak_explicit(
                &s_wake.followup_requested_generation, &state, cancel_state,
                memory_order_acq_rel, memory_order_acquire)) {
            break;
        }
    }
    notify_fetch_task_if_running();
}

void mosaico_wake_cancel_turn(void)
{
    if (!resource_user_enter()) return;
    cancel_turn_internal();
    resource_user_exit();
}

#define MANUAL_TURN_REQUEST_TTL_US (1500LL * 1000LL)

bool mosaico_wake_request_manual_turn(void)
{
    if (!resource_user_enter()) return false;
    if (!atomic_load_explicit(&s_wake.fetch_running, memory_order_acquire) ||
            !atomic_load_explicit(&s_wake.processing_enabled,
                                  memory_order_acquire)) {
        resource_user_exit();
        return false;
    }
    atomic_store_explicit(&s_wake.manual_turn_deadline_us,
                          esp_timer_get_time() + MANUAL_TURN_REQUEST_TTL_US,
                          memory_order_release);
    /* 唤醒 fetch 任务：请求要么立刻被下一帧消费，要么在 TTL 到点时由循环头
     * 判过期，不必干等采集侧送帧。 */
    notify_fetch_task_if_running();
    resource_user_exit();
    return true;
}

static void capture_discontinuity_mutation(void)
{
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    mosaico_wake_reference_queue_invalidate(&s_wake.reference_queue);
#endif
    atomic_fetch_add_explicit(&s_wake.reset_generation, 1, memory_order_acq_rel);
}

static void capture_discontinuity_internal(void)
{
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    begin_capture_phase_transition();
#endif
    capture_discontinuity_mutation();
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    end_capture_phase_transition();
#endif
    cancel_turn_internal();
}

void mosaico_wake_capture_discontinuity(void)
{
    if (!resource_user_enter()) return;
    capture_discontinuity_internal();
    resource_user_exit();
}

void mosaico_wake_set_processing_enabled(bool enabled)
{
    if (!resource_user_enter()) return;
    if (atomic_load_explicit(&s_wake.processing_enabled,
                             memory_order_acquire) != enabled) {
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        begin_capture_phase_transition();
#endif
        const bool previous = atomic_exchange_explicit(
                &s_wake.processing_enabled, enabled, memory_order_acq_rel);
        if (previous != enabled) {
            capture_discontinuity_mutation();
        }
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
        end_capture_phase_transition();
#endif
        if (previous != enabled) {
            cancel_turn_internal();
            notify_fetch_task_if_running();
        }
    }
    resource_user_exit();
}

void mosaico_wake_allow_rearm(void)
{
    if (!resource_user_enter()) return;
    atomic_store_explicit(&s_wake.rearm_allow_request, true,
                          memory_order_release);
    resource_user_exit();
}

void mosaico_wake_set_speech_barge_allowed(bool allowed)
{
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
    if (!resource_user_enter()) return;
    if (atomic_load_explicit(&s_wake.speech_barge_allowed,
                             memory_order_acquire) != allowed) {
        begin_capture_phase_transition();
        /* Publish a new interval before the allowed bit. Fetch can never
         * observe an enabled phase that still carries the preceding reply's
         * gate state. Concurrent writers remain fail-closed through the
         * capture-phase writer count. */
        atomic_fetch_add_explicit(&s_wake.speech_barge_epoch, 1,
                                  memory_order_acq_rel);
        atomic_store_explicit(&s_wake.speech_barge_allowed, allowed,
                              memory_order_release);
        end_capture_phase_transition();
        notify_fetch_task_if_running();
    }
    resource_user_exit();
#else
    (void)allowed;
#endif
}

void mosaico_wake_set_playback_reference_active(bool active)
{
    if (!resource_user_enter()) return;
    if (active) {
        if (!atomic_load_explicit(&s_wake.playback_reference_active,
                                  memory_order_acquire)) {
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
            begin_capture_phase_transition();
#endif
            atomic_store_explicit(&s_wake.playback_reference_active, true,
                                  memory_order_release);
#if CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE
            end_capture_phase_transition();
#endif
        }
    } else {
        invalidate_playback_reference_publication(true);
    }
    resource_user_exit();
}

void mosaico_wake_get_status(mosaico_wake_status_t *status)
{
    if (status == NULL) return;
    memset(status, 0, sizeof(*status));
    if (!resource_user_enter()) return;
    *status = (mosaico_wake_status_t) {
        .initialized =
            atomic_load_explicit(&s_lifecycle, memory_order_acquire) ==
                WAKE_LIFECYCLE_RUNNING &&
            atomic_load_explicit(&s_wake.fetch_running,
                                 memory_order_acquire),
        .voice_ready = atomic_load_explicit(&s_wake.voice_ready,
                                            memory_order_acquire),
        .automatic_turn_active = atomic_load_explicit(&s_wake.turn_active,
                                                       memory_order_acquire),
        .wakenet_enabled = atomic_load_explicit(&s_wake.wakenet_enabled,
                                                memory_order_acquire),
        .playback_reference_active = atomic_load_explicit(
                &s_wake.playback_reference_active, memory_order_acquire),
        .followup_waiting = atomic_load_explicit(
                &s_wake.followup_requested_generation,
                memory_order_acquire) != 0,
        .manual_turn_ready = atomic_load_explicit(
                &s_wake.manual_turn_ready, memory_order_acquire),
        .detections = atomic_load_explicit(&s_wake.detections,
                                           memory_order_relaxed),
        .completed_turns = atomic_load_explicit(&s_wake.completed_turns,
                                                memory_order_relaxed),
        .canceled_turns = atomic_load_explicit(&s_wake.canceled_turns,
                                               memory_order_relaxed),
        .feed_failures = atomic_load_explicit(&s_wake.feed_failures,
                                              memory_order_relaxed),
        .fetch_failures = atomic_load_explicit(&s_wake.fetch_failures,
                                               memory_order_relaxed),
        .fetch_stack_min_free_bytes = atomic_load_explicit(
                &s_wake.fetch_stack_min_free_bytes, memory_order_relaxed),
        .feed_samples_per_channel = (uint32_t)s_wake.feed_samples_per_channel,
        .fetch_samples = (uint32_t)s_wake.fetch_samples,
        .input_channels = AFE_INPUT_CHANNELS,
    };
    resource_user_exit();
}

const char *mosaico_wake_phrase(void)
{
    return CONFIG_MOSAICO_WAKE_WORD_LABEL;
}

#endif
