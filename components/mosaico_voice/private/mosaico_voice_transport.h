/* SDK resource owner. All calls are serialized by the session task; SDK
 * callbacks retain their original delivery contexts and only publish mailboxes. */
#pragma once

#include "mosaico_voice.h"
#include "esp_event.h"
#include "esp_xiaozhi_chat.h"

typedef struct mosaico_voice_transport mosaico_voice_transport_t;

typedef struct {
    esp_xiaozhi_chat_audio_callback_t audio_callback;
    esp_xiaozhi_chat_event_callback_t chat_callback;
    esp_event_handler_t transport_callback;
    void *callback_ctx;
    mosaico_voice_mcp_register_tools_cb_t register_mcp_tools;
    void *mcp_ctx;
    uint32_t sample_rate_hz;
    uint32_t frame_ms;
} mosaico_voice_transport_config_t;

/* Borrowed callback contexts remain valid through final cleanup. Creation
 * starts no SDK work. Destroy refuses live or pending SDK resources so a
 * timeout can never free callback state indirectly. NULL destruction is safe. */
esp_err_t mosaico_voice_transport_create(
        const mosaico_voice_transport_config_t *config,
        mosaico_voice_transport_t **out);
esp_err_t mosaico_voice_transport_destroy(mosaico_voice_transport_t *transport);

/* The owner retains MCP ownership, including after successful SDK init. SDK
 * init may internally deinit on failure, so handing it MCP ownership before
 * init succeeds would make error cleanup ambiguous. A connect error after
 * chat creation leaves that chat for the caller's normal close transaction. */
esp_err_t mosaico_voice_transport_connect(mosaico_voice_transport_t *transport,
        bool use_mqtt, bool use_websocket);
bool mosaico_voice_transport_exists(const mosaico_voice_transport_t *transport);

/* The coordinator closes audio before disconnect, preserving callback/session
 * fencing before handler removal and SDK teardown. A timeout retains chat and
 * MCP together; retry is paced internally and never consumes a handle twice.
 * Other SDK deinit errors mean destruction completed and are not retried. */
void mosaico_voice_transport_disconnect(mosaico_voice_transport_t *transport,
        int64_t now_us);
bool mosaico_voice_transport_cleanup_pending(
        const mosaico_voice_transport_t *transport);
bool mosaico_voice_transport_poll_cleanup(mosaico_voice_transport_t *transport,
        int64_t now_us);

esp_err_t mosaico_voice_transport_open_audio(mosaico_voice_transport_t *transport);
esp_err_t mosaico_voice_transport_close_audio(mosaico_voice_transport_t *transport);
uint32_t mosaico_voice_transport_audio_generation(
        const mosaico_voice_transport_t *transport);
esp_err_t mosaico_voice_transport_send_audio(mosaico_voice_transport_t *transport,
        const uint8_t *data, size_t size);
esp_err_t mosaico_voice_transport_start_listening(
        mosaico_voice_transport_t *transport, bool realtime);
/* Submit a bounded text turn through XiaoZhi's listen/detect message. */
esp_err_t mosaico_voice_transport_send_prompt(
        mosaico_voice_transport_t *transport, const char *utf8_text);
esp_err_t mosaico_voice_transport_stop_listening(mosaico_voice_transport_t *transport);
esp_err_t mosaico_voice_transport_abort_response(mosaico_voice_transport_t *transport);
