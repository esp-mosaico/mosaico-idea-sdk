/**
 * ESP-SR AFE owner for the Mosaico single-ES8311 "MR" path: one analog
 * microphone plus a DAC loopback channel used as the AEC reference.
 *
 * The board capture task is the sole feed caller. A PSRAM-stack fetch task
 * publishes post-AEC mono PCM and bounded wake/VAD events through callbacks;
 * ESP-SR on S31 has no internal AFE task, so that fetch task also runs
 * VAD/WakeNet inline. Noise suppression, speech enhancement, and AGC are
 * intentionally disabled in the production voice-communication profile.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MOSAICO_WAKE_EVENT_DETECTED = 0,
    MOSAICO_WAKE_EVENT_SPEECH_END,
    MOSAICO_WAKE_EVENT_NO_SPEECH,
    MOSAICO_WAKE_EVENT_MAX_DURATION,
    MOSAICO_WAKE_EVENT_PIPELINE_ERROR,
    /* Sustained near-end speech heard through the full-duplex AEC while the
     * cloud reply is playing. */
    MOSAICO_WAKE_EVENT_BARGE_SPEECH,
    /* A lock-key request (mosaico_wake_request_manual_turn) opened the turn.
     * It ends like a wake-word turn; only its admission gate and the product
     * permission that governs it differ. */
    MOSAICO_WAKE_EVENT_MANUAL_TURN,
} mosaico_wake_event_t;

typedef void (*mosaico_wake_pcm_cb_t)(const int16_t *samples,
                                    size_t sample_count,
                                    void *context);
typedef void (*mosaico_wake_event_cb_t)(mosaico_wake_event_t event, void *context);

typedef enum {
    MOSAICO_WAKE_FOLLOWUP_SPEECH = 0,
    MOSAICO_WAKE_FOLLOWUP_TIMEOUT,
} mosaico_wake_followup_event_t;

typedef void (*mosaico_wake_followup_cb_t)(mosaico_wake_followup_event_t event,
                                         uint32_t generation,
                                         void *context);

typedef struct {
    mosaico_wake_pcm_cb_t pcm_ready;
    mosaico_wake_event_cb_t event;
    void *context;
    /* Appended to preserve source compatibility with existing initializers. */
    mosaico_wake_followup_cb_t followup;
} mosaico_wake_config_t;

/* Ask the fetch task to open a voice turn the way a wake-word detection
 * would: begin_wake_turn() runs on the AFE task, publishes
 * MOSAICO_WAKE_EVENT_MANUAL_TURN to the board, and the same VAD endpointing
 * that closes a wake-word turn (SPEECH_END / NO_SPEECH / MAX_DURATION) closes
 * this one. Used by the lock-key hold. Only the manual-turn gate
 * (mosaico_wake_set_manual_turn_ready) admits it; the wake-word gate is not
 * consulted, so a product can deny the wake word and still allow this turn.
 * The request stays pending for a short TTL so it survives the settle window
 * of a conversation the key press just cancelled; it is dropped by a cancel
 * and expires silently otherwise. Returns false when the wake pipeline is not
 * running. */
bool mosaico_wake_request_manual_turn(void);

typedef struct {
    bool initialized;
    bool voice_ready;
    bool automatic_turn_active;
    bool wakenet_enabled;
    bool playback_reference_active;
    uint32_t detections;
    uint32_t completed_turns;
    uint32_t canceled_turns;
    uint32_t feed_failures;
    uint32_t fetch_failures;
    uint32_t fetch_stack_min_free_bytes;
    uint32_t feed_samples_per_channel;
    uint32_t fetch_samples;
    uint8_t input_channels;
    /* Appended so existing status field offsets remain stable. */
    bool followup_waiting;
    bool manual_turn_ready;
} mosaico_wake_status_t;

