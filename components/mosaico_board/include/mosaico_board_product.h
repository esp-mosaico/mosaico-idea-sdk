/**
 * Product-level services supplied by the Mosaico/ESP32-S31 board integration.
 *
 * These contracts keep product configuration, persistence and captive-portal
 * code out of mosaico_core. All pointed-to descriptors must remain valid for the
 * complete firmware lifetime.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "esp_err.h"
#include "mosaico_product.h"
#include "mosaico_board_subboard.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_BOARD_CONFIG_ABI_VERSION 1u
#define MOSAICO_BOARD_PRODUCT_STATE_MAX_BYTES 4096u
#define MOSAICO_BOARD_PORTAL_AP_PREFIX_MAX_BYTES 10u
#define MOSAICO_BOARD_PORTAL_BODY_MAX_BYTES 4096u
#define MOSAICO_BOARD_PORTAL_RESPONSE_MAX_BYTES 16384u
#define MOSAICO_BOARD_PRODUCT_PCM_SAMPLE_RATE_HZ 16000u
#define MOSAICO_BOARD_PRODUCT_PCM_MAX_SAMPLES 960u
#define MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES 320u
#define MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_QUEUE_PERIODS 8u
#define MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIME_PERIODS 3u
#define MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_QUEUE_SAMPLES \
    (MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES * \
     MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_QUEUE_PERIODS)
#define MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_WRITE_TIMEOUT_MAX_MS 100u
#define MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX 8u
#define MOSAICO_BOARD_NETWORK_SESSION_AP_SSID_MAX_BYTES 32u
#define MOSAICO_BOARD_NETWORK_SESSION_AP_PASSPHRASE_BYTES 16u
#define MOSAICO_BOARD_NETWORK_SESSION_AP_IPV4_BYTES 16u
#define MOSAICO_BOARD_NETWORK_SESSION_AP_CHANNEL 6u
#define MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS 1u

typedef uint32_t mosaico_board_network_realtime_lease_t;
#define MOSAICO_BOARD_NETWORK_REALTIME_LEASE_INVALID \
    ((mosaico_board_network_realtime_lease_t)0u)

typedef uint32_t mosaico_board_network_session_ap_t;
#define MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID \
    ((mosaico_board_network_session_ap_t)0u)

typedef enum {
    MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSED = 0,
    MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING,
    MOSAICO_BOARD_NETWORK_SESSION_AP_READY,
    MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING,
    MOSAICO_BOARD_NETWORK_SESSION_AP_PREEMPTED,
    MOSAICO_BOARD_NETWORK_SESSION_AP_FAILED,
} mosaico_board_network_session_ap_state_t;

typedef enum {
    MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_NONE = 0,
    MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_BUSY,
    MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_DRIVER,
    MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_SHUTDOWN,
} mosaico_board_network_session_ap_error_t;

typedef struct {
    mosaico_board_network_session_ap_state_t state;
    mosaico_board_network_session_ap_error_t error;
    uint32_t generation;
    uint8_t channel;
    uint8_t client_count;
    uint8_t max_clients;
    uint8_t reserved;
    char ssid[MOSAICO_BOARD_NETWORK_SESSION_AP_SSID_MAX_BYTES + 1u];
    char passphrase[MOSAICO_BOARD_NETWORK_SESSION_AP_PASSPHRASE_BYTES + 1u];
    char ipv4[MOSAICO_BOARD_NETWORK_SESSION_AP_IPV4_BYTES];
} mosaico_board_network_session_ap_snapshot_t;

struct esp_mcp_s;

typedef struct {
    const char *timezone;          /* POSIX TZ string, for example "CST-8". */
    const char *server;            /* NULL selects the baseline NTP server. */
} mosaico_board_clock_config_t;

typedef struct {
    bool synchronized;
    time_t unix_time;
    struct tm local_time;
} mosaico_board_clock_snapshot_t;

