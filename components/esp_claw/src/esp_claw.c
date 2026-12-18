#include "esp_claw.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

#define ESP_CLAW_NVS_NAMESPACE "esp_claw"
#define ESP_CLAW_NVS_PROVIDER_KEY "provider"
#define ESP_CLAW_PAIRING_ATTEMPTS 5u

static const char *TAG = "esp_claw";

/* The provider, under s_lock; its save holds the lock across the NVS commit. */
static SemaphoreHandle_t s_lock;
static esp_claw_provider_t s_provider = ESP_CLAW_PROVIDER_XIAOZHI;
static esp_claw_provider_t s_boot_provider = ESP_CLAW_PROVIDER_XIAOZHI;

/* Pairing (esp_claw_pairing_*), under s_pairing_lock. Nothing holds that lock
 * across flash or network I/O, and the display is called outside it, so the
 * UI task may take it. */
static SemaphoreHandle_t s_pairing_lock;
static struct {
    esp_claw_pairing_display_t display;
    char cancel_id[33];
    char code[7];                       /* empty: none pending */
    int64_t code_expires_us;
    uint8_t attempts_left;
    char token[ESP_CLAW_PAIRING_TOKEN_CHARS + 1];   /* empty: not paired */
    bool started;
    int64_t started_us;                 /* the last start, for its interval */
    uint32_t failed_codes;              /* codes in a row ended by wrong attempts */
    int64_t locked_until_us;            /* no start before this */
} s_pairing;

const char *esp_claw_provider_name(esp_claw_provider_t provider)
{
    return provider == ESP_CLAW_PROVIDER_CLAW ? "claw" : "xiaozhi";
}

static esp_err_t lock_service(void)
{
    return (s_lock && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE)
               ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static void unlock_service(void)
{
    xSemaphoreGive(s_lock);
}

static esp_err_t lock_pairing(void)
{
    return (s_pairing_lock && xSemaphoreTake(s_pairing_lock, portMAX_DELAY) == pdTRUE)
               ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static void unlock_pairing(void)
{
    xSemaphoreGive(s_pairing_lock);
}

static void secure_clear(void *memory, size_t size)
{
    volatile uint8_t *cursor = (volatile uint8_t *)memory;
    while (size-- > 0) *cursor++ = 0;
}

/* Compare without an early exit, so timing tells nothing about a prefix. */
static bool secret_equal(const char *a, const char *b, size_t length)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < length; i++) diff |= (uint8_t)(a[i] ^ b[i]);
    return diff == 0;
}

/* Take the pending code's display call out of the lock. */
static void pairing_code_clear_locked(bool *hide)
{
    *hide = s_pairing.code[0] != '\0';
    secure_clear(s_pairing.cancel_id, sizeof(s_pairing.cancel_id));
    secure_clear(s_pairing.code, sizeof(s_pairing.code));
    s_pairing.attempts_left = 0;
    s_pairing.code_expires_us = 0;
}

/* A code ended by wrong attempts: after the free ones, every further failed
 * code doubles the lockout before the next start. */
static void pairing_code_failed_locked(int64_t now_us)
{
    s_pairing.failed_codes++;
    if (s_pairing.failed_codes <= ESP_CLAW_PAIRING_FREE_FAILURES) return;
    uint64_t lockout_ms = ESP_CLAW_PAIRING_LOCKOUT_MS;
    for (uint32_t i = ESP_CLAW_PAIRING_FREE_FAILURES + 1u;
         i < s_pairing.failed_codes && lockout_ms < ESP_CLAW_PAIRING_LOCKOUT_MAX_MS; i++) {
        lockout_ms *= 2u;
    }
    if (lockout_ms > ESP_CLAW_PAIRING_LOCKOUT_MAX_MS) lockout_ms = ESP_CLAW_PAIRING_LOCKOUT_MAX_MS;
    s_pairing.locked_until_us = now_us + (int64_t)lockout_ms * 1000;
}

static void pairing_display_hide(const esp_claw_pairing_display_t *display, bool hide)
{
    if (hide && display->hide) display->hide(display->user_ctx);
}

