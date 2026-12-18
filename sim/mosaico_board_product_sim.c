/** Host implementation of the public product-facing board services. */
#include "mosaico_board_product_sim.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "mosaico_runtime_board.h"
#include "mosaico_board_subboard_sim.h"

#define SIM_EVENT_CAPACITY 32u

typedef struct {
    pthread_mutex_t lock;
    bool configured;
    bool owner_valid;
    pthread_t owner;
    const mosaico_board_product_state_t *product_state;
    mosaico_product_event_t events[SIM_EVENT_CAPACITY];
    size_t event_head;
    size_t event_count;
    size_t dropped_events;
    bool invalidate_pending;
    mosaico_board_product_indicator_mode_t indicator_mode;
    uint8_t senses[SIM_EVENT_CAPACITY];
    size_t sense_head;
    size_t sense_count;
    bool clock_available;
    mosaico_board_clock_snapshot_t clock;
    mosaico_board_network_snapshot_t network;
    mosaico_board_motion_snapshot_t motion;
    mosaico_board_audio_meter_snapshot_t meter;
    mosaico_board_microphone_features_snapshot_t microphone_features;
    mosaico_board_mic_tap_fn mic_tap_cb;
    void *mic_tap_ctx;
    bool realtime_lease_active[MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX];
    uint32_t realtime_lease_generation[MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX];
    size_t realtime_lease_count;
    uint32_t session_ap_generation;
    mosaico_board_network_session_ap_snapshot_t session_ap;
    uint8_t saved_state[MOSAICO_BOARD_PRODUCT_STATE_MAX_BYTES];
    size_t saved_state_size;
    uint32_t saved_state_schema;
    bool saved_state_valid;
    size_t state_save_count;
    esp_err_t pcm_result;
    int16_t last_pcm[MOSAICO_BOARD_PRODUCT_PCM_MAX_SAMPLES];
    size_t last_pcm_samples;
    size_t pcm_chunk_count;
    size_t pcm_total_samples;
    esp_err_t product_audio_open_result;
    bool product_audio_open;
    bool product_audio_focus_available;
    uint32_t product_audio_generation;
    mosaico_board_product_audio_stream_t product_audio_handle;
    uint8_t product_audio_state;
    size_t product_audio_queued_periods;
    uint32_t product_audio_underruns;
    uint32_t product_audio_preemptions;
    int16_t product_audio_last_pcm[
            MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES];
} sim_board_t;

static sim_board_t s_sim = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .pcm_result = ESP_OK,
    .product_audio_open_result = ESP_OK,
    .product_audio_focus_available = true,
};

static bool event_is_valid(const mosaico_product_event_t *event)
{
    return event != NULL && event->type != MOSAICO_PRODUCT_EVENT_NONE &&
           event->payload_size <= MOSAICO_PRODUCT_EVENT_PAYLOAD_CAPACITY &&
           (event->flags & ~MOSAICO_PRODUCT_EVENT_FLAG_MASK) == 0;
}

static void set_default_clock(mosaico_board_clock_snapshot_t *clock)
{
    memset(clock, 0, sizeof(*clock));
    clock->synchronized = true;
    clock->unix_time = (time_t)1704067200; /* 2024-01-01 10:00:00 CST */
    clock->local_time.tm_year = 124;
    clock->local_time.tm_mon = 0;
    clock->local_time.tm_mday = 1;
    clock->local_time.tm_wday = 1;
    clock->local_time.tm_hour = 10;
    clock->local_time.tm_min = 0;
}

static bool state_descriptor_is_valid(
        const mosaico_board_product_state_t *state)
{
    return state == NULL ||
           (state->schema_version != 0 && state->data != NULL &&
            state->size > 0 &&
            state->size <= MOSAICO_BOARD_PRODUCT_STATE_MAX_BYTES);
}

static void state_apply_defaults(const mosaico_board_product_state_t *state)
{
    if (state->defaults != NULL) {
        memcpy(state->data, state->defaults, state->size);
    } else {
        memset(state->data, 0, state->size);
    }
}

static bool state_restore(const mosaico_board_product_state_t *state)
{
    if (state == NULL) return true;
    uint8_t saved[MOSAICO_BOARD_PRODUCT_STATE_MAX_BYTES];
    uint32_t saved_schema;
    size_t saved_size;
    bool saved_valid;
    pthread_mutex_lock(&s_sim.lock);
    saved_valid = s_sim.saved_state_valid;
    saved_schema = s_sim.saved_state_schema;
    saved_size = s_sim.saved_state_size;
    if (saved_valid) memcpy(saved, s_sim.saved_state, saved_size);
    pthread_mutex_unlock(&s_sim.lock);

    state_apply_defaults(state);
    if (saved_valid) {
        if (saved_schema == state->schema_version &&
            saved_size == state->size) {
            memcpy(state->data, saved, state->size);
        } else if (state->migrate != NULL &&
                   !state->migrate(saved_schema,
                                   saved,
                                   saved_size,
                                   state->data,
                                   state->size,
                                   state->user_context)) {
            state_apply_defaults(state);
        }
    }
    if (state->validate != NULL &&
        !state->validate(state->data, state->size, state->user_context)) {
        state_apply_defaults(state);
        if (!state->validate(state->data, state->size,
                             state->user_context)) {
            return false;
        }
    }
    return true;
}

