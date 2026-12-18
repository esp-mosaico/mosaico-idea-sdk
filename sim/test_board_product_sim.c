#include <assert.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "mosaico_board_product_sim.h"
#include "mosaico_runtime_board.h"

typedef struct {
    uint32_t value;
    uint32_t revision;
} fixture_state_t;

static size_t s_dispatched;
static mosaico_product_event_t s_last_event;
static size_t s_sensed;
static mosaico_sense_evt_t s_last_sense;

bool mosaico_rt_product_dispatch(const mosaico_product_event_t *event)
{
    assert(event != NULL);
    s_last_event = *event;
    s_dispatched++;
    return true;
}

void mosaico_rt_sense(mosaico_sense_evt_t evt)
{
    s_last_sense = evt;
    s_sensed++;
}

static bool migrate_state(uint32_t stored_schema, const void *stored_data,
                          size_t stored_size, void *current_data,
                          size_t current_size, void *context)
{
    (void)context;
    if (stored_schema != 1 || stored_size != sizeof(uint32_t) ||
        current_size != sizeof(fixture_state_t)) {
        return false;
    }
    fixture_state_t *state = current_data;
    memcpy(&state->value, stored_data, sizeof(state->value));
    state->revision = 2;
    return true;
}

static bool validate_state(const void *data, size_t size, void *context)
{
    (void)context;
    const fixture_state_t *state = data;
    return size == sizeof(*state) && state->revision == 2 &&
           state->value <= 100;
}

static mosaico_product_descriptor_t make_product(void)
{
    static const mosaico_theme_t themes[] = {
        {
            .key = "sim",
            .zh = "sim",
            .en = "sim",
            .tag_zh = "sim",
            .tag_en = "sim",
        },
    };
    static const mosaico_mode_t modes[] = {
        {.zh = "home", .en = "home", .styles = 1},
    };
    static const mosaico_content_adapter_t adapter = {
        .id = "sim-board-test",
        .version = "1.0.0",
        .themes = themes,
        .theme_count = 1,
        .modes = modes,
        .mode_count = 1,
    };
    mosaico_product_descriptor_t product;
    mosaico_product_descriptor_from_legacy(&product, &adapter);
    return product;
}

static bool portal_handler(mosaico_board_portal_request_t *request, void *context)
{
    (void)request;
    (void)context;
    return false;
}

static void test_portal_validation(void)
{
    const char *reason = "stale";
    assert(mosaico_board_portal_config_validate(NULL, &reason));
    assert(reason == NULL);

    mosaico_board_portal_config_t portal = {0};
    assert(mosaico_board_portal_config_validate(&portal, &reason));
    assert(reason == NULL);

    portal.ap_ssid_prefix = "A123456789";
    assert(mosaico_board_portal_config_validate(&portal, &reason));
    portal.ap_ssid_prefix = "";
    assert(!mosaico_board_portal_config_validate(&portal, &reason));
    assert(reason != NULL);
    portal.ap_ssid_prefix = "A1234567890";
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    portal.ap_ssid_prefix = "bad_name";
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    const char non_ascii_prefix[] = {(char)0xc3, (char)0xa9, '\0'};
    portal.ap_ssid_prefix = non_ascii_prefix;
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    portal = (mosaico_board_portal_config_t) {
        .content_encoding = "gzip",
    };
    assert(!mosaico_board_portal_config_validate(&portal, NULL));

    /* A station page needs the product's routes and a plain path. */
    portal = (mosaico_board_portal_config_t) {.station_home = "/esp-claw"};
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    portal.handle_request = portal_handler;
    assert(mosaico_board_portal_config_validate(&portal, NULL));
    static const char too_long[] =
        "/0123456789012345678901234567890123456789012345678901234567890123";
    const char *invalid_homes[] = {"", "/", "esp-claw", "/a b", "/a\"b", "/a?x=1",
                                   too_long};
    for (size_t i = 0; i < sizeof(invalid_homes) / sizeof(invalid_homes[0]); i++) {
        portal.station_home = invalid_homes[i];
        assert(!mosaico_board_portal_config_validate(&portal, NULL));
    }
    portal.station_home = too_long + 1;      /* 64 characters with a leading digit */
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    char longest[65];
    memset(longest, 'a', 64);
    longest[0] = '/';
    longest[64] = '\0';
    portal.station_home = longest;
    assert(mosaico_board_portal_config_validate(&portal, NULL));

    static const uint8_t html[] = "<html></html>";
    portal = (mosaico_board_portal_config_t) {
        .ap_ssid_prefix = "Product-1",
        .html = html,
        .html_size = sizeof(html) - 1u,
        .content_encoding = "gzip",
        .request_body_limit = MOSAICO_BOARD_PORTAL_BODY_MAX_BYTES,
        .response_limit = MOSAICO_BOARD_PORTAL_RESPONSE_MAX_BYTES,
    };
    assert(mosaico_board_portal_config_validate(&portal, &reason));
    assert(reason == NULL);

    portal.html = NULL;
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    portal.html = html;
    portal.html_size = 0;
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    portal.html_size = (size_t)INT_MAX + 1u;
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    portal.html_size = sizeof(html) - 1u;
    portal.content_encoding = "identity";
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    portal.content_encoding = NULL;
    portal.request_body_limit = MOSAICO_BOARD_PORTAL_BODY_MAX_BYTES + 1u;
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
    portal.request_body_limit = 0;
    portal.response_limit = MOSAICO_BOARD_PORTAL_RESPONSE_MAX_BYTES + 1u;
    assert(!mosaico_board_portal_config_validate(&portal, NULL));
}

