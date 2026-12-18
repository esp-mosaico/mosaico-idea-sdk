/* Owns: the setup portal's HTTP server, its routes and the product API.
 * Tested by: board_source_contracts; a phone on the setup network
 * (hardware). */
/**
 * board_prov_http.c -- the setup portal on the provisioning SoftAP.
 *
 * The product's portal configuration, the HTTP server with its built-in
 * routes (the page, the scan list, the status, the credential form and the
 * /api/ family), and the product API dispatch with its request and response
 * bounds. Handlers run on the httpd task. The setup routes answer only
 * clients of the setup network; the product routes also answer the joined
 * network when the product names a station page (station_home), and then
 * the owner keeps this server running while the station has an address.
 * Handlers never touch Wi-Fi: they read the owner's state
 * through board_network_internal.h and hand credentials, scans and the
 * stop to board_network.c as BOARD_NETWORK_EVENTS.
 */
#include "board_internal.h"
#include "board_network_internal.h"
#include "board_prov_codec.h"
#include "board_prov_portal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"


static const char *TAG = "board_network";

#define PROV_BODY_MAX       384
#define PROV_SCAN_JSON_MAX 4096
#define PROV_PORTAL_DEFAULT_RESPONSE_MAX 4096

static char s_ap_prefix[MOSAICO_BOARD_PORTAL_AP_PREFIX_MAX_BYTES + 1] = "Mosaico";
static mosaico_board_portal_config_t s_portal_config;
static size_t s_portal_body_limit = PROV_BODY_MAX - 1;
static size_t s_portal_response_limit = PROV_PORTAL_DEFAULT_RESPONSE_MAX;

static const char *portal_state_name(portal_state_t state)
{
    switch (state) {
    case PORTAL_STATE_CONNECTING: return "connecting";
    case PORTAL_STATE_SUCCESS: return "success";
    case PORTAL_STATE_FAILED: return "failed";
    case PORTAL_STATE_WAITING:
    default: return "waiting";
    }
}