esp_err_t esp_claw_pairing_set_display(const esp_claw_pairing_display_t *display)
{
    ESP_RETURN_ON_ERROR(lock_pairing(), TAG, "not initialized");
    if (display) s_pairing.display = *display;
    else memset(&s_pairing.display, 0, sizeof(s_pairing.display));
    unlock_pairing();
    return ESP_OK;
}

static esp_err_t pairing_begin(char *cancel_id)
{
    ESP_RETURN_ON_ERROR(lock_pairing(), TAG, "not initialized");
    if (!s_pairing.display.show) {
        unlock_pairing();
        return ESP_ERR_NOT_SUPPORTED;
    }
    const int64_t now_us = esp_timer_get_time();
    if (now_us < s_pairing.locked_until_us ||
        (s_pairing.started && now_us >= s_pairing.started_us &&
         now_us - s_pairing.started_us <
                 (int64_t)ESP_CLAW_PAIRING_START_INTERVAL_MS * 1000)) {
        unlock_pairing();
        return ESP_ERR_INVALID_STATE;
    }
    s_pairing.started = true;
    s_pairing.started_us = now_us;
    /* Uniform over 000000..999999: reject the top of the 32-bit range. */
    uint32_t value;
    do {
        value = esp_random();
    } while (value >= 4294000000u);
    snprintf(s_pairing.code, sizeof(s_pairing.code), "%06" PRIu32, value % 1000000u);
    for (unsigned i = 0; i < 32; i += 8)
        snprintf(s_pairing.cancel_id + i, 9, "%08" PRIx32, esp_random());
    if (cancel_id) memcpy(cancel_id, s_pairing.cancel_id, sizeof(s_pairing.cancel_id));
    s_pairing.attempts_left = ESP_CLAW_PAIRING_ATTEMPTS;
    s_pairing.code_expires_us = now_us + (int64_t)ESP_CLAW_PAIRING_TIMEOUT_MS * 1000;
    char code[sizeof(s_pairing.code)];
    memcpy(code, s_pairing.code, sizeof(code));
    const esp_claw_pairing_display_t display = s_pairing.display;
    unlock_pairing();
    const bool shown = display.show(code, ESP_CLAW_PAIRING_TIMEOUT_MS, display.user_ctx);
    secure_clear(code, sizeof(code));
    if (!shown) {
        esp_claw_pairing_cancel();
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "pairing code shown on the device");
    return ESP_OK;
}

esp_err_t esp_claw_pairing_start(void)
{
    return pairing_begin(NULL);
}

esp_err_t esp_claw_pairing_confirm(const char *code, char *token_out, size_t capacity)
{
    ESP_RETURN_ON_FALSE(code && token_out && capacity > ESP_CLAW_PAIRING_TOKEN_CHARS,
                        ESP_ERR_INVALID_ARG, TAG, "invalid pairing arguments");
    token_out[0] = '\0';
    ESP_RETURN_ON_ERROR(lock_pairing(), TAG, "not initialized");
    bool hide = false;
    esp_err_t err;
    const int64_t now_us = esp_timer_get_time();
    if (s_pairing.code[0] == '\0' || now_us >= s_pairing.code_expires_us) {
        pairing_code_clear_locked(&hide);
        err = ESP_ERR_INVALID_STATE;
    } else if (strlen(code) == 6 && secret_equal(code, s_pairing.code, 6)) {
        pairing_code_clear_locked(&hide);
        s_pairing.failed_codes = 0;
        s_pairing.locked_until_us = 0;
        for (size_t i = 0; i < ESP_CLAW_PAIRING_TOKEN_CHARS / 8u; i++) {
            snprintf(s_pairing.token + i * 8u, 9, "%08" PRIx32, esp_random());
        }
        memcpy(token_out, s_pairing.token, ESP_CLAW_PAIRING_TOKEN_CHARS + 1u);
        err = ESP_OK;
    } else {
        if (--s_pairing.attempts_left == 0) {
            pairing_code_clear_locked(&hide);
            pairing_code_failed_locked(now_us);
        }
        err = ESP_ERR_INVALID_RESPONSE;
    }
    const uint8_t attempts_left = s_pairing.attempts_left;
    const esp_claw_pairing_display_t display = s_pairing.display;
    unlock_pairing();
    pairing_display_hide(&display, hide);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "client paired");
    } else if (err == ESP_ERR_INVALID_RESPONSE) {
        ESP_LOGW(TAG, "wrong pairing code; %u attempt(s) left", (unsigned)attempts_left);
    }
    return err;
}

