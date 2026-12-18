/* Product-owned ABI-v3 GSP scene access. The generated product-only header
 * provides bindings and callbacks without exposing runtime startup or input. */
#pragma once

#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The composed UI handle, borrowed only from a product callback on the runtime
 * render thread (on_start/on_event/on_scene_event/on_tap/on_frame).
 * NULL before startup. */
esp_gsp_handle_t mosaico_gsp_product_ui(void);

#ifdef __cplusplus
}
#endif