void mosaico_board_sim_reset(void)
{
    mosaico_board_sim_subboard_reset();
    pthread_mutex_lock(&s_sim.lock);
    s_sim.configured = false;
    s_sim.owner_valid = false;
    s_sim.product_state = NULL;
    s_sim.event_head = 0;
    s_sim.event_count = 0;
    s_sim.sense_head = 0;
    s_sim.sense_count = 0;
    s_sim.dropped_events = 0;
    s_sim.invalidate_pending = false;
    s_sim.indicator_mode = MOSAICO_BOARD_PRODUCT_INDICATOR_OFF;
    s_sim.clock_available = false;
    memset(&s_sim.clock, 0, sizeof(s_sim.clock));
    memset(&s_sim.network, 0, sizeof(s_sim.network));
    memset(&s_sim.motion, 0, sizeof(s_sim.motion));
    memset(&s_sim.meter, 0, sizeof(s_sim.meter));
    memset(&s_sim.microphone_features, 0,
           sizeof(s_sim.microphone_features));
    memset(s_sim.realtime_lease_active, 0,
           sizeof(s_sim.realtime_lease_active));
    s_sim.realtime_lease_count = 0;
    memset(&s_sim.session_ap, 0, sizeof(s_sim.session_ap));
    s_sim.session_ap.state = MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSED;
    memset(s_sim.saved_state, 0, sizeof(s_sim.saved_state));
    s_sim.saved_state_size = 0;
    s_sim.saved_state_schema = 0;
    s_sim.saved_state_valid = false;
    s_sim.state_save_count = 0;
    s_sim.pcm_result = ESP_OK;
    memset(s_sim.last_pcm, 0, sizeof(s_sim.last_pcm));
    s_sim.last_pcm_samples = 0;
    s_sim.pcm_chunk_count = 0;
    s_sim.pcm_total_samples = 0;
    s_sim.product_audio_open_result = ESP_OK;
    s_sim.product_audio_open = false;
    s_sim.product_audio_focus_available = true;
    s_sim.product_audio_handle = MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID;
    s_sim.product_audio_state = MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING;
    s_sim.product_audio_queued_periods = 0;
    s_sim.product_audio_underruns = 0;
    s_sim.product_audio_preemptions = 0;
    memset(s_sim.product_audio_last_pcm, 0,
           sizeof(s_sim.product_audio_last_pcm));
    pthread_mutex_unlock(&s_sim.lock);
}

bool mosaico_board_sim_is_configured(void)
{
    pthread_mutex_lock(&s_sim.lock);
    bool configured = s_sim.configured;
    pthread_mutex_unlock(&s_sim.lock);
    return configured;
}

bool mosaico_board_product_indicator_set(
        mosaico_board_product_indicator_mode_t mode)
{
    if ((unsigned)mode >
        (unsigned)MOSAICO_BOARD_PRODUCT_INDICATOR_BLINK_FAST) {
        return false;
    }
    pthread_mutex_lock(&s_sim.lock);
    bool configured = s_sim.configured;
    if (configured) s_sim.indicator_mode = mode;
    pthread_mutex_unlock(&s_sim.lock);
    return configured;
}

mosaico_board_product_indicator_mode_t mosaico_board_sim_indicator_mode(void)
{
    pthread_mutex_lock(&s_sim.lock);
    mosaico_board_product_indicator_mode_t mode = s_sim.indicator_mode;
    pthread_mutex_unlock(&s_sim.lock);
    return mode;
}