typedef enum {
    MOSAICO_BOARD_NETWORK_OFFLINE = 0,
    MOSAICO_BOARD_NETWORK_CONNECTING,
    MOSAICO_BOARD_NETWORK_ONLINE,
    MOSAICO_BOARD_NETWORK_PROVISIONING,
    MOSAICO_BOARD_NETWORK_FAILED,
} mosaico_board_network_state_t;

typedef struct {
    mosaico_board_network_state_t state;
    char ssid[33];
    char ipv4[16];
    int8_t rssi;
    bool time_synchronized;
} mosaico_board_network_snapshot_t;

typedef struct {
    bool valid;
    uint32_t timestamp_ms;
    float acceleration_x_g;
    float acceleration_y_g;
    float acceleration_z_g;
} mosaico_board_motion_snapshot_t;

typedef struct {
    bool valid;
    uint32_t timestamp_ms;
    uint16_t mean_absolute_pcm;  /* 0..32768, after AFE when it is available. */
    uint16_t peak_absolute_pcm;  /* 0..32768. */
} mosaico_board_audio_meter_snapshot_t;

#define MOSAICO_BOARD_MICROPHONE_CHANNELS 2u

/**
 * Raw capture features calculated by the sole MR capture owner.
 *
 * [MOSAICO] The board has a single ES8311 microphone, so the interleaved
 * capture frame is MR: index 0 = microphone (M), index 1 = the AEC playback
 * reference (R). Both are reported before AFE processing. The two-entry array
 * is kept for contract-shape compatibility with the retired four-channel
 * layout: microphone_*_pcm[0] is the microphone, microphone_*_pcm[1] mirrors
 * the reference channel — it is NOT a second physical microphone. RMS is
 * DC-removed over one 20 ms capture period; reference_rms_pcm reports the
 * same reference slot for the legacy "raw reference" reader.
 */
typedef struct {
    bool valid;
    uint8_t channel_count;
    uint16_t reserved;
    uint32_t timestamp_ms;
    uint32_t sequence;
    uint16_t microphone_rms_pcm[MOSAICO_BOARD_MICROPHONE_CHANNELS];
    uint16_t microphone_peak_pcm[MOSAICO_BOARD_MICROPHONE_CHANNELS];
    uint16_t reference_rms_pcm;
    uint16_t reserved2;
} mosaico_board_microphone_features_snapshot_t;

typedef uint32_t mosaico_board_product_audio_stream_t;
#define MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID \
    ((mosaico_board_product_audio_stream_t)0u)

typedef enum {
    MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING = 0,
    MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PLAYING,
    MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED,
} mosaico_board_product_audio_stream_state_t;

typedef struct {
    bool valid;
    uint8_t state;
    uint16_t queued_samples;
    uint32_t underruns;
    uint32_t preemptions;
} mosaico_board_product_audio_stream_snapshot_t;

typedef bool (*mosaico_board_state_migrate_fn)(
        uint32_t stored_schema,
        const void *stored_data,
        size_t stored_size,
        void *current_data,
        size_t current_size,
        void *user_context);

typedef bool (*mosaico_board_state_validate_fn)(
        const void *data,
        size_t size,
        void *user_context);

typedef struct {
    uint32_t schema_version;
    void *data;
    size_t size;
    const void *defaults;          /* NULL means zero-filled defaults. */
    mosaico_board_state_migrate_fn migrate;
    mosaico_board_state_validate_fn validate;
    void *user_context;
} mosaico_board_product_state_t;

typedef enum {
    MOSAICO_BOARD_HTTP_GET = 0,
    MOSAICO_BOARD_HTTP_POST,
} mosaico_board_http_method_t;

/**
 * Bounded, request-scoped portal exchange.
 *
 * The callback runs on the ESP HTTP server task. It must not call the runtime
 * or mutate product state without its own synchronization. Long-running work is
 * posted to the product owner task, while this callback returns a snapshot.
 */
typedef struct {
    mosaico_board_http_method_t method;
    const char *uri;
    const uint8_t *body;
    size_t body_size;
    char *response;
    size_t response_capacity;
    size_t response_size;
    uint16_t status_code;          /* 200 when left zero by a handled request. */
    char content_type[64];         /* Empty selects application/json. */
} mosaico_board_portal_request_t;

