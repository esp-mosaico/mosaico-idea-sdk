#include "mosaico_voice_transport.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

#define VOICE_CHAT_DEINIT_RETRY_US (250LL * 1000LL)

static const char *TAG = "mosaico_voice_transport";

struct mosaico_voice_transport {
    mosaico_voice_transport_config_t config;
    esp_xiaozhi_chat_handle_t chat;
    esp_mcp_t *mcp;
    esp_event_handler_instance_t event_instance;
    bool event_registered;
    bool deinit_pending;
    int64_t deinit_retry_due_us;
};

esp_err_t mosaico_voice_transport_create(
        const mosaico_voice_transport_config_t *config,
        mosaico_voice_transport_t **out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (config == NULL || config->audio_callback == NULL ||
            config->chat_callback == NULL || config->transport_callback == NULL ||
            config->sample_rate_hz == 0 || config->frame_ms == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    mosaico_voice_transport_t *transport = heap_caps_calloc(
            1, sizeof(*transport), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (transport == NULL) return ESP_ERR_NO_MEM;
    transport->config = *config;
    *out = transport;
    return ESP_OK;
}

esp_err_t mosaico_voice_transport_destroy(mosaico_voice_transport_t *transport)
{
    if (transport == NULL) return ESP_OK;
    if (transport->chat != 0 || transport->mcp != NULL ||
            transport->event_registered || transport->deinit_pending) {
        return ESP_ERR_INVALID_STATE;
    }
    heap_caps_free(transport);
    return ESP_OK;
}

static void voice_transport_destroy_mcp(mosaico_voice_transport_t *transport)
{
    if (transport->mcp == NULL) return;
    esp_err_t err = esp_mcp_destroy(transport->mcp);
    transport->mcp = NULL;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MCP deinit: %s", esp_err_to_name(err));
    }
}

bool mosaico_voice_transport_exists(const mosaico_voice_transport_t *transport)
{
    return transport != NULL && transport->chat != 0;
}

esp_err_t mosaico_voice_transport_connect(mosaico_voice_transport_t *transport,
        bool use_mqtt, bool use_websocket)
{
    if (transport == NULL) return ESP_ERR_INVALID_ARG;
    if (transport->chat != 0 || transport->mcp != NULL ||
            transport->event_registered || transport->deinit_pending) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = esp_mcp_create(&transport->mcp);
    if (err != ESP_OK) return err;
    if (transport->config.register_mcp_tools != NULL) {
        err = transport->config.register_mcp_tools(
                transport->mcp, transport->config.mcp_ctx);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "product MCP tool registration failed: %s",
                     esp_err_to_name(err));
            voice_transport_destroy_mcp(transport);
            return err;
        }
    }
    esp_xiaozhi_chat_config_t chat_config = ESP_XIAOZHI_CHAT_DEFAULT_CONFIG();
    chat_config.audio_callback = transport->config.audio_callback;
    chat_config.event_callback = transport->config.chat_callback;
    chat_config.audio_callback_ctx = transport->config.callback_ctx;
    chat_config.event_callback_ctx = transport->config.callback_ctx;
    chat_config.mcp_engine = transport->mcp;
    /* Keep exactly one MCP owner even when chat_init internally calls deinit
     * before returning an error. TIMEOUT later retains both resources here. */
    chat_config.owns_mcp_engine = false;
#ifdef ESP_PLATFORM
    chat_config.notify_json_only = true;
#endif
    chat_config.has_mqtt_config = use_mqtt;
    chat_config.has_websocket_config = use_websocket;
    err = esp_xiaozhi_chat_init(&chat_config, &transport->chat);
    if (err != ESP_OK) {
        voice_transport_destroy_mcp(transport);
        return err;
    }
    err = esp_event_handler_instance_register(ESP_XIAOZHI_CHAT_EVENTS,
            ESP_EVENT_ANY_ID, transport->config.transport_callback,
            transport->config.callback_ctx, &transport->event_instance);
    if (err != ESP_OK) return err;
    transport->event_registered = true;
    /* The voice owner sets protocol log levels once during initialization. */
    return esp_xiaozhi_chat_start(transport->chat);
}