bool mosaico_board_start_ex(const mosaico_board_config_t *config)
{
    if (config == NULL ||
        config->abi_version != MOSAICO_BOARD_CONFIG_ABI_VERSION ||
        config->struct_size < MOSAICO_BOARD_CONFIG_V1_BASE_SIZE ||
        !state_descriptor_is_valid(config->product_state)) {
        return false;
    }
    const char *reason = NULL;
    if (!mosaico_product_validate(config->product, &reason)) return false;
    if (!mosaico_board_portal_config_validate(config->portal, &reason)) return false;
    if (config->struct_size >= MOSAICO_BOARD_CONFIG_V1_MCP_SIZE &&
        config->mcp != NULL && config->mcp->register_tools == NULL) {
        return false;
    }
    const mosaico_board_subboard_config_t *subboard_config =
        config->struct_size >= MOSAICO_BOARD_CONFIG_V1_SUBBOARDS_SIZE
            ? config->subboards : NULL;
    if (subboard_config != NULL &&
        !mosaico_board_subboard_config_validate(subboard_config, &reason)) {
        return false;
    }

    pthread_mutex_lock(&s_sim.lock);
    bool already_configured = s_sim.configured;
    pthread_mutex_unlock(&s_sim.lock);
    if (already_configured || !state_restore(config->product_state)) {
        return false;
    }

    /* Match the firmware: a subboard driver that fails to start degrades the
     * expansion service but never prevents the product from booting. */
    bool subboards_owned = false;
    if (subboard_config != NULL) {
        subboards_owned =
            mosaico_board_subboard_start(subboard_config) != ESP_ERR_INVALID_STATE &&
            mosaico_board_subboard_is_started();
    }

    pthread_mutex_lock(&s_sim.lock);
    if (s_sim.configured) {
        pthread_mutex_unlock(&s_sim.lock);
        if (subboards_owned) mosaico_board_subboard_stop();
        return false;
    }
    s_sim.configured = true;
    s_sim.owner = pthread_self();
    s_sim.owner_valid = true;
    s_sim.product_state = config->product_state;
    s_sim.event_head = 0;
    s_sim.event_count = 0;
    s_sim.sense_head = 0;
    s_sim.sense_count = 0;
    s_sim.invalidate_pending = false;
    s_sim.indicator_mode = MOSAICO_BOARD_PRODUCT_INDICATOR_OFF;
    s_sim.clock_available = config->clock != NULL;
    if (s_sim.clock_available) set_default_clock(&s_sim.clock);
    memset(&s_sim.network, 0, sizeof(s_sim.network));
    s_sim.network.state = MOSAICO_BOARD_NETWORK_OFFLINE;
    s_sim.network.time_synchronized = s_sim.clock_available &&
                                      s_sim.clock.synchronized;
    pthread_mutex_unlock(&s_sim.lock);
    return true;
}

bool mosaico_board_post_product_event(const mosaico_product_event_t *event)
{
    if (!event_is_valid(event)) return false;
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured || s_sim.event_count == SIM_EVENT_CAPACITY) {
        s_sim.dropped_events++;
        pthread_mutex_unlock(&s_sim.lock);
        return false;
    }
    size_t tail = (s_sim.event_head + s_sim.event_count) % SIM_EVENT_CAPACITY;
    s_sim.events[tail] = *event;
    s_sim.event_count++;
    pthread_mutex_unlock(&s_sim.lock);
    return true;
}

bool mosaico_board_product_post_sense(mosaico_sense_evt_t evt)
{
    if ((unsigned)evt > (unsigned)MOSAICO_SENSE_PICKUP) return false;
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured || s_sim.sense_count == SIM_EVENT_CAPACITY) {
        s_sim.dropped_events++;
        pthread_mutex_unlock(&s_sim.lock);
        return false;
    }
    size_t tail = (s_sim.sense_head + s_sim.sense_count) % SIM_EVENT_CAPACITY;
    s_sim.senses[tail] = (uint8_t)evt;
    s_sim.sense_count++;
    pthread_mutex_unlock(&s_sim.lock);
    return true;
}

bool mosaico_board_product_invalidate(uint32_t reason)
{
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured) {
        pthread_mutex_unlock(&s_sim.lock);
        return false;
    }
    if (s_sim.invalidate_pending) {
        pthread_mutex_unlock(&s_sim.lock);
        return true;
    }
    if (s_sim.event_count == SIM_EVENT_CAPACITY) {
        s_sim.dropped_events++;
        pthread_mutex_unlock(&s_sim.lock);
        return false;
    }
    mosaico_product_event_t event;
    mosaico_product_event_init(&event, MOSAICO_PRODUCT_EVENT_INVALIDATE, 0);
    event.flags = MOSAICO_PRODUCT_EVENT_FLAG_INVALIDATE_CONTENT;
    if (!mosaico_product_event_set_payload(&event, &reason, sizeof(reason))) {
        pthread_mutex_unlock(&s_sim.lock);
        return false;
    }
    size_t tail = (s_sim.event_head + s_sim.event_count) % SIM_EVENT_CAPACITY;
    s_sim.events[tail] = event;
    s_sim.event_count++;
    s_sim.invalidate_pending = true;
    pthread_mutex_unlock(&s_sim.lock);
    return true;
}