typedef bool (*mosaico_board_portal_handler_fn)(
        mosaico_board_portal_request_t *request,
        void *user_context);

typedef struct {
    const char *ap_ssid_prefix;   /* 1..10 ASCII chars; NULL selects "Mosaico". */
    const uint8_t *html;
    size_t html_size;
    const char *content_encoding;  /* NULL for plain HTML, or "gzip". */
    size_t request_body_limit;
    size_t response_limit;
    mosaico_board_portal_handler_fn handle_request;
    void *user_context;
    /* NULL: handle_request answers only during setup, on the setup network.
     * A path ("/my-page"): it also answers on the joined Wi-Fi network while
     * the station has an address, and "/" there redirects to this page. Such
     * requests must name the device in Host (its IPv4 or <mdns>.local) and
     * POST JSON; the product authenticates every change itself. If the
     * callback does not handle GET at this path, html is served there with
     * content_encoding. The setup routes stay on the setup network. */
    const char *station_home;
} mosaico_board_portal_config_t;

/**
 * Validate a portal descriptor without allocating or accessing device state.
 *
 * NULL selects the complete baseline portal and is valid. On failure, reason
 * receives a process-lifetime diagnostic string when it is non-NULL.
 */
bool mosaico_board_portal_config_validate(
        const mosaico_board_portal_config_t *portal,
        const char **reason);

/**
 * Add product-owned tools to a newly-created XiaoZhi MCP engine.
 *
 * Registration runs on the voice owner before chat initialization and repeats
 * after every reconnect that creates a replacement engine. The engine owns all
 * successfully-added tools. Tool callbacks themselves run on the MCP worker;
 * they must post bounded work to the product owner instead of touching the
 * runtime or mutable product state directly.
 */
typedef esp_err_t (*mosaico_board_mcp_register_tools_fn)(
        struct esp_mcp_s *engine,
        void *user_context);

typedef struct {
    mosaico_board_mcp_register_tools_fn register_tools;
    void *user_context;
} mosaico_board_mcp_config_t;

typedef enum {
    MOSAICO_BOARD_AI_PROVIDER_XIAOZHI = 0,
    MOSAICO_BOARD_AI_PROVIDER_CLAW = 1,
} mosaico_board_ai_provider_t;

typedef struct {
    uint32_t abi_version;
    uint32_t struct_size;
    const mosaico_product_descriptor_t *product;
    const mosaico_board_clock_config_t *clock;       /* NULL disables SNTP. */
    const mosaico_board_product_state_t *product_state;
    const mosaico_board_portal_config_t *portal;
    const mosaico_board_mcp_config_t *mcp;           /* Optional XiaoZhi tools. */
    const mosaico_board_subboard_config_t *subboards; /* Optional expansion drivers. */
    mosaico_board_ai_provider_t ai_provider;         /* Selected AI owner at boot. */
} mosaico_board_config_t;

/**
 * Optional product entry point selected by product.json.
 *
 * Returning one immutable, process-lifetime configuration lets firmware and
 * the host simulator consume the exact same product service declaration. The
 * getter name is product-owned and is intentionally selected by the manifest
 * instead of being a globally fixed symbol.
 */
typedef const mosaico_board_config_t *(*mosaico_board_config_getter_fn)(void);

/* ABI v1 originally ended at portal. Accept that exact prefix while probing
 * optional tail members through struct_size. */
#define MOSAICO_BOARD_CONFIG_V1_BASE_SIZE \
    (offsetof(mosaico_board_config_t, portal) + \
     sizeof(((mosaico_board_config_t *)0)->portal))
#define MOSAICO_BOARD_CONFIG_V1_MCP_SIZE \
    (offsetof(mosaico_board_config_t, mcp) + \
     sizeof(((mosaico_board_config_t *)0)->mcp))
