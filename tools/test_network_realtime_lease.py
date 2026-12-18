#!/usr/bin/env python3
"""Host tests for the fixed-capacity product network realtime leases."""

from __future__ import annotations

import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
PRIVATE = ROOT / "components" / "mosaico_board" / "private"
IMPLEMENTATION = (
    ROOT / "components" / "mosaico_board" / "src" / "board_network_lease.c"
)


HARNESS = r"""
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "board_network_lease.h"

int main(void)
{
    board_network_realtime_lease_manager_t manager = {0};
    uint32_t leases[BOARD_NETWORK_REALTIME_LEASE_CAPACITY] = {0};

    assert(board_network_realtime_lease_allocate(&manager) == 0);
    assert(!board_network_realtime_lease_any(&manager));
    board_network_realtime_lease_start(&manager);

    for (size_t i = 0; i < BOARD_NETWORK_REALTIME_LEASE_CAPACITY; ++i) {
        leases[i] = board_network_realtime_lease_allocate(&manager);
        assert(leases[i] != 0);
        for (size_t j = 0; j < i; ++j) assert(leases[i] != leases[j]);
    }
    assert(board_network_realtime_lease_any(&manager));
    assert(board_network_realtime_lease_allocate(&manager) == 0);

    const uint32_t first = leases[0];
    assert(board_network_realtime_lease_free(&manager, first));
    assert(!board_network_realtime_lease_free(&manager, first));
    assert(!board_network_realtime_lease_free(&manager, 0));
    assert(!board_network_realtime_lease_free(&manager, UINT32_MAX));

    const uint32_t replacement =
        board_network_realtime_lease_allocate(&manager);
    assert(replacement != 0 && replacement != first);
    assert(!board_network_realtime_lease_free(&manager, first));
    assert(board_network_realtime_lease_free(&manager, replacement));

    board_network_realtime_lease_stop(&manager);
    assert(!board_network_realtime_lease_any(&manager));
    assert(board_network_realtime_lease_allocate(&manager) == 0);
    for (size_t i = 1; i < BOARD_NETWORK_REALTIME_LEASE_CAPACITY; ++i) {
        assert(!board_network_realtime_lease_free(&manager, leases[i]));
    }

    board_network_realtime_lease_start(&manager);
    const uint32_t after_restart =
        board_network_realtime_lease_allocate(&manager);
    assert(after_restart != 0 && after_restart != first);
    assert(!board_network_realtime_lease_free(&manager, first));
    assert(board_network_realtime_lease_free(&manager, after_restart));
    assert(!board_network_realtime_lease_any(&manager));
    return 0;
}
"""


class NetworkRealtimeLeaseTests(unittest.TestCase):
    def test_allocator_lifecycle_capacity_and_stale_handles(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            harness = directory / "lease_test.c"
            executable = directory / "lease_test"
            harness.write_text(HARNESS, encoding="utf-8")
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    f"-I{PRIVATE}",
                    str(harness),
                    str(IMPLEMENTATION),
                    "-o",
                    str(executable),
                ],
                check=True,
                cwd=ROOT,
            )
            subprocess.run([str(executable)], check=True, cwd=ROOT)


if __name__ == "__main__":
    unittest.main()
