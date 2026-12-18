/* Owns: the ESP-Claw runtime of a product built with MOSAICO_WITH_ESP_CLAW:
 * its configuration (the `claw_app` NVS namespace), its data on the NAND
 * (claw_storage.c), the management server on port 8080 and, when Claw is the
 * selected AI provider, the agent itself.
 *
 * The management server shows secrets only as SECRET_MASK: a save that sends
 * the mask back keeps the stored value, and a change of the LLM endpoint or
 * backend without a new key clears the stored key. The Wi-Fi network belongs
 * to the board: its password goes to the board's network owner and is never
 * stored here. */
#include "esp_claw_runtime.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "app_claw.h"
#include "claw_channels.h"
#include "app_config.h"
#include "cap_im_wechat.h"
#include "claw_paths.h"
#include "claw_storage.h"
#include "claw_task.h"
#include "esp_check.h"
#include "esp_claw.h"
#include "esp_claw_http_auth.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "http_server.h"
#include "mosaico_board_product.h"
#include "mosaico_task_reaper.h"

#define SECRET_MASK "********"
/* The board's setup network, where a phone reaches the device while it is
 * being provisioned. */
#define SETUP_AP_IPV4 "192.168.4.1"

static const char *TAG = "esp_claw_runtime";

/* The stored configuration, in PSRAM (it is about 9.5 KB), under s_config_lock. */
static app_config_t *s_config;
static SemaphoreHandle_t s_config_lock;
static bool s_claw_active;
static unsigned s_unavailable;
#if MOSAICO_WITH_CLAW_WEB
static esp_timer_handle_t s_restart_timer;
static const char *s_agent = "inactive";
static unsigned s_pending;
#endif

#define SECRET(field) { offsetof(app_config_t, field), sizeof(((app_config_t *)0)->field) }
static const struct { size_t offset, size; } k_secrets[] = {
    SECRET(ap_password),
    SECRET(llm_api_key),
    SECRET(qq_app_secret),
    SECRET(feishu_app_secret),
    SECRET(tg_bot_token),
    SECRET(wechat_token),
    SECRET(search_brave_key),
    SECRET(search_tavily_key),
};

static char *secret_at(app_config_t *config, size_t index)
{
    return (char *)config + k_secrets[index].offset;
}

