#pragma once
#include <stdbool.h>

void board_mcp_test_start(void);
bool board_mcp_test_caller(void);
bool board_mcp_test_unchanged(bool volume, int value);
