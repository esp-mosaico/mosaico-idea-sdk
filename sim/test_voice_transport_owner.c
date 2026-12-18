/* Real transport owner, deterministic SDK boundaries. Resource assertions
 * detect double destruction, reusing consumed handles and early callback free. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "test_sdk.h"
#include "mosaico_voice_transport.h"

struct esp_mcp_s { unsigned serial; };
static unsigned allocations;
static bool fail_allocation;
static int64_t now_us;
static esp_err_t create_error, tools_error, init_error, register_error;
static esp_err_t start_error, deinit_error, mcp_destroy_error, operation_error;
static bool init_internal_deinit;
static bool internal_deinit_call;
static bool chat_live, event_live;
static bool sdk_owns_mcp;
static esp_mcp_t *sdk_mcp;
static esp_mcp_t *live_mcp;
static unsigned mcp_created, mcp_destroyed, chat_created, chat_destroyed;
static unsigned tools_registered, register_calls, unregister_calls, deinit_calls;
static uint32_t audio_generation;
static int last_mode;
static const uint8_t *last_audio;
static size_t last_audio_size;
static const char *last_prompt;
static char trace[256];
static unsigned trace_size;
static char callback_ctx, tools_ctx, event_instance;
static mosaico_voice_transport_t *owner;

static void record(char event)
{
    assert(trace_size < sizeof(trace) - 1);
    trace[trace_size++] = event;
    trace[trace_size] = '\0';
}

void *heap_caps_calloc(size_t n, size_t size, unsigned caps)
{
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (fail_allocation) return NULL;
    void *p = calloc(n, size);
    assert(p != NULL);
    allocations++;
    return p;
}

void heap_caps_free(void *p)
{
    if (p == NULL) return;
    assert(allocations > 0 && !chat_live && !event_live && live_mcp == NULL);
    allocations--;
    free(p);
}

int64_t esp_timer_get_time(void) { return now_us; }
const char *esp_err_to_name(esp_err_t err) { (void)err; return "fake SDK error"; }
void esp_log_level_set(const char *tag, int level)
{
    assert(strcmp(tag, "ESP_XIAOZHI_CHAT") == 0 || strcmp(tag, "ESP_XIAOZHI_MCP") == 0);
    assert(level == ESP_LOG_INFO);
}

esp_err_t esp_mcp_create(esp_mcp_t **out)
{
    assert(out != NULL && *out == NULL && live_mcp == NULL);
    record('M');
    if (create_error != ESP_OK) return create_error;
    live_mcp = calloc(1, sizeof(*live_mcp));
    assert(live_mcp != NULL);
    live_mcp->serial = ++mcp_created;
    *out = live_mcp;
    return ESP_OK;
}

esp_err_t esp_mcp_destroy(esp_mcp_t *mcp)
{
    assert(mcp != NULL && mcp == live_mcp && !chat_live);
    record('m');
    mcp_destroyed++;
    live_mcp = NULL;
    free(mcp);
    return mcp_destroy_error;
}

static esp_err_t register_tools(struct esp_mcp_s *mcp, void *ctx)
{
    assert(mcp == live_mcp && ctx == &tools_ctx && !chat_live);
    record('T');
    tools_registered++;
    return tools_error;
}

static void audio_callback(const uint8_t *data, int len, void *ctx)
{
    (void)data; (void)len;
    assert(ctx == &callback_ctx);
}

static void chat_callback(esp_xiaozhi_chat_event_t event, void *data, void *ctx)
{
    (void)event; (void)data;
    assert(ctx == &callback_ctx);
}

static void transport_callback(void *ctx, esp_event_base_t base, int32_t event, void *data)
{
    (void)base; (void)event; (void)data;
    assert(ctx == &callback_ctx);
}

static void check_handle(esp_xiaozhi_chat_handle_t handle)
{
    assert(handle == 100u + chat_created && chat_live);
    assert(sdk_mcp == live_mcp && live_mcp != NULL);
}

esp_err_t esp_xiaozhi_chat_init(esp_xiaozhi_chat_config_t *config,
        esp_xiaozhi_chat_handle_t *handle)
{
    assert(!chat_live && config->audio_type == 42 && handle != NULL);
    assert(config->audio_callback == audio_callback);
    assert(config->event_callback == chat_callback);
    assert(config->audio_callback_ctx == &callback_ctx);
    assert(config->event_callback_ctx == &callback_ctx);
    assert(config->mcp_engine == live_mcp);
    assert(config->has_mqtt_config != config->has_websocket_config);
    sdk_owns_mcp = config->owns_mcp_engine;
    sdk_mcp = config->mcp_engine;
    *handle = 0;
    record('I');
    if (init_error != ESP_OK && !init_internal_deinit) return init_error;
    chat_created++;
    chat_live = true;
    if (init_internal_deinit) {
        /* Model the pinned SDK's register-instance failure: init internally
         * consumes chat and optionally MCP, then returns the original error. */
        internal_deinit_call = true;
        (void)esp_xiaozhi_chat_deinit(100u + chat_created);
        internal_deinit_call = false;
        return init_error;
    }
    assert(!sdk_owns_mcp); /* The transport owner keeps unambiguous ownership. */
    *handle = 100u + chat_created;
    return ESP_OK;
}

