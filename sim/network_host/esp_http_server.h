#pragma once
#include "esp_err.h"
typedef void *httpd_handle_t;
typedef struct httpd_req httpd_req_t;
esp_err_t httpd_stop(httpd_handle_t handle);
