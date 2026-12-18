/** Product board-service declaration shared by firmware and the simulator. */
#include "product_content_adapter.h"

const mosaico_board_config_t *product_board_config_get(void)
{
    static mosaico_board_config_t config;
    if (!config.abi_version) {
        config = (mosaico_board_config_t)MOSAICO_BOARD_CONFIG_INIT(
                product_descriptor_get());
        config.product_state = product_state_descriptor_get();
        /* Add process-lifetime clock, portal and MCP descriptors here. */
    }
    return &config;
}