static app_config_t *config_alloc(void)
{
    return heap_caps_calloc(1, sizeof(app_config_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

#if MOSAICO_WITH_CLAW_WEB
/* What the management server may read: secrets masked, no Wi-Fi password. */
static esp_err_t load_config(app_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_config_lock, portMAX_DELAY);
    *config = *s_config;
    xSemaphoreGive(s_config_lock);
    for (size_t i = 0; i < sizeof(k_secrets) / sizeof(k_secrets[0]); i++) {
        char *secret = secret_at(config, i);
        if (secret[0]) strlcpy(secret, SECRET_MASK, k_secrets[i].size);
    }
    config->wifi_password[0] = '\0';
    mosaico_board_network_snapshot_t snapshot = {0};
    if (mosaico_board_network_snapshot(&snapshot))
        strlcpy(config->wifi_ssid, snapshot.ssid, sizeof(config->wifi_ssid));
    return ESP_OK;
}

#endif

/* Save a configuration from the management server or from the agent. The
 * caller's copy is not changed. */
static esp_err_t save_config(const app_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    esp_err_t err = app_config_validate_wifi(config, NULL);
    if (err != ESP_OK) return err;
    app_config_t *next = config_alloc();
    app_claw_config_t *claw = s_claw_active ? calloc(1, sizeof(*claw)) : NULL;
    if (!next || (s_claw_active && !claw)) {
        free(next);
        free(claw);
        return ESP_ERR_NO_MEM;
    }
    *next = *config;

    xSemaphoreTake(s_config_lock, portMAX_DELAY);
    for (size_t i = 0; i < sizeof(k_secrets) / sizeof(k_secrets[0]); i++) {
        if (!strcmp(secret_at(next, i), SECRET_MASK))
            strlcpy(secret_at(next, i), secret_at(s_config, i), k_secrets[i].size);
    }
#if MOSAICO_WITH_CLAW_WEB
    /* A stale, masked form must not undo a newer single-channel save. */
    claw_channels_preserve(next, s_config);
#endif
    /* A stored key never follows a new endpoint or backend on its own. */
    if (!strcmp(config->llm_api_key, SECRET_MASK) &&
        (strcmp(next->llm_base_url, s_config->llm_base_url) ||
         strcmp(next->llm_backend_type, s_config->llm_backend_type))) {
        memset(next->llm_api_key, 0, sizeof(next->llm_api_key));
    }

    /* The board owns the station: ask it first, and save nothing if it
     * refuses. The same network with no new password is no change. */
    mosaico_board_network_snapshot_t snapshot = {0};
    (void)mosaico_board_network_snapshot(&snapshot);
    if (next->wifi_ssid[0] &&
        (strcmp(next->wifi_ssid, snapshot.ssid) || next->wifi_password[0])) {
        err = mosaico_board_network_connect_request(next->wifi_ssid, next->wifi_password);
    }
    memset(next->wifi_password, 0, sizeof(next->wifi_password));

    if (err == ESP_OK) err = app_config_save(next);
    if (err == ESP_OK) {
        *s_config = *next;
        if (claw) app_config_to_claw(s_config, claw);
    }
    xSemaphoreGive(s_config_lock);
    memset(next, 0, sizeof(*next));
    free(next);
    if (err == ESP_OK && claw) err = app_claw_update_config(claw);
    if (claw) {
        memset(claw, 0, sizeof(*claw));
        free(claw);
    }
    return err;
}

#if MOSAICO_WITH_CLAW_WEB
/* HTTP handlers run on one server task. The agent may also save configuration. */
int esp_claw_channel_request(const cJSON *request, cJSON *out)
{
    int status = 200;
    app_config_t *next = request ? config_alloc() : NULL;
    cap_im_wechat_qr_login_status_t *login = NULL;
    if (request && !next) return 500;
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "channel"));
    const char *action = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "action"));
    if (name && !strcmp(name, "wechat") && action && !strcmp(action, "save")) {
        login = calloc(1, sizeof(*login));
        if (!login || cap_im_wechat_qr_login_get_status(login) != ESP_OK) status = 503;
    }
    xSemaphoreTake(s_config_lock, portMAX_DELAY);
    if (next && status == 200) {
        *next = *s_config;
        const int channel = claw_channel_update(next, request, login);
        if (channel < 0) status = 400;
        else if (claw_channel_store(channel, next) != ESP_OK) status = 500;
        else {
            *s_config = *next;
            s_unavailable &= ~(1U << channel);
            s_pending |= 1U << channel;
            if (channel == IM_WECHAT)
                (void)cap_im_wechat_qr_login_finish(login ? login->session_key : NULL, login != NULL);
        }
    }
    if (status == 200 && !claw_channel_snapshot(out, s_config, s_pending, s_unavailable, s_agent)) status = 500;
    xSemaphoreGive(s_config_lock);
    if (login) memset(login, 0, sizeof(*login));
    if (next) memset(next, 0, sizeof(*next));
    free(login);
    free(next);
    return status;
}

static esp_err_t wifi_status(http_server_wifi_status_t *status)
{
    static char s_wifi_ip[16];      /* the server's handlers run on one task */
    if (!status) return ESP_ERR_INVALID_ARG;
    mosaico_board_network_snapshot_t snapshot = {0};
    if (!mosaico_board_network_snapshot(&snapshot)) return ESP_ERR_INVALID_STATE;
    status->wifi_connected = snapshot.state == MOSAICO_BOARD_NETWORK_ONLINE;
    strlcpy(s_wifi_ip, snapshot.ipv4, sizeof(s_wifi_ip));
    status->ip = s_wifi_ip;
    status->ap_active = snapshot.state == MOSAICO_BOARD_NETWORK_PROVISIONING;
    status->ap_ssid = "";
    status->ap_ip = status->ap_active ? SETUP_AP_IPV4 : "";
    status->wifi_mode = status->ap_active ? "provisioning" : "station";
    return ESP_OK;
}

static void restart_timer(void *ctx)
{
    (void)ctx;
    esp_restart();
}

static esp_err_t restart_device(void)
{
    return esp_timer_start_once(s_restart_timer, 500000);
}

#endif