esp_err_t esp_xiaozhi_chat_deinit(esp_xiaozhi_chat_handle_t handle)
{
    check_handle(handle);
    assert(!event_live); /* Session close and handler removal precede teardown. */
    record('D');
    deinit_calls++;
    now_us += 80000; /* Retry is paced from completion of a blocking attempt. */
    if (deinit_error == ESP_ERR_TIMEOUT) return deinit_error;
    chat_live = false;
    chat_destroyed++;
    if (sdk_owns_mcp) (void)esp_mcp_destroy(sdk_mcp);
    if (internal_deinit_call) assert(!event_live);
    return deinit_error;
}

esp_err_t esp_xiaozhi_chat_start(esp_xiaozhi_chat_handle_t handle)
{
    check_handle(handle);
    assert(event_live);
    record('S');
    return start_error;
}

esp_err_t esp_event_handler_instance_register(esp_event_base_t base, int32_t event,
        esp_event_handler_t handler, void *ctx, esp_event_handler_instance_t *instance)
{
    assert(strcmp(base, ESP_XIAOZHI_CHAT_EVENTS) == 0 && event == ESP_EVENT_ANY_ID);
    assert(handler == transport_callback && ctx == &callback_ctx && !event_live);
    assert(chat_live);
    register_calls++;
    record('R');
    if (register_error != ESP_OK) return register_error;
    event_live = true;
    *instance = &event_instance;
    return ESP_OK;
}

esp_err_t esp_event_handler_instance_unregister(esp_event_base_t base,
        int32_t event, esp_event_handler_instance_t instance)
{
    assert(strcmp(base, ESP_XIAOZHI_CHAT_EVENTS) == 0 && event == ESP_EVENT_ANY_ID);
    assert(instance == &event_instance && event_live && chat_live);
    unregister_calls++;
    event_live = false;
    record('U');
    return ESP_OK;
}

esp_err_t esp_xiaozhi_chat_open_audio_channel(esp_xiaozhi_chat_handle_t handle,
        const esp_xiaozhi_chat_audio_t *audio, char *message, size_t message_len)
{
    check_handle(handle);
    assert(strcmp(audio->format, "opus") == 0 && audio->channels == 1);
    assert(audio->sample_rate == 16000 && audio->frame_duration == 60);
    assert(message == NULL && message_len == 0);
    record('O');
    if (operation_error != ESP_ERR_NOT_FINISHED) audio_generation++;
    return operation_error;
}

esp_err_t esp_xiaozhi_chat_close_audio_channel(esp_xiaozhi_chat_handle_t handle)
{
    check_handle(handle);
    record('C');
    return operation_error;
}

uint32_t esp_xiaozhi_chat_get_audio_session_generation(esp_xiaozhi_chat_handle_t handle)
{
    check_handle(handle);
    return audio_generation;
}