#define MOSAICO_BOARD_CONFIG_V1_SUBBOARDS_SIZE \
    (offsetof(mosaico_board_config_t, subboards) + \
     sizeof(((mosaico_board_config_t *)0)->subboards))
#define MOSAICO_BOARD_CONFIG_V1_AI_PROVIDER_SIZE \
    (offsetof(mosaico_board_config_t, ai_provider) + \
     sizeof(((mosaico_board_config_t *)0)->ai_provider))

#define MOSAICO_BOARD_CONFIG_INIT(product_descriptor) \
    { \
        .abi_version = MOSAICO_BOARD_CONFIG_ABI_VERSION, \
        .struct_size = sizeof(mosaico_board_config_t), \
        .product = (product_descriptor), \
        .ai_provider = MOSAICO_BOARD_AI_PROVIDER_XIAOZHI, \
    }

/** Start the board with a versioned product descriptor and optional services. */
bool mosaico_board_start_ex(const mosaico_board_config_t *config);

/** Queue a copied product event for delivery on the runtime's thread. */
bool mosaico_board_post_product_event(const mosaico_product_event_t *event);

/** Coalesced convenience event used after a background model snapshot changes. */
bool mosaico_board_product_invalidate(uint32_t reason);

/** Queue the active product-state blob for asynchronous NVS persistence. */
bool mosaico_board_product_state_save(void);

/** Single-color product indicator state. Blink-fast uses a 250 ms half-period. */
typedef enum {
    MOSAICO_BOARD_PRODUCT_INDICATOR_OFF = 0,
    MOSAICO_BOARD_PRODUCT_INDICATOR_ON,
    MOSAICO_BOARD_PRODUCT_INDICATOR_BLINK_FAST,
} mosaico_board_product_indicator_mode_t;

/**
 * Publish the desired single-color product indicator mode without blocking.
 *
 * The board owns the GPIO/driver and applies blinking from its existing UI
 * pump. The call is thread-safe and returns false before board startup, after
 * teardown, or for an invalid mode.
 */
bool mosaico_board_product_indicator_set(
        mosaico_board_product_indicator_mode_t mode);

/**
 * Queue one product-classified sense event (for example MOSAICO_SENSE_BLOW or
 * MOSAICO_SENSE_PICKUP derived from the microphone-feature/motion snapshots)
 * for the shared system dispatch path. Delivery runs on the runtime's thread
 * and honours the same modal gating as board-classified senses, so products
 * never need a direct runtime call from a background task. Thread-safe;
 * returns false when the event is out of range or the board queue is full.
 */
bool mosaico_board_product_post_sense(mosaico_sense_evt_t evt);

/**
 * Join a Wi-Fi network with these credentials (any task; nothing is logged).
 *
 * While the setup portal waits for credentials this is the portal's own
 * submission. Otherwise the network owner tries them as a station change: the
 * new configuration runs from RAM, and Wi-Fi flash keeps the previous one
 * until the station obtains an IPv4 address; a failure or a 20 s timeout
 * restores and rejoins the previous network. The outcome reaches the runtime
 * (mosaico_rt_wifi_change_result()) and products see the network events.
 *
 * @return ESP_OK when queued; ESP_ERR_INVALID_ARG/ESP_ERR_INVALID_SIZE for an
 *         invalid SSID or password (8..63 bytes, 64 hex digits, or empty for an
 *         open network); ESP_ERR_INVALID_STATE while the network owner is not
 *         ready or another setup or change is in progress.
 */
typedef enum {
    MOSAICO_BOARD_WIFI_CHANGE_NONE = 0,
    MOSAICO_BOARD_WIFI_CHANGE_CONNECTED = 1,
    MOSAICO_BOARD_WIFI_CHANGE_CONNECTED_UNSAVED = 2,
    MOSAICO_BOARD_WIFI_CHANGE_FAILED = 3,
    MOSAICO_BOARD_WIFI_CHANGE_BUSY = 4,
} mosaico_board_wifi_change_status_t;

esp_err_t mosaico_board_network_connect_request(const char *ssid, const char *password);