/* The agent changed its own configuration (app_claw's save callback). */
static esp_err_t save_claw_config(const app_claw_config_t *config, void *ctx)
{
    (void)ctx;
    if (!config) return ESP_ERR_INVALID_ARG;
    app_config_t *next = config_alloc();
    if (!next) return ESP_ERR_NO_MEM;
    xSemaphoreTake(s_config_lock, portMAX_DELAY);
    *next = *s_config;
    xSemaphoreGive(s_config_lock);
    strlcpy(next->llm_api_key, config->llm_api_key, sizeof(next->llm_api_key));
    strlcpy(next->llm_backend_type, config->llm_backend_type, sizeof(next->llm_backend_type));
    strlcpy(next->llm_model, config->llm_model, sizeof(next->llm_model));
    strlcpy(next->llm_base_url, config->llm_base_url, sizeof(next->llm_base_url));
    strlcpy(next->llm_auth_type, config->llm_auth_type, sizeof(next->llm_auth_type));
    strlcpy(next->llm_timeout_ms, config->llm_timeout_ms, sizeof(next->llm_timeout_ms));
    strlcpy(next->llm_max_tokens, config->llm_max_tokens, sizeof(next->llm_max_tokens));
    strlcpy(next->llm_default_image_max_bytes, config->llm_default_image_max_bytes, sizeof(next->llm_default_image_max_bytes));
    strlcpy(next->llm_max_tokens_field, config->llm_max_tokens_field, sizeof(next->llm_max_tokens_field));
    strlcpy(next->llm_reasoning_effort, config->llm_reasoning_effort, sizeof(next->llm_reasoning_effort));
    strlcpy(next->llm_supports_tools, config->llm_supports_tools, sizeof(next->llm_supports_tools));
    strlcpy(next->llm_supports_vision, config->llm_supports_vision, sizeof(next->llm_supports_vision));
    strlcpy(next->llm_image_remote_url_only, config->llm_image_remote_url_only, sizeof(next->llm_image_remote_url_only));
    strlcpy(next->search_brave_key, config->search_brave_key, sizeof(next->search_brave_key));
    strlcpy(next->search_tavily_key, config->search_tavily_key, sizeof(next->search_tavily_key));
    strlcpy(next->search_http_allowlist, config->search_http_allowlist, sizeof(next->search_http_allowlist));
    strlcpy(next->enabled_cap_groups, config->enabled_cap_groups, sizeof(next->enabled_cap_groups));
    strlcpy(next->llm_visible_cap_groups, config->llm_visible_cap_groups, sizeof(next->llm_visible_cap_groups));
    strlcpy(next->enabled_lua_modules, config->enabled_lua_modules, sizeof(next->enabled_lua_modules));
    const esp_err_t err = save_config(next);
    memset(next, 0, sizeof(*next));
    free(next);
    return err;
}

static bool network_ready(void *ctx)
{
    (void)ctx;
    mosaico_board_network_snapshot_t snapshot = {0};
    return mosaico_board_network_snapshot(&snapshot) &&
           snapshot.state == MOSAICO_BOARD_NETWORK_ONLINE;
}

#if MOSAICO_WITH_CLAW_WEB
static esp_err_t wechat_login_start(const char *account_id, bool force)
{
    return cap_im_wechat_qr_login_start(account_id, force);
}

static esp_err_t wechat_login_get_status(http_server_wechat_login_status_t *status)
{
    esp_err_t ret = ESP_OK;
    cap_im_wechat_qr_login_status_t *raw = NULL;

    ESP_RETURN_ON_FALSE(status, ESP_ERR_INVALID_ARG, TAG, "status is NULL");

    raw = calloc(1, sizeof(*raw));
    ESP_RETURN_ON_FALSE(raw, ESP_ERR_NO_MEM, TAG, "Failed to allocate login status");

    ESP_GOTO_ON_ERROR(cap_im_wechat_qr_login_get_status(raw), cleanup, TAG,
                      "Failed to query WeChat login status");

    memset(status, 0, sizeof(*status));
    status->active = raw->active;
    status->configured = raw->configured;
    status->completed = raw->completed;
    status->persisted = raw->persisted;
    strlcpy(status->session_key, raw->session_key, sizeof(status->session_key));
    strlcpy(status->status, raw->status, sizeof(status->status));
    strlcpy(status->message, raw->message, sizeof(status->message));
    strlcpy(status->qr_data_url, raw->qr_data_url, sizeof(status->qr_data_url));
    strlcpy(status->account_id, raw->account_id, sizeof(status->account_id));
    strlcpy(status->user_id, raw->user_id, sizeof(status->user_id));
    strlcpy(status->base_url, raw->base_url, sizeof(status->base_url));

cleanup:
    memset(raw, 0, sizeof(*raw));
    free(raw);
    return ret;
}

static esp_err_t wechat_login_cancel(const char *session)
{
    return cap_im_wechat_qr_login_finish(session, false);
}

#endif

static esp_err_t runtime_start(void)
{
    s_config = config_alloc();
    s_config_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_config && s_config_lock, ESP_ERR_NO_MEM, TAG, "no memory");
#if MOSAICO_WITH_CLAW_WEB
    ESP_RETURN_ON_ERROR(esp_timer_create(&(esp_timer_create_args_t) {
        .callback = restart_timer, .name = "claw_restart",
    }, &s_restart_timer), TAG, "restart timer init failed");
