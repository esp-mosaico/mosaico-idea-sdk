#pragma once
#include "mosaico_scheduler.h"
#include "mosaico_runtime_board.h"

void mosaico_private_scheduler_init(uint32_t now_ms);
void mosaico_private_scheduler_stop(void);
void mosaico_private_scheduler_tick(uint32_t now_ms);
void mosaico_private_scheduler_voice(mosaico_rt_voice_status_t status);