#define MOSAICO_BOARD_WIFI_REMEMBERED_MAX 4u

/**
 * True if `ssid` is present in Vibe Mode's shared remembered Wi-Fi profiles
 * (any task). Safe to call from UI render/input tasks.
 */
bool mosaico_board_network_is_remembered(const char *ssid);

/**
 * Copy Vibe Mode's shared remembered Wi-Fi SSIDs (up to
 * MOSAICO_BOARD_WIFI_REMEMBERED_MAX) in MRU / auto-connect priority order
 * (index 0 is highest priority). Safe to call from any task.
 */
size_t mosaico_board_network_remembered_copy(char out_ssids[][33], size_t capacity);

/**
 * Read the latest completed station credential change outcome (any task,
 * lock-free). `out_seq` increments on every completed or rejected request.
 */
bool mosaico_board_network_change_snapshot(
    uint32_t *out_seq, mosaico_board_wifi_change_status_t *out_status);

/**
 * Forget the currently active Wi-Fi network in Vibe Mode shared `sysmeta`
 * (preserving other remembered networks, custom shared keys, and preferences)
 * and disconnect the station (any task).
 */
esp_err_t mosaico_board_network_forget(void);

/**
 * Forget a specific remembered SSID (`ssid == NULL` or empty forgets the
 * currently active SSID). Forgetting an inactive remembered SSID removes it
 * from the remembered pool without disrupting the active connection.
 */
esp_err_t mosaico_board_network_forget_ssid(const char *ssid);

/**
 * Promote an already-remembered SSID to slot 0 (highest auto-connect priority)
 * in both runtime memory and Vibe Mode's shared `sysmeta` partition (any task).
 */
esp_err_t mosaico_board_network_promote_ssid(const char *ssid);

/**
 * Copy the station scan cache (any task), in SSID order. secured is false for
 * an open network. Returns how many records were written, at most capacity.
 */
typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secured;
} mosaico_board_wifi_ap_t;
size_t mosaico_board_network_scan_copy(mosaico_board_wifi_ap_t *out, size_t capacity);

/**
 * Start a station scan while the radio is idle (any task). Does not open the
 * setup SoftAP. ESP_OK when a scan is already running.
 */
esp_err_t mosaico_board_network_scan_request(void);

/**
 * Monotonic generation counter incremented whenever a station scan completes
 * (any task, lock-free). Callers can distinguish a fresh result from cached
 * entries written by an earlier scan.
 */
uint32_t mosaico_board_network_scan_generation(void);

/**
 * Show a six-digit pairing code full screen (any task), for a client that
 * must prove it can see the device, until timeout_ms, hide, or the device's
 * Cancel. The handler (UI task, keep it short) learns that the card ended on
 * the device: Cancel or the timeout. One handler; NULL clears it.
 */
typedef void (*mosaico_board_pairing_cancel_fn)(void *user_context);
bool mosaico_board_pairing_show(const char *code, uint32_t timeout_ms);
void mosaico_board_pairing_hide(void);
void mosaico_board_set_pairing_cancel_handler(mosaico_board_pairing_cancel_fn handler,
                                              void *user_context);

/**
 * The ESP-Claw management console is running (any task): the control centre's
 * connection page offers the Claw page, which tells where to open it. Set by
 * the ESP-Claw runtime once its server listens; off by default.
 */
void mosaico_board_set_claw_console(bool running);

/** Thread-safe read-only service snapshots. */
bool mosaico_board_clock_snapshot(mosaico_board_clock_snapshot_t *out);
bool mosaico_board_network_snapshot(mosaico_board_network_snapshot_t *out);
/** Copy the stable device hostname without .local; false if unavailable or too small. */
bool mosaico_board_network_mdns_hostname(char *out, size_t capacity);
bool mosaico_board_motion_snapshot(mosaico_board_motion_snapshot_t *out);
bool mosaico_board_audio_meter_snapshot(mosaico_board_audio_meter_snapshot_t *out);
bool mosaico_board_microphone_features_snapshot(
        mosaico_board_microphone_features_snapshot_t *out);