static void http_response_headers(httpd_req_t *request, const char *content_type)
{
    httpd_resp_set_type(request, content_type);
    httpd_resp_set_hdr(request, "Cache-Control", "no-store, max-age=0");
    httpd_resp_set_hdr(request, "Pragma", "no-cache");
    httpd_resp_set_hdr(request, "Connection", "close");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(request, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(
        request, "Content-Security-Policy",
        "default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
        "img-src 'self' data:; connect-src 'self'; form-action 'self'; "
        "base-uri 'none'; frame-ancestors 'none'");
}

static bool sockaddr_get_ipv4(const struct sockaddr_storage *address,
                              uint32_t *ipv4)
{
    if (address == NULL || ipv4 == NULL) return false;
    if (address->ss_family == AF_INET) {
        *ipv4 = ((const struct sockaddr_in *)address)->sin_addr.s_addr;
        return true;
    }
#if CONFIG_LWIP_IPV6
    if (address->ss_family == AF_INET6) {
        const struct sockaddr_in6 *address6 =
                (const struct sockaddr_in6 *)address;
        if (!IN6_IS_ADDR_V4MAPPED(&address6->sin6_addr)) return false;
        memcpy(ipv4, &address6->sin6_addr.s6_addr[12], sizeof(*ipv4));
        return true;
    }
#endif
    return false;
}

static bool request_is_from_provision_ap(httpd_req_t *request)
{
    if (request == NULL || board_network_ap_netif() == NULL) return false;
    /* Media sessions remain isolated from configuration. A private portal
     * session explicitly admits its WPA-authenticated AP peers. */
    if (board_session_ap_owns_radio() && !board_session_ap_is_portal()) return false;

    int socket_fd = httpd_req_to_sockfd(request);
    struct sockaddr_storage local = {0};
    struct sockaddr_storage peer = {0};
    socklen_t local_len = sizeof(local);
    socklen_t peer_len = sizeof(peer);
    if (socket_fd < 0 ||
        getsockname(socket_fd, (struct sockaddr *)&local, &local_len) != 0 ||
        getpeername(socket_fd, (struct sockaddr *)&peer, &peer_len) != 0) {
        return false;
    }

    esp_netif_ip_info_t ap_info;
    if (esp_netif_get_ip_info(board_network_ap_netif(), &ap_info) != ESP_OK) {
        return false;
    }
    uint32_t local_ip;
    uint32_t peer_ip;
    if (!sockaddr_get_ipv4(&local, &local_ip) ||
        !sockaddr_get_ipv4(&peer, &peer_ip)) {
        return false;
    }
    uint32_t network = ap_info.ip.addr & ap_info.netmask.addr;
    uint32_t broadcast = network | ~ap_info.netmask.addr;
    /* With IPv6 enabled, ESP-IDF's dual-stack HTTP listener reports IPv4
     * endpoints as ::ffff:a.b.c.d.  Compare their normalized IPv4 addresses so
     * legitimate AP clients pass without exposing the portal on the STA IP. */
    return local_ip == ap_info.ip.addr &&
           (peer_ip & ap_info.netmask.addr) == network &&
           peer_ip != network && peer_ip != broadcast &&
           peer_ip != ap_info.ip.addr;
}

/* Whether the Host header names this device on the joined network: its
 * station IPv4 or its mDNS name, with an optional port. A page that rebinds
 * its own domain to the device's address sends its own name and is refused. */
static bool host_names_this_device(httpd_req_t *request)
{
    char host[80];
    const size_t length = httpd_req_get_hdr_value_len(request, "Host");
    if (length == 0 || length >= sizeof(host) ||
        httpd_req_get_hdr_value_str(request, "Host", host, sizeof(host)) != ESP_OK) {
        return false;
    }
    char *port = strrchr(host, ':');
    if (port != NULL) *port = '\0';
    mosaico_board_network_snapshot_t network;
    if (mosaico_board_network_snapshot(&network) && network.ipv4[0] != '\0' &&
        strcmp(host, network.ipv4) == 0) {
        return true;
    }
    char mdns[40];
    const char *hostname = board_network_mdns_hostname();
    return hostname != NULL && hostname[0] != '\0' &&
           snprintf(mdns, sizeof(mdns), "%s.local", hostname) < (int)sizeof(mdns) &&
           strcasecmp(host, mdns) == 0;
}

static bool content_type_matches(httpd_req_t *request, const char *expected);

/* The product routes also answer the joined network, where any web page the
 * user opens can send requests to the device. Refuse a Host that is not the
 * device, and a POST that is not JSON: a browser sends cross-site JSON only
 * after a CORS preflight, which this server never grants. */
static esp_err_t reject_unsafe_network_request(httpd_req_t *request, bool post)
{
    if (!host_names_this_device(request)) {
        http_response_headers(request, "text/plain; charset=utf-8");
        return httpd_resp_send_custom_err(request, "403 Forbidden",
                                          "Unknown host");
    }
    if (post && !content_type_matches(request, "application/json")) {
        http_response_headers(request, "text/plain; charset=utf-8");
        return httpd_resp_send_custom_err(request, "415 Unsupported Media Type",
                                          "Expected JSON data");
    }
    return ESP_OK;
}

static bool network_request_is_unsafe(httpd_req_t *request, bool post)
{
    return !host_names_this_device(request) ||
           (post && !content_type_matches(request, "application/json"));
}

static esp_err_t reject_non_ap_request(httpd_req_t *request)
{
    http_response_headers(request, "text/plain; charset=utf-8");
    return httpd_resp_send_custom_err(request, "403 Forbidden",
                                      "Provisioning is available only on the Mosaico setup network");
}

bool board_prov_http_configure(const mosaico_board_portal_config_t *portal)
{
    const char *validation_error = NULL;
    if (!mosaico_board_portal_config_validate(portal, &validation_error)) {
        ESP_LOGE(TAG, "Invalid product portal: %s",
                 validation_error ? validation_error : "unknown");
        return false;
    }
    const char *prefix = portal && portal->ap_ssid_prefix
                             ? portal->ap_ssid_prefix : "Mosaico";

    const size_t body_limit = portal && portal->request_body_limit
                                  ? portal->request_body_limit : PROV_BODY_MAX - 1;
    const size_t response_limit = portal && portal->response_limit
                                      ? portal->response_limit
                                      : PROV_PORTAL_DEFAULT_RESPONSE_MAX;
    memset(&s_portal_config, 0, sizeof(s_portal_config));
    if (portal != NULL) s_portal_config = *portal;
    strlcpy(s_ap_prefix, prefix, sizeof(s_ap_prefix));
    s_portal_body_limit = body_limit;
    s_portal_response_limit = response_limit;
    return true;
}

void board_prov_http_reset(void)
{
    memset(&s_portal_config, 0, sizeof(s_portal_config));
    strlcpy(s_ap_prefix, "Mosaico", sizeof(s_ap_prefix));
    s_portal_body_limit = PROV_BODY_MAX - 1;
    s_portal_response_limit = PROV_PORTAL_DEFAULT_RESPONSE_MAX;
}

const char *board_prov_http_ap_prefix(void)
{
    return s_ap_prefix;
}

const char *board_prov_http_station_home(void)
{
    return s_portal_config.handle_request != NULL ? s_portal_config.station_home
                                                  : NULL;
}

/* Finish a submission that could not be handed to the network owner.  The
 * pending flag is cleared before sampling admission so a concurrent device
 * cancellation either sees the in-flight claim and defers, or closes the
 * portal itself.  In the deferred case this task posts the missing stop event;
 * the HTTP task never tears down Wi-Fi or the server directly. */
static void finish_failed_credential_submission(void)
{
    board_network_submit_pending_clear();
    if (!board_network_accepting_credentials()) {
        esp_err_t err = esp_event_post(BOARD_NETWORK_EVENTS,
                                       BOARD_NETWORK_EVENT_STOP_PROVISIONING,
                                       NULL, 0, pdMS_TO_TICKS(10));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Deferred provisioning stop was not queued: %s",
                     esp_err_to_name(err));
        }
        return;
    }
    board_network_portal_status_set(PORTAL_STATE_FAILED, "busy");
}

static bool content_type_matches(httpd_req_t *request, const char *expected)
{
    char content_type[64];
    const size_t expected_len = strlen(expected);
    const size_t length = httpd_req_get_hdr_value_len(request, "Content-Type");
    return length > 0 && length < sizeof(content_type) &&
           httpd_req_get_hdr_value_str(request, "Content-Type", content_type,
                                       sizeof(content_type)) == ESP_OK &&
           strncasecmp(content_type, expected, expected_len) == 0 &&
           (content_type[expected_len] == '\0' ||
            content_type[expected_len] == ';');
}

