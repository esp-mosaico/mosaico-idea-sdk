/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <limits.h>
#include <esp_timer.h>
#include <stdio.h>
#include <string.h>

#include <esp_check.h>
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>

#include "esp_xiaozhi_board.h"
#include "esp_xiaozhi_vision.h"

#define ESP_XIAOZHI_VISION_BOUNDARY "----ESP32_CAMERA_BOUNDARY"

static esp_err_t write_part(esp_http_client_handle_t client, const uint8_t *bytes,
                            size_t length, int64_t deadline)
{
    while (length) {
        int remaining = (int)((deadline - esp_timer_get_time()) / 1000);
        if (remaining <= 0) return ESP_ERR_TIMEOUT;
        if (esp_http_client_set_timeout_ms(client, remaining) != ESP_OK) return ESP_FAIL;
        int n = esp_http_client_write(client, (const char *)bytes, length > 2048 ? 2048 : length);
        if (n <= 0) return ESP_FAIL;
        length -= n;
        bytes += n;
    }
    return ESP_OK;
}

esp_err_t esp_xiaozhi_vision_init(esp_xiaozhi_vision_t *vision,
                                  const char *url,
                                  const char *token)
{
    ESP_RETURN_ON_FALSE(vision != NULL, ESP_ERR_INVALID_ARG, "ESP_XIAOZHI_VISION", "Invalid vision");

    memset(vision, 0, sizeof(*vision));
    return esp_xiaozhi_vision_set_endpoint(vision, url, token);
}

esp_err_t esp_xiaozhi_vision_set_endpoint(esp_xiaozhi_vision_t *vision,
                                          const char *url,
                                          const char *token)
{
    ESP_RETURN_ON_FALSE(vision != NULL, ESP_ERR_INVALID_ARG, "ESP_XIAOZHI_VISION", "Invalid vision");
    ESP_RETURN_ON_FALSE(url == NULL || strlen(url) < sizeof(vision->explain_url), ESP_ERR_INVALID_SIZE,
                        "ESP_XIAOZHI_VISION", "Set endpoint failed: URL is too long");
    ESP_RETURN_ON_FALSE(token == NULL || strlen(token) < sizeof(vision->explain_token), ESP_ERR_INVALID_SIZE,
                        "ESP_XIAOZHI_VISION", "Set endpoint failed: token is too long");

    if (url != NULL) {
        strlcpy(vision->explain_url, url, sizeof(vision->explain_url));
    } else {
        vision->explain_url[0] = '\0';
    }

    if (token != NULL) {
        strlcpy(vision->explain_token, token, sizeof(vision->explain_token));
    } else {
        vision->explain_token[0] = '\0';
    }

    return ESP_OK;
}