/**
 * Optional read-only 16 kHz mono PCM tap from the sole ES8311 capture task.
 *
 * The callback runs on the capture task with 320 samples (20 ms) of raw
 * microphone PCM and must never block or allocate. Passing NULL clears the tap.
 * While a XiaoZhi voice turn owns the microphone the tap is automatically
 * suppressed so voice capture and product DSP/recording never contend.
 */
typedef void (*mosaico_board_mic_tap_fn)(
        const int16_t *mono_pcm,
        size_t sample_count,
        void *user_context);

void mosaico_board_product_mic_tap_set(
        mosaico_board_mic_tap_fn callback,
        void *user_context);

/**
 * Hold Wi-Fi in its realtime performance policy for product network traffic.
 *
 * Acquire and release are thread-safe task-context calls. They only enqueue a
 * policy update to the network owner; neither function calls the Wi-Fi driver
 * from the caller's task. A lease survives station disconnect/reconnect and is
 * invalidated by board/network shutdown. At most
 * MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX product leases may be active.
 *
 * Products should hold a lease only while latency-sensitive streaming or
 * alert delivery is active. Each valid handle must be released exactly once.
 */
mosaico_board_network_realtime_lease_t
mosaico_board_network_realtime_lease_acquire(void);

/** Return false for invalid, stale or already-released handles. */
bool mosaico_board_network_realtime_lease_release(
        mosaico_board_network_realtime_lease_t lease);

/**
 * Asynchronously replace the station connection with one private session AP.
 *
 * Credentials are generated for every successful open request. The returned
 * handle selects one generation; poll snapshot() until READY or FAILED. The
 * board remains the sole owner of every esp_wifi_* call. Provisioning and
 * board shutdown preempt an active session. At most one session is active.
 */
esp_err_t mosaico_board_network_session_ap_open(
        mosaico_board_network_session_ap_t *out_session);

/** Open a private configuration AP while preserving the station connection.
 * The existing product HTTP portal also serves this AP's authenticated peers.
 * Snapshot and close use the same generation-bound session API below.
 */
esp_err_t mosaico_board_network_portal_ap_open(
        mosaico_board_network_session_ap_t *out_session);

/** Copy the current state and credentials for one live/terminal generation. */
esp_err_t mosaico_board_network_session_ap_snapshot(
        mosaico_board_network_session_ap_t session,
        mosaico_board_network_session_ap_snapshot_t *out);

/**
 * Asynchronously close a session and restore the prior station posture.
 *
 * Duplicate close calls for the same generation are idempotent. A CLOSED,
 * PREEMPTED or FAILED snapshot contains no passphrase.
 */
esp_err_t mosaico_board_network_session_ap_close(
        mosaico_board_network_session_ap_t session);

/**
 * Synchronously play one bounded 16 kHz mono product PCM chunk.
 *
 * sample_count must be 1..MOSAICO_BOARD_PRODUCT_PCM_MAX_SAMPLES. Playback is
 * accepted only while no voice turn owns audio. A physical PTT or local wake
 * may preempt an accepted chunk; contention or preemption returns
 * ESP_ERR_INVALID_STATE. The input is consumed before this function returns
 * and no persistent copy is allocated.
 */
esp_err_t mosaico_board_play_product_pcm(const int16_t *mono_pcm,
                                       size_t sample_count);

/**
 * Play an arbitrary product PCM buffer as a UI cue.
 *
 * Unlike mosaico_board_play_product_pcm (which is admitted only while the mic
 * turn is idle), this rides the system-cue path: at idle it uses the same
 * short-effect admission, and while a wake/physical turn is armed it plays
 * *over* the open microphone turn, publishing the product-effect AEC
 * reference so WakeNet/ASR subtract the sound from the capture path. A voice
 * phase change or any barge-in truncates it at the next 20 ms boundary. The
 * whole buffer is chunked internally at 16 kHz mono; the call blocks until
 * playback finishes or is preempted.
 */