size_t mosaico_board_sim_pump_events(size_t max_events)
{
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured || !s_sim.owner_valid ||
        !pthread_equal(s_sim.owner, pthread_self())) {
        pthread_mutex_unlock(&s_sim.lock);
        return 0;
    }
    pthread_mutex_unlock(&s_sim.lock);

    size_t dispatched = 0;
    while (max_events == 0 || dispatched < max_events) {
        pthread_mutex_lock(&s_sim.lock);
        if (s_sim.sense_count != 0) {
            mosaico_sense_evt_t sense =
                    (mosaico_sense_evt_t)s_sim.senses[s_sim.sense_head];
            s_sim.sense_head = (s_sim.sense_head + 1u) % SIM_EVENT_CAPACITY;
            s_sim.sense_count--;
            pthread_mutex_unlock(&s_sim.lock);
            mosaico_rt_sense(sense);
            dispatched++;
            continue;
        }
        if (s_sim.event_count == 0) {
            pthread_mutex_unlock(&s_sim.lock);
            break;
        }
        mosaico_product_event_t event = s_sim.events[s_sim.event_head];
        s_sim.event_head = (s_sim.event_head + 1u) % SIM_EVENT_CAPACITY;
        s_sim.event_count--;
        if (event.type == MOSAICO_PRODUCT_EVENT_INVALIDATE) {
            s_sim.invalidate_pending = false;
        }
        pthread_mutex_unlock(&s_sim.lock);
        (void)mosaico_rt_product_dispatch(&event);
        dispatched++;
    }
    return dispatched;
}

size_t mosaico_board_sim_pending_events(void)
{
    pthread_mutex_lock(&s_sim.lock);
    size_t count = s_sim.event_count;
    pthread_mutex_unlock(&s_sim.lock);
    return count;
}

size_t mosaico_board_sim_dropped_events(void)
{
    pthread_mutex_lock(&s_sim.lock);
    size_t count = s_sim.dropped_events;
    pthread_mutex_unlock(&s_sim.lock);
    return count;
}

mosaico_board_network_realtime_lease_t
mosaico_board_network_realtime_lease_acquire(void)
{
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured ||
        s_sim.realtime_lease_count >= MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX) {
        pthread_mutex_unlock(&s_sim.lock);
        return MOSAICO_BOARD_NETWORK_REALTIME_LEASE_INVALID;
    }
    mosaico_board_network_realtime_lease_t lease =
        MOSAICO_BOARD_NETWORK_REALTIME_LEASE_INVALID;
    for (size_t index = 0;
         index < MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX; index++) {
        if (s_sim.realtime_lease_active[index]) continue;
        uint32_t generation =
            (s_sim.realtime_lease_generation[index] + 1u) & 0x00ffffffu;
        if (generation == 0) generation = 1;
        s_sim.realtime_lease_generation[index] = generation;
        s_sim.realtime_lease_active[index] = true;
        s_sim.realtime_lease_count++;
        lease = (generation << 8) | (uint32_t)(index + 1u);
        break;
    }
    pthread_mutex_unlock(&s_sim.lock);
    return lease;
}

bool mosaico_board_network_realtime_lease_release(
        mosaico_board_network_realtime_lease_t lease)
{
    uint32_t encoded_slot = lease & 0xffu;
    uint32_t generation = lease >> 8;
    if (encoded_slot == 0 ||
        encoded_slot > MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX ||
        generation == 0) {
        return false;
    }
    size_t index = encoded_slot - 1u;
    pthread_mutex_lock(&s_sim.lock);
    bool valid = s_sim.configured && s_sim.realtime_lease_active[index] &&
                 s_sim.realtime_lease_generation[index] == generation;
    if (valid) {
        s_sim.realtime_lease_active[index] = false;
        s_sim.realtime_lease_count--;
    }
    pthread_mutex_unlock(&s_sim.lock);
    return valid;
}

size_t mosaico_board_sim_realtime_lease_count(void)
{
    pthread_mutex_lock(&s_sim.lock);
    size_t count = s_sim.realtime_lease_count;
    pthread_mutex_unlock(&s_sim.lock);
    return count;
}

esp_err_t mosaico_board_network_session_ap_open(
        mosaico_board_network_session_ap_t *out_session)
{
    if (out_session == NULL) return ESP_ERR_INVALID_ARG;
    *out_session = MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
    pthread_mutex_lock(&s_sim.lock);
    const bool active =
        s_sim.session_ap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING ||
        s_sim.session_ap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY ||
        s_sim.session_ap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING;
    if (!s_sim.configured || active) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_sim.session_ap_generation++;
    if (s_sim.session_ap_generation == 0) s_sim.session_ap_generation++;
    memset(&s_sim.session_ap, 0, sizeof(s_sim.session_ap));
    s_sim.session_ap.state = MOSAICO_BOARD_NETWORK_SESSION_AP_READY;
    s_sim.session_ap.generation = s_sim.session_ap_generation;
    s_sim.session_ap.channel = MOSAICO_BOARD_NETWORK_SESSION_AP_CHANNEL;
    s_sim.session_ap.max_clients =
        MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS;
    snprintf(s_sim.session_ap.ssid, sizeof(s_sim.session_ap.ssid),
             "%s", "MosaicoCam-SIM0");
    snprintf(s_sim.session_ap.passphrase,
             sizeof(s_sim.session_ap.passphrase),
             "SimCam%010u", (unsigned)s_sim.session_ap_generation);
    snprintf(s_sim.session_ap.ipv4, sizeof(s_sim.session_ap.ipv4),
             "%s", "192.168.4.1");
    *out_session = s_sim.session_ap_generation;
    pthread_mutex_unlock(&s_sim.lock);
    return ESP_OK;
}