esp_err_t esp_xiaozhi_chat_send_audio_data(esp_xiaozhi_chat_handle_t handle,
        const char *data, size_t data_len)
{
    check_handle(handle);
    last_audio = (const uint8_t *)data;
    last_audio_size = data_len;
    record('A');
    return operation_error;
}

esp_err_t esp_xiaozhi_chat_send_start_listening(esp_xiaozhi_chat_handle_t handle, int mode)
{
    check_handle(handle);
    last_mode = mode;
    record('L');
    return operation_error;
}

esp_err_t esp_xiaozhi_chat_send_wake_word(esp_xiaozhi_chat_handle_t handle,
        const char *text)
{
    check_handle(handle);
    last_prompt = text;
    record('W');
    return operation_error;
}

esp_err_t esp_xiaozhi_chat_send_stop_listening(esp_xiaozhi_chat_handle_t handle)
{
    check_handle(handle);
    record('E');
    return operation_error;
}

esp_err_t esp_xiaozhi_chat_send_abort_speaking(esp_xiaozhi_chat_handle_t handle,
        esp_xiaozhi_chat_abort_speaking_reason_t reason)
{
    check_handle(handle);
    assert(reason == ESP_XIAOZHI_CHAT_ABORT_SPEAKING_REASON_WAKE_WORD_DETECTED);
    record('B');
    return operation_error;
}

static mosaico_voice_transport_config_t config(void)
{
    return (mosaico_voice_transport_config_t) {
        .audio_callback = audio_callback, .chat_callback = chat_callback,
        .transport_callback = transport_callback, .callback_ctx = &callback_ctx,
        .register_mcp_tools = register_tools, .mcp_ctx = &tools_ctx,
        .sample_rate_hz = 16000, .frame_ms = 60,
    };
}

static void setup(void)
{
    assert(allocations == 0 && live_mcp == NULL && !event_live && !chat_live);
    fail_allocation = init_internal_deinit = internal_deinit_call = false;
    create_error = tools_error = init_error = register_error = ESP_OK;
    start_error = deinit_error = mcp_destroy_error = operation_error = ESP_OK;
    mcp_created = mcp_destroyed = chat_created = chat_destroyed = 0;
    tools_registered = register_calls = unregister_calls = deinit_calls = 0;
    trace_size = 0; trace[0] = '\0';
    audio_generation = 0;
    now_us = 1000;
    mosaico_voice_transport_config_t cfg = config();
    assert(mosaico_voice_transport_create(&cfg, &owner) == ESP_OK);
}

static void teardown(void)
{
    assert(mosaico_voice_transport_destroy(owner) == ESP_OK);
    owner = NULL;
    assert(allocations == 0 && live_mcp == NULL && !event_live && !chat_live);
    assert(mcp_created == mcp_destroyed && chat_created == chat_destroyed);
}

static void test_create_and_empty_operations(void)
{
    mosaico_voice_transport_config_t cfg = config();
    assert(mosaico_voice_transport_create(NULL, &owner) == ESP_ERR_INVALID_ARG);
    assert(owner == NULL);
    assert(mosaico_voice_transport_create(&cfg, NULL) == ESP_ERR_INVALID_ARG);
    fail_allocation = true;
    assert(mosaico_voice_transport_create(&cfg, &owner) == ESP_ERR_NO_MEM);
    assert(owner == NULL && allocations == 0);
    setup();
    assert(!mosaico_voice_transport_exists(owner));
    assert(mosaico_voice_transport_audio_generation(owner) == 0);
    assert(mosaico_voice_transport_open_audio(owner) == ESP_ERR_INVALID_STATE);
    assert(mosaico_voice_transport_close_audio(owner) == ESP_ERR_INVALID_STATE);
    assert(mosaico_voice_transport_send_audio(owner, NULL, 0) == ESP_ERR_INVALID_STATE);
    assert(mosaico_voice_transport_start_listening(owner, false) == ESP_ERR_INVALID_STATE);
    assert(mosaico_voice_transport_stop_listening(owner) == ESP_ERR_INVALID_STATE);
    assert(mosaico_voice_transport_abort_response(owner) == ESP_ERR_INVALID_STATE);
    assert(mosaico_voice_transport_poll_cleanup(owner, now_us));
    mosaico_voice_transport_disconnect(owner, now_us);
    teardown();
    assert(mosaico_voice_transport_destroy(NULL) == ESP_OK);
}

