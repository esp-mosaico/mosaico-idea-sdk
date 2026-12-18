#pragma once
#include "mosaico_board_product.h"
#include "mosaico_board_mcp.h"

/* The product owns these optional hooks for the lifetime of the firmware.
 * Each runs on GSP. Do not block on storage, network or hardware. */
typedef struct {
    uint8_t home_styles;
    bool settings;
    bool motion;
    bool (*queue_rain)(unsigned minutes);
    bool (*cached_tides)(char *out, size_t capacity);
    bool (*request_album_confirmation)(void);
} product_voice_hooks_t;

esp_err_t product_register_voice_tools(struct esp_mcp_s *engine, void *user_context);
