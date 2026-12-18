#include "mosaico_voice_provision.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_xiaozhi_info.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "nvs.h"
#include "mosaico_voice_identity.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

static const char *TAG = "voice_provision";

/* esp_http_client_perform() wait windows before the activation request gives
 * up; the vendored XiaoZhi info request uses the same bound. */
#define MOSAICO_XIAOZHI_HTTP_EAGAIN_LIMIT 3u
#define VOICE_ACTIVATION_URL_CAPACITY 384u
#define VOICE_CONFIG_TTL_US (6LL * 60LL * 60LL * 1000LL * 1000LL)

/* Only the protocol owner resolves, resets or updates this transport cache.
 * Snapshot readers use the separate lock and never access owner-only state. */
static struct {
    bool config_cached;
    bool cached_use_mqtt;
    bool cached_use_websocket;
    bool activation_completed_pending_transport;
    int64_t config_refresh_due_us;
    uint32_t activation_retry_ms;
} s_cache;
static int64_t s_activation_failure_log_due_us;
static portMUX_TYPE s_binding_lock = portMUX_INITIALIZER_UNLOCKED;
static mosaico_voice_binding_snapshot_t s_binding_snapshot = {
    .state = MOSAICO_VOICE_BINDING_UNAVAILABLE,
};

void mosaico_voice_binding_publish(mosaico_voice_binding_state_t state,
                                  const char *code, const char *message)
{
    mosaico_voice_binding_snapshot_t next = {
        .state = state,
    };
    if (code != NULL) {
        snprintf(next.code, sizeof(next.code), "%s", code);
    }
    if (message != NULL) {
        snprintf(next.message, sizeof(next.message), "%s", message);
    }

    portENTER_CRITICAL(&s_binding_lock);
    if (s_binding_snapshot.state == next.state &&
            memcmp(s_binding_snapshot.code, next.code, sizeof(next.code)) == 0 &&
            memcmp(s_binding_snapshot.message, next.message,
                   sizeof(next.message)) == 0) {
        portEXIT_CRITICAL(&s_binding_lock);
        return;
    }
    next.generation = s_binding_snapshot.generation + 1u;
    if (next.generation == 0) {
        next.generation = 1;
    }
    s_binding_snapshot = next;
    portEXIT_CRITICAL(&s_binding_lock);
}

void mosaico_voice_binding_transition(mosaico_voice_binding_state_t state)
{
    mosaico_voice_binding_snapshot_t current;
    mosaico_voice_binding_snapshot(&current);
    mosaico_voice_binding_publish(state, NULL, current.message);
}

bool mosaico_voice_binding_is_ready(void)
{
    bool ready;
    portENTER_CRITICAL(&s_binding_lock);
    ready = s_binding_snapshot.state == MOSAICO_VOICE_BINDING_READY;
    portEXIT_CRITICAL(&s_binding_lock);
    return ready;
}

void mosaico_voice_binding_mark_error(void)
{
    if (!mosaico_voice_binding_is_ready()) {
        mosaico_voice_binding_transition(MOSAICO_VOICE_BINDING_ERROR);
    }
}

void mosaico_voice_binding_snapshot(mosaico_voice_binding_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_binding_lock);
    *snapshot = s_binding_snapshot;
    portEXIT_CRITICAL(&s_binding_lock);
}

static esp_err_t voice_ensure_board_uuid(void)
{
    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open("board", NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }

    char uuid[37] = {0};
    size_t uuid_len = sizeof(uuid);
    err = nvs_get_str(nvs, "uuid", uuid, &uuid_len);
    if (err == ESP_ERR_NVS_NOT_FOUND || (err == ESP_OK && uuid[0] == '\0')) {
        uint8_t raw[16];
        esp_fill_random(raw, sizeof(raw));
        raw[6] = (raw[6] & 0x0fu) | 0x40u;
        raw[8] = (raw[8] & 0x3fu) | 0x80u;
        snprintf(uuid, sizeof(uuid),
                 "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                 raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6], raw[7],
                 raw[8], raw[9], raw[10], raw[11], raw[12], raw[13], raw[14], raw[15]);
        err = nvs_set_str(nvs, "uuid", uuid);
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
    }
    nvs_close(nvs);
    return err;
}