bool esp_claw_pairing_token_valid(const char *token)
{
    if (!token || strlen(token) != ESP_CLAW_PAIRING_TOKEN_CHARS) return false;
    if (lock_pairing() != ESP_OK) return false;
    const bool valid = s_pairing.token[0] != '\0' &&
                       secret_equal(token, s_pairing.token, ESP_CLAW_PAIRING_TOKEN_CHARS);
    unlock_pairing();
    return valid;
}

static bool pairing_cancel_if_current(const char *id)
{
    if (lock_pairing() != ESP_OK) return false;
    if (id && (strlen(id) != 32 || !secret_equal(id, s_pairing.cancel_id, 32))) {
        unlock_pairing();
        return false;
    }
    bool hide = false;
    pairing_code_clear_locked(&hide);
    const esp_claw_pairing_display_t display = s_pairing.display;
    unlock_pairing();
    pairing_display_hide(&display, hide);
    return true;
}

void esp_claw_pairing_cancel(void)
{
    (void)pairing_cancel_if_current(NULL);
}

esp_err_t esp_claw_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (!s_lock) return ESP_ERR_NO_MEM;
    }
    if (!s_pairing_lock) {
        s_pairing_lock = xSemaphoreCreateMutex();
        if (!s_pairing_lock) return ESP_ERR_NO_MEM;
    }
    /* A boot forgets every code, token and lockout. */
    ESP_RETURN_ON_ERROR(lock_pairing(), TAG, "lock failed");
    secure_clear(&s_pairing, sizeof(s_pairing));
    unlock_pairing();

    ESP_RETURN_ON_ERROR(lock_service(), TAG, "lock failed");
    s_provider = ESP_CLAW_PROVIDER_XIAOZHI;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(ESP_CLAW_NVS_NAMESPACE, NVS_READONLY, &nvs);
    if (err == ESP_OK) {
        uint8_t provider = (uint8_t)ESP_CLAW_PROVIDER_XIAOZHI;
        if (nvs_get_u8(nvs, ESP_CLAW_NVS_PROVIDER_KEY, &provider) == ESP_OK &&
            provider <= (uint8_t)ESP_CLAW_PROVIDER_CLAW) {
            s_provider = (esp_claw_provider_t)provider;
        }
        nvs_close(nvs);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
#if defined(ESP_PLATFORM) && !CONFIG_MOSAICO_XIAOZHI_ENABLE
    /* Do not overwrite the saved preference when only one service is built. */
    s_provider = ESP_CLAW_PROVIDER_CLAW;
#endif
    s_boot_provider = s_provider;
    unlock_service();
    ESP_LOGI(TAG, "provider %s", esp_claw_provider_name(s_provider));
    return err;
}

esp_err_t esp_claw_provider_get(esp_claw_provider_t *out_provider)
{
    ESP_RETURN_ON_FALSE(out_provider, ESP_ERR_INVALID_ARG, TAG, "provider is NULL");
    ESP_RETURN_ON_ERROR(lock_service(), TAG, "not initialized");
    *out_provider = s_provider;
    unlock_service();
    return ESP_OK;
}