static esp_err_t receive_request_body(httpd_req_t *request, size_t limit,
                                      uint8_t **body_out, size_t *size_out)
{
    *body_out = NULL;
    *size_out = 0;
    if (request->content_len == 0) return ESP_OK;
    if (request->content_len > limit) {
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_err(request, HTTPD_413_CONTENT_TOO_LARGE,
                                   "Request body is too large");
    }

    uint8_t *body = heap_caps_malloc(request->content_len + 1,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (body == NULL) {
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "503 Service Unavailable",
                                          "Request memory is unavailable");
    }

    size_t received = 0;
    unsigned timeout_count = 0;
    while (received < request->content_len) {
        int count = httpd_req_recv(request, (char *)body + received,
                                   request->content_len - received);
        if (count == HTTPD_SOCK_ERR_TIMEOUT && timeout_count++ < 2) continue;
        if (count == HTTPD_SOCK_ERR_TIMEOUT) {
            secure_zero(body, received);
            free(body);
            http_response_headers(request, "application/json; charset=utf-8");
            return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT,
                                       "Request timed out");
        }
        if (count <= 0) {
            secure_zero(body, received);
            free(body);
            return ESP_FAIL;
        }
        received += (size_t)count;
    }
    body[received] = '\0';
    *body_out = body;
    *size_out = received;
    return ESP_OK;
}

static const char *http_status_text(uint16_t status)
{
    switch (status) {
    case 200: return "200 OK";
    case 201: return "201 Created";
    case 202: return "202 Accepted";
    case 204: return "204 No Content";
    case 400: return "400 Bad Request";
    case 401: return "401 Unauthorized";
    case 403: return "403 Forbidden";
    case 404: return "404 Not Found";
    case 409: return "409 Conflict";
    case 413: return "413 Content Too Large";
    case 422: return "422 Unprocessable Content";
    case 429: return "429 Too Many Requests";
    case 500: return "500 Internal Server Error";
    case 503: return "503 Service Unavailable";
    default: return NULL;
    }
}

static bool response_content_type_is_valid(const char *content_type,
                                           size_t capacity)
{
    if (content_type == NULL || capacity == 0) return false;
    const size_t length = strnlen(content_type, capacity);
    if (length == capacity) return false;
    for (size_t index = 0; index < length; index++) {
        const unsigned char value = (unsigned char)content_type[index];
        if (value < 0x20 || value >= 0x7f) return false;
    }
    return true;
}

/* Run a product-owned portal handler with strict request/response bounds.
 * This executes on the HTTP task; product code must hand mutations to its
 * owner task and must never call the UI directly. */
static esp_err_t dispatch_product_api(httpd_req_t *request,
                                      mosaico_board_http_method_t method,
                                      bool *handled_out)
{
    *handled_out = false;
    if (s_portal_config.handle_request == NULL) return ESP_OK;

    uint8_t *body = NULL;
    size_t body_size = 0;
    esp_err_t err = receive_request_body(request, s_portal_body_limit,
                                         &body, &body_size);
    if (err != ESP_OK) return err;

    /* Capture the actual allocation bound before invoking product code. The
     * exchange structure is mutable for response metadata, so its capacity
     * field must never become the authority for a later memory access. */
    const size_t response_limit = s_portal_response_limit;
    char *response = heap_caps_calloc(1, response_limit + 1,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (response == NULL) {
        if (body != NULL) {
            secure_zero(body, body_size);
            free(body);
        }
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "503 Service Unavailable",
                                          "Response memory is unavailable");
    }

    mosaico_board_portal_request_t exchange = {
        .method = method,
        .uri = request->uri,
        .body = body,
        .body_size = body_size,
        .response = response,
        .response_capacity = response_limit,
    };
    const bool handled = s_portal_config.handle_request(
            &exchange, s_portal_config.user_context);
    if (body != NULL) {
        secure_zero(body, body_size);
        free(body);
    }
    if (!handled) {
        free(response);
        return ESP_OK;
    }
    *handled_out = true;

    if (exchange.response != response ||
        exchange.response_capacity != response_limit) {
        free(response);
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "500 Internal Server Error",
                                          "Product mutated its response buffer contract");
    }
    if (exchange.response_size > response_limit) {
        free(response);
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "500 Internal Server Error",
                                          "Product response exceeds its bound");
    }
    if (exchange.response_size == 0) {
        exchange.response_size = strnlen(response, response_limit);
    }
    const uint16_t status = exchange.status_code == 0 ? 200 : exchange.status_code;
    const char *status_text = http_status_text(status);
    if (status_text == NULL) {
        free(response);
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "500 Internal Server Error",
                                          "Product returned an unsupported HTTP status");
    }
    if (!response_content_type_is_valid(exchange.content_type,
                                         sizeof(exchange.content_type))) {
        free(response);
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "500 Internal Server Error",
                                          "Product returned an invalid Content-Type");
    }

    httpd_resp_set_status(request, status_text);
    http_response_headers(request, exchange.content_type[0] != '\0'
                                       ? exchange.content_type
                                       : "application/json; charset=utf-8");
    err = httpd_resp_send(request, response,
                          status == 204 ? 0 : (ssize_t)exchange.response_size);
    free(response);
    return err;
}

