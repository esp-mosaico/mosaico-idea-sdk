/* Owns: the fixed-capacity realtime Wi-Fi lease allocator.
 * Tested by: network_realtime_lease (tools/test_network_realtime_lease.py
 * compiles it), board_source_contracts. */
#include "board_network_lease.h"

#include <stddef.h>

#define LEASE_SLOT_BITS 4u
#define LEASE_SLOT_MASK ((1u << LEASE_SLOT_BITS) - 1u)
#define LEASE_GENERATION_MAX (UINT32_MAX >> LEASE_SLOT_BITS)

_Static_assert(BOARD_NETWORK_REALTIME_LEASE_CAPACITY <= LEASE_SLOT_MASK,
               "lease handle has too few slot bits");

void board_network_realtime_lease_start(
        board_network_realtime_lease_manager_t *manager)
{
    if (manager == NULL) return;
    manager->accepting = true;
}

void board_network_realtime_lease_stop(
        board_network_realtime_lease_manager_t *manager)
{
    if (manager == NULL) return;
    manager->accepting = false;
    manager->active_count = 0;
    for (size_t i = 0; i < BOARD_NETWORK_REALTIME_LEASE_CAPACITY; i++) {
        manager->slots[i].active = false;
    }
}

uint32_t board_network_realtime_lease_allocate(
        board_network_realtime_lease_manager_t *manager)
{
    if (manager == NULL || !manager->accepting ||
        manager->active_count >= BOARD_NETWORK_REALTIME_LEASE_CAPACITY) {
        return 0;
    }

    for (size_t i = 0; i < BOARD_NETWORK_REALTIME_LEASE_CAPACITY; i++) {
        board_network_realtime_lease_slot_t *slot = &manager->slots[i];
        if (slot->active) continue;

        slot->generation++;
        if (slot->generation == 0 ||
            slot->generation > LEASE_GENERATION_MAX) {
            slot->generation = 1;
        }
        slot->active = true;
        manager->active_count++;
        return (slot->generation << LEASE_SLOT_BITS) | (uint32_t)(i + 1u);
    }
    return 0;
}

bool board_network_realtime_lease_free(
        board_network_realtime_lease_manager_t *manager,
        uint32_t handle)
{
    if (manager == NULL || handle == 0) return false;

    const uint32_t encoded_slot = handle & LEASE_SLOT_MASK;
    const uint32_t generation = handle >> LEASE_SLOT_BITS;
    if (encoded_slot == 0 ||
        encoded_slot > BOARD_NETWORK_REALTIME_LEASE_CAPACITY ||
        generation == 0) {
        return false;
    }

    board_network_realtime_lease_slot_t *slot =
        &manager->slots[encoded_slot - 1u];
    if (!slot->active || slot->generation != generation) return false;

    slot->active = false;
    if (manager->active_count > 0) manager->active_count--;
    return true;
}

bool board_network_realtime_lease_any(
        const board_network_realtime_lease_manager_t *manager)
{
    return manager != NULL && manager->active_count > 0;
}