esp_err_t esp_claw_provider_set(esp_claw_provider_t provider)
{
#if defined(ESP_PLATFORM) && !CONFIG_MOSAICO_XIAOZHI_ENABLE
    if (provider != ESP_CLAW_PROVIDER_CLAW) return ESP_ERR_NOT_SUPPORTED;
#endif
    ESP_RETURN_ON_FALSE(provider == ESP_CLAW_PROVIDER_XIAOZHI ||
                       provider == ESP_CLAW_PROVIDER_CLAW,
                       ESP_ERR_INVALID_ARG, TAG, "unknown provider");
    ESP_RETURN_ON_ERROR(lock_service(), TAG, "not initialized");
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(ESP_CLAW_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_u8(nvs, ESP_CLAW_NVS_PROVIDER_KEY, (uint8_t)provider);
        if (err == ESP_OK) err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    if (err == ESP_OK) s_provider = provider;
    unlock_service();
    return err;
}

static bool portal_response_json(char *response, size_t capacity,
                                 size_t *response_size, uint16_t *status_code,
                                 cJSON *root, uint16_t status)
{
    char *encoded = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!encoded) return false;
    size_t length = strlen(encoded);
    if (length + 1u > capacity) {
        free(encoded);
        return false;
    }
    memcpy(response, encoded, length);
    response[length] = '\0';
    free(encoded);
    if (response_size) *response_size = length;
    if (status_code) *status_code = status;
    return true;
}

static bool portal_error(char *response, size_t capacity,
                         size_t *response_size, uint16_t *status_code,
                         uint16_t status, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return false;
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", message ? message : "request failed");
    return portal_response_json(response, capacity, response_size, status_code,
                                root, status);
}

static const char *portal_json_string(cJSON *root, const char *name)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

/* A request from a paired client: its JSON body carries the pairing token. */
static bool portal_paired(cJSON *root)
{
    return root && esp_claw_pairing_token_valid(portal_json_string(root, "token"));
}

static bool portal_parse_body(const uint8_t *body, size_t body_size, cJSON **out)
{
    if (!body || body_size == 0 || body_size > 4096u) {
        return false;
    }
    *out = cJSON_ParseWithLength((const char *)body, body_size);
    return *out != NULL;
}

/* The WebUI puts query strings on its API routes; compare the path only. */
static bool portal_uri_is(const char *uri, const char *path)
{
    if (!uri || !path) return false;
    const size_t path_len = strlen(path);
    return strncmp(uri, path, path_len) == 0 &&
           (uri[path_len] == '\0' || uri[path_len] == '?');
}

static bool portal_provider(int method, const uint8_t *body, size_t body_size,
                            char *response, size_t response_capacity,
                            size_t *response_size, uint16_t *status_code)
{
    if (method == 0) {
        esp_claw_provider_t provider;
        if (esp_claw_provider_get(&provider) != ESP_OK)
            return portal_error(response, response_capacity, response_size,
                                status_code, 503, "provider unavailable");
        cJSON *root = cJSON_CreateObject();
        if (!root) return false;
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "provider", esp_claw_provider_name(provider));
#if defined(ESP_PLATFORM) && !CONFIG_MOSAICO_XIAOZHI_ENABLE
        cJSON_AddBoolToObject(root, "claw_only", true);
#endif
        cJSON_AddStringToObject(root, "active_provider", esp_claw_provider_name(s_boot_provider));
        cJSON_AddBoolToObject(root, "restart_required", provider != s_boot_provider);
        return portal_response_json(response, response_capacity, response_size,
                                    status_code, root, 200);
    }
    cJSON *root = NULL;
    if (method != 1 || !portal_parse_body(body, body_size, &root)) {
        cJSON_Delete(root);
        return portal_error(response, response_capacity, response_size,
                            status_code, 400, "invalid provider request");
    }
    if (!portal_paired(root)) {
        cJSON_Delete(root);
        return portal_error(response, response_capacity, response_size,
                            status_code, 401, "pairing required");
    }
    const char *name = portal_json_string(root, "provider");
    if (!name || (strcmp(name, "claw") && strcmp(name, "xiaozhi"))) {
        cJSON_Delete(root);
        return portal_error(response, response_capacity, response_size,
                            status_code, 400, "unknown provider");
    }
    const esp_claw_provider_t provider = strcmp(name, "claw") == 0
        ? ESP_CLAW_PROVIDER_CLAW : ESP_CLAW_PROVIDER_XIAOZHI;
    cJSON_Delete(root);
    if (esp_claw_provider_set(provider) != ESP_OK)
        return portal_error(response, response_capacity, response_size,
                            status_code, 500, "failed to save provider");
    root = cJSON_CreateObject();
    if (!root) return false;
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddStringToObject(root, "provider", esp_claw_provider_name(provider));
    cJSON_AddBoolToObject(root, "restart_required", provider != s_boot_provider);
    return portal_response_json(response, response_capacity, response_size,
                                status_code, root, 200);
}