static esp_err_t submit_credentials(httpd_req_t *request,
                                    const char *ssid, size_t ssid_len,
                                    const char *password, size_t password_len,
                                    bool json_response)
{
    if (!board_prov_ssid_is_valid(ssid, ssid_len) ||
        !board_prov_password_is_valid(password, password_len)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid SSID or password");
    }

    portal_status_t status = board_network_portal_status_snapshot();
    if (!board_network_accepting_credentials() ||
        status.state == PORTAL_STATE_CONNECTING ||
        status.state == PORTAL_STATE_SUCCESS ||
        board_network_submit_pending_exchange()) {
        return httpd_resp_send_custom_err(request, "409 Conflict",
                                          "Credentials are already being processed");
    }
    /* Cancellation closes admission before it checks for a pending submission.
     * Recheck after claiming so a cancellation cannot strand an accepted
     * request. */
    if (!board_network_accepting_credentials()) {
        finish_failed_credential_submission();
        return httpd_resp_send_custom_err(request, "409 Conflict",
                                          "Provisioning was cancelled");
    }
    board_network_portal_status_set(PORTAL_STATE_CONNECTING, NULL);

    provision_request_t event = {
        .ssid_len = (uint8_t)ssid_len,
        .password_len = (uint8_t)password_len,
    };
    memcpy(event.ssid, ssid, ssid_len);
    memcpy(event.password, password, password_len);

    /* Finish the response before the owner changes channel or disconnects
     * STA. The state machine's ACK hold remains only a TCP drain margin. */
    httpd_resp_set_status(request, "202 Accepted");
    http_response_headers(request, json_response
                                       ? "application/json; charset=utf-8"
                                       : "text/html; charset=utf-8");
    esp_err_t send_err = httpd_resp_send(
            request,
            json_response ? "{\"ok\":true,\"state\":\"connecting\"}"
#if MOSAICO_WITH_WIFI_SETUP_UI
                          : board_prov_connecting_html(),
#else
                          : "Connecting",
#endif
            HTTPD_RESP_USE_STRLEN);
    if (send_err != ESP_OK) {
        finish_failed_credential_submission();
        secure_zero(&event, sizeof(event));
        return send_err;
    }

    esp_err_t err = esp_event_post(BOARD_NETWORK_EVENTS,
                                   BOARD_NETWORK_EVENT_APPLY_CREDENTIALS,
                                   &event, sizeof(event), 0);
    secure_zero(&event, sizeof(event));
    if (err != ESP_OK) {
        finish_failed_credential_submission();
        ESP_LOGW(TAG, "Credential event queue is full: %s",
                 esp_err_to_name(err));
        /* The accepted response is complete. A status poll exposes busy and
         * lets the page retry without duplicating the owner event. */
    }
    return ESP_OK;
}

static esp_err_t send_portal_page(httpd_req_t *request)
{
    http_response_headers(request, "text/html; charset=utf-8");
    if (s_portal_config.html != NULL) {
        if (s_portal_config.content_encoding != NULL) {
            httpd_resp_set_hdr(request, "Content-Encoding",
                               s_portal_config.content_encoding);
        }
        return httpd_resp_send(request,
                               (const char *)s_portal_config.html,
                               (ssize_t)s_portal_config.html_size);
    }
#if MOSAICO_WITH_WIFI_SETUP_UI
    httpd_resp_set_hdr(request, "Content-Encoding", board_prov_portal_content_encoding());
    return httpd_resp_send(request, board_prov_portal_html(), board_prov_portal_html_size());
#else
    return httpd_resp_send_err(request, HTTPD_404_NOT_FOUND, "No setup page installed");
#endif
}

static esp_err_t root_get_handler(httpd_req_t *request)
{
    if (!request_is_from_provision_ap(request)) {
        /* On the joined network "/" leads to the product's page. */
        const char *home = board_prov_http_station_home();
        if (home == NULL) return reject_non_ap_request(request);
        if (network_request_is_unsafe(request, false)) {
            return reject_unsafe_network_request(request, false);
        }
        /* Preserve setup intent when the root redirects to a product page. */
        const char *query = strchr(request->uri, '?');
        char *location = NULL;
        if (query != NULL) {
            const size_t bytes = strlen(home) + strlen(query) + 1u;
            location = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (location == NULL) {
                return httpd_resp_send_custom_err(request, "503 Service Unavailable",
                                                  "Redirect is temporarily unavailable");
            }
            snprintf(location, bytes, "%s%s", home, query);
        }
        httpd_resp_set_status(request, "303 See Other");
        httpd_resp_set_hdr(request, "Location", location != NULL ? location : home);
        http_response_headers(request, "text/plain; charset=utf-8");
        const esp_err_t result = httpd_resp_send(request, NULL, 0);
        free(location);
        return result;
    }
    return send_portal_page(request);
}

static esp_err_t send_scan_response(httpd_req_t *request, bool api_format)
{
    provision_scan_cache_t snapshot = board_prov_scan_snapshot();
    char *json = heap_caps_malloc(PROV_SCAN_JSON_MAX,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (json == NULL) {
        http_response_headers(request, "text/plain; charset=utf-8");
        return httpd_resp_send_custom_err(request, "503 Service Unavailable",
                                          "Wi-Fi scan results are temporarily unavailable");
    }

    size_t used = 0;
    bool ok = board_prov_json_append_format(json, PROV_SCAN_JSON_MAX, &used,
                                            "{\"scanning\":%s,\"generation\":%u,\"%s\":[",
                                            snapshot.scanning ? "true" : "false",
                                            (unsigned)snapshot.generation,
                                            api_format ? "nets" : "aps");
    for (uint8_t i = 0; ok && i < snapshot.count; i++) {
        const provision_ap_t *ap = &snapshot.aps[i];
        ok = board_prov_json_append_format(json, PROV_SCAN_JSON_MAX, &used,
                                           "%s{\"ssid\":", i == 0 ? "" : ",") &&
             board_prov_json_append_string(json, PROV_SCAN_JSON_MAX, &used,
                                           ap->ssid, ap->ssid_len) &&
             board_prov_json_append_format(json, PROV_SCAN_JSON_MAX, &used,
                                           ",\"rssi\":%d,\"secure\":%s%s}",
                                           (int)ap->rssi,
                                           ap->authmode == WIFI_AUTH_OPEN ? "false" : "true",
                                           api_format
                                               ? (ap->authmode == WIFI_AUTH_OPEN
                                                      ? ",\"lock\":false"
                                                      : ",\"lock\":true")
                                               : "");
    }
    ok = ok && board_prov_json_append_format(json, PROV_SCAN_JSON_MAX, &used,
                                             "]}");
    if (!ok) {
        free(json);
        http_response_headers(request, "text/plain; charset=utf-8");
        return httpd_resp_send_custom_err(request, "500 Internal Server Error",
                                          "Wi-Fi scan response is too large");
    }
    http_response_headers(request, "application/json; charset=utf-8");
    esp_err_t err = httpd_resp_send(request, json, used);
    free(json);
    return err;
}

static esp_err_t scan_get_handler(httpd_req_t *request)
{
    if (!request_is_from_provision_ap(request)) {
        return reject_non_ap_request(request);
    }
    char query[32];
    char refresh[4];
    size_t query_len = httpd_req_get_url_query_len(request);
    if (query_len > 0 && query_len < sizeof(query) &&
        httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "refresh", refresh, sizeof(refresh)) == ESP_OK &&
        strcmp(refresh, "1") == 0) {
        (void)esp_event_post(BOARD_NETWORK_EVENTS,
                             BOARD_NETWORK_EVENT_SCAN_REQUEST, NULL, 0, 0);
    }
    return send_scan_response(request, false);
}

