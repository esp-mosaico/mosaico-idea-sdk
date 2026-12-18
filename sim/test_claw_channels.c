/* Test the same parser and public snapshots used by the paired management server. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "claw_channels.h"

#include "nvs.h"

static char stored[128];
static size_t stored_len;
static bool fail;
static unsigned unavailable;
static bool restore_telegram;
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    (void)mode;
    assert(!strcmp(name, "claw_app"));
    *out = 1;
    return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *size)
{
    (void)h;
    if (restore_telegram && !strcmp(key, "im_telegram_v1")) {
        static const char token[] = "123:private";
        assert(sizeof(token) <= *size);
        *size = sizeof(token);
        memcpy(out, token, *size);
        return ESP_OK;
    }
    if (strcmp(key, "im_feishu_v1") || !stored_len) return ESP_ERR_NVS_NOT_FOUND;
    assert(stored_len <= *size);
    *size = stored_len;
    memcpy(out, stored, *size);
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t size)
{
    (void)h;
    assert(!strcmp(key, "im_feishu_v1") && size <= sizeof(stored));
    if (fail) return ESP_FAIL;
    stored_len = size;
    memcpy(stored, value, size);
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    (void)h;
    assert(!strcmp(key, "feishu_app_id") || !strcmp(key, "feishu_secret"));
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }

static app_config_t config;
static cap_im_wechat_qr_login_status_t login;
static im_health_t health;

im_health_t cap_im_health_get(im_channel_t channel)
{
    (void)channel;
    return health;
}

static int update(const char *json)
{
    app_config_t before = config;
    cJSON *request = cJSON_Parse(json);
    assert(request);
    int channel = claw_channel_update(&config, request, &login);
    cJSON_Delete(request);
    if (channel < 0) assert(!memcmp(&before, &config, sizeof(config)));
    assert(!strcmp(config.wifi_ssid, "unchanged"));
    return channel;
}

static void snapshot(unsigned pending, const char *agent, const char *state)
{
    cJSON *root = cJSON_CreateObject();
    assert(claw_channel_snapshot(root, &config, pending, unavailable, agent));
    cJSON *rows = cJSON_GetObjectItemCaseSensitive(root, "channels");
    cJSON *row = cJSON_GetObjectItemCaseSensitive(rows, "feishu");
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "state")), state));
    char *text = cJSON_PrintUnformatted(root);
    assert(text && !strstr(text, "private") && !strstr(text, "unchanged"));
    cJSON_free(text);
    cJSON_Delete(root);
}

int main(void)
{
    strcpy(config.wifi_ssid, "unchanged");
    snapshot(0, "running", "unconfigured");
    assert(update("{\"action\":\"save\",\"channel\":\"feishu\",\"id\":\"id\"}") < 0);
    assert(update("{\"action\":\"save\",\"channel\":\"feishu\",\"id\":\"id\",\"secret\":\"private\"}") == IM_FEISHU);
    assert(update("{\"action\":\"save\",\"channel\":\"feishu\",\"id\":\"new\",\"secret\":\"********\"}") < 0);
    char too_long[480];
    snprintf(too_long, sizeof too_long,
             "{\"action\":\"save\",\"channel\":\"feishu\",\"id\":\"new\",\"secret\":\"%0256d\"}", 1);
    assert(update(too_long) < 0);
    assert(update("{\"action\":\"save\",\"channel\":\"qq\",\"id\":\"bot\",\"secret\":\"private\"}") == IM_QQ);
    assert(update("{\"action\":\"save\",\"channel\":\"telegram\",\"secret\":\"123:private\"}") == IM_TELEGRAM);
    const char *confirm = "{\"action\":\"save\",\"channel\":\"wechat\",\"session_key\":\"current\"}";
    strcpy(login.token, "private-wechat");
    strcpy(login.base_url, "https://example.invalid/");
    strcpy(login.account_id, "wx");
    strcpy(login.session_key, "current");
    assert(update(confirm) < 0);
    login.completed = true;
    assert(update("{\"action\":\"save\",\"channel\":\"wechat\",\"session_key\":\"old\"}") < 0);
    assert(update(confirm) == IM_WECHAT);
    snapshot(1 << IM_FEISHU, "running", "restart_required");
    snapshot(0, "inactive", "inactive");
    snapshot(0, "running", "starting");
    health = IM_AUTH_ERROR;
    snapshot(0, "running", "auth_error");
    health = IM_NETWORK_ERROR;
    snapshot(0, "running", "network_error");
    health = IM_CONNECTED;
    snapshot(0, "running", "connected");
    app_config_t stale = config;
    assert(claw_channels_restore(&stale, &unavailable) == ESP_OK && !strcmp(stale.feishu_app_secret, "private"));
    assert(claw_channel_store(IM_FEISHU, &config) == ESP_OK);
    memset(&stale, 0, sizeof(stale));
    assert(claw_channels_restore(&stale, &unavailable) == ESP_OK && !strcmp(stale.feishu_app_id, "id"));
    assert(!strcmp(stale.feishu_app_secret, "private"));
    stale = config;
    assert(update("{\"action\":\"unbind\",\"channel\":\"wechat\"}") == IM_WECHAT);
    assert(!config.wechat_token[0] && !strcmp(config.feishu_app_secret, "private"));
    claw_channels_preserve(&stale, &config);
    assert(!stale.wechat_token[0]);
    assert(update("{\"action\":\"unbind\",\"channel\":\"feishu\"}") == IM_FEISHU);
    fail = true;
    assert(claw_channel_store(IM_FEISHU, &config) == ESP_FAIL);
    assert(claw_channels_restore(&stale, &unavailable) == ESP_OK && !strcmp(stale.feishu_app_secret, "private"));
    fail = false;
    assert(claw_channel_store(IM_FEISHU, &config) == ESP_OK);
    assert(claw_channels_restore(&stale, &unavailable) == ESP_OK && !stale.feishu_app_secret[0]);
    restore_telegram = true;
    stored_len = 1;
    strcpy(stale.feishu_app_secret, "legacy");
    strcpy(stale.feishu_app_id, "legacy");
    stale.tg_bot_token[0] = 0;
    assert(claw_channels_restore(&stale, &unavailable) == ESP_OK);
    assert(unavailable == (1U << IM_FEISHU));
    assert(!stale.feishu_app_id[0] && !stale.feishu_app_secret[0]);
    assert(!strcmp(stale.tg_bot_token, "123:private"));
    snapshot(0, "running", "storage_error");
    assert(!config.feishu_app_id[0] && !config.feishu_app_secret[0]);
    assert(!strcmp(config.qq_app_id, "bot") && !strcmp(config.tg_bot_token, "123:private"));
    return 0;
}
