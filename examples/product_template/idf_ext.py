"""Fail-closed ESP-IDF CLI policy for retained factory recovery."""

from __future__ import annotations

from typing import Any, Iterable


# Keep this list aligned with the reviewed ESP-IDF serial extensions and the
# CMake retained-recovery guard. The direct erase and eFuse actions bypass the
# CMake build graph; merge-bin and UF2 can create an aggregate with the normal
# application at the retained factory offset. mosaico-flash is the USB-CDC
# extension of the earlier esp-mosaico BSP bundle (the current BSP ships none);
# it writes the full flash_args set, including the factory offset, so it stays
# refused here like flash.
BLOCKED_IDF_ACTIONS = frozenset(
    {
        "app-flash",
        "bootloader-flash",
        "dfu",
        "dfu-flash",
        "efuse-burn",
        "efuse-burn-key",
        "efuse-read-protect",
        "efuse-write-protect",
        "encrypted-app-flash",
        "encrypted-bootloader-flash",
        "encrypted-flash",
        "encrypted-otadata-flash",
        "encrypted-partition-table-flash",
        "erase-flash",
        "erase-otadata",
        "erase_flash",
        "erase_otadata",
        "flash",
        "merge-bin",
        "mosaico-flash",
        "otadata-flash",
        "partition-table-flash",
        "switch-ota-partition",
        "switch_ota_partition",
        "uf2",
        "uf2-app",
    }
)

REFUSAL_TEXT = (
    "Raw ESP-IDF write, erase, and aggregate-image actions are disabled because "
    "this project retains the esp-mosaico-utils Recovery. Use mosaico.py iris "
    "app-update or system-update for updates, and "
    "tools/migrate_to_utils_recovery.py for first provisioning."
)


def blocked_action_names(tasks: Iterable[Any]) -> tuple[str, ...]:
    """Return requested unsafe action names without expanding dependencies."""

    return tuple(
        sorted(
            {
                name
                for task in tasks
                if isinstance((name := getattr(task, "name", None)), str)
                and name in BLOCKED_IDF_ACTIONS
            }
        )
    )


def refuse_retained_recovery_writes(ctx: Any, global_args: Any, tasks: Iterable[Any]) -> None:
    """Stop unsafe idf.py actions before dependency resolution or tool launch."""

    del ctx, global_args
    blocked = blocked_action_names(tasks)
    if not blocked:
        return
    message = f"{REFUSAL_TEXT} Refused action(s): {', '.join(blocked)}"
    try:
        from idf_py_actions.errors import FatalError
    except ImportError as error:
        # The extension is normally imported by idf.py, where FatalError is
        # available. Retain fail-closed behavior for isolated host tests too.
        raise RuntimeError(message) from error
    raise FatalError(message)


def action_extensions(base_actions: dict[str, Any], project_path: str) -> dict[str, Any]:
    """Register the policy through ESP-IDF's project extension API."""

    del base_actions, project_path
    return {
        "version": "1.0.0",
        "global_action_callbacks": [refuse_retained_recovery_writes],
    }
