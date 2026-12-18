/**
 * Bounded XiaoZhi push-to-talk service.
 *
 * One owner task serializes every esp_xiaozhi API call. A dedicated downlink
 * feeder owns Opus decode and playback. Callbacks only copy into bounded
 * PSRAM-backed slots; they never call hardware or UI.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_VOICE_SAMPLE_RATE_HZ 16000u
#define MOSAICO_VOICE_BINDING_CODE_CAPACITY 32u
#define MOSAICO_VOICE_BINDING_MESSAGE_CAPACITY 128u
#define MOSAICO_VOICE_TEXT_PROMPT_MAX_BYTES 255u

struct esp_mcp_s;

typedef enum {
    MOSAICO_VOICE_STATUS_OFFLINE = 0,
    MOSAICO_VOICE_STATUS_CONNECTING,
    MOSAICO_VOICE_STATUS_ACTIVATION,
    MOSAICO_VOICE_STATUS_READY,
    MOSAICO_VOICE_STATUS_LISTENING,
    MOSAICO_VOICE_STATUS_PROCESSING,
    MOSAICO_VOICE_STATUS_SPEAKING,
    MOSAICO_VOICE_STATUS_USER_TEXT,
    MOSAICO_VOICE_STATUS_ASSISTANT_TEXT,
    MOSAICO_VOICE_STATUS_ERROR,
} mosaico_voice_status_t;

/** Stable XiaoZhi account-binding state, independent of conversational UI. */
typedef enum {
    MOSAICO_VOICE_BINDING_UNAVAILABLE = 0,
    MOSAICO_VOICE_BINDING_WAITING_NETWORK,
    MOSAICO_VOICE_BINDING_CHECKING,
    MOSAICO_VOICE_BINDING_ACTIVATION_REQUIRED,
    MOSAICO_VOICE_BINDING_READY,
    MOSAICO_VOICE_BINDING_ERROR,
} mosaico_voice_binding_state_t;

typedef struct {
    mosaico_voice_binding_state_t state;
    uint32_t generation;
    char code[MOSAICO_VOICE_BINDING_CODE_CAPACITY];
    char message[MOSAICO_VOICE_BINDING_MESSAGE_CAPACITY];
} mosaico_voice_binding_snapshot_t;

/**
 * Runs on the dedicated downlink feeder task. Keep playback bounded and do
 * not call mosaico_voice_shutdown() from this callback.
 */
typedef esp_err_t (*mosaico_voice_play_pcm_cb_t)(const int16_t *mono_pcm,
                                               size_t sample_count,
                                               uint32_t sample_rate_hz,
                                               void *ctx);

/**
 * Generation-tagged playback callback for consumers that must reject a block
 * from an interrupted response after a replacement response is accepted.
 * When configured, this callback takes precedence over play_pcm.
 */
typedef esp_err_t (*mosaico_voice_play_pcm_tagged_cb_t)(
        const int16_t *mono_pcm,
        size_t sample_count,
        uint32_t sample_rate_hz,
        uint32_t tts_generation,
        void *ctx);

/**
 * Called only by the voice owner task. The detail pointer is callback-scoped.
 * Do not call mosaico_voice_shutdown() from this callback.
 */
typedef void (*mosaico_voice_status_cb_t)(mosaico_voice_status_t status,
                                        const char *detail,
                                        void *ctx);

/**
 * Register product tools on a newly-created MCP engine.
 *
 * This callback runs on the voice owner before XiaoZhi chat initialization and
 * runs again for every replacement engine after a reconnect. The engine owns
 * successfully-added tools. Return an error to discard this engine and retry
 * the connection without publishing a partially configured chat instance.
 */
typedef esp_err_t (*mosaico_voice_mcp_register_tools_cb_t)(
        struct esp_mcp_s *engine,
        void *ctx);

typedef struct {
    mosaico_voice_play_pcm_cb_t play_pcm;
    mosaico_voice_status_cb_t status_changed;
    /* Keep the original three-field prefix source-compatible with products
     * that use positional initialization. Additive options belong at the end. */
    void *ctx;
    mosaico_voice_mcp_register_tools_cb_t register_mcp_tools;
    void *mcp_ctx;
    mosaico_voice_play_pcm_tagged_cb_t play_pcm_tagged;
    /* Borrowed until return. True selects a notify envelope, false an emotion. */
    void (*media_event)(bool notification, const char *text, size_t len);
} mosaico_voice_config_t;

typedef struct {
    uint32_t received_packets;
    uint32_t played_packets;
    uint32_t dropped_packets;
    uint32_t stale_packets;
    uint32_t decode_errors;
    uint32_t underflows;
    uint32_t queue_current;
    uint32_t queue_peak;
    uint32_t queue_capacity;
    uint32_t play_max_us;
    uint32_t gap_max_us;
    uint32_t arrival_gap_max_us;
    uint32_t dispatch_max_us;
    bool prebuffering;
} mosaico_voice_downlink_stats_t;

/** Allocate bounded PSRAM buffers and start the owner and downlink feeder. */
esp_err_t mosaico_voice_init(const mosaico_voice_config_t *config);