esp_err_t mosaico_board_network_portal_ap_open(
        mosaico_board_network_session_ap_t *out_session)
{
    const esp_err_t error = mosaico_board_network_session_ap_open(out_session);
    if (error == ESP_OK) {
        pthread_mutex_lock(&s_sim.lock);
        snprintf(s_sim.session_ap.ssid, sizeof(s_sim.session_ap.ssid),
                 "%s", "Mosaico-SIM0-Setup");
        pthread_mutex_unlock(&s_sim.lock);
    }
    return error;
}

esp_err_t mosaico_board_network_session_ap_snapshot(
        mosaico_board_network_session_ap_t session,
        mosaico_board_network_session_ap_snapshot_t *out)
{
    if (session == MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&s_sim.lock);
    const bool current = s_sim.configured &&
                         s_sim.session_ap.generation == session;
    if (current) *out = s_sim.session_ap;
    pthread_mutex_unlock(&s_sim.lock);
    return current ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t mosaico_board_network_session_ap_close(
        mosaico_board_network_session_ap_t session)
{
    if (session == MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID) {
        return ESP_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured || s_sim.session_ap.generation != session) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_NOT_FOUND;
    }
    s_sim.session_ap.state = MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSED;
    s_sim.session_ap.error = MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_NONE;
    s_sim.session_ap.client_count = 0;
    memset(s_sim.session_ap.passphrase, 0,
           sizeof(s_sim.session_ap.passphrase));
    pthread_mutex_unlock(&s_sim.lock);
    return ESP_OK;
}

void mosaico_board_sim_set_session_ap_client_count(uint8_t client_count)
{
    pthread_mutex_lock(&s_sim.lock);
    if (s_sim.configured &&
        s_sim.session_ap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY) {
        s_sim.session_ap.client_count =
            client_count > MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS
                ? MOSAICO_BOARD_NETWORK_SESSION_AP_MAX_CLIENTS
                : client_count;
    }
    pthread_mutex_unlock(&s_sim.lock);
}

void mosaico_board_sim_preempt_session_ap(void)
{
    pthread_mutex_lock(&s_sim.lock);
    if (s_sim.configured &&
        (s_sim.session_ap.state ==
             MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING ||
         s_sim.session_ap.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY ||
         s_sim.session_ap.state ==
             MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSING)) {
        s_sim.session_ap.state =
            MOSAICO_BOARD_NETWORK_SESSION_AP_PREEMPTED;
        s_sim.session_ap.error =
            MOSAICO_BOARD_NETWORK_SESSION_AP_ERROR_BUSY;
        s_sim.session_ap.client_count = 0;
        memset(s_sim.session_ap.passphrase, 0,
               sizeof(s_sim.session_ap.passphrase));
    }
    pthread_mutex_unlock(&s_sim.lock);
}

bool mosaico_board_product_state_save(void)
{
    pthread_mutex_lock(&s_sim.lock);
    const mosaico_board_product_state_t *state = s_sim.product_state;
    if (!s_sim.configured || state == NULL) {
        pthread_mutex_unlock(&s_sim.lock);
        return false;
    }
    memcpy(s_sim.saved_state, state->data, state->size);
    s_sim.saved_state_size = state->size;
    s_sim.saved_state_schema = state->schema_version;
    s_sim.saved_state_valid = true;
    s_sim.state_save_count++;
    pthread_mutex_unlock(&s_sim.lock);
    return true;
}

bool mosaico_board_clock_snapshot(mosaico_board_clock_snapshot_t *out)
{
    if (out == NULL) return false;
    pthread_mutex_lock(&s_sim.lock);
    bool available = s_sim.configured && s_sim.clock_available;
    if (available) *out = s_sim.clock;
    pthread_mutex_unlock(&s_sim.lock);
    return available;
}

bool mosaico_board_network_mdns_hostname(char *out, size_t capacity)
{
    if (out == NULL || capacity == 0) return false;
    out[0] = '\0';
    const char hostname[] = "mosaico-sim0";
    pthread_mutex_lock(&s_sim.lock);
    const bool available = s_sim.configured && sizeof(hostname) <= capacity;
    if (available) memcpy(out, hostname, sizeof(hostname));
    pthread_mutex_unlock(&s_sim.lock);
    return available;
}

