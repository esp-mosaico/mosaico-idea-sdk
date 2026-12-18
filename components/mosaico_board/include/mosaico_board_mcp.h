#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_mcp_engine.h"
#include "esp_mcp_tool.h"
#include "esp_mcp_property.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Set the selected provider key in NVS. Pass "" to erase. Reconnect to
 * refresh discovery. Server-side search stores no credentials on the device. */
esp_err_t mosaico_board_mcp_set_search_key(const char *key);

/* Consumes the properties on both success and failure. */
esp_err_t mosaico_board_mcp_add(struct esp_mcp_s *engine, const char *name, const char *description,
                                esp_mcp_tool_callback_ex_t callback, esp_mcp_property_t **properties, size_t count);
esp_err_t mosaico_board_mcp_answer(esp_mcp_tool_result_t *result, bool ok, const char *text);

/* Called from an MCP worker only. Copies up to 128 bytes of value data.
 * The handler runs on the UI thread and must not block or retain pointers.
 * It can report completion of a submission, not of a subsequent long job. */
typedef bool (*mosaico_board_mcp_ui_fn)(const void *data, size_t size, char *reply, size_t capacity);
esp_err_t mosaico_board_mcp_dispatch(esp_mcp_tool_result_t *result, mosaico_board_mcp_ui_fn apply,
                                     const void *data, size_t size);

#ifdef __cplusplus
}
#endif
