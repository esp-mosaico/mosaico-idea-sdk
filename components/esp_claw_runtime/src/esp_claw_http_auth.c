#include "esp_claw_http_auth.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include "lwip/inet.h"
#include "esp_claw.h"
#include "claw_channels.h"

/* Accept the address of this server and a matching browser Origin. */
static bool local_request(httpd_req_t *req)
{
    char host[96], origin[128], local_ip[INET_ADDRSTRLEN];
    struct sockaddr_in address = {0};
    socklen_t length = sizeof(address);
    if (getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&address, &length) ||
        !inet_ntop(AF_INET, &address.sin_addr, local_ip, sizeof(local_ip)) ||
        httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
    char expected[144];
    snprintf(expected, sizeof(expected), "%s:8080", local_ip);
    if (strcmp(host, expected)) return false;
    size_t origin_length = httpd_req_get_hdr_value_len(req, "Origin");
    if (!origin_length) return true;
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK) return false;
    snprintf(expected, sizeof(expected), "http://%s", host);
    return strcmp(origin, expected) == 0;
}

bool esp_claw_http_authorize(httpd_req_t *req)
{
    if (!local_request(req)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Invalid host or origin");
        return false;
    }
    char authorization[96] = {0};
    bool paired = false;
    if (httpd_req_get_hdr_value_str(req, "Authorization", authorization, sizeof(authorization)) == ESP_OK &&
        strncmp(authorization, "Bearer ", 7) == 0) {
        paired = esp_claw_pairing_token_valid(authorization + 7);
    }
    /* WebSocket handshakes and direct download links cannot add a header. */
    if (!paired && (strncmp(req->uri, "/ws/", 4) == 0 || strncmp(req->uri, "/files/", 7) == 0)) {
        char query[384], token[64];
        if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
            httpd_query_key_value(query, "pairing_token", token, sizeof(token)) == ESP_OK) {
            paired = esp_claw_pairing_token_valid(token);
        }
    }
    if (!paired) httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Pairing required");
    return paired;
}

static esp_err_t portal_handler(httpd_req_t *req)
{
    if (!local_request(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Invalid host or origin");
    const bool channels = !strncmp(req->uri, "/api/channels", 13);
    if (channels && !esp_claw_http_authorize(req)) return ESP_FAIL;
    if (req->content_len > 4096) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Request too large");
    uint8_t *body = calloc(1, req->content_len + 1);
    char *response = calloc(1, 8192);
    if (!body || !response) { free(body); free(response); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory"); }
    size_t received = 0;
    while (received < req->content_len) {
        int count = httpd_req_recv(req, (char *)body + received, req->content_len - received);
        if (count <= 0) { free(body); free(response); return ESP_FAIL; }
        received += (size_t)count;
    }
    char uri[96], type[64] = "application/json";
    strlcpy(uri, req->uri, sizeof(uri));
    char *query = strchr(uri, '?');
    if (query) *query = 0;
    size_t size = 0;
    uint16_t status = 200;
    bool handled = true;
    if (channels) {
        cJSON *input = req->method == HTTP_POST ?
            cJSON_ParseWithLengthOpts((const char *)body, received + 1, NULL, true) : NULL;
        cJSON *result = cJSON_CreateObject();
        status = !result ? 500 : req->method == HTTP_POST &&
            (!cJSON_IsObject(input) || strlen((char *)body) != received || strstr((char *)body, "\\u0000")) ?
            400 : esp_claw_channel_request(input, result);
        if (status == 200 && cJSON_PrintPreallocated(result, response, 8192, false))
            size = strlen(response);
        else {
            if (status == 200) status = 500;
            size = strlcpy(response, "{\"ok\":false}", 8192);
        }
        cJSON_Delete(input);
        cJSON_Delete(result);
    } else {
        handled = esp_claw_portal_handle(req->method == HTTP_POST, uri, body, received,
            response, 8192, &size, &status, type, sizeof(type));
    }
    memset(body, 0, received);
    free(body);
    if (!handled) { free(response); return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Unknown route"); }
    char status_line[32];
    snprintf(status_line, sizeof(status_line), "%u %s", status, status == 200 ? "OK" : "Request failed");
    httpd_resp_set_status(req, status_line);
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    esp_err_t err = httpd_resp_send(req, response, size);
    free(response);
    return err;
}

esp_err_t esp_claw_http_register_routes(httpd_handle_t server)
{
    const httpd_uri_t routes[] = {
        {.uri = "/api/channels", .method = HTTP_GET, .handler = portal_handler},
        {.uri = "/api/channels", .method = HTTP_POST, .handler = portal_handler},
        {.uri = "/api/esp-claw/*", .method = HTTP_GET, .handler = portal_handler},
        {.uri = "/api/esp-claw/*", .method = HTTP_POST, .handler = portal_handler},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
