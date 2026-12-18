#pragma once
#include "esp_http_server.h"
bool esp_claw_http_authorize(httpd_req_t *request);
esp_err_t esp_claw_http_register_routes(httpd_handle_t server);
