/** Deterministic expansion-board fixtures for the PC simulator. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mosaico_board_subboard.h"

#ifdef __cplusplus
extern "C" {
#endif

void mosaico_board_sim_subboard_reset(void);

/** Report this board revision; reset restores V1_2. */
void mosaico_board_sim_subboard_set_variant(
        mosaico_board_subboard_board_variant_t variant);

/** Configure one virtual EEPROM. A missing slot is represented by present=false. */
bool mosaico_board_sim_subboard_set_slot(
        mosaico_board_subboard_slot_t slot,
        bool present,
        const void *eeprom_data,
        size_t eeprom_size);

#ifdef __cplusplus
}
#endif