bool mosaico_board_network_snapshot(mosaico_board_network_snapshot_t *out)
{
    if (out == NULL) return false;
    pthread_mutex_lock(&s_sim.lock);
    bool available = s_sim.configured;
    if (available) *out = s_sim.network;
    pthread_mutex_unlock(&s_sim.lock);
    return available;
}

bool mosaico_board_motion_snapshot(mosaico_board_motion_snapshot_t *out)
{
    if (out == NULL) return false;
    pthread_mutex_lock(&s_sim.lock);
    bool available = s_sim.configured && s_sim.motion.valid;
    if (s_sim.configured) *out = s_sim.motion;
    pthread_mutex_unlock(&s_sim.lock);
    return available;
}

bool mosaico_board_audio_meter_snapshot(mosaico_board_audio_meter_snapshot_t *out)
{
    if (out == NULL) return false;
    pthread_mutex_lock(&s_sim.lock);
    bool available = s_sim.configured && s_sim.meter.valid;
    if (s_sim.configured) *out = s_sim.meter;
    pthread_mutex_unlock(&s_sim.lock);
    return available;
}

bool mosaico_board_microphone_features_snapshot(
        mosaico_board_microphone_features_snapshot_t *out)
{
    if (out == NULL) return false;
    pthread_mutex_lock(&s_sim.lock);
    bool available = s_sim.configured && s_sim.microphone_features.valid;
    if (s_sim.configured) *out = s_sim.microphone_features;
    pthread_mutex_unlock(&s_sim.lock);
    return available;
}

void mosaico_board_product_mic_tap_set(
        mosaico_board_mic_tap_fn callback,
        void *user_context)
{
    pthread_mutex_lock(&s_sim.lock);
    s_sim.mic_tap_cb = callback;
    s_sim.mic_tap_ctx = callback != NULL ? user_context : NULL;
    pthread_mutex_unlock(&s_sim.lock);
}

void mosaico_board_sim_feed_mic_pcm(const int16_t *mono_pcm,
                                    size_t sample_count)
{
    if (mono_pcm == NULL || sample_count == 0) return;
    pthread_mutex_lock(&s_sim.lock);
    mosaico_board_mic_tap_fn cb = s_sim.mic_tap_cb;
    void *ctx = s_sim.mic_tap_ctx;
    pthread_mutex_unlock(&s_sim.lock);
    if (cb != NULL) {
        cb(mono_pcm, sample_count, ctx);
    }
}

void mosaico_board_sim_set_clock(const mosaico_board_clock_snapshot_t *snapshot,
                               bool available)
{
    pthread_mutex_lock(&s_sim.lock);
    s_sim.clock_available = available;
    if (snapshot != NULL) s_sim.clock = *snapshot;
    s_sim.network.time_synchronized = available && s_sim.clock.synchronized;
    pthread_mutex_unlock(&s_sim.lock);
}

void mosaico_board_sim_set_network(
        const mosaico_board_network_snapshot_t *snapshot)
{
    if (snapshot == NULL) return;
    pthread_mutex_lock(&s_sim.lock);
    s_sim.network = *snapshot;
    pthread_mutex_unlock(&s_sim.lock);
}

void mosaico_board_sim_set_motion(
        const mosaico_board_motion_snapshot_t *snapshot)
{
    if (snapshot == NULL) return;
    pthread_mutex_lock(&s_sim.lock);
    s_sim.motion = *snapshot;
    pthread_mutex_unlock(&s_sim.lock);
}

void mosaico_board_sim_set_audio_meter(
        const mosaico_board_audio_meter_snapshot_t *snapshot)
{
    if (snapshot == NULL) return;
    pthread_mutex_lock(&s_sim.lock);
    s_sim.meter = *snapshot;
    pthread_mutex_unlock(&s_sim.lock);
}

void mosaico_board_sim_set_microphone_features(
        const mosaico_board_microphone_features_snapshot_t *snapshot)
{
    if (snapshot == NULL) return;
    pthread_mutex_lock(&s_sim.lock);
    s_sim.microphone_features = *snapshot;
    pthread_mutex_unlock(&s_sim.lock);
}

bool mosaico_board_sim_seed_state(uint32_t schema_version, const void *data,
                                size_t size)
{
    if (schema_version == 0 || data == NULL || size == 0 ||
        size > MOSAICO_BOARD_PRODUCT_STATE_MAX_BYTES) {
        return false;
    }
    pthread_mutex_lock(&s_sim.lock);
    if (s_sim.configured) {
        pthread_mutex_unlock(&s_sim.lock);
        return false;
    }
    memcpy(s_sim.saved_state, data, size);
    s_sim.saved_state_size = size;
    s_sim.saved_state_schema = schema_version;
    s_sim.saved_state_valid = true;
    pthread_mutex_unlock(&s_sim.lock);
    return true;
}

