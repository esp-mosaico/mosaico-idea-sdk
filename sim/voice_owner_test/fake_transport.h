/* voice_transport_owner (test_voice_transport_owner.c): the XiaoZhi chat SDK
 * and event loop, for the SDK owner's partial-failure and timeout paths. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_TIMEOUT 0x107
#define ESP_ERR_NOT_FINISHED 0x10c
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 4
#define ESP_LOG_INFO 3
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGE(tag, ...) ((void)(tag))
typedef const char *esp_event_base_t;
typedef void (*esp_event_handler_t)(void *, esp_event_base_t, int32_t, void *);
typedef void *esp_event_handler_instance_t;
#define ESP_EVENT_ANY_ID -1
#define ESP_XIAOZHI_CHAT_EVENTS "chat_events"
typedef struct esp_mcp_s esp_mcp_t;
typedef uint32_t esp_xiaozhi_chat_handle_t;
typedef int esp_xiaozhi_chat_event_t;
typedef void (*esp_xiaozhi_chat_audio_callback_t)(const uint8_t *, int, void *);
typedef void (*esp_xiaozhi_chat_event_callback_t)(esp_xiaozhi_chat_event_t, void *, void *);
typedef struct {
    int audio_type;
    esp_xiaozhi_chat_audio_callback_t audio_callback;
    esp_xiaozhi_chat_event_callback_t event_callback;
    void *audio_callback_ctx;
    void *event_callback_ctx;
    esp_mcp_t *mcp_engine;
    bool owns_mcp_engine;
    bool has_mqtt_config;
    bool has_websocket_config;
} esp_xiaozhi_chat_config_t;
#define ESP_XIAOZHI_CHAT_DEFAULT_CONFIG() { .audio_type = 42 }
typedef struct {
    const char *format;
    int sample_rate;
    int channels;
    int frame_duration;
} esp_xiaozhi_chat_audio_t;
#define ESP_XIAOZHI_CHAT_LISTENING_MODE_REALTIME 1
#define ESP_XIAOZHI_CHAT_LISTENING_MODE_MANUAL 2
typedef enum {
    ESP_XIAOZHI_CHAT_ABORT_SPEAKING_REASON_WAKE_WORD_DETECTED = 7,
} esp_xiaozhi_chat_abort_speaking_reason_t;
void *heap_caps_calloc(size_t n, size_t size, unsigned caps);
void heap_caps_free(void *p);
int64_t esp_timer_get_time(void);
const char *esp_err_to_name(esp_err_t err);
void esp_log_level_set(const char *tag, int level);
esp_err_t esp_mcp_create(esp_mcp_t **out);
esp_err_t esp_mcp_destroy(esp_mcp_t *mcp);
esp_err_t esp_xiaozhi_chat_init(esp_xiaozhi_chat_config_t *config,
        esp_xiaozhi_chat_handle_t *handle);
esp_err_t esp_xiaozhi_chat_deinit(esp_xiaozhi_chat_handle_t handle);
esp_err_t esp_xiaozhi_chat_start(esp_xiaozhi_chat_handle_t handle);
esp_err_t esp_event_handler_instance_register(esp_event_base_t base, int32_t event,
        esp_event_handler_t handler, void *ctx, esp_event_handler_instance_t *instance);
esp_err_t esp_event_handler_instance_unregister(esp_event_base_t base,
        int32_t event, esp_event_handler_instance_t instance);
esp_err_t esp_xiaozhi_chat_open_audio_channel(esp_xiaozhi_chat_handle_t handle,
        const esp_xiaozhi_chat_audio_t *audio, char *message, size_t message_len);
esp_err_t esp_xiaozhi_chat_close_audio_channel(esp_xiaozhi_chat_handle_t handle);
uint32_t esp_xiaozhi_chat_get_audio_session_generation(esp_xiaozhi_chat_handle_t handle);
esp_err_t esp_xiaozhi_chat_send_audio_data(esp_xiaozhi_chat_handle_t handle,
        const char *data, size_t data_len);
esp_err_t esp_xiaozhi_chat_send_wake_word(esp_xiaozhi_chat_handle_t handle,
        const char *text);
esp_err_t esp_xiaozhi_chat_send_start_listening(esp_xiaozhi_chat_handle_t handle, int mode);
esp_err_t esp_xiaozhi_chat_send_stop_listening(esp_xiaozhi_chat_handle_t handle);
esp_err_t esp_xiaozhi_chat_send_abort_speaking(esp_xiaozhi_chat_handle_t handle,
        esp_xiaozhi_chat_abort_speaking_reason_t reason);