bool esp_claw_portal_handle(int method, const char *uri,
                            const uint8_t *body, size_t body_size,
                            char *response, size_t response_capacity,
                            size_t *response_size, uint16_t *status_code,
                            char *content_type, size_t content_type_capacity)
{
    if (!uri || !response || response_capacity == 0) return false;
    if (portal_uri_is(uri, "/claw") && method == 0) {
        static const char html[] = "<!doctype html><meta charset=utf-8><title>Claw</title>"
            "<p>Opening ESP-Claw management...</p><script>"
            "location.replace(location.protocol+'//'+location.hostname+':8080/')</script>";
        if (sizeof(html) > response_capacity) return false;
        memcpy(response, html, sizeof(html));
        if (response_size) *response_size = sizeof(html) - 1u;
        if (status_code) *status_code = 200;
        if (content_type && content_type_capacity > 0)
            strlcpy(content_type, "text/html; charset=utf-8", content_type_capacity);
        return true;
    }
    if (portal_uri_is(uri, "/api/esp-claw/provider")) {
        return portal_provider(method, body, body_size, response, response_capacity,
                               response_size, status_code);
    }

    if (portal_uri_is(uri, "/api/esp-claw/pairing/start") && method == 1) {
        char cancel_id[sizeof(s_pairing.cancel_id)];
        const esp_err_t err = pairing_begin(cancel_id);
        if (err == ESP_ERR_INVALID_STATE)
            return portal_error(response, response_capacity, response_size,
                                status_code, 429, "wait before asking for another code");
        if (err != ESP_OK)
            return portal_error(response, response_capacity, response_size,
                                status_code, 503, "the device cannot show a code");
        cJSON *root = cJSON_CreateObject();
        if (!root) return false;
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "session", cancel_id);
        cJSON_AddNumberToObject(root, "expires_in", ESP_CLAW_PAIRING_TIMEOUT_MS / 1000u);
        return portal_response_json(response, response_capacity, response_size,
                                    status_code, root, 200);
    }

    if (portal_uri_is(uri, "/api/esp-claw/pairing/cancel") && method == 1) {
        cJSON *root = NULL;
        if (!portal_parse_body(body, body_size, &root))
            return portal_error(response, response_capacity, response_size,
                                status_code, 400, "invalid JSON");
        const char *id = portal_json_string(root, "session");
        const bool cancelled = id && pairing_cancel_if_current(id);
        cJSON_Delete(root);
        if (!cancelled)
            return portal_error(response, response_capacity, response_size,
                                status_code, 409, "pairing expired");
        root = cJSON_CreateObject();
        if (!root) return false;
        cJSON_AddBoolToObject(root, "ok", true);
        return portal_response_json(response, response_capacity, response_size,
                                    status_code, root, 200);
    }

    if (portal_uri_is(uri, "/api/esp-claw/pairing/confirm") && method == 1) {
        cJSON *root = NULL;
        if (!portal_parse_body(body, body_size, &root))
            return portal_error(response, response_capacity, response_size,
                                status_code, 400, "invalid JSON");
        const char *code = portal_json_string(root, "code");
        char token[ESP_CLAW_PAIRING_TOKEN_CHARS + 1];
        const esp_err_t err = esp_claw_pairing_confirm(code ? code : "", token, sizeof(token));
        cJSON_Delete(root);
        if (err == ESP_ERR_INVALID_STATE)
            return portal_error(response, response_capacity, response_size,
                                status_code, 409, "no code is waiting; request a new one");
        if (err != ESP_OK)
            return portal_error(response, response_capacity, response_size,
                                status_code, 403, "wrong code");
        root = cJSON_CreateObject();
        if (!root) return false;
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "token", token);
        secure_clear(token, sizeof(token));
        return portal_response_json(response, response_capacity, response_size,
                                    status_code, root, 200);
    }
    return false;
}