static void *foreign_thread(void *context)
{
    size_t *pumped = context;
    *pumped = mosaico_board_sim_pump_events(0);
    mosaico_product_event_t event;
    mosaico_product_event_init(&event, MOSAICO_PRODUCT_EVENT_NETWORK, 17);
    assert(mosaico_board_post_product_event(&event));
    return NULL;
}

int main(void)
{
    test_portal_validation();
    mosaico_board_sim_reset();
    assert(!mosaico_board_sim_is_configured());
    assert(mosaico_board_sim_indicator_mode() ==
           MOSAICO_BOARD_PRODUCT_INDICATOR_OFF);
    assert(!mosaico_board_product_indicator_set(
            MOSAICO_BOARD_PRODUCT_INDICATOR_ON));

    uint32_t old_value = 42;
    assert(mosaico_board_sim_seed_state(1, &old_value, sizeof(old_value)));
    fixture_state_t state = {0};
    const fixture_state_t defaults = {.value = 7, .revision = 2};
    const mosaico_board_product_state_t state_config = {
        .schema_version = 2,
        .data = &state,
        .size = sizeof(state),
        .defaults = &defaults,
        .migrate = migrate_state,
        .validate = validate_state,
    };
    const mosaico_board_clock_config_t clock_config = {
        .timezone = "UTC0",
    };
    mosaico_product_descriptor_t product = make_product();
    mosaico_board_config_t config = MOSAICO_BOARD_CONFIG_INIT(&product);
    config.clock = &clock_config;
    config.product_state = &state_config;
    const mosaico_board_portal_config_t invalid_portal = {
        .ap_ssid_prefix = "bad_name",
    };
    config.portal = &invalid_portal;
    assert(!mosaico_board_start_ex(&config));
    assert(!mosaico_board_sim_is_configured());
    config.portal = NULL;
    assert(mosaico_board_start_ex(&config));
    assert(mosaico_board_sim_is_configured());
    assert(mosaico_board_product_indicator_set(
            MOSAICO_BOARD_PRODUCT_INDICATOR_BLINK_FAST));
    assert(mosaico_board_sim_indicator_mode() ==
           MOSAICO_BOARD_PRODUCT_INDICATOR_BLINK_FAST);
    assert(!mosaico_board_product_indicator_set(
            (mosaico_board_product_indicator_mode_t)
                (MOSAICO_BOARD_PRODUCT_INDICATOR_BLINK_FAST + 1)));
    assert(state.value == 42 && state.revision == 2);
    assert(!mosaico_board_start_ex(&config));

    mosaico_board_clock_snapshot_t clock;
    assert(mosaico_board_clock_snapshot(&clock));
    assert(clock.synchronized && clock.unix_time == (time_t)1704067200);
    mosaico_board_network_snapshot_t network;
    assert(mosaico_board_network_snapshot(&network));
    assert(network.state == MOSAICO_BOARD_NETWORK_OFFLINE);

    mosaico_board_network_session_ap_t session =
        MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID;
    assert(mosaico_board_network_session_ap_open(&session) == ESP_OK);
    assert(session != MOSAICO_BOARD_NETWORK_SESSION_AP_INVALID);
    mosaico_board_network_session_ap_snapshot_t session_snapshot;
    assert(mosaico_board_network_session_ap_snapshot(
               session, &session_snapshot) == ESP_OK);
    assert(session_snapshot.state ==
           MOSAICO_BOARD_NETWORK_SESSION_AP_READY);
    assert(session_snapshot.channel ==
           MOSAICO_BOARD_NETWORK_SESSION_AP_CHANNEL);
    assert(strcmp(session_snapshot.ssid, "MosaicoCam-SIM0") == 0);
    assert(strcmp(session_snapshot.ipv4, "192.168.4.1") == 0);
    assert(strlen(session_snapshot.passphrase) ==
           MOSAICO_BOARD_NETWORK_SESSION_AP_PASSPHRASE_BYTES);
    char first_passphrase[
        MOSAICO_BOARD_NETWORK_SESSION_AP_PASSPHRASE_BYTES + 1u];
    memcpy(first_passphrase, session_snapshot.passphrase,
           sizeof(first_passphrase));
    mosaico_board_network_session_ap_t duplicate;
    assert(mosaico_board_network_session_ap_open(&duplicate) ==
           ESP_ERR_INVALID_STATE);
    mosaico_board_sim_set_session_ap_client_count(7);
    assert(mosaico_board_network_session_ap_snapshot(
               session, &session_snapshot) == ESP_OK);
    assert(session_snapshot.client_count == 1);
    mosaico_board_sim_preempt_session_ap();
    assert(mosaico_board_network_session_ap_snapshot(
               session, &session_snapshot) == ESP_OK);
    assert(session_snapshot.state ==
           MOSAICO_BOARD_NETWORK_SESSION_AP_PREEMPTED);
    assert(session_snapshot.passphrase[0] == '\0');
    assert(mosaico_board_network_session_ap_close(session) == ESP_OK);
    assert(mosaico_board_network_session_ap_close(session) == ESP_OK);
    assert(mosaico_board_network_session_ap_snapshot(
               session, &session_snapshot) == ESP_OK);
    assert(session_snapshot.state ==
           MOSAICO_BOARD_NETWORK_SESSION_AP_CLOSED);
    mosaico_board_network_session_ap_t replacement;
    assert(mosaico_board_network_session_ap_open(&replacement) == ESP_OK);
    assert(replacement != session);
    assert(mosaico_board_network_session_ap_snapshot(
               replacement, &session_snapshot) == ESP_OK);
    assert(strcmp(first_passphrase, session_snapshot.passphrase) != 0);
    assert(mosaico_board_network_session_ap_snapshot(
               session, &session_snapshot) == ESP_ERR_NOT_FOUND);
    assert(mosaico_board_network_session_ap_close(replacement) == ESP_OK);

    assert(mosaico_board_network_snapshot(&network));
    const mosaico_board_network_state_t before_portal = network.state;
    mosaico_board_network_session_ap_t configuration_session;
    assert(mosaico_board_network_portal_ap_open(&configuration_session) == ESP_OK);
    assert(mosaico_board_network_session_ap_snapshot(
               configuration_session, &session_snapshot) == ESP_OK);
    assert(session_snapshot.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY);
    assert(strstr(session_snapshot.ssid, "-Setup") != NULL);
    assert(mosaico_board_network_snapshot(&network));
    assert(network.state == before_portal);
    assert(mosaico_board_network_portal_ap_open(&duplicate) == ESP_ERR_INVALID_STATE);
    assert(mosaico_board_network_session_ap_close(configuration_session) == ESP_OK);
    assert(mosaico_board_network_session_ap_snapshot(
               configuration_session, &session_snapshot) == ESP_OK);
    assert(session_snapshot.passphrase[0] == '\0');


    mosaico_board_motion_snapshot_t motion;
    assert(!mosaico_board_motion_snapshot(&motion));
    motion = (mosaico_board_motion_snapshot_t) {
        .valid = true,
        .timestamp_ms = 123,
        .acceleration_z_g = 1.0f,
    };
    mosaico_board_sim_set_motion(&motion);
    memset(&motion, 0, sizeof(motion));
    assert(mosaico_board_motion_snapshot(&motion));
    assert(motion.timestamp_ms == 123);

    mosaico_board_microphone_features_snapshot_t microphone_features;
    assert(!mosaico_board_microphone_features_snapshot(&microphone_features));
    const mosaico_board_microphone_features_snapshot_t feature_fixture = {
        .valid = true,
        .channel_count = MOSAICO_BOARD_MICROPHONE_CHANNELS,
        .timestamp_ms = 321,
        .sequence = 7,
        .microphone_rms_pcm = {100, 200},
        .microphone_peak_pcm = {300, 400},
        .reference_rms_pcm = 50,
    };
    mosaico_board_sim_set_microphone_features(&feature_fixture);
    memset(&microphone_features, 0, sizeof(microphone_features));
    assert(mosaico_board_microphone_features_snapshot(&microphone_features));
    assert(memcmp(&microphone_features, &feature_fixture,
                  sizeof(microphone_features)) == 0);

    mosaico_board_network_realtime_lease_t
        leases[MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX];
    for (size_t index = 0;
         index < MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX; index++) {
        leases[index] = mosaico_board_network_realtime_lease_acquire();
        assert(leases[index] != MOSAICO_BOARD_NETWORK_REALTIME_LEASE_INVALID);
    }
    assert(mosaico_board_sim_realtime_lease_count() ==
           MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX);
    assert(mosaico_board_network_realtime_lease_acquire() ==
           MOSAICO_BOARD_NETWORK_REALTIME_LEASE_INVALID);
    mosaico_board_network_realtime_lease_t stale = leases[0];
    assert(mosaico_board_network_realtime_lease_release(stale));
    assert(!mosaico_board_network_realtime_lease_release(stale));
    leases[0] = mosaico_board_network_realtime_lease_acquire();
    assert(leases[0] != stale);
    assert(!mosaico_board_network_realtime_lease_release(stale));
    for (size_t index = 0;
         index < MOSAICO_BOARD_NETWORK_REALTIME_LEASE_MAX; index++) {
        assert(mosaico_board_network_realtime_lease_release(leases[index]));
    }
    assert(mosaico_board_sim_realtime_lease_count() == 0);

    pthread_t worker;
    size_t foreign_pumped = 99;
    assert(pthread_create(&worker, NULL, foreign_thread, &foreign_pumped) == 0);
    assert(pthread_join(worker, NULL) == 0);
    assert(foreign_pumped == 0);
    assert(mosaico_board_sim_pending_events() == 1);
    assert(mosaico_board_product_invalidate(0x1234));
    assert(mosaico_board_product_invalidate(0x5678));
    assert(mosaico_board_sim_pending_events() == 2);
    assert(mosaico_board_sim_pump_events(1) == 1);
    assert(s_dispatched == 1 &&
           s_last_event.type == MOSAICO_PRODUCT_EVENT_NETWORK);
    assert(mosaico_board_sim_pump_events(0) == 1);
    assert(s_dispatched == 2 &&
           s_last_event.type == MOSAICO_PRODUCT_EVENT_INVALIDATE);

    assert(!mosaico_board_product_post_sense(
            (mosaico_sense_evt_t)(MOSAICO_SENSE_PICKUP + 1)));
    assert(mosaico_board_product_post_sense(MOSAICO_SENSE_BLOW));
    assert(mosaico_board_product_post_sense(MOSAICO_SENSE_PICKUP));
    mosaico_product_event_t sense_epoch_event;
    mosaico_product_event_init(&sense_epoch_event, MOSAICO_PRODUCT_EVENT_NETWORK,
                             18);
    assert(mosaico_board_post_product_event(&sense_epoch_event));
    /* Queued senses drain ahead of queued product events within one pump
     * budget so classified input stays ahead of slower model refreshes. */
    assert(mosaico_board_sim_pump_events(1) == 1);
    assert(s_sensed == 1 && s_last_sense == MOSAICO_SENSE_BLOW);
    assert(mosaico_board_sim_pump_events(0) == 2);
    assert(s_sensed == 2 && s_last_sense == MOSAICO_SENSE_PICKUP);
    assert(s_dispatched == 3 &&
           s_last_event.type == MOSAICO_PRODUCT_EVENT_NETWORK);

    int16_t pcm[] = {1, -2, 3, -4};
    assert(mosaico_board_play_product_pcm(NULL, 1) == ESP_ERR_INVALID_ARG);
    assert(mosaico_board_play_product_pcm(pcm, 4) == ESP_OK);
    assert(mosaico_board_sim_pcm_chunk_count() == 1);
    assert(mosaico_board_sim_pcm_total_samples() == 4);
    int16_t observed[4] = {0};
    assert(mosaico_board_sim_last_pcm(observed, 4) == 4);
    assert(memcmp(observed, pcm, sizeof(pcm)) == 0);
    mosaico_board_sim_set_pcm_result(ESP_ERR_INVALID_STATE);
    assert(mosaico_board_play_product_pcm(pcm, 4) == ESP_ERR_INVALID_STATE);
    assert(mosaico_board_sim_pcm_chunk_count() == 1);

    mosaico_board_product_audio_stream_t stream =
            MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID;
    assert(mosaico_board_product_audio_stream_open(NULL) == ESP_ERR_INVALID_ARG);
    mosaico_board_sim_set_product_audio_open_result(ESP_ERR_NO_MEM);
    assert(mosaico_board_product_audio_stream_open(&stream) == ESP_ERR_NO_MEM);
    assert(stream == MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID);
    mosaico_board_sim_set_product_audio_open_result(ESP_OK);
    assert(mosaico_board_product_audio_stream_open(&stream) == ESP_OK);
    assert(stream != MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID);
    mosaico_board_product_audio_stream_t first_stream = stream;
    mosaico_board_product_audio_stream_t second_stream =
            MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID;
    assert(mosaico_board_product_audio_stream_open(&second_stream) ==
           ESP_ERR_INVALID_STATE);
    assert(mosaico_board_play_product_pcm(pcm, 4) == ESP_ERR_INVALID_STATE);

    int16_t period[MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES];
    for (size_t index = 0;
         index < MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES; index++) {
        period[index] = (int16_t)index;
    }
    assert(mosaico_board_product_audio_stream_write(
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_INVALID, period,
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES, 0) ==
           ESP_ERR_INVALID_ARG);
    assert(mosaico_board_product_audio_stream_write(
                   stream, NULL,
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES, 0) ==
           ESP_ERR_INVALID_ARG);
    assert(mosaico_board_product_audio_stream_write(
                   stream, period,
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES - 1u, 0) ==
           ESP_ERR_INVALID_ARG);
    assert(mosaico_board_product_audio_stream_write(
                   stream, period,
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES,
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_WRITE_TIMEOUT_MAX_MS + 1u) ==
           ESP_ERR_INVALID_ARG);
    for (size_t index = 0;
         index < MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_QUEUE_PERIODS; index++) {
        assert(mosaico_board_product_audio_stream_write(
                       stream, period,
                       MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES, 0) ==
               ESP_OK);
    }
    mosaico_board_product_audio_stream_snapshot_t stream_snapshot;
    assert(mosaico_board_product_audio_stream_snapshot(stream,
                                                      &stream_snapshot));
    assert(stream_snapshot.valid);
    assert(stream_snapshot.state ==
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PLAYING);
    assert(stream_snapshot.queued_samples ==
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_QUEUE_SAMPLES);
    mosaico_board_sim_set_product_audio_focus(true);
    assert(mosaico_board_product_audio_stream_snapshot(stream,
                                                      &stream_snapshot));
    assert(stream_snapshot.state ==
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PLAYING);
    assert(stream_snapshot.preemptions == 0);
    assert(mosaico_board_product_audio_stream_write(
                   stream, period,
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES, 0) ==
           ESP_ERR_TIMEOUT);
    assert(mosaico_board_sim_drain_product_audio(
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES) ==
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES);
    assert(mosaico_board_sim_product_audio_queued_samples() ==
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_QUEUE_SAMPLES -
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES);

    mosaico_board_sim_set_product_audio_focus(false);
    mosaico_board_sim_set_product_audio_focus(false);
    assert(mosaico_board_sim_product_audio_queued_samples() == 0);
    assert(mosaico_board_product_audio_stream_snapshot(stream,
                                                      &stream_snapshot));
    assert(stream_snapshot.state ==
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_SUSPENDED);
    assert(stream_snapshot.preemptions == 1);
    assert(mosaico_board_product_audio_stream_write(
                   stream, period,
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES, 0) ==
           ESP_ERR_INVALID_STATE);
    mosaico_board_sim_set_product_audio_focus(true);
    assert(mosaico_board_product_audio_stream_snapshot(stream,
                                                      &stream_snapshot));
    assert(stream_snapshot.state ==
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING);
    for (size_t index = 0;
         index < MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIME_PERIODS; index++) {
        assert(mosaico_board_product_audio_stream_write(
                       stream, period,
                       MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES, 0) ==
               ESP_OK);
    }
    assert(mosaico_board_sim_drain_product_audio(
                   (MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIME_PERIODS + 1u) *
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES) ==
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIME_PERIODS *
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES);
    assert(mosaico_board_product_audio_stream_snapshot(stream,
                                                      &stream_snapshot));
    assert(stream_snapshot.state ==
           MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PRIMING);
    assert(stream_snapshot.underruns == 1);

    assert(mosaico_board_product_audio_stream_close(stream) == ESP_OK);
    assert(!mosaico_board_product_audio_stream_snapshot(stream,
                                                       &stream_snapshot));
    assert(mosaico_board_product_audio_stream_write(
                   stream, period,
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES, 0) ==
           ESP_ERR_INVALID_STATE);
    assert(mosaico_board_product_audio_stream_close(stream) ==
           ESP_ERR_INVALID_STATE);
    assert(mosaico_board_product_audio_stream_open(&stream) == ESP_OK);
    assert(stream != first_stream);
    assert(mosaico_board_product_audio_stream_write(
                   first_stream, period,
                   MOSAICO_BOARD_PRODUCT_AUDIO_STREAM_PERIOD_SAMPLES, 0) ==
           ESP_ERR_INVALID_STATE);
    assert(mosaico_board_product_audio_stream_close(stream) == ESP_OK);

    state.value = 99;
    assert(mosaico_board_product_state_save());
    assert(mosaico_board_sim_state_save_count() == 1);
    fixture_state_t saved = {0};
    uint32_t saved_schema = 0;
    size_t saved_size = 0;
    assert(mosaico_board_sim_saved_state(&saved_schema, &saved, sizeof(saved),
                                       &saved_size));
    assert(saved_schema == 2 && saved_size == sizeof(saved));
    assert(saved.value == 99 && saved.revision == 2);

    puts("sim board product services PASS");
    return 0;
}
