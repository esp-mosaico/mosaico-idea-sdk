#pragma once
#include "sdkconfig.h"
#if CONFIG_MOSAICO_CAMERA_MCP
#include "mosaico_board_subboard.h"
struct esp_mcp_s;
extern const mosaico_board_subboard_config_t board_camera_subboards;
esp_err_t board_camera_mcp_register(struct esp_mcp_s *engine);
bool board_camera_action_key(bool down);
void board_camera_pump(void);
void board_camera_cancel_pending(void);
#endif
