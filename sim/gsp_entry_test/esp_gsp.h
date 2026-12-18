/* The GSP callback boundary used by the runtime entry's host test. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef void *esp_gsp_handle_t;
typedef int esp_gsp_err_t;
enum { ESP_GSP_OK = 0, ESP_GSP_ERR_NO_MEM = 0x101,
       ESP_GSP_ERR_INVALID_ARG = 0x102, ESP_GSP_ERR_INVALID_STATE = 0x103 };
typedef struct esp_gsp_event { uint32_t arg; } esp_gsp_event_t;
typedef void (*esp_gsp_event_cb_t)(esp_gsp_handle_t, const esp_gsp_event_t *, void *);
typedef void (*esp_gsp_pointer_observer_cb_t)(esp_gsp_handle_t, int32_t, int32_t, bool, void *);
typedef void (*esp_gsp_timer_cb_t)(esp_gsp_handle_t, void *);
esp_gsp_err_t esp_gsp_on_event(esp_gsp_handle_t, esp_gsp_event_cb_t, void *);
esp_gsp_err_t esp_gsp_set_pointer_observer(esp_gsp_handle_t, esp_gsp_pointer_observer_cb_t, void *);
void *esp_gsp_timer_create(esp_gsp_handle_t, uint32_t, esp_gsp_timer_cb_t, void *);