static void test_failures_before_chat_publication(void)
{
    for (unsigned failure = 0; failure < 4; failure++) {
        setup();
        if (failure == 0) create_error = ESP_ERR_NO_MEM;
        if (failure == 1) tools_error = ESP_FAIL;
        if (failure == 2) init_error = ESP_ERR_NO_MEM;
        if (failure == 3) {
            init_error = ESP_ERR_INVALID_STATE;
            init_internal_deinit = true;
            deinit_error = ESP_FAIL; /* SDK consumed chat despite its error. */
        }
        assert(mosaico_voice_transport_connect(owner, true, false) != ESP_OK);
        assert(!mosaico_voice_transport_exists(owner));
        assert(live_mcp == NULL && mcp_created == mcp_destroyed);
        assert(register_calls == 0 && unregister_calls == 0);
        if (failure == 3) {
            assert(deinit_calls == 1 && mcp_destroyed == 1 && !sdk_owns_mcp);
            assert(strcmp(trace, "MTIDm") == 0);
        }
        create_error = tools_error = init_error = deinit_error = ESP_OK;
        init_internal_deinit = false;
        unsigned previous_tools = tools_registered;
        assert(mosaico_voice_transport_connect(owner, false, true) == ESP_OK);
        assert(tools_registered == previous_tools + 1);
        assert(mosaico_voice_transport_close_audio(owner) == ESP_OK);
        mosaico_voice_transport_disconnect(owner, now_us);
        teardown();
    }
}

static void test_late_connect_failure_and_cleanup_order(void)
{
    for (unsigned failure = 0; failure < 2; failure++) {
        setup();
        if (failure == 0) register_error = ESP_FAIL;
        else start_error = ESP_FAIL;
        assert(mosaico_voice_transport_connect(owner, true, false) == ESP_FAIL);
        assert(mosaico_voice_transport_exists(owner) && live_mcp != NULL);
        assert(mosaico_voice_transport_destroy(owner) == ESP_ERR_INVALID_STATE);
        assert(mosaico_voice_transport_close_audio(owner) == ESP_OK);
        mosaico_voice_transport_disconnect(owner, now_us);
        assert(strcmp(trace, failure == 0 ? "MTIRCDm" : "MTIRSCUDm") == 0);
        assert(unregister_calls == failure);
        mosaico_voice_transport_disconnect(owner, now_us);
        assert(deinit_calls == 1 && mcp_destroyed == 1);
        teardown();
    }
}

static void test_timeout_retains_callbacks_mcp_and_retry_deadline(void)
{
    setup();
    assert(mosaico_voice_transport_connect(owner, true, false) == ESP_OK);
    assert(mosaico_voice_transport_close_audio(owner) == ESP_OK);
    deinit_error = ESP_ERR_TIMEOUT;
    mosaico_voice_transport_disconnect(owner, now_us);
    assert(mosaico_voice_transport_cleanup_pending(owner));
    assert(mosaico_voice_transport_exists(owner) && live_mcp != NULL);
    assert(mcp_destroyed == 0 && chat_destroyed == 0 && unregister_calls == 1);
    assert(mosaico_voice_transport_destroy(owner) == ESP_ERR_INVALID_STATE);
    assert(mosaico_voice_transport_connect(owner, true, false) == ESP_ERR_INVALID_STATE);
    unsigned calls = deinit_calls;
    now_us += 249999;
    assert(!mosaico_voice_transport_poll_cleanup(owner, now_us));
    mosaico_voice_transport_disconnect(owner, now_us);
    assert(deinit_calls == calls && unregister_calls == 1 && mcp_created == 1);
    now_us++;
    assert(!mosaico_voice_transport_poll_cleanup(owner, now_us));
    assert(deinit_calls == calls + 1 && live_mcp != NULL);
    /* Repeated timeout holds the same MCP engine and re-arms from completion. */
    now_us += 250000;
    deinit_error = ESP_FAIL;
    assert(mosaico_voice_transport_poll_cleanup(owner, now_us));
    assert(!mosaico_voice_transport_cleanup_pending(owner));
    assert(!mosaico_voice_transport_exists(owner));
    assert(mcp_destroyed == 1 && chat_destroyed == 1);
    calls = deinit_calls;
    assert(mosaico_voice_transport_poll_cleanup(owner, now_us + 1000000));
    mosaico_voice_transport_disconnect(owner, now_us + 1000000);
    assert(deinit_calls == calls);
    deinit_error = ESP_OK;
    assert(mosaico_voice_transport_connect(owner, false, true) == ESP_OK);
    assert(mcp_created == 2 && tools_registered == 2);
    mosaico_voice_transport_disconnect(owner, now_us);
    teardown();
}