bool mosaico_board_sim_saved_state(uint32_t *schema_version, void *data,
                                 size_t capacity, size_t *size)
{
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.saved_state_valid || size == NULL ||
        (data != NULL && capacity < s_sim.saved_state_size)) {
        pthread_mutex_unlock(&s_sim.lock);
        return false;
    }
    if (data != NULL) memcpy(data, s_sim.saved_state, s_sim.saved_state_size);
    *size = s_sim.saved_state_size;
    if (schema_version != NULL) *schema_version = s_sim.saved_state_schema;
    pthread_mutex_unlock(&s_sim.lock);
    return true;
}

size_t mosaico_board_sim_state_save_count(void)
{
    pthread_mutex_lock(&s_sim.lock);
    size_t count = s_sim.state_save_count;
    pthread_mutex_unlock(&s_sim.lock);
    return count;
}

esp_err_t mosaico_board_play_product_pcm(const int16_t *mono_pcm,
                                       size_t sample_count)
{
    if (mono_pcm == NULL || sample_count == 0 ||
        sample_count > MOSAICO_BOARD_PRODUCT_PCM_MAX_SAMPLES) {
        return ESP_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured || s_sim.product_audio_open) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t result = s_sim.pcm_result;
    if (result == ESP_OK) {
        memcpy(s_sim.last_pcm, mono_pcm, sample_count * sizeof(*mono_pcm));
        s_sim.last_pcm_samples = sample_count;
        s_sim.pcm_chunk_count++;
        s_sim.pcm_total_samples += sample_count;
    }
    pthread_mutex_unlock(&s_sim.lock);
    return result;
}

esp_err_t mosaico_board_play_ui_cue_pcm(const int16_t *mono_pcm,
                                      size_t sample_count)
{
    if (mono_pcm == NULL || sample_count == 0) return ESP_ERR_INVALID_ARG;
    return ESP_OK;
}

esp_err_t mosaico_board_product_audio_stream_open(
        mosaico_board_product_audio_stream_t *out_stream)
{
    if (out_stream == NULL) return ESP_ERR_INVALID_ARG;
    *out_stream = MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID;
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured || s_sim.product_audio_open) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_sim.product_audio_open_result != ESP_OK) {
        esp_err_t result = s_sim.product_audio_open_result;
        pthread_mutex_unlock(&s_sim.lock);
        return result;
    }
    uint32_t generation =
            (s_sim.product_audio_generation + 1u) & 0x00ffffffu;
    if (generation == 0) generation = 1;
    s_sim.product_audio_generation = generation;
    s_sim.product_audio_handle = (generation << 8) | UINT32_C(1);
    s_sim.product_audio_open = true;
    s_sim.product_audio_queued_periods = 0;
    s_sim.product_audio_underruns = 0;
    s_sim.product_audio_preemptions = 0;
    s_sim.product_audio_state = s_sim.product_audio_focus_available
            ? MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING
            : MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED;
    *out_stream = s_sim.product_audio_handle;
    pthread_mutex_unlock(&s_sim.lock);
    return ESP_OK;
}

esp_err_t mosaico_board_product_audio_stream_write(
        mosaico_board_product_audio_stream_t stream,
        const int16_t *mono_pcm,
        size_t sample_count,
        uint32_t timeout_ms)
{
    if (stream == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID || mono_pcm == NULL ||
        sample_count != MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES ||
        timeout_ms > MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_WRITE_TIMEOUT_MAX_MS) {
        return ESP_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured || !s_sim.product_audio_open ||
        s_sim.product_audio_handle != stream ||
        !s_sim.product_audio_focus_available) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_sim.product_audio_queued_periods >=
            MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_QUEUE_PERIODS) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_TIMEOUT;
    }
    memcpy(s_sim.product_audio_last_pcm, mono_pcm,
           sizeof(s_sim.product_audio_last_pcm));
    s_sim.product_audio_queued_periods++;
    if (s_sim.product_audio_queued_periods >=
            MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIME_PERIODS) {
        s_sim.product_audio_state = MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PLAYING;
    }
    pthread_mutex_unlock(&s_sim.lock);
    return ESP_OK;
}

bool mosaico_board_product_audio_stream_snapshot(
        mosaico_board_product_audio_stream_t stream,
        mosaico_board_product_audio_stream_snapshot_t *out)
{
    if (stream == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID || out == NULL) {
        return false;
    }
    pthread_mutex_lock(&s_sim.lock);
    bool valid = s_sim.configured && s_sim.product_audio_open &&
                 s_sim.product_audio_handle == stream;
    if (valid) {
        *out = (mosaico_board_product_audio_stream_snapshot_t) {
            .valid = true,
            .state = s_sim.product_audio_state,
            .queued_samples = (uint16_t)(
                    s_sim.product_audio_queued_periods *
                    MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES),
            .underruns = s_sim.product_audio_underruns,
            .preemptions = s_sim.product_audio_preemptions,
        };
    }
    pthread_mutex_unlock(&s_sim.lock);
    return valid;
}