#endif
    ESP_RETURN_ON_ERROR(app_config_init(), TAG, "app config init failed");
    ESP_RETURN_ON_ERROR(app_config_load(s_config), TAG, "app config load failed");
    const esp_err_t channels_err = claw_channels_restore(s_config, &s_unavailable);
    if (s_unavailable) ESP_LOGE(TAG, "Skipped invalid channel records: 0x%x", s_unavailable);
    if (channels_err != ESP_OK)
        ESP_LOGE(TAG, "Channel store unavailable: %s", esp_err_to_name(channels_err));
    /* The Wi-Fi password is the board's; drop any copy an older build kept. */
    if (s_config->wifi_password[0]) {
        memset(s_config->wifi_password, 0, sizeof(s_config->wifi_password));
        if (app_config_save(s_config) != ESP_OK)
            ESP_LOGW(TAG, "could not drop the stored Wi-Fi password copy");
    }

    /* Without its data the agent does not start; the management server still
     * does, so the configuration can be read and changed. */
    const esp_err_t storage_err = claw_storage_start();
    if (storage_err != ESP_OK) {
        ESP_LOGE(TAG, "Claw data storage unavailable; the agent stays off: %s",
                 esp_err_to_name(storage_err));
        ESP_LOGE(TAG, "NAND probe %s", claw_storage_probe());
    }
    (void)claw_paths_set(CLAW_PATH_DATA, CLAW_STORAGE_DATA_DIR);
    (void)claw_paths_set(CLAW_PATH_SYSTEM, CLAW_STORAGE_DATA_DIR "/system");

    esp_err_t agent_err = app_claw_set_save_config_callback(save_claw_config, NULL);
    if (agent_err == ESP_OK) agent_err = app_claw_set_network_ready_callback(network_ready, NULL);
#if MOSAICO_WITH_CLAW_WEB
    ESP_RETURN_ON_ERROR(http_server_init(&(http_server_config_t) {
        .storage_base_path = CLAW_STORAGE_DATA_DIR,
        .services = {
            .authorize_request = esp_claw_http_authorize,
            .register_extension_routes = esp_claw_http_register_routes,
            .load_config = load_config,
            .save_config = save_config,
            .get_wifi_status = wifi_status,
            .restart_device = restart_device,
            .wechat_login_start = wechat_login_start,
            .wechat_login_get_status = wechat_login_get_status,
            .wechat_login_cancel = wechat_login_cancel,
        },
    }), TAG, "Claw HTTP server init failed");

#endif
    esp_claw_provider_t provider = ESP_CLAW_PROVIDER_XIAOZHI;
    (void)esp_claw_provider_get(&provider);
    if (agent_err == ESP_OK) agent_err = channels_err;
    if (provider == ESP_CLAW_PROVIDER_CLAW && storage_err == ESP_OK && agent_err == ESP_OK) {
        app_claw_config_t *claw = calloc(1, sizeof(*claw));
        if (claw) {
            app_config_to_claw(s_config, claw);
            agent_err = app_claw_start(claw);
            memset(claw, 0, sizeof(*claw));
            free(claw);
        } else agent_err = ESP_ERR_NO_MEM;
        s_claw_active = agent_err == ESP_OK;
    }
    if (agent_err != ESP_OK)
        ESP_LOGE(TAG, "Agent startup failed: %s", esp_err_to_name(agent_err));
#if MOSAICO_WITH_CLAW_WEB
    if (provider == ESP_CLAW_PROVIDER_CLAW)
        s_agent = storage_err != ESP_OK ? "storage_error" : s_claw_active ? "running" : "start_error";
    ESP_RETURN_ON_ERROR(http_server_start(), TAG, "Claw HTTP server start failed");
    if (s_claw_active) {
        esp_err_t err = http_server_webim_bind_im();
        if (err != ESP_OK) {
            xSemaphoreTake(s_config_lock, portMAX_DELAY);
            s_agent = "webim_error";
            xSemaphoreGive(s_config_lock);
            ESP_LOGE(TAG, "WebIM bind failed: %s", esp_err_to_name(err));
        }
    }
    mosaico_board_set_claw_console(true);
    ESP_LOGI(TAG, "management server on port 8080; agent %s", s_agent);
#else
    if (provider == ESP_CLAW_PROVIDER_CLAW) return storage_err != ESP_OK ? storage_err : agent_err;
#endif
    return ESP_OK;
}

static void runtime_start_task(void *context)
{
    (void)context;
    esp_err_t err = runtime_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "Runtime initialization failed: %s", esp_err_to_name(err));
    mosaico_task_reap_current_with_caps();
}

esp_err_t esp_claw_runtime_start(void)
{
    static bool requested;
    if (requested) return ESP_ERR_INVALID_STATE;
    const claw_task_config_t config = {
        .name = "claw_init", .stack_size = 32768, .priority = 3,
        .core_id = tskNO_AFFINITY, .stack_policy = CLAW_TASK_STACK_PSRAM_ONLY,
    };
    if (claw_task_create(&config, runtime_start_task, NULL, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    requested = true;
    return ESP_OK;
}