static void test_sdk_operations_keep_values_and_error_semantics(void)
{
    setup();
    assert(mosaico_voice_transport_connect(owner, true, false) == ESP_OK);
    assert(strcmp(trace, "MTIRS") == 0);
    assert(mosaico_voice_transport_open_audio(owner) == ESP_OK);
    assert(mosaico_voice_transport_audio_generation(owner) == 1);
    operation_error = ESP_ERR_NOT_FINISHED;
    assert(mosaico_voice_transport_open_audio(owner) == ESP_ERR_NOT_FINISHED);
    assert(mosaico_voice_transport_audio_generation(owner) == 1);
    operation_error = ESP_OK;
    assert(mosaico_voice_transport_start_listening(owner, false) == ESP_OK);
    assert(last_mode == ESP_XIAOZHI_CHAT_LISTENING_MODE_MANUAL);
    assert(mosaico_voice_transport_start_listening(owner, true) == ESP_OK);
    assert(last_mode == ESP_XIAOZHI_CHAT_LISTENING_MODE_REALTIME);
    const char *prompt = "printer alert";
    const size_t audio_before = last_audio_size;
    assert(mosaico_voice_transport_send_prompt(owner, NULL) == ESP_ERR_INVALID_ARG);
    assert(mosaico_voice_transport_send_prompt(owner, "") == ESP_ERR_INVALID_ARG);
    assert(mosaico_voice_transport_send_prompt(owner, prompt) == ESP_OK);
    assert(last_prompt == prompt && last_audio_size == audio_before);
    const uint8_t packet[] = { 0x12, 0x34, 0x00, 0xff };
    assert(mosaico_voice_transport_send_audio(owner, packet, sizeof(packet)) == ESP_OK);
    assert(last_audio == packet && last_audio_size == sizeof(packet));
    operation_error = ESP_FAIL;
    assert(mosaico_voice_transport_send_prompt(owner, prompt) == ESP_FAIL);
    assert(mosaico_voice_transport_send_audio(owner, packet, sizeof(packet)) == ESP_FAIL);
    assert(mosaico_voice_transport_start_listening(owner, false) == ESP_FAIL);
    assert(mosaico_voice_transport_stop_listening(owner) == ESP_FAIL);
    assert(mosaico_voice_transport_abort_response(owner) == ESP_FAIL);
    assert(mosaico_voice_transport_close_audio(owner) == ESP_FAIL);
    /* MCP destroy errors consume the resource too and must not be retried. */
    mcp_destroy_error = ESP_FAIL;
    mosaico_voice_transport_disconnect(owner, now_us);
    assert(mcp_destroyed == 1);
    mosaico_voice_transport_disconnect(owner, now_us);
    assert(mcp_destroyed == 1);
    teardown();
}

int main(void)
{
    test_create_and_empty_operations();
    test_failures_before_chat_publication();
    test_late_connect_failure_and_cleanup_order();
    test_timeout_retains_callbacks_mcp_and_retry_deadline();
    test_sdk_operations_keep_values_and_error_semantics();
    puts("Transport owner: 5 production-C scenario groups passed");
    return 0;
}