esp_err_t esp_xiaozhi_vision_explain_jpeg(const esp_xiaozhi_vision_t *vision,
                                          const char *log_tag,
                                          const char *filename,
                                          const char *question,
                                          const uint8_t *jpeg_data,
                                          size_t jpeg_len,
                                          char *out_buf,
                                          size_t buf_size,
                                          size_t *out_len)
{
    ESP_RETURN_ON_FALSE(vision != NULL, ESP_ERR_INVALID_ARG, log_tag, "Invalid vision");
    ESP_RETURN_ON_FALSE(filename != NULL, ESP_ERR_INVALID_ARG, log_tag, "Invalid filename");
    ESP_RETURN_ON_FALSE(question != NULL, ESP_ERR_INVALID_ARG, log_tag, "Invalid question");
    ESP_RETURN_ON_FALSE(jpeg_data != NULL, ESP_ERR_INVALID_ARG, log_tag, "Invalid JPEG data");
    ESP_RETURN_ON_FALSE(vision->explain_url[0] != '\0', ESP_ERR_INVALID_STATE, log_tag, "Explain URL is not configured");

    if (out_len != NULL) {
        *out_len = 0;
    }
    if (out_buf != NULL && buf_size > 0) {
        out_buf[0] = '\0';
    }

    esp_xiaozhi_chat_board_info_t board_info = {0};
    esp_err_t ret = esp_xiaozhi_chat_get_board_info(&board_info);
    ESP_RETURN_ON_ERROR(ret, log_tag, "Failed to get board info");

    if (strncmp(vision->explain_url, "https://", 8) || strpbrk(vision->explain_url, "\r\n ") ||
            strpbrk(vision->explain_token, "\r\n") || strpbrk(filename, "\"\r\n") ||
            !out_buf || buf_size < 2 || buf_size > INT_MAX || !jpeg_len || jpeg_len > INT_MAX - 2048 ||
            strstr(question, ESP_XIAOZHI_VISION_BOUNDARY)) return ESP_ERR_INVALID_ARG;
    char prefix[1024];
    int header = snprintf(prefix, sizeof prefix,
                          "--" ESP_XIAOZHI_VISION_BOUNDARY "\r\n"
                          "Content-Disposition: form-data; name=\"question\"\r\n\r\n"
                          "%s\r\n--" ESP_XIAOZHI_VISION_BOUNDARY "\r\n"
                          "Content-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
                          "Content-Type: image/jpeg\r\n\r\n", question, filename);
    if (header < 0 || header >= sizeof prefix) return ESP_ERR_INVALID_SIZE;
    static const char footer[] = "\r\n--" ESP_XIAOZHI_VISION_BOUNDARY "--\r\n";
    const int64_t deadline = esp_timer_get_time() + 10000000;
    esp_http_client_config_t config = {
        .url = vision->explain_url, .method = HTTP_METHOD_POST, .timeout_ms = 10000,
        .buffer_size = 2048, .buffer_size_tx = 2048,
        .crt_bundle_attach = esp_crt_bundle_attach, .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_ERR_NO_MEM;
    ret = esp_http_client_set_header(client, "Content-Type",
                                     "multipart/form-data; boundary=" ESP_XIAOZHI_VISION_BOUNDARY);
    if (ret == ESP_OK) ret = esp_http_client_set_header(client, "Device-Id", board_info.mac_address);
    if (ret == ESP_OK) ret = esp_http_client_set_header(client, "Client-Id", board_info.uuid);
    if (ret == ESP_OK && vision->explain_token[0]) {
        char auth[ESP_XIAOZHI_VISION_EXPLAIN_TOKEN_LEN + 8];
        snprintf(auth, sizeof auth, "Bearer %s", vision->explain_token);
        ret = esp_http_client_set_header(client, "Authorization", auth);
        for (volatile char *s = auth; *s; ++s) *s = 0;
    }
    if (ret == ESP_OK) ret = esp_http_client_open(client, header + jpeg_len + sizeof footer - 1);
    if (ret == ESP_OK) ret = write_part(client, (const uint8_t *)prefix, header, deadline);
    if (ret == ESP_OK) ret = write_part(client, jpeg_data, jpeg_len, deadline);
    if (ret == ESP_OK) ret = write_part(client, (const uint8_t *)footer, sizeof footer - 1, deadline);
    size_t used = 0;
    int64_t size = 0;
    if (ret == ESP_OK) {
        int remaining = (int)((deadline - esp_timer_get_time()) / 1000);
        ret = remaining > 0 ? esp_http_client_set_timeout_ms(client, remaining) : ESP_ERR_TIMEOUT;
    }
    if (ret == ESP_OK) {
        size = esp_http_client_fetch_headers(client);
        if (size < 0 || size >= (int64_t)buf_size || esp_http_client_get_status_code(client) != 200)
            ret = ESP_ERR_INVALID_RESPONSE;
    }
    /* Even complete responses can still have unread data cached by fetch_headers. */
    while (ret == ESP_OK) {
        int remaining = (int)((deadline - esp_timer_get_time()) / 1000);
        if (remaining <= 0) { ret = ESP_ERR_TIMEOUT; break; }
        ret = esp_http_client_set_timeout_ms(client, remaining);
        if (ret != ESP_OK) break;
        int n = esp_http_client_read(client, out_buf + used, buf_size - used);
        if (n < 0 || used + n >= buf_size) { ret = ESP_ERR_INVALID_RESPONSE; break; }
        if (!n) break;
        used += n;
    }
    if (ret == ESP_OK && (!used || (size > 0 && used != (size_t)size) ||
                          !esp_http_client_is_complete_data_received(client)))
        ret = ESP_ERR_INVALID_RESPONSE;
    if (ret == ESP_OK && esp_timer_get_time() > deadline) ret = ESP_ERR_TIMEOUT;
    esp_http_client_cleanup(client);
    if (ret != ESP_OK) used = 0;
    out_buf[used] = 0;
    if (out_len) *out_len = used;
    return ret;
}
