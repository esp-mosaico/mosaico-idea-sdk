/**
 * Fixed-capacity realtime network lease allocator.
 *
 * The allocator has no synchronization of its own. board_network.c protects
 * every call with its realtime lock, then asks the network owner event loop to
 * apply the aggregate Wi-Fi policy.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_NETWORK_REALTIME_LEASE_CAPACITY 8u

typedef struct {
    uint32_t generation;
    bool active;
} board_network_realtime_lease_slot_t;

typedef struct {
    board_network_realtime_lease_slot_t
        slots[BOARD_NETWORK_REALTIME_LEASE_CAPACITY];
    uint8_t active_count;
    bool accepting;
} board_network_realtime_lease_manager_t;

/** Enable allocation without disturbing slot generations from an older run. */
void board_network_realtime_lease_start(
        board_network_realtime_lease_manager_t *manager);

/** Invalidate every outstanding handle and reject new allocations. */
void board_network_realtime_lease_stop(
        board_network_realtime_lease_manager_t *manager);

/** Return zero when stopped or at capacity. */
uint32_t board_network_realtime_lease_allocate(
        board_network_realtime_lease_manager_t *manager);

/** Reject zero, malformed, stale and already-released handles. */
bool board_network_realtime_lease_free(
        board_network_realtime_lease_manager_t *manager,
        uint32_t handle);

bool board_network_realtime_lease_any(
        const board_network_realtime_lease_manager_t *manager);

#ifdef __cplusplus
}
#endif