static esp_err_t status_get_handler(httpd_req_t *request)
{
    if (!request_is_from_provision_ap(request)) {
        return reject_non_ap_request(request);
    }
    portal_status_t snapshot = board_network_portal_status_snapshot();
    char json[192];
    size_t used = 0;
    bool ok = board_prov_json_append_format(json, sizeof(json), &used,
                                            "{\"state\":\"%s\",\"generation\":%u,\"detail\":",
                                            portal_state_name(snapshot.state),
                                            (unsigned)snapshot.generation) &&
              board_prov_json_append_string(json, sizeof(json), &used,
                                            (const uint8_t *)snapshot.detail,
                                            strnlen(snapshot.detail,
                                                    sizeof(snapshot.detail))) &&
              board_prov_json_append_format(json, sizeof(json), &used, "}");
    if (!ok) {
        http_response_headers(request, "text/plain; charset=utf-8");
        return httpd_resp_send_custom_err(request, "500 Internal Server Error",
                                          "Provisioning status is unavailable");
    }
    http_response_headers(request, "application/json; charset=utf-8");
    esp_err_t err = httpd_resp_send(request, json, used);
    if (err == ESP_OK && snapshot.state == PORTAL_STATE_SUCCESS) {
        /* Keep the AP alive until a browser has received the success state.
         * A hard maximum still releases resources when no client remains. */
        board_network_success_observed_set();
    }
    return err;
}

static const char *api_network_state_name(mosaico_board_network_state_t state)
{
    switch (state) {
    case MOSAICO_BOARD_NETWORK_CONNECTING: return "connecting";
    case MOSAICO_BOARD_NETWORK_ONLINE: return "online";
    case MOSAICO_BOARD_NETWORK_FAILED: return "failed";
    case MOSAICO_BOARD_NETWORK_PROVISIONING:
    case MOSAICO_BOARD_NETWORK_OFFLINE:
    default: return "idle";
    }
}

static esp_err_t api_setup_status_handler(httpd_req_t *request)
{
    portal_status_t portal = board_network_portal_status_snapshot();
    mosaico_board_network_snapshot_t network;
    if (!mosaico_board_network_snapshot(&network)) {
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "503 Service Unavailable",
                                          "Setup status is unavailable");
    }

    char json[1024];
    size_t used = 0;
    bool ok = board_prov_json_append_format(
                    json, sizeof(json), &used,
                    "{\"portal\":{\"state\":\"%s\",\"detail\":",
                    portal_state_name(portal.state)) &&
              board_prov_json_append_string(
                    json, sizeof(json), &used,
                    (const uint8_t *)portal.detail,
                    strnlen(portal.detail, sizeof(portal.detail))) &&
              board_prov_json_append_format(
                    json, sizeof(json), &used,
                    ",\"generation\":%u},\"network\":{\"state\":\"%s\","
                    "\"online\":%s}}",
                    (unsigned)portal.generation,
                    api_network_state_name(network.state),
                    network.state == MOSAICO_BOARD_NETWORK_ONLINE ? "true" : "false");
    if (!ok) {
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "500 Internal Server Error",
                                          "Setup status response is too large");
    }

    http_response_headers(request, "application/json; charset=utf-8");
    return httpd_resp_send(request, json, (ssize_t)used);
}

static esp_err_t api_setup_finish_handler(httpd_req_t *request)
{
    portal_status_t portal = board_network_portal_status_snapshot();
    mosaico_board_network_snapshot_t network;
    if (!mosaico_board_network_snapshot(&network)) {
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "503 Service Unavailable",
                                          "Network status is unavailable");
    }

    const bool provisioned_now =
            portal.state == PORTAL_STATE_SUCCESS &&
            network.state == MOSAICO_BOARD_NETWORK_ONLINE;
    /* A provisioned device may open the setup portal from Settings while its
     * station remains online. WAITING plus open credential admission is the
     * HTTP-task-safe snapshot of the owner's WAIT_CONFIG phase. */
    const bool online_settings_session =
            portal.state == PORTAL_STATE_WAITING &&
            network.state == MOSAICO_BOARD_NETWORK_ONLINE &&
            board_network_accepting_credentials();
    const bool online_portal_session = board_session_ap_is_portal() &&
            network.state == MOSAICO_BOARD_NETWORK_ONLINE;
    if (!provisioned_now && !online_settings_session && !online_portal_session) {
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "409 Conflict",
                                          "Setup cannot finish in the current state");
    }

    /* Drain the acknowledgement before the owner tears down the AP or HTTP
     * server. The existing 1.5 second observed-success hold supplies a final
     * TCP margin for newly provisioned devices. */
    http_response_headers(request, "application/json; charset=utf-8");
    esp_err_t err = httpd_resp_send(request, "{\"ok\":true}",
                                    HTTPD_RESP_USE_STRLEN);
    if (err != ESP_OK) return err;

    if (online_portal_session) {
        /* Its product owns the session lifetime and response-drain grace. */
        return ESP_OK;
    } else if (provisioned_now) {
        board_network_success_observed_set();
    } else {
        board_network_finish_stop_pending_set();
        err = esp_event_post(BOARD_NETWORK_EVENTS,
                             BOARD_NETWORK_EVENT_STOP_PROVISIONING,
                             NULL, 0, pdMS_TO_TICKS(10));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Setup finish event was not queued: %s",
                     esp_err_to_name(err));
        }
    }
    return ESP_OK;
}