esp_err_t mosaico_wake_init(const mosaico_wake_config_t *config);
/** Stop the fetch task and release all AFE resources.
 *
 * Returns ESP_OK only after the lifecycle has reached STOPPED. A timeout keeps
 * every resource intact so the caller can retry without racing a late user or
 * fetch-task exit. Must be called from task context, never from a wake callback
 * running on the AFE fetch task itself.
 */
esp_err_t mosaico_wake_deinit(void);

/** Feed "MR" data: 16 kHz, two interleaved signed 16-bit channels
 * (microphone + AEC reference). The rmnm name is retained for ABI stability. */
esp_err_t mosaico_wake_feed_rmnm(const int16_t *interleaved,
                               size_t samples_per_channel);

/**
 * Snapshot the playback/policy phase at a capture boundary. The board capture
 * owner must carry the preceding successful read's end serial into the next
 * chunk, quarantine the hardware DMA depth after an edge, and publish the
 * resulting start/end serials with mosaico_wake_feed_phase_guard(). A changed
 * or missing guard keeps AEC feed operational but makes barge metadata fail
 * closed.
 */
uint32_t mosaico_wake_capture_phase_serial(void);
void mosaico_wake_feed_phase_guard(uint32_t before, uint32_t after);

/** Enable WakeNet only when the XiaoZhi owner can accept a new turn. This is
 * the wake-word gate: it also admits WakeNet detections and speech barge. */
void mosaico_wake_set_voice_ready(bool ready);
/** Admit lock-key requests (mosaico_wake_request_manual_turn) only while the
 * XiaoZhi owner can accept a new turn and the product allows manual turns.
 * Unlike mosaico_wake_set_voice_ready(), this never arms WakeNet. */
void mosaico_wake_set_manual_turn_ready(bool ready);
/* Lift the post-turn rearm latch: the voice owner acknowledged the previous
 * turn, so WakeNet may arm again mid-response for wake-word barge-in. */
void mosaico_wake_allow_rearm(void);

/** Authorize arbitrary-speech detection for the XiaoZhi SPEAKING phase only.
 * This is deliberately separate from playback_reference_active because the
 * latter also includes product effects and ambient streams. */
void mosaico_wake_set_speech_barge_allowed(bool allowed);

/** Cancel automatic endpointing from any task. */
void mosaico_wake_cancel_turn(void);

/**
 * Wait for a spoken follow-up after response playback has fully drained.
 *
 * Detection and timeout callbacks run asynchronously on the AFE fetch task.
 * The nonzero generation is returned with the callback so the owner can
 * reject stale events after cancellation or replacement.
 */
bool mosaico_wake_followup_arm(uint32_t generation, uint32_t timeout_ms);

/**
 * Arm follow-up with a short speech-qualification window bounded by an
 * absolute esp_timer deadline. Speech must begin before timeout_ms expires;
 * the extra window only lets that same bounded candidate, including gaps no
 * longer than the configured limit, reach the minimum speech duration.
 */
bool mosaico_wake_followup_arm_until(uint32_t generation,
                                   uint32_t timeout_ms,
                                   int64_t hard_deadline_us);

/** Cancel a matching follow-up wait. Pass zero to cancel any generation. */
void mosaico_wake_followup_cancel(uint32_t generation);
/* Ask the fetch owner to finish this wait on a quiet frame. A live speech
 * candidate or accepted capture keeps ownership; stale generations fail. */
bool mosaico_wake_followup_finish_idle(uint32_t generation);

/** Discard partial frames after an I2S discontinuity. */
void mosaico_wake_capture_discontinuity(void);

/** Pause or resume AFE feed/fetch work without destroying its model state.
 * Raw board microphone features can remain active while processing is paused. */
void mosaico_wake_set_processing_enabled(bool enabled);

/** Keep AEC active while WakeNet is idle but a product speaker stream is on. */
void mosaico_wake_set_playback_reference_active(bool active);

void mosaico_wake_get_status(mosaico_wake_status_t *status);
const char *mosaico_wake_phrase(void);

#ifdef __cplusplus
}
#endif