/** Notify the owner task when an IP route becomes available or disappears. */
void mosaico_voice_network_changed(bool online);

/** Snapshot physical key-down as the earliest consented audio boundary. */
void mosaico_voice_ptt_arm(void);

/** Snapshot a local WakeNet trigger and tag the next turn as automatic. */
void mosaico_voice_wake_arm(void);
/* Arm a wake-style turn with capture pre-roll: full-duplex speech barge-in
 * confirmed on the echo-cancelled stream rewinds to the utterance onset. */
void mosaico_voice_barge_arm(void);
/* Arm a passive follow-up with enough capture pre-roll for its longer speech
 * qualification window, VAD attack, and one frame of scheduling margin. */
void mosaico_voice_followup_arm(void);

/**
 * Admit locally-qualified near-end speech while a realtime TTS response is
 * guarded. The nonzero request ID is bound to the current audio/TTS generation
 * and keeps the existing server realtime lease open.
 */
uint32_t mosaico_voice_realtime_barge_begin(void);

/** Freeze the natural endpoint of the matching realtime barge utterance. */
bool mosaico_voice_realtime_barge_end(uint32_t request_id);

/** Discard the matching realtime barge utterance without reopening raw PCM. */
void mosaico_voice_realtime_barge_cancel(uint32_t request_id);

/**
 * Claim the locally-gated follow-up token for the current drained realtime
 * response. The token is opaque, generation-fenced, and nonzero only while the
 * existing audio lease is waiting for locally-qualified speech.
 */
uint32_t mosaico_voice_realtime_followup_arm(void);

/**
 * Publish locally-qualified follow-up speech for the exact armed token. The
 * owner admits bounded retained PCM on the existing realtime lease; this call
 * never opens an audio channel or sends another start-listening command.
 * Returns a nonzero admission request ID when the mailbox was published.
 */
uint32_t mosaico_voice_realtime_followup_begin(uint32_t token);

/**
 * Expire the exact unconsumed follow-up token while keeping realtime media
 * fail-closed. Stale, consumed, replaced, or closing tokens return false.
 */
bool mosaico_voice_realtime_followup_expire(uint32_t token);

/** Cancel an armed boundary when the physical key is released before PTT. */
void mosaico_voice_ptt_disarm(void);

/** Request one manual listening turn from the most recent arm boundary and
 * report whether its ordered boundary was accepted. */
bool mosaico_voice_ptt_start_checked(void);

/**
 * Start one assistant turn from bounded UTF-8 text instead of microphone PCM.
 *
 * The text is copied before this function returns and is sent by the voice
 * owner with XiaoZhi's listen/detect text path. The request is accepted only
 * at the same idle/online boundary as a new PTT turn; it never interrupts a
 * user conversation. A successful return means queued, not yet delivered.
 */
bool mosaico_voice_prompt(const char *utf8_text);

/** Freeze the release boundary; queued tail audio is sent before stop-listening. */
void mosaico_voice_ptt_stop(void);

/**
 * Cancel the current listening/processing/speaking turn while keeping the
 * connected transport available for a later turn. This call is non-blocking;
 * the voice owner performs protocol and audio-channel teardown.
 */
void mosaico_voice_cancel_turn(void);

/**
 * Request that the whole hands-free conversation end after the current turn
 * finishes settling (any farewell TTS plays to completion first). Safe from
 * any task: an MCP tool callback uses this to honour "退下"/"再见". The
 * session-end sequence below increments when the audio session then closes,
 * for either this request or a server goodbye, so the board layer can end
 * the conversation instead of re-arming the passive follow-up window.
 */
void mosaico_voice_request_session_end(void);

/** Monotonic count of ended sessions (server goodbye or requested end). */
uint32_t mosaico_voice_session_end_seq(void);

/** Single-writer, non-blocking 16 kHz mono PCM ingress from the capture task. */
void mosaico_voice_push_pcm(const int16_t *samples, size_t sample_count);

/**
 * Stop transport and owner resources. Concurrent callers are serialized. A
 * timeout leaves the service safely in STOPPING; a later call can finish the
 * cleanup. Calls from play_pcm or status_changed return ESP_ERR_INVALID_STATE.
 */
esp_err_t mosaico_voice_shutdown(uint32_t timeout_ms);

/** True after initialization; this does not imply network readiness. */
bool mosaico_voice_is_initialized(void);

/** True while the connected transport can accept or open a new audio turn. */
bool mosaico_voice_is_ready(void);

/** Exact accepted TTS generation, or zero when no response owns playback. */
uint32_t mosaico_voice_active_tts_generation(void);

/** Minimum unused stack across owner and downlink feeder, in bytes. */
uint32_t mosaico_voice_stack_min_free_bytes(void);

/** Snapshot cumulative downlink health without blocking the voice owner. */
void mosaico_voice_get_downlink_stats(mosaico_voice_downlink_stats_t *stats);

/** Request a new binding check on the voice owner. */
bool mosaico_voice_binding_retry(void);
/** Copy the latest XiaoZhi binding state from any task. */
void mosaico_voice_get_binding_snapshot(mosaico_voice_binding_snapshot_t *snapshot);

#ifdef __cplusplus
}
#endif