static esp_err_t api_status_fallback(httpd_req_t *request)
{
    mosaico_board_network_snapshot_t snapshot;
    if (!mosaico_board_network_snapshot(&snapshot)) {
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "503 Service Unavailable",
                                          "Network status is unavailable");
    }

    const char *ap_ssid = board_network_ap_ssid();
    const bool setup_session = request_is_from_provision_ap(request) && board_session_ap_is_portal();
    const char *page = request_is_from_provision_ap(request) &&
                       !board_session_ap_is_portal() ? "setup" : "home";
    char json[640];
    size_t used = 0;
    bool ok = board_prov_json_append_format(json, sizeof(json), &used,
                                            "{\"portal\":\"%s\",\"setup_session\":%s,\"mdns\":\"%s\",\"ap_ssid\":",
                                            page, setup_session ? "true" : "false", board_network_mdns_hostname()) &&
              board_prov_json_append_string(json, sizeof(json), &used,
                                            (const uint8_t *)ap_ssid,
                                            strnlen(ap_ssid, PROV_AP_SSID_BYTES)) &&
              board_prov_json_append_format(json, sizeof(json), &used,
                                            ",\"sta\":\"%s\",\"ssid\":",
                                            api_network_state_name(snapshot.state)) &&
              board_prov_json_append_string(json, sizeof(json), &used,
                                            (const uint8_t *)snapshot.ssid,
                                            strnlen(snapshot.ssid, sizeof(snapshot.ssid))) &&
              board_prov_json_append_format(json, sizeof(json), &used, ",\"ip\":") &&
              board_prov_json_append_string(json, sizeof(json), &used,
                                            (const uint8_t *)snapshot.ipv4,
                                            strnlen(snapshot.ipv4, sizeof(snapshot.ipv4))) &&
              board_prov_json_append_format(json, sizeof(json), &used,
                                            ",\"rssi\":%d,\"time_synced\":%s}",
                                            (int)snapshot.rssi,
                                            snapshot.time_synchronized ? "true" : "false");
    if (!ok) {
        http_response_headers(request, "application/json; charset=utf-8");
        return httpd_resp_send_custom_err(request, "500 Internal Server Error",
                                          "Network status response is too large");
    }

    http_response_headers(request, "application/json; charset=utf-8");
    esp_err_t err = httpd_resp_send(request, json, (ssize_t)used);
    if (err == ESP_OK && snapshot.state == MOSAICO_BOARD_NETWORK_ONLINE &&
        board_network_portal_status_snapshot().state == PORTAL_STATE_SUCCESS) {
        board_network_success_observed_set();
    }
    return err;
}

static esp_err_t api_not_found(httpd_req_t *request)
{
    httpd_resp_set_status(request, "404 Not Found");
    http_response_headers(request, "application/json; charset=utf-8");
    return httpd_resp_send(request, "{\"error\":\"not_found\"}",
                           HTTPD_RESP_USE_STRLEN);
}

static esp_err_t api_get_handler(httpd_req_t *request)
{
    const bool from_provision_ap = request_is_from_provision_ap(request);
    if (!from_provision_ap &&
        (strcmp(request->uri, "/api/setup/status") == 0 ||
         strcmp(request->uri, "/api/scan") == 0 ||
         strcmp(request->uri, "/api/wifi/scan") == 0)) {
        return reject_non_ap_request(request);
    }
    if (strcmp(request->uri, "/api/setup/status") == 0) {
        return api_setup_status_handler(request);
    }
    if (strcmp(request->uri, "/api/scan") == 0 ||
        strcmp(request->uri, "/api/wifi/scan") == 0) {
        /* Serve the station-mode pre-scan cache. Only trigger a live scan when
         * there is nothing cached yet; a periodic auto-refresh would make the
         * SoftAP+STA radio hop channels and repeatedly hide the setup SSID from
         * phones. An explicit user refresh still lives on /scan?refresh=1. */
        provision_scan_cache_t snapshot = board_prov_scan_snapshot();
        if (!snapshot.scanning && snapshot.count == 0) {
            (void)esp_event_post(BOARD_NETWORK_EVENTS,
                                 BOARD_NETWORK_EVENT_SCAN_REQUEST,
                                 NULL, 0, 0);
        }
        return send_scan_response(request, true);
    }

    if (!from_provision_ap && network_request_is_unsafe(request, false)) {
        return reject_unsafe_network_request(request, false);
    }
    bool handled = false;
    esp_err_t err = dispatch_product_api(request, MOSAICO_BOARD_HTTP_GET,
                                         &handled);
    if (handled || err != ESP_OK) {
        if (handled && strcmp(request->uri, "/api/status") == 0 &&
            board_network_portal_status_snapshot().state == PORTAL_STATE_SUCCESS) {
            board_network_success_observed_set();
        }
        return err;
    }
    if (strcmp(request->uri, "/api/status") == 0) {
        return api_status_fallback(request);
    }
    if (!request_is_from_provision_ap(request)) return reject_non_ap_request(request);
    return api_not_found(request);
}

