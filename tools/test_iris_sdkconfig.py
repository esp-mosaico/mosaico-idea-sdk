#!/usr/bin/env python3
"""Application contract tests for ESP-Iris under the esp-mosaico-utils Recovery."""

from __future__ import annotations

import unittest

from verify_sdkconfig import (
    REQUIRED,
    WIFI_REMOTE_REQUIRED,
    verification_failures,
)


def application() -> dict[str, str]:
    # The follow-up quiet window is product-tunable, so REQUIRED leaves it out.
    return {
        **REQUIRED,
        **WIFI_REMOTE_REQUIRED,
        "CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS": "512",
    }


class IrisSdkconfigTests(unittest.TestCase):
    def direct(self) -> dict[str, str]:
        result = {key: value for key, value in application().items()
                  if not key.startswith(("CONFIG_ESP_IRIS_", "CONFIG_MOSAICO_IRIS_"))
                  and key not in {"CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE",
                                  "CONFIG_ESP_COREDUMP_ENABLE",
                                  "CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH"}}
        result.update({"CONFIG_MOSAICO_BOARD_DIRECT_USB_CONSOLE": "1",
                       "CONFIG_MOSAICO_BOARD_DIRECT_USB_AUTO_DOWNLOAD": "1",
                       "CONFIG_TINYUSB_CDC_ENABLED": "1",
                       "CONFIG_TINYUSB_CDC_COUNT": "1",
                       "CONFIG_ESP_COREDUMP_ENABLE_TO_NONE": "1"})
        return result

    def test_voice_heap_experiment_requires_matching_reserve(self) -> None:
        marker = "CONFIG_MOSAICO_BOARD_VOICE_HEAP_32K"
        reserve = "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL"
        self.assertTrue(verification_failures({**application(), reserve: "32768"}))
        self.assertTrue(verification_failures({**application(), marker: "1"}))
        self.assertEqual(verification_failures({**application(), marker: "1", reserve: "32768"}), [])

    def test_direct_profile_requires_its_usb_owner_and_common_memory_rules(self) -> None:
        self.assertEqual([], verification_failures(self.direct(), without_iris=True))
        for key in ("CONFIG_MOSAICO_BOARD_DIRECT_USB_CONSOLE",
                    "CONFIG_MOSAICO_BOARD_DIRECT_USB_AUTO_DOWNLOAD",
                    "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL",
                    "CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC"):
            with self.subTest(key=key):
                changed = self.direct()
                changed.pop(key)
                self.assertTrue(any(key in failure for failure in
                                    verification_failures(changed, without_iris=True)))

    def test_direct_profile_rejects_recovery_components_and_cdc_conflicts(self) -> None:
        for key, value in (("CONFIG_ESP_IRIS_ENABLE", "1"),
                           ("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE", "1"),
                           ("CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH", "1"),
                           ("CONFIG_TINYUSB_CDC_COUNT", "2")):
            with self.subTest(key=key):
                changed = {**self.direct(), key: value}
                self.assertTrue(any(key in failure for failure in
                                    verification_failures(changed, without_iris=True)))

    def test_direct_configuration_cannot_satisfy_the_retained_profile(self) -> None:
        self.assertTrue(verification_failures(self.direct()))

    def test_application_identity_must_match_the_recovery_contract(self) -> None:
        for key, value in [
            ("CONFIG_ESP_IRIS_FIRMWARE_ROLE", "0"),
            ("CONFIG_ESP_IRIS_FIRMWARE_ROLE", "2"),
            ("CONFIG_ESP_IRIS_LAYOUT_ID", '"mosaico-retained-recovery-1m-v1"'),
            ("CONFIG_ESP_IRIS_PRODUCT_CONTRACT", '"other/v1"'),
            ("CONFIG_ESP_IRIS_RECOVERY_ABI", "1"),
        ]:
            with self.subTest(key=key, value=value):
                changed = {**application(), key: value}
                self.assertTrue(any(key in failure
                                    for failure in verification_failures(changed)))

    def test_application_requires_recovery_assisted_ota(self) -> None:
        self.assertEqual([], verification_failures(application()))

        direct_writer = application()
        direct_writer["CONFIG_ESP_IRIS_OTA"] = "1"
        failures = verification_failures(direct_writer)
        self.assertTrue(
            any("CONFIG_ESP_IRIS_OTA" in failure for failure in failures),
            failures,
        )

    def test_product_followup_quiet_window_can_tune_within_safe_range(self) -> None:
        tuned = {**application(), "CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS": "192"}
        self.assertEqual([], verification_failures(tuned))

        for value in ("159", "1001", "invalid"):
            with self.subTest(value=value):
                changed = {**tuned, "CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS": value}
                failures = verification_failures(changed)
                self.assertTrue(
                    any("CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS" in failure
                        for failure in failures),
                    failures,
                )

    def test_recovery_shared_state_and_inventory_are_required(self) -> None:
        # The Recovery shares the crash-loop record through sysmeta and reads
        # a System Update result back through the application's inventory.
        for key in ("CONFIG_ESP_IRIS_NVS_PARTITION_NAME",
                    "CONFIG_ESP_IRIS_SYSTEM_INVENTORY"):
            with self.subTest(key=key):
                changed = application()
                changed.pop(key)
                self.assertTrue(any(key in failure
                                    for failure in verification_failures(changed)))
        default_nvs = {**application(), "CONFIG_ESP_IRIS_NVS_PARTITION_NAME": '"nvs"'}
        self.assertTrue(verification_failures(default_nvs))

    def test_application_rejects_unaccepted_diagnostic_image(self) -> None:
        diagnostic = application()
        diagnostic.pop("CONFIG_MOSAICO_IRIS_AUTO_ACCEPT")
        self.assertTrue(any("CONFIG_MOSAICO_IRIS_AUTO_ACCEPT" in failure
                            for failure in verification_failures(diagnostic)))

    def test_only_the_application_profile_exists(self) -> None:
        # The Recovery is built and verified by esp-mosaico-utils.
        for profile in ("recovery", "candidate"):
            with self.subTest(profile=profile):
                with self.assertRaisesRegex(ValueError, "unsupported"):
                    verification_failures(application(), profile=profile)


if __name__ == "__main__":
    unittest.main()