typedef struct {
    char uuid[37];
    char mac_address[18];
} voice_device_identity_t;

typedef enum {
    VOICE_ACTIVATION_COMPLETE = 0,
    VOICE_ACTIVATION_WAITING,
} voice_activation_result_t;

static esp_err_t voice_read_device_identity(voice_device_identity_t *identity)
{
    if (identity == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(identity, 0, sizeof(*identity));

    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open("board", NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        return err;
    }
    size_t uuid_len = sizeof(identity->uuid);
    err = nvs_get_str(nvs, "uuid", identity->uuid, &uuid_len);
    nvs_close(nvs);
    if (err != ESP_OK) {
        return err;
    }
    if (identity->uuid[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t mac[MOSAICO_XIAOZHI_MAC_SIZE] = {0};
    err = mosaico_voice_read_xiaozhi_mac(mac);
    if (err != ESP_OK) {
        return err;
    }
    snprintf(identity->mac_address, sizeof(identity->mac_address),
             "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return ESP_OK;
}

static esp_err_t voice_build_activation_url(char *url, size_t capacity)
{
    static const char suffix[] = "/activate";
    if (url == NULL || capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    const char *base = CONFIG_XIAOZHI_OTA_URL;
    /* Kconfig supplies a terminated string literal. Bound the destination
     * separately; its capacity is not the source object's readable size. */
    size_t base_len = strlen(base);
    if (base_len >= capacity) {
        return ESP_ERR_INVALID_SIZE;
    }
    while (base_len > 0 && base[base_len - 1u] == '/') {
        base_len--;
    }
    if (base_len + sizeof(suffix) > capacity) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(url, base, base_len);
    memcpy(url + base_len, suffix, sizeof(suffix));
    if (strncasecmp(url, "https://", 8) != 0) {
        memset(url, 0, capacity);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

static esp_err_t voice_activation_http_event(esp_http_client_event_t *event)
{
    /* The activation endpoint needs only its status code. Consume response
     * events without retaining or printing potentially sensitive content. */
    (void)event;
    return ESP_OK;
}

static void voice_activation_log_failure(esp_err_t err, int http_status)
{
    const int64_t now = esp_timer_get_time();
    if (s_activation_failure_log_due_us != 0 &&
        now < s_activation_failure_log_due_us) {
        return;
    }
    s_activation_failure_log_due_us = now + 30 * 1000 * 1000;
    /* Do not print the endpoint, response body, device identifiers, pairing
     * code, or challenge. The transport result is enough for field diagnosis. */
    ESP_LOGW(TAG, "XiaoZhi activation request failed: err=%s http=%d",
             esp_err_to_name(err), http_status);
}

static esp_err_t voice_activate_v1(const voice_device_identity_t *identity,
                                   voice_activation_result_t *result)
{
    if (identity == NULL || result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *result = VOICE_ACTIVATION_WAITING;

    char url[VOICE_ACTIVATION_URL_CAPACITY] = {0};
    esp_err_t err = voice_build_activation_url(url, sizeof(url));
    if (err != ESP_OK) {
        voice_activation_log_failure(err, 0);
        return err;
    }

    const esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = CONFIG_XIAOZHI_INFO_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .event_handler = voice_activation_http_event,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        voice_activation_log_failure(ESP_ERR_NO_MEM, 0);
        return ESP_ERR_NO_MEM;
    }

    err = esp_http_client_set_header(client, "Activation-Version", "1");
    if (err == ESP_OK) {
        err = esp_http_client_set_header(client, "Device-Id",
                                         identity->mac_address);
    }
    if (err == ESP_OK) {
        err = esp_http_client_set_header(client, "Client-Id", identity->uuid);
    }
    if (err == ESP_OK) {
        err = esp_http_client_set_header(client, "User-Agent",
                                         CONFIG_IDF_TARGET);
    }
    if (err == ESP_OK) {
        /* Match the locale used by the pinned esp_xiaozhi board-info JSON. */
        err = esp_http_client_set_header(client, "Accept-Language", "zh-CN");
    }
    if (err == ESP_OK) {
        err = esp_http_client_set_header(client, "Content-Type",
                                         "application/json");
    }
    if (err == ESP_OK) {
        err = esp_http_client_set_post_field(client, "{}", 2);
    }
    unsigned eagain_count = 0u;
    while (err == ESP_OK) {
        err = esp_http_client_perform(client);
        if (err != ESP_ERR_HTTP_EAGAIN) {
            break;
        }
        if (++eagain_count >= MOSAICO_XIAOZHI_HTTP_EAGAIN_LIMIT) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        err = ESP_OK;
    }

    int status = err == ESP_OK ? esp_http_client_get_status_code(client) : 0;
    esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        voice_activation_log_failure(err, 0);
        return err;
    }
    if (status == 200) {
        s_activation_failure_log_due_us = 0;
        *result = VOICE_ACTIVATION_COMPLETE;
        return ESP_OK;
    }
    if (status == 202) {
        s_activation_failure_log_due_us = 0;
        *result = VOICE_ACTIVATION_WAITING;
        return ESP_OK;
    }
    voice_activation_log_failure(ESP_ERR_INVALID_RESPONSE, status);
    return ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t voice_validate_secure_websocket(void)
{
    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open("websocket", NVS_READONLY, &nvs);
    if (err != ESP_OK) return err;
    char url[256] = {0};
    size_t length = sizeof(url);
    err = nvs_get_str(nvs, "url", url, &length);
    nvs_close(nvs);
    if (err != ESP_OK) return err;
    return strncasecmp(url, "wss://", 6) == 0 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}


void mosaico_voice_provision_reset(void)
{
    memset(&s_cache, 0, sizeof(s_cache));
}

void mosaico_voice_provision_transport_connected(void)
{
    s_cache.activation_completed_pending_transport = false;
}

uint32_t mosaico_voice_provision_retry_ms(void)
{
    return s_cache.activation_retry_ms;
}

esp_err_t mosaico_voice_provision_resolve(
        void (*report_activation)(const char *detail, void *ctx),
        void *status_ctx, bool *activation_wait,
        mosaico_voice_transport_selection_t *selection)
{
    *activation_wait = false;
    esp_err_t err = voice_ensure_board_uuid();
    if (err != ESP_OK) {
        mosaico_voice_binding_mark_error();
        return err;
    }

    bool use_mqtt = false;
    bool use_websocket = false;
    int64_t now = esp_timer_get_time();
    bool refresh_info = !s_cache.config_cached || now >= s_cache.config_refresh_due_us;
    if (refresh_info) {
        bool binding_was_ready = mosaico_voice_binding_is_ready();
        mosaico_voice_binding_snapshot_t previous;
        mosaico_voice_binding_snapshot(&previous);
        if (!binding_was_ready && previous.state != MOSAICO_VOICE_BINDING_ACTIVATION_REQUIRED)
            mosaico_voice_binding_transition(MOSAICO_VOICE_BINDING_CHECKING);
        esp_xiaozhi_chat_info_t info = {0};
        err = esp_xiaozhi_chat_get_info(&info);
        if (err != ESP_OK) {
            esp_xiaozhi_chat_free_info(&info);
            if (!binding_was_ready) {
                mosaico_voice_binding_transition(MOSAICO_VOICE_BINDING_ERROR);
            }
            return err;
        }

        s_cache.activation_retry_ms = 5000;
        if (info.activation_timeout_ms > 0) {
            s_cache.activation_retry_ms = (uint32_t)info.activation_timeout_ms;
            if (s_cache.activation_retry_ms < 3000) {
                s_cache.activation_retry_ms = 3000;
            } else if (s_cache.activation_retry_ms > 30000) {
                s_cache.activation_retry_ms = 30000;
            }
        }
#if CONFIG_MOSAICO_XIAOZHI_PREFER_WEBSOCKET
        use_websocket = info.has_websocket_config;
        if (!use_websocket) {
#if CONFIG_MOSAICO_XIAOZHI_ALLOW_MQTT
            use_mqtt = info.has_mqtt_config;
#endif
        }
#else
#if CONFIG_MOSAICO_XIAOZHI_ALLOW_MQTT
        use_mqtt = info.has_mqtt_config;
#endif
        use_websocket = !use_mqtt && info.has_websocket_config;
#endif

        bool activation_required = info.has_activation_code ||
                                   info.has_activation_challenge;
        if (activation_required) {
            s_cache.activation_completed_pending_transport = false;
            const char *activation_code = info.has_activation_code &&
                    info.activation_code != NULL ? info.activation_code : "";
            const char *activation_message = info.activation_message != NULL ?
                    info.activation_message : "";
            mosaico_voice_binding_publish(MOSAICO_VOICE_BINDING_ACTIVATION_REQUIRED,
                                  activation_code, activation_message);
            report_activation(
                         activation_code[0] != '\0' ? activation_code :
                         activation_message[0] != '\0' ? activation_message :
                         "请完成 AI 小智绑定", status_ctx);

            voice_device_identity_t identity;
            err = voice_read_device_identity(&identity);
            if (err != ESP_OK) {
                mosaico_voice_binding_publish(MOSAICO_VOICE_BINDING_ERROR, NULL, activation_message);
                *activation_wait = true;
                esp_xiaozhi_chat_free_info(&info);
                return err;
            }

            voice_activation_result_t activation_result;
            err = voice_activate_v1(&identity, &activation_result);
            if (err != ESP_OK) {
                mosaico_voice_binding_publish(MOSAICO_VOICE_BINDING_ERROR, NULL, activation_message);
                *activation_wait = true;
                esp_xiaozhi_chat_free_info(&info);
                return err;
            }
            if (activation_result == VOICE_ACTIVATION_WAITING) {
                *activation_wait = true;
                esp_xiaozhi_chat_free_info(&info);
                return ESP_ERR_NOT_FINISHED;
            }

            /* A consumed activation code cannot be used again. */
            s_cache.activation_completed_pending_transport = true;
            mosaico_voice_binding_publish(MOSAICO_VOICE_BINDING_CHECKING,
                                  NULL, activation_message);
            if (!use_mqtt && !use_websocket) {
                *activation_wait = true;
                esp_xiaozhi_chat_free_info(&info);
                return ESP_ERR_NOT_FOUND;
            }
        }

        if (!use_mqtt && !use_websocket) {
            if (s_cache.activation_completed_pending_transport) {
                mosaico_voice_binding_transition(MOSAICO_VOICE_BINDING_CHECKING);
                *activation_wait = true;
                esp_xiaozhi_chat_free_info(&info);
                return ESP_ERR_NOT_FOUND;
            }
            mosaico_voice_binding_mark_error();
            esp_xiaozhi_chat_free_info(&info);
            return ESP_ERR_NOT_FOUND;
        }
        s_cache.cached_use_mqtt = use_mqtt;
        s_cache.cached_use_websocket = use_websocket;
        s_cache.config_cached = true;
        s_cache.config_refresh_due_us = now + VOICE_CONFIG_TTL_US;
        ESP_LOGI(TAG, "selected XiaoZhi %s transport (mqtt=%d websocket=%d)",
                 use_mqtt ? "MQTT+UDP" : "WebSocket",
                 info.has_mqtt_config, info.has_websocket_config);
        esp_xiaozhi_chat_free_info(&info);
    } else {
        use_mqtt = s_cache.cached_use_mqtt;
        use_websocket = s_cache.cached_use_websocket;
    }

    if (use_websocket) {
        err = voice_validate_secure_websocket();
        if (err != ESP_OK) {
            s_cache.config_cached = false;
            mosaico_voice_binding_mark_error();
            ESP_LOGE(TAG, "refusing insecure or missing XiaoZhi WebSocket URL");
            return err;
        }
    }

    *selection = (mosaico_voice_transport_selection_t) {
        .use_mqtt = use_mqtt,
        .use_websocket = use_websocket,
    };
    return ESP_OK;
}

#endif