static esp_err_t api_connect_handler(httpd_req_t *request)
{
    http_response_headers(request, "application/json; charset=utf-8");
    if (!content_type_matches(request, "application/json")) {
        return httpd_resp_send_custom_err(request, "415 Unsupported Media Type",
                                          "Expected JSON data");
    }
    uint8_t *body = NULL;
    size_t body_size = 0;
    esp_err_t err = receive_request_body(request, s_portal_body_limit,
                                         &body, &body_size);
    if (err != ESP_OK) return err;

    char ssid[PROV_SSID_MAX + 1] = {0};
    char password[PROV_PASSWORD_MAX + 1] = {0};
    size_t ssid_len = 0;
    size_t password_len = 0;
    const bool valid = body != NULL &&
                       board_prov_json_parse_credentials(body, body_size,
                                                         ssid, sizeof(ssid), &ssid_len,
                                                         password, sizeof(password),
                                                         &password_len);
    if (body != NULL) {
        secure_zero(body, body_size);
        free(body);
    }
    if (!valid) {
        secure_zero(password, sizeof(password));
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid credential JSON");
    }

    err = submit_credentials(request, ssid, ssid_len,
                             password, password_len, true);
    secure_zero(password, sizeof(password));
    return err;
}

static esp_err_t api_post_handler(httpd_req_t *request)
{
    const bool from_provision_ap = request_is_from_provision_ap(request);
    if (!from_provision_ap &&
        (strcmp(request->uri, "/api/setup/finish") == 0 ||
         strcmp(request->uri, "/api/connect") == 0 ||
         strcmp(request->uri, "/api/wifi/connect") == 0)) {
        return reject_non_ap_request(request);
    }
    if (strcmp(request->uri, "/api/setup/finish") == 0) {
        return api_setup_finish_handler(request);
    }
    if (strcmp(request->uri, "/api/connect") == 0 ||
        strcmp(request->uri, "/api/wifi/connect") == 0) {
        return api_connect_handler(request);
    }

    if (!from_provision_ap && network_request_is_unsafe(request, true)) {
        return reject_unsafe_network_request(request, true);
    }
    bool handled = false;
    esp_err_t err = dispatch_product_api(request, MOSAICO_BOARD_HTTP_POST,
                                         &handled);
    if (handled || err != ESP_OK) return err;
    if (!request_is_from_provision_ap(request)) return reject_non_ap_request(request);

    /* No built-in destructive route: the setup network is open, so a factory
     * reset over it is a product decision with the product's own checks. */
    return api_not_found(request);
}

static esp_err_t configure_post_handler(httpd_req_t *request)
{
    if (!request_is_from_provision_ap(request)) {
        return reject_non_ap_request(request);
    }
    http_response_headers(request, "text/plain; charset=utf-8");
    if (!board_network_accepting_credentials()) {
        return httpd_resp_send_custom_err(request, "409 Conflict",
                                          "Provisioning is not accepting credentials");
    }
    static const char form_type[] = "application/x-www-form-urlencoded";
    if (!content_type_matches(request, form_type)) {
        return httpd_resp_send_custom_err(request, "415 Unsupported Media Type",
                                          "Expected form-encoded data");
    }
    if (request->content_len == 0) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Missing form data");
    }
    if (request->content_len >= PROV_BODY_MAX) {
        return httpd_resp_send_err(request, HTTPD_413_CONTENT_TOO_LARGE,
                                   "Form data is too large");
    }

    char body[PROV_BODY_MAX];
    size_t received = 0;
    unsigned timeout_count = 0;
    while (received < request->content_len) {
        int count = httpd_req_recv(request, body + received,
                                   request->content_len - received);
        if (count == HTTPD_SOCK_ERR_TIMEOUT && timeout_count++ < 2) continue;
        if (count == HTTPD_SOCK_ERR_TIMEOUT) {
            secure_zero(body, received);
            return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT, "Request timed out");
        }
        if (count <= 0) {
            secure_zero(body, received);
            return ESP_FAIL;
        }
        received += (size_t)count;
    }
    if (memchr(body, '\0', received) != NULL) {
        secure_zero(body, received);
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Form data contains a null byte");
    }
    body[received] = '\0';

    char ssid[PROV_SSID_MAX + 1];
    char password[PROV_PASSWORD_MAX + 1];
    size_t ssid_len = 0;
    size_t password_len = 0;
    form_value_result_t ssid_result =
        board_prov_form_get_value(body, "ssid", ssid, sizeof(ssid), &ssid_len);
    form_value_result_t password_result =
        board_prov_form_get_value(body, "password", password, sizeof(password),
                                  &password_len);
    if (ssid_result != FORM_VALUE_OK || password_result != FORM_VALUE_OK) {
        secure_zero(body, sizeof(body));
        secure_zero(password, sizeof(password));
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid SSID or password");
    }
    esp_err_t err = submit_credentials(request, ssid, ssid_len,
                                       password, password_len, false);
    secure_zero(body, sizeof(body));
    secure_zero(password, sizeof(password));
    return err;
}