static bool voice_transport_try_deinit(mosaico_voice_transport_t *transport)
{
    if (transport->chat == 0) {
        transport->deinit_pending = false;
        transport->deinit_retry_due_us = 0;
        return true;
    }
    esp_err_t err = esp_xiaozhi_chat_deinit(transport->chat);
    if (err == ESP_ERR_TIMEOUT) {
        /* RX tasks and callbacks still reach chat and its borrowed MCP engine.
         * Neither resource can be destroyed until SDK teardown acknowledges. */
        transport->deinit_pending = true;
        transport->deinit_retry_due_us =
                esp_timer_get_time() + VOICE_CHAT_DEINIT_RETRY_US;
        ESP_LOGW(TAG, "chat RX task still exiting; deinit will retry");
        return false;
    }
    if (err != ESP_OK) {
        /* Every non-timeout SDK result has already consumed this handle. */
        ESP_LOGW(TAG, "chat deinit: %s", esp_err_to_name(err));
    }
    transport->chat = 0;
    transport->deinit_pending = false;
    transport->deinit_retry_due_us = 0;
    voice_transport_destroy_mcp(transport);
    return true;
}

void mosaico_voice_transport_disconnect(mosaico_voice_transport_t *transport,
        int64_t now_us)
{
    if (transport == NULL) return;
    if (transport->event_registered) {
        esp_event_handler_instance_unregister(ESP_XIAOZHI_CHAT_EVENTS,
                ESP_EVENT_ANY_ID, transport->event_instance);
        transport->event_registered = false;
        transport->event_instance = NULL;
    }
    if (transport->chat != 0 && (!transport->deinit_pending ||
            now_us >= transport->deinit_retry_due_us)) {
        (void)voice_transport_try_deinit(transport);
    }
}

bool mosaico_voice_transport_cleanup_pending(
        const mosaico_voice_transport_t *transport)
{
    return transport != NULL && transport->deinit_pending;
}

bool mosaico_voice_transport_poll_cleanup(mosaico_voice_transport_t *transport,
        int64_t now_us)
{
    if (!mosaico_voice_transport_cleanup_pending(transport)) return true;
    if (now_us < transport->deinit_retry_due_us) return false;
    return voice_transport_try_deinit(transport);
}

esp_err_t mosaico_voice_transport_open_audio(mosaico_voice_transport_t *transport)
{
    if (!mosaico_voice_transport_exists(transport)) return ESP_ERR_INVALID_STATE;
    esp_xiaozhi_chat_audio_t audio = {
        .format = "opus",
        .sample_rate = transport->config.sample_rate_hz,
        .channels = 1,
        .frame_duration = transport->config.frame_ms,
    };
    return esp_xiaozhi_chat_open_audio_channel(transport->chat, &audio, NULL, 0);
}

esp_err_t mosaico_voice_transport_close_audio(mosaico_voice_transport_t *transport)
{
    if (!mosaico_voice_transport_exists(transport)) return ESP_ERR_INVALID_STATE;
    return esp_xiaozhi_chat_close_audio_channel(transport->chat);
}

uint32_t mosaico_voice_transport_audio_generation(
        const mosaico_voice_transport_t *transport)
{
    if (!mosaico_voice_transport_exists(transport)) return 0;
    return esp_xiaozhi_chat_get_audio_session_generation(transport->chat);
}

esp_err_t mosaico_voice_transport_send_audio(mosaico_voice_transport_t *transport,
        const uint8_t *data, size_t size)
{
    if (!mosaico_voice_transport_exists(transport)) return ESP_ERR_INVALID_STATE;
    return esp_xiaozhi_chat_send_audio_data(transport->chat, (const char *)data, size);
}

esp_err_t mosaico_voice_transport_start_listening(
        mosaico_voice_transport_t *transport, bool realtime)
{
    if (!mosaico_voice_transport_exists(transport)) return ESP_ERR_INVALID_STATE;
    return esp_xiaozhi_chat_send_start_listening(transport->chat,
            realtime ? ESP_XIAOZHI_CHAT_LISTENING_MODE_REALTIME
                     : ESP_XIAOZHI_CHAT_LISTENING_MODE_MANUAL);
}

esp_err_t mosaico_voice_transport_send_prompt(
        mosaico_voice_transport_t *transport, const char *utf8_text)
{
    if (!mosaico_voice_transport_exists(transport)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (utf8_text == NULL || utf8_text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    return esp_xiaozhi_chat_send_wake_word(transport->chat, utf8_text);
}

esp_err_t mosaico_voice_transport_stop_listening(mosaico_voice_transport_t *transport)
{
    if (!mosaico_voice_transport_exists(transport)) return ESP_ERR_INVALID_STATE;
    return esp_xiaozhi_chat_send_stop_listening(transport->chat);
}

esp_err_t mosaico_voice_transport_abort_response(mosaico_voice_transport_t *transport)
{
    if (!mosaico_voice_transport_exists(transport)) return ESP_ERR_INVALID_STATE;
    return esp_xiaozhi_chat_send_abort_speaking(transport->chat,
            ESP_XIAOZHI_CHAT_ABORT_SPEAKING_REASON_WAKE_WORD_DETECTED);
}

#endif
