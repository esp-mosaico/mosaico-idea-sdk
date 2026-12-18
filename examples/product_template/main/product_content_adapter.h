#pragma once

#include "mosaico_board_product.h"

#ifdef __cplusplus
extern "C" {
#endif

const mosaico_content_adapter_t *product_content_adapter_get(void);
const mosaico_product_descriptor_t *product_descriptor_get(void);
const mosaico_board_config_t *product_board_config_get(void);
const mosaico_board_product_state_t *product_state_descriptor_get(void);

#ifdef __cplusplus
}
#endif