esp_err_t mosaico_board_product_audio_stream_close(
        mosaico_board_product_audio_stream_t stream)
{
    if (stream == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID) {
        return ESP_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&s_sim.lock);
    if (!s_sim.configured || !s_sim.product_audio_open ||
        s_sim.product_audio_handle != stream) {
        pthread_mutex_unlock(&s_sim.lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_sim.product_audio_open = false;
    s_sim.product_audio_handle = MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID;
    s_sim.product_audio_queued_periods = 0;
    s_sim.product_audio_state = MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING;
    pthread_mutex_unlock(&s_sim.lock);
    return ESP_OK;
}

void mosaico_board_sim_set_product_audio_open_result(esp_err_t result)
{
    pthread_mutex_lock(&s_sim.lock);
    s_sim.product_audio_open_result = result;
    pthread_mutex_unlock(&s_sim.lock);
}

void mosaico_board_sim_set_product_audio_focus(bool available)
{
    pthread_mutex_lock(&s_sim.lock);
    bool previous = s_sim.product_audio_focus_available;
    s_sim.product_audio_focus_available = available;
    if (s_sim.product_audio_open && !available) {
        if (previous && s_sim.product_audio_state !=
                MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED) {
            s_sim.product_audio_preemptions++;
            s_sim.product_audio_queued_periods = 0;
        }
        s_sim.product_audio_state =
                MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED;
    } else if (s_sim.product_audio_open && available && !previous) {
        s_sim.product_audio_state = MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING;
    }
    pthread_mutex_unlock(&s_sim.lock);
}

size_t mosaico_board_sim_product_audio_queued_samples(void)
{
    pthread_mutex_lock(&s_sim.lock);
    size_t samples = s_sim.product_audio_queued_periods *
                     MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES;
    pthread_mutex_unlock(&s_sim.lock);
    return samples;
}

size_t mosaico_board_sim_drain_product_audio(size_t sample_count)
{
    size_t requested_periods = sample_count /
            MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES;
    pthread_mutex_lock(&s_sim.lock);
    size_t drained_periods = requested_periods;
    if (!s_sim.product_audio_open || !s_sim.product_audio_focus_available) {
        drained_periods = 0;
    } else if (drained_periods > s_sim.product_audio_queued_periods) {
        drained_periods = s_sim.product_audio_queued_periods;
    }
    s_sim.product_audio_queued_periods -= drained_periods;
    if (s_sim.product_audio_open && s_sim.product_audio_focus_available &&
        requested_periods > drained_periods) {
        s_sim.product_audio_underruns++;
        s_sim.product_audio_state = MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING;
    }
    pthread_mutex_unlock(&s_sim.lock);
    return drained_periods * MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES;
}

void mosaico_board_sim_set_pcm_result(esp_err_t result)
{
    pthread_mutex_lock(&s_sim.lock);
    s_sim.pcm_result = result;
    pthread_mutex_unlock(&s_sim.lock);
}

size_t mosaico_board_sim_pcm_chunk_count(void)
{
    pthread_mutex_lock(&s_sim.lock);
    size_t count = s_sim.pcm_chunk_count;
    pthread_mutex_unlock(&s_sim.lock);
    return count;
}

size_t mosaico_board_sim_pcm_total_samples(void)
{
    pthread_mutex_lock(&s_sim.lock);
    size_t count = s_sim.pcm_total_samples;
    pthread_mutex_unlock(&s_sim.lock);
    return count;
}

size_t mosaico_board_sim_last_pcm(int16_t *samples, size_t capacity)
{
    pthread_mutex_lock(&s_sim.lock);
    size_t count = s_sim.last_pcm_samples;
    if (samples == NULL) {
        /* Query-only call. */
    } else if (capacity >= count) {
        memcpy(samples, s_sim.last_pcm, count * sizeof(*samples));
    } else if (count != 0) {
        count = 0;
    }
    pthread_mutex_unlock(&s_sim.lock);
    return count;
}

void mosaico_board_set_factory_reset_prepare_cb(
        mosaico_board_factory_reset_prepare_fn cb,
        void *user_context)
{
    (void)cb;
    (void)user_context;
}

void mosaico_board_wifi_scan_tap_set(
        const mosaico_board_wifi_scan_tap_t *tap,
        void *user_context)
{
    (void)tap;
    (void)user_context;
}
