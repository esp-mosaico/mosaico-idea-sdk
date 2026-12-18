#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
void board_voice_media_receive(bool notification, const char *text, size_t len);
void board_voice_media_init(void);
bool board_voice_media_interrupted(uint32_t stream);
void board_voice_media_pump(void);
bool board_voice_media_idle(void);
void board_voice_media_cancel(void);
bool board_voice_media_shutdown(uint32_t timeout_ms);