esp_err_t mosaico_board_play_ui_cue_pcm(const int16_t *mono_pcm,
                                      size_t sample_count);

/**
 * Queue one product-originated XiaoZhi text turn.
 *
 * The assistant receives a copied UTF-8 prompt through the same bounded voice
 * session used for spoken turns, so it can call registered product MCP tools
 * and speak the result. The call never uploads microphone audio and refuses
 * while voice is offline, busy, policy-disabled, or the text exceeds the
 * voice service's 255-byte bound. ESP_OK means queued asynchronously.
 */
esp_err_t mosaico_board_voice_prompt(const char *utf8_text);

/**
 * Open the single product-owned continuous audio stream.
 *
 * The stream is fixed at 16 kHz, signed PCM16, mono. Its eight 20 ms periods
 * and worker stack are allocated from PSRAM only and released by close. It
 * primes three periods before unmuting. A voice turn, local wake or physical
 * PTT suspends the stream, drops queued ambient audio and retains audio focus
 * until the voice owner becomes idle again. The product must then refill the
 * stream from PRIMING; stale handles are rejected.
 *
 * While a stream is open, mosaico_board_play_product_pcm() returns
 * ESP_ERR_INVALID_STATE. Product sound effects must be mixed into the stream
 * by the product's own bounded mixer.
 */
esp_err_t mosaico_board_product_audio_stream_open(
        mosaico_board_product_audio_stream_t *out_stream);

/**
 * Copy exactly one 20 ms PCM period into the bounded stream queue.
 *
 * timeout_ms is capped at
 * MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_WRITE_TIMEOUT_MAX_MS so product shutdown
 * cannot be held indefinitely by a writer. ESP_ERR_INVALID_STATE reports a
 * stale/suspended stream; ESP_ERR_TIMEOUT reports bounded backpressure.
 */
esp_err_t mosaico_board_product_audio_stream_write(
        mosaico_board_product_audio_stream_t stream,
        const int16_t *mono_pcm,
        size_t sample_count,
        uint32_t timeout_ms);

bool mosaico_board_product_audio_stream_snapshot(
        mosaico_board_product_audio_stream_t stream,
        mosaico_board_product_audio_stream_snapshot_t *out);

/**
 * Stop the worker, mute playback and release session queue/task PSRAM.
 *
 * ESP_ERR_TIMEOUT leaves the stream in a non-writable closing state. Calling
 * close again with the same handle retries cleanup after delayed users exit;
 * shutdown and a later open also reclaim a quiescent closing stream.
 *
 * A small PSRAM lifecycle mutex is retained after first use so concurrent
 * stale-handle calls remain safe until process reset.
 */
esp_err_t mosaico_board_product_audio_stream_close(
        mosaico_board_product_audio_stream_t stream);

/**
 * Optional pre-reset hook invoked on the shutdown worker during factory reset,
 * after network and store owners stop. When registered and returning ESP_OK,
 * the board clears shared Vibe preferences and preserves application NVS so
 * retained Recovery can finish product-scoped cleanup on the next boot.
 */
typedef esp_err_t (*mosaico_board_factory_reset_prepare_fn)(void *user_context);
void mosaico_board_set_factory_reset_prepare_cb(
        mosaico_board_factory_reset_prepare_fn cb, void *user_context);

/**
 * Optional read-only tap for full Wi-Fi scan records (SSID, BSSID, RSSI,
 * channel, security) reported whenever a Wi-Fi scan completes. Callbacks run
 * on the network event context and must never block. Pass NULL to unregister.
 */
typedef struct {
    void (*on_begin)(uint16_t count, void *user_context);
    void (*on_item)(const uint8_t *ssid, size_t ssid_len,
                    const uint8_t bssid[6], int8_t rssi,
                    uint8_t channel, bool secured, void *user_context);
    void (*on_end)(void *user_context);
} mosaico_board_wifi_scan_tap_t;

void mosaico_board_wifi_scan_tap_set(
        const mosaico_board_wifi_scan_tap_t *tap,
        void *user_context);

#ifdef __cplusplus
}
#endif