static esp_err_t redirect_404_handler(httpd_req_t *request, httpd_err_code_t error)
{
    (void)error;
    const bool post = request->method == HTTP_POST;
    const bool from_provision_ap = request_is_from_provision_ap(request);
    if (!from_provision_ap && network_request_is_unsafe(request, post)) {
        return reject_unsafe_network_request(request, post);
    }
    bool handled = false;
    /* The portal contract supports GET and POST. Never present another HTTP
     * method to product code as GET, including HEAD and unsupported verbs. */
    if (request->method == HTTP_GET || post) {
        const mosaico_board_http_method_t method =
            post ? MOSAICO_BOARD_HTTP_POST : MOSAICO_BOARD_HTTP_GET;
        const esp_err_t product_err = dispatch_product_api(request, method, &handled);
        if (handled || product_err != ESP_OK) return product_err;
    }
    /* A static product page needs no request callback. Keep dynamic product
     * routes first, then serve only the declared home, with the same Host
     * validation and encoding as the setup page. */
    const char *home = board_prov_http_station_home();
    if (request->method == HTTP_GET && home != NULL &&
        s_portal_config.html != NULL) {
        const size_t length = strlen(home);
        if (strncmp(request->uri, home, length) == 0 &&
            (request->uri[length] == '\0' || request->uri[length] == '?')) {
            return send_portal_page(request);
        }
    }
    if (!from_provision_ap) {
        return board_prov_http_station_home() != NULL
                   ? api_not_found(request) : reject_non_ap_request(request);
    }
    /* Every captive-portal probe (Apple hotspot-detect, Android generate_204,
     * Windows connecttest/ncsi) lands here through the DNS hijack. A 303 to
     * the portal root — instead of the "success" body each OS expects — makes
     * the OS classify the network as captive and open the setup sheet. The
     * HTML body carries a meta-refresh and a link for clients that render it. */
    const char *captive_uri = board_network_captive_uri();
    httpd_resp_set_status(request, "303 See Other");
    httpd_resp_set_hdr(request, "Location", captive_uri);
    http_response_headers(request, "text/html; charset=utf-8");
    /* 140 bytes of markup plus two copies of the portal URI (31 + 31). */
    char body[224];
    int len = snprintf(body, sizeof(body),
                       "<!DOCTYPE html><meta charset=utf-8>"
                       "<meta http-equiv=refresh content=\"0;url=%s\">"
                       "<title>Mosaico</title><a href=\"%s\">Open the Mosaico setup page</a>",
                       captive_uri, captive_uri);
    /* snprintf returns the untruncated length; never send past the buffer. */
    if (len < 0) len = 0;
    if ((size_t)len >= sizeof(body)) len = (int)sizeof(body) - 1;
    return httpd_resp_send(request, body, (size_t)len);
}

/* The station page is a route of its own, so a visit is not a 404 first
 * (which ESP-IDF logs as a warning); it answers as any product route. */
static esp_err_t station_home_get_handler(httpd_req_t *request)
{
    return redirect_404_handler(request, HTTPD_404_NOT_FOUND);
}

bool board_prov_http_start(httpd_handle_t *server)
{
    if (*server) return true;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    /* The provisioning task never performs flash/NVS access. Credential
     * persistence is serialized by board_store's internal-stack worker, so
     * this short-lived portal stack can safely live in PSRAM. */
    config.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    /* Handlers keep their responses on this stack (the setup status JSON is
     * 1 KiB, the credential form 384 B plus decoded fields, a scan snapshot
     * about 580 B). The 4 KiB default leaves too little for lwIP below them;
     * the stack is in PSRAM, so the headroom costs no internal RAM. */
    config.stack_size = 6144;
    /* macOS captive-network detection opens several requests in parallel.
     * Five sessions avoid starving the actual setup form while staying below
     * ESP-IDF's seven-socket default and its larger transient RAM footprint. */
    config.max_open_sockets = 5;
    config.max_uri_handlers = 7;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;
    config.uri_match_fn = httpd_uri_match_wildcard;
    /* With a station page this server runs all the time: leave ESP-IDF's
     * default control port to a server the product starts itself. */
    config.ctrl_port = ESP_HTTPD_DEF_CTRL_PORT + 1;

    esp_err_t err = httpd_start(server, &config);
    if (err != ESP_OK) {
        *server = NULL;
        ESP_LOGE(TAG, "HTTP provisioning server start failed: %s", esp_err_to_name(err));
        return false;
    }

    const httpd_uri_t root = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = root_get_handler,
    };
    const httpd_uri_t configure = {
        .uri = "/configure",
        .method = HTTP_POST,
        .handler = configure_post_handler,
    };
    const httpd_uri_t scan = {
        .uri = "/scan",
        .method = HTTP_GET,
        .handler = scan_get_handler,
    };
    const httpd_uri_t status = {
        .uri = "/status",
        .method = HTTP_GET,
        .handler = status_get_handler,
    };
    const httpd_uri_t api_get = {
        .uri = "/api/*",
        .method = HTTP_GET,
        .handler = api_get_handler,
    };
    const httpd_uri_t api_post = {
        .uri = "/api/*",
        .method = HTTP_POST,
        .handler = api_post_handler,
    };
    err = httpd_register_uri_handler(*server, &root);
    if (err == ESP_OK) err = httpd_register_uri_handler(*server, &configure);
    if (err == ESP_OK) err = httpd_register_uri_handler(*server, &scan);
    if (err == ESP_OK) err = httpd_register_uri_handler(*server, &status);
    if (err == ESP_OK) err = httpd_register_uri_handler(*server, &api_get);
    if (err == ESP_OK) err = httpd_register_uri_handler(*server, &api_post);
    const httpd_uri_t station_home = {
        .uri = board_prov_http_station_home(),
        .method = HTTP_GET,
        .handler = station_home_get_handler,
    };
    if (err == ESP_OK && station_home.uri != NULL) {
        err = httpd_register_uri_handler(*server, &station_home);
    }
    if (err == ESP_OK) {
        err = httpd_register_err_handler(*server, HTTPD_404_NOT_FOUND,
                                         redirect_404_handler);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP provisioning handler registration failed: %s",
                 esp_err_to_name(err));
        httpd_stop(*server);
        *server = NULL;
        return false;
    }
    return true;
}
