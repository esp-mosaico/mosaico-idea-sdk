#!/usr/bin/env python3
"""Verify the generated configuration required by Mosaico IDEA SDK."""

from __future__ import annotations

import argparse
import json
import re
from pathlib import Path


REQUIRED = {
    "CONFIG_IDF_TARGET_ESP32S31": "1",
    # The S31 at 320 MHz needs PVT auto dbias (ESP-IDF's pmu_init()); without
    # it the fixed dbias flips bits under load (mosaico_board/src/board_supply.c).
    "CONFIG_ESP_ENABLE_PVT": "1",
    "CONFIG_ESPTOOLPY_FLASHMODE_DIO": "1",
    "CONFIG_ESPTOOLPY_FLASHFREQ_80M": "1",
    # ESP-Iris exclusively owns TinyUSB CDC0. UART remains the early-log
    # console; USB Serial/JTAG is not connected to the Mosaico USB port.
    "CONFIG_ESP_CONSOLE_UART_DEFAULT": "1",
    "CONFIG_ESP_IRIS_ENABLE": "1",
    "CONFIG_ESP_IRIS_FIRMWARE_ROLE": "1",
    "CONFIG_ESP_IRIS_PRODUCT_CONTRACT": '"esp-mosaico/v2"',
    "CONFIG_ESP_IRIS_BOARD_ID": '"esp-mosaico"',
    # esp-mosaico-utils Recovery contract (mosaico_cli/product_contract.py).
    "CONFIG_ESP_IRIS_LAYOUT_ID": '"mosaico-retained-test-2m-v2"',
    "CONFIG_ESP_IRIS_RECOVERY_ABI": "2",
    "CONFIG_ESP_IRIS_NVS_PARTITION_NAME": '"sysmeta"',
    "CONFIG_ESP_IRIS_SYSTEM_INVENTORY": "1",
    "CONFIG_ESP_IRIS_TRANSPORT_USB": "1",
    "CONFIG_ESP_IRIS_OTA_DEFAULT_VIA_RECOVERY": "1",
    "CONFIG_ESP_IRIS_USB_PRODUCT": '"ESP-Mosaico"',
    "CONFIG_MOSAICO_IRIS_AUTO_ACCEPT": "1",
    "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE": "1",
    "CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION": "1",
    "CONFIG_TINYUSB_CDC_COUNT": "2",
    "CONFIG_TINYUSB_CDC_RX_BUFSIZE": "4096",
    "CONFIG_TINYUSB_CDC_TX_BUFSIZE": "4096",
    "CONFIG_TINYUSB_CDC_EP_BUFSIZE": "4096",
    "CONFIG_BSP_CO5300_ENABLE_TE": "1",
    # Haptics (v2.8.0) render on the BSP's LEDC PWM motor path (GPIO8).
    "CONFIG_BSP_MOTOR_ENABLE_PWM": "1",
    "CONFIG_ESP_COREDUMP_ENABLE": "1",
    "CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH": "1",
    "CONFIG_IDF_EXPERIMENTAL_FEATURES": "1",
    "CONFIG_SPIRAM_MODE_OCT": "1",
    "CONFIG_SPIRAM_SPEED_250M": "1",
    "CONFIG_COMPILER_OPTIMIZATION_PERF": "1",
    "CONFIG_FREERTOS_HZ": "1000",
    # The UI: GSP's render and decode stacks in PSRAM (docs/SRAM-OPTIMIZATION.md).
    "CONFIG_ESP_GSP_RENDER_TASK_STACK_PSRAM": "1",
    "CONFIG_ESP_GSP_DECODE_TASK_STACK_PSRAM": "1",
    # ESP-GSP 1.5 lowered its drag start and fling thresholds; the reviewed
    # gesture feel keeps 24 and 32 px.
    "CONFIG_ESP_GSP_DRAG_START_PX": "24",
    "CONFIG_ESP_GSP_SCENE_SWIPE_MIN_FLING_PX": "32",
    "CONFIG_MOSAICO_XIAOZHI_ENABLE": "1",
    "CONFIG_MOSAICO_XIAOZHI_ALLOW_MQTT": "1",
    "CONFIG_MOSAICO_VOICE_TASK_STACK_SIZE": "32768",
    "CONFIG_MOSAICO_VOICE_FEEDER_TASK_STACK_SIZE": "40960",
    "CONFIG_MOSAICO_VOICE_FEEDER_TASK_CORE": "1",
    "CONFIG_MOSAICO_VOICE_FEEDER_TASK_PRIORITY": "8",
    "CONFIG_MOSAICO_VOICE_WS_SEND_TIMEOUT_MS": "1500",
    "CONFIG_MOSAICO_VOICE_WS_NETWORK_TIMEOUT_MS": "5000",
    "CONFIG_MOSAICO_VOICE_RX_QUEUE_PACKETS": "20",
    "CONFIG_XIAOZHI_MCP_STACK_IN_PSRAM": "1",
    "CONFIG_XIAOZHI_MCP_WORKER_STACK_SIZE": "16384",
    "CONFIG_XIAOZHI_INFO_TIMEOUT_MS": "5000",
    "CONFIG_XIAOZHI_AUDIO_TASK_ALLOC_DYNAMIC": "1",
    "CONFIG_XIAOZHI_STACK_IN_PSRAM": "1",
    "CONFIG_XIAOZHI_AUDIO_TASK_CORE": "1",
    "CONFIG_XIAOZHI_AUDIO_TASK_PRIORITY": "9",
    "CONFIG_MOSAICO_VOICE_TASK_CORE": "1",
    "CONFIG_MOSAICO_VOICE_TASK_PRIORITY": "10",
    "CONFIG_MOSAICO_AFE_HIGH_PERF": "1",
    "CONFIG_MOSAICO_AFE_FETCH_TASK_STACK_SIZE": "4096",
    "CONFIG_MOSAICO_AFE_FETCH_TASK_CORE": "1",
    "CONFIG_MOSAICO_AFE_FETCH_TASK_PRIORITY": "6",
    "CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE": "1",
    "CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS": "10000",
    "CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MAX_LEVEL": "48",
    "CONFIG_MOSAICO_WAKE_FOLLOWUP_ABS_LEVEL": "64",
    "CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS": "960",
    "CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS": "480",
    "CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS": "160",
    "CONFIG_MOSAICO_WAKE_CONTINUOUS_SESSION_MAX_SECONDS": "180",
    "CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE": "1",
    "CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC": "1",
    "CONFIG_MBEDTLS_DYNAMIC_BUFFER": "1",
    "CONFIG_SPIRAM_XIP_FROM_PSRAM": "1",
    "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL": "256",
    "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL": "49152",
    "CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP": "1",
    "CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM": "1",
    "CONFIG_NVS_ALLOCATE_CACHE_IN_SPIRAM": "1",
    "CONFIG_MOSAICO_WIFI_REALTIME_POWER_POLICY": "1",
    "CONFIG_ESP_WIFI_NVS_ENABLED": "1",
    "CONFIG_ESP_WIFI_SOFTAP_SUPPORT": "1",
    "CONFIG_ESP_WIFI_AMPDU_TX_ENABLED": "1",
    "CONFIG_ESP_WIFI_TX_BA_WIN": "6",
    "CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM": "16",
    "CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM": "32",
    "CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM": "20",
    "CONFIG_ESP_WIFI_CACHE_TX_BUFFER_NUM": "32",
    "CONFIG_ESP_WIFI_MGMT_SBUF_NUM": "8",
    "CONFIG_ESP_WIFI_DYNAMIC_RX_MGMT_BUFFER": "1",
    "CONFIG_LWIP_DHCPS": "1",
    "CONFIG_LWIP_IPV4": "1",
    "CONFIG_LWIP_UDP_RECVMBOX_SIZE": "16",
    "CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE": "4096",
    "CONFIG_AUDIO_DECODER_OPUS_SUPPORT": "1",
    "CONFIG_AUDIO_ENCODER_OPUS_SUPPORT": "1",
}

FORBIDDEN = {
    "CONFIG_LWIP_IPV6",
    "CONFIG_ESP_COREDUMP_ENABLE_TO_NONE",
    "CONFIG_ESP_COREDUMP_ENABLE_TO_UART",
    # The bundled BSP declares no USB console; these stay forbidden in case a
    # BSP that has one (the earlier esp-mosaico bundle) is selected again.
    "CONFIG_BSP_USB_CONSOLE",
    "CONFIG_BSP_USB_CONSOLE_AUTO_INIT",
    "CONFIG_BSP_USB_AUTO_DOWNLOAD",
    # The BSP hands the raw panel and touch to the renderer; its LVGL display
    # path would pull esp_lvgl_adapter and LVGL into the firmware.
    "CONFIG_BSP_DISPLAY_LVGL_ENABLE",
    "CONFIG_ESP_IRIS_OTA",
    "CONFIG_ESP_IRIS_OTA_ALLOW_APPLICATION_FALLBACK",
    "CONFIG_ESP_IRIS_TRANSPORT_TCP",
    "CONFIG_ESP_IRIS_TRANSPORT_USB_SERIAL_JTAG",
    "CONFIG_XIAOZHI_SYNC_SYSTEM_TIME_FROM_SERVER",
    "CONFIG_XIAOZHI_AUDIO_TASK_ALLOC_STATIC",
    "CONFIG_MCP_TRANSPORT_HTTP_SERVER",
    "CONFIG_MCP_TRANSPORT_HTTP_CLIENT",
    "CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE",
    "CONFIG_MOSAICO_XIAOZHI_PREFER_WEBSOCKET",
    # Arbitrary-speech interruption remains an experiment: enclosure tests
    # could not separate residual reply echo from real double-talk safely.
    "CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE",
    "CONFIG_MOSAICO_WAKE_BARGE_CORRELATION_TELEMETRY",
    "CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER",
    "CONFIG_ESP_WIFI_IRAM_OPT",
    "CONFIG_ESP_WIFI_RX_IRAM_OPT",
    "CONFIG_ESP_WIFI_STATIC_RX_MGMT_BUFFER",
    "CONFIG_BT_ENABLED",
    "CONFIG_BLUEDROID_ENABLED",
    "CONFIG_BT_NIMBLE_ENABLED",
    # The UI draws no JPEG, and an enabled decoder is linked into every image.
    "CONFIG_ESP_GSP_ENABLE_JPEG",
    # Pinned S31: linker cursor failure and reproduced BSS restart watchdogs.
    "CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY",
    "CONFIG_SPIRAM_ALLOW_NOINIT_SEG_EXTERNAL_MEMORY",
    # These experiments have no complete hardware/callback qualification yet.
    "CONFIG_FREERTOS_PLACE_TASK_STACKS_IN_EXT_RAM",
    "CONFIG_ESP_EVENT_LOOP_IN_EXT_RAM",
    "CONFIG_SPI_FLASH_AUTO_SUSPEND",
    # The Mosaico USB connector is wired to the OTG PHY.
    "CONFIG_USJ_ENABLE_USB_SERIAL_JTAG",
    "CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG",
}

# TinyUSB is required, but only behind the ESP-Iris binary Gateway transport.
# Ownership is enforced through the exact required and forbidden symbols above.
FORBIDDEN_PREFIXES = ()

DEFAULT_USB_PRODUCT = "ESP-Mosaico"

# Four entries were dropped here when the S31 port landed, because the target
# does not declare them and an unsatisfiable requirement enforces nothing except
# a permanent gate failure for every BLE-enabled product:
#
#   CONFIG_BSP_LCD_DRAW_BUF_HEIGHT / _DOUBLE  - no such knobs in the CO5300 BSP,
#       which renders TE-synchronized into PSRAM surfaces rather than internal
#       row chunks. Neither symbol is declared by ESP-IDF or the Mosaico BSP.
#   CONFIG_BT_CTRL_BLE_MAX_ACT / _RUN_IN_FLASH_ONLY - declared only by the
#       esp32c2/esp32c3 controller Kconfigs, not by the S31 controller.
#
# ESP-IDF drops an unknown CONFIG_ line with only a warning, so a product cannot
# satisfy these by setting them either. Do not re-add a requirement without
# first confirming the symbol is declared for esp32s31.
PRODUCT_NIMBLE_REQUIRED = {
    "CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM": "6",
    "CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM": "16",
    "CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM": "3",
    "CONFIG_MQTT_TASK_CORE_SELECTION_ENABLED": "1",
    "CONFIG_MQTT_USE_CORE_0": "1",
    "CONFIG_BT_ENABLED": "1",
    "CONFIG_BT_NIMBLE_ENABLED": "1",
    "CONFIG_BT_CONTROLLER_ENABLED": "1",
    "CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL": "1",
    "CONFIG_BT_NIMBLE_MEM_OPTIMIZATION": "1",
    "CONFIG_BT_NIMBLE_STATIC_TO_DYNAMIC": "1",
    "CONFIG_BT_NIMBLE_PINNED_TO_CORE": "0",
    "CONFIG_BT_NIMBLE_PINNED_TO_CORE_0": "1",
    "CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE": "4096",
    "CONFIG_BT_NIMBLE_LOG_LEVEL_WARNING": "1",
    "CONFIG_BT_NIMBLE_ROLE_PERIPHERAL": "1",
    "CONFIG_BT_NIMBLE_ROLE_BROADCASTER": "1",
    "CONFIG_BT_NIMBLE_GATT_SERVER": "1",
    "CONFIG_BT_NIMBLE_SECURITY_ENABLE": "1",
    "CONFIG_BT_NIMBLE_SM_SC": "1",
    "CONFIG_BT_NIMBLE_SM_SC_ONLY": "0",
    "CONFIG_BT_NIMBLE_NVS_PERSIST": "1",
    "CONFIG_BT_NIMBLE_MAX_BONDS": "3",
    "CONFIG_BT_NIMBLE_MAX_CONNECTIONS": "1",
    "CONFIG_BT_NIMBLE_MAX_CCCDS": "2",
    "CONFIG_BT_NIMBLE_WHITELIST_SIZE": "1",
    "CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU": "256",
    "CONFIG_BT_NIMBLE_RECONFIG_MTU": "1",
    "CONFIG_BT_NIMBLE_ATT_MAX_PREP_ENTRIES": "1",
    "CONFIG_BT_NIMBLE_GATT_MAX_PROCS": "1",
}

PRODUCT_NIMBLE_HOST_STACK_ALLOWED = frozenset(("4096", "6144"))
# ESP32-S31 compiles against native CONFIG_ESP_WIFI_* with PSRAM-backed Wi-Fi/lwIP.
# Allow either the legacy compact NimBLE buffer tuple (6/16/3) or the audio-streaming
# tuple (8-16 static RX, 16-32 dynamic RX, 8-20 static TX, 32-64 cached TX, 8-32 mgmt).
PRODUCT_NIMBLE_WIFI_STATIC_RX_ALLOWED = frozenset(("6", "8", "10", "16"))
PRODUCT_NIMBLE_WIFI_DYNAMIC_RX_ALLOWED = frozenset(("16", "32"))
PRODUCT_NIMBLE_WIFI_STATIC_TX_ALLOWED = frozenset(("3", "8", "10", "12", "16", "20"))
PRODUCT_NIMBLE_WIFI_CACHE_TX_ALLOWED = frozenset(("32", "64"))
PRODUCT_NIMBLE_WIFI_MGMT_SBUF_ALLOWED = frozenset(("8", "16", "32"))

PRODUCT_NIMBLE_FORBIDDEN = {
    "CONFIG_BT_BLUEDROID_ENABLED",
    "CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_INTERNAL",
    "CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_DEFAULT",
    "CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_IRAM_8BIT",
    "CONFIG_BT_NIMBLE_LOG_LEVEL_INFO",
    "CONFIG_BT_NIMBLE_LOG_LEVEL_DEBUG",
    "CONFIG_BT_NIMBLE_PINNED_TO_CORE_1",
    "CONFIG_BT_NIMBLE_ROLE_CENTRAL",
    "CONFIG_BT_NIMBLE_GATT_CLIENT",
    "CONFIG_BT_NIMBLE_SM_LEGACY",
    "CONFIG_BT_NIMBLE_SM_SC_DEBUG_KEYS",
    "CONFIG_BT_NIMBLE_ENABLE_CONN_REATTEMPT",
    "CONFIG_BT_NIMBLE_50_FEATURE_SUPPORT",
    "CONFIG_BT_NIMBLE_DTM_MODE_TEST",
    "CONFIG_BT_NIMBLE_SM_SIGN_CNT",
    "CONFIG_BT_NIMBLE_CPFD_CAFD",
    "CONFIG_BT_NIMBLE_EXTRA_ADV_FIELDS",
    "CONFIG_MQTT_USE_CORE_1",
    "CONFIG_BT_CTRL_DTM_ENABLE",
    "CONFIG_BT_NIMBLE_PROX_SERVICE",
    "CONFIG_BT_NIMBLE_ANS_SERVICE",
    "CONFIG_BT_NIMBLE_CTS_SERVICE",
    "CONFIG_BT_NIMBLE_HTP_SERVICE",
    "CONFIG_BT_NIMBLE_IPSS_SERVICE",
    "CONFIG_BT_NIMBLE_TPS_SERVICE",
    "CONFIG_BT_NIMBLE_IAS_SERVICE",
    "CONFIG_BT_NIMBLE_LLS_SERVICE",
    "CONFIG_BT_NIMBLE_SPS_SERVICE",
    "CONFIG_BT_NIMBLE_HR_SERVICE",
    "CONFIG_BT_NIMBLE_HID_SERVICE",
    "CONFIG_BT_NIMBLE_BAS_SERVICE",
    "CONFIG_BT_NIMBLE_DIS_SERVICE",
}

# HOGP is a deliberately narrow extension of the secure product NimBLE
# profile. A HID Device requires the HID, Battery and Device Information
# services; accepting only this exact service footprint prevents a product
# from enabling arbitrary built-in NimBLE services under the generic product
# Bluetooth exception. Three CCCDs cover the HID input report, Battery Level
# notification and one product Session Event notification.
PRODUCT_HOGP_REQUIRED = {
    "CONFIG_BT_NIMBLE_MAX_CCCDS": "3",
    "CONFIG_BT_NIMBLE_HID_SERVICE": "1",
    "CONFIG_BT_NIMBLE_SVC_HID_MAX_INSTANCES": "1",
    "CONFIG_BT_NIMBLE_SVC_HID_MAX_RPTS": "1",
    "CONFIG_BT_NIMBLE_BAS_SERVICE": "1",
    "CONFIG_BT_NIMBLE_SVC_BAS_BATTERY_LEVEL_NOTIFY": "1",
    "CONFIG_BT_NIMBLE_DIS_SERVICE": "1",
    "CONFIG_BT_NIMBLE_SVC_DIS_MANUFACTURER_NAME": "1",
    "CONFIG_BT_NIMBLE_SVC_DIS_FIRMWARE_REVISION": "1",
    "CONFIG_BT_NIMBLE_SVC_DIS_PNP_ID": "1",
}

PRODUCT_HOGP_FORBIDDEN = {
    "CONFIG_BT_NIMBLE_SVC_DIS_SERIAL_NUMBER",
    "CONFIG_BT_NIMBLE_SVC_DIS_HARDWARE_REVISION",
    "CONFIG_BT_NIMBLE_SVC_DIS_SOFTWARE_REVISION",
    "CONFIG_BT_NIMBLE_SVC_DIS_SYSTEM_ID",
    "CONFIG_BT_NIMBLE_SVC_DIS_IEEE",
    "CONFIG_BT_NIMBLE_SVC_DIS_UDI",
    "CONFIG_BT_NIMBLE_SVC_DIS_INCLUDED",
}

# ESP32-S31 keeps a host-compatibility ESP_WIFI_* profile and a distinct
# effective remote-radio WIFI_RMT_* profile. The hardware-qualified build uses
# the exact split below, so validate each namespace without rewriting one into
# the other. The verifier is S31-specific, so the remote namespace is required;
# otherwise a header that omits every WIFI_RMT symbol could bypass this gate.
WIFI_REMOTE_REQUIRED = {
    "CONFIG_WIFI_RMT_NVS_ENABLED": "1",
    "CONFIG_WIFI_RMT_SOFTAP_SUPPORT": "1",
    "CONFIG_WIFI_RMT_STATIC_RX_BUFFER_NUM": "16",
    "CONFIG_WIFI_RMT_DYNAMIC_RX_BUFFER_NUM": "32",
    "CONFIG_WIFI_RMT_STATIC_TX_BUFFER": "1",
    "CONFIG_WIFI_RMT_STATIC_TX_BUFFER_NUM": "16",
    "CONFIG_WIFI_RMT_CACHE_TX_BUFFER_NUM": "32",
    "CONFIG_WIFI_RMT_STATIC_RX_MGMT_BUFFER": "1",
    "CONFIG_WIFI_RMT_MGMT_SBUF_NUM": "32",
    "CONFIG_WIFI_RMT_AMPDU_TX_ENABLED": "1",
    "CONFIG_WIFI_RMT_TX_BA_WIN": "6",
    "CONFIG_WIFI_RMT_AMPDU_RX_ENABLED": "1",
    "CONFIG_WIFI_RMT_RX_BA_WIN": "16",
    "CONFIG_WIFI_RMT_IRAM_OPT": "1",
    "CONFIG_WIFI_RMT_RX_IRAM_OPT": "1",
}

WIFI_REMOTE_FORBIDDEN = {
    "CONFIG_WIFI_RMT_DYNAMIC_TX_BUFFER",
    "CONFIG_WIFI_RMT_DYNAMIC_RX_MGMT_BUFFER",
}

# The opt-in NimBLE product keeps its existing lower-memory Wi-Fi exception in
# the remote namespace as well as in the host compatibility namespace.
PRODUCT_NIMBLE_WIFI_REMOTE_REQUIRED = {
    "CONFIG_WIFI_RMT_NVS_ENABLED": "1",
    "CONFIG_WIFI_RMT_SOFTAP_SUPPORT": "1",
    "CONFIG_WIFI_RMT_STATIC_RX_BUFFER_NUM": "6",
    "CONFIG_WIFI_RMT_DYNAMIC_RX_BUFFER_NUM": "16",
    "CONFIG_WIFI_RMT_STATIC_TX_BUFFER": "1",
    "CONFIG_WIFI_RMT_STATIC_TX_BUFFER_NUM": "3",
    "CONFIG_WIFI_RMT_CACHE_TX_BUFFER_NUM": "32",
    "CONFIG_WIFI_RMT_MGMT_SBUF_NUM": "8",
    "CONFIG_WIFI_RMT_DYNAMIC_RX_MGMT_BUFFER": "1",
    "CONFIG_WIFI_RMT_AMPDU_TX_ENABLED": "1",
    "CONFIG_WIFI_RMT_TX_BA_WIN": "6",
}

PRODUCT_NIMBLE_WIFI_REMOTE_FORBIDDEN = {
    "CONFIG_WIFI_RMT_DYNAMIC_TX_BUFFER",
    "CONFIG_WIFI_RMT_STATIC_RX_MGMT_BUFFER",
    "CONFIG_WIFI_RMT_AMPDU_RX_ENABLED",
    "CONFIG_WIFI_RMT_IRAM_OPT",
    "CONFIG_WIFI_RMT_RX_IRAM_OPT",
}


def parse_defines(path: Path) -> dict[str, str]:
    defines: dict[str, str] = {}
    pattern = re.compile(r"^#define\s+(CONFIG_[A-Za-z0-9_]+)\s+(.+?)\s*$")
    for line in path.read_text(encoding="utf-8").splitlines():
        match = pattern.match(line)
        if match:
            defines[match.group(1)] = match.group(2)
    return defines


def verification_failures(
    defines: dict[str, str], *, allow_product_nimble: bool = False,
    profile: str = "application", expected_usb_product: str | None = None,
    without_iris: bool = False,
    without_xiaozhi: bool = False,
) -> list[str]:
    # The retained Recovery is built and verified by esp-mosaico-utils; this
    # framework only produces the normal application.
    if profile != "application":
        raise ValueError(f"unsupported sdkconfig profile: {profile}")
    if expected_usb_product is None:
        expected_usb_product = DEFAULT_USB_PRODUCT
    if not expected_usb_product or "\x00" in expected_usb_product:
        raise ValueError("expected USB product must be a non-empty string")
    expected_usb_define = json.dumps(expected_usb_product)
    defines = dict(defines)
    # ESP-IDF master renamed the rollback confirmation symbol while keeping
    # the generated compatibility alias. Normalize the new canonical symbol
    # so the framework's safety gate remains valid across both IDF trains.
    rollback_alias = defines.get("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE")
    if (
        defines.get("CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_BY_APP") == "1"
        and rollback_alias in {None, "CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_BY_APP"}
    ):
        defines["CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE"] = "1"
    required = dict(REQUIRED)
    if defines.get("CONFIG_MOSAICO_BOARD_VOICE_HEAP_32K") == "1":
        required["CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL"] = "32768"
    if defines.get("CONFIG_MOSAICO_VOICE_SHORT_FOLLOWUP") == "1":
        required["CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS"] = "704"
    required["CONFIG_ESP_IRIS_USB_PRODUCT"] = expected_usb_define
    forbidden = set(FORBIDDEN)
    if without_xiaozhi:
        forbidden.add("CONFIG_MOSAICO_XIAOZHI_ENABLE")
        for name in list(required):
            if name.startswith(("CONFIG_MOSAICO_XIAOZHI_", "CONFIG_MOSAICO_VOICE_",
                                "CONFIG_MOSAICO_AFE_", "CONFIG_MOSAICO_WAKE_")):
                del required[name]
    if without_iris:
        recovery_only = {
            name for name in required
            if name.startswith(("CONFIG_ESP_IRIS_", "CONFIG_MOSAICO_IRIS_", "CONFIG_TINYUSB_CDC_"))
        } | {"CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE", "CONFIG_ESP_COREDUMP_ENABLE",
             "CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH"}
        for name in recovery_only:
            required.pop(name, None)
        forbidden.discard("CONFIG_ESP_COREDUMP_ENABLE_TO_NONE")
        forbidden.update({"CONFIG_ESP_IRIS_ENABLE", "CONFIG_BOOTLOADER_APP_ROLLBACK",
                          "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE", "CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH"})
        required.update({"CONFIG_MOSAICO_BOARD_DIRECT_USB_CONSOLE": "1",
                         "CONFIG_MOSAICO_BOARD_DIRECT_USB_AUTO_DOWNLOAD": "1",
                         "CONFIG_TINYUSB_CDC_ENABLED": "1", "CONFIG_TINYUSB_CDC_COUNT": "1",
                         "CONFIG_TINYUSB_CDC_RX_BUFSIZE": "4096", "CONFIG_TINYUSB_CDC_TX_BUFSIZE": "4096",
                         "CONFIG_TINYUSB_CDC_EP_BUFSIZE": "4096", "CONFIG_ESP_COREDUMP_ENABLE_TO_NONE": "1"})
    product_nimble_enabled = (
        allow_product_nimble
        and defines.get("CONFIG_BT_NIMBLE_ENABLED") == "1"
    )
    product_hogp_enabled = product_nimble_enabled and any(
        name in defines
        for name in (
            "CONFIG_BT_NIMBLE_HID_SERVICE",
            "CONFIG_BT_NIMBLE_BAS_SERVICE",
            "CONFIG_BT_NIMBLE_DIS_SERVICE",
        )
    )
    # [MOSAICO] The S31 trains memory timing in hardware (DQS); the S3
    # temperature-retuning conditional is retired.
    if product_nimble_enabled:
        required.update(PRODUCT_NIMBLE_REQUIRED)
        required.pop("CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE", None)
        required.pop("CONFIG_BT_NIMBLE_MAX_CCCDS", None)
        for _wkey in (
            "CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM",
            "CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM",
            "CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM",
            "CONFIG_ESP_WIFI_CACHE_TX_BUFFER_NUM",
            "CONFIG_ESP_WIFI_MGMT_SBUF_NUM",
        ):
            required.pop(_wkey, None)
        forbidden.difference_update(PRODUCT_NIMBLE_REQUIRED)
        forbidden.update(PRODUCT_NIMBLE_FORBIDDEN)
        if product_hogp_enabled:
            required.update(PRODUCT_HOGP_REQUIRED)
            required.pop("CONFIG_BT_NIMBLE_MAX_CCCDS", None)
            forbidden.difference_update(PRODUCT_HOGP_REQUIRED)
            forbidden.update(PRODUCT_HOGP_FORBIDDEN)
    if product_nimble_enabled:
        required.update(PRODUCT_NIMBLE_WIFI_REMOTE_REQUIRED)
        forbidden.update(PRODUCT_NIMBLE_WIFI_REMOTE_FORBIDDEN)
    else:
        required.update(WIFI_REMOTE_REQUIRED)
        forbidden.update(WIFI_REMOTE_FORBIDDEN)

    failures = [
        f"{name}: expected {expected}, got {defines.get(name, '<undefined>')}"
        for name, expected in required.items()
        if defines.get(name) != expected
    ]
    failures.extend(
        f"{name}: expected disabled, got {defines[name]}"
        for name in sorted(forbidden)
        if name in defines
    )
    if not without_xiaozhi:
        followup_quiet_ms = defines.get("CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS")
        try:
            quiet_ms = int(followup_quiet_ms, 0) if followup_quiet_ms is not None else None
            if quiet_ms is None or not 160 <= quiet_ms <= 1000:
                failures.append(
                    "CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS: expected an integer "
                    f"in range 160..1000, got {followup_quiet_ms or '<undefined>'}"
                )
        except ValueError:
            failures.append(
                "CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS: expected an integer "
                f"in range 160..1000, got {followup_quiet_ms}"
            )
    if product_nimble_enabled:
        for _wname, _wallowed in (
            ("CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM", PRODUCT_NIMBLE_WIFI_STATIC_RX_ALLOWED),
            ("CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM", PRODUCT_NIMBLE_WIFI_DYNAMIC_RX_ALLOWED),
            ("CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM", PRODUCT_NIMBLE_WIFI_STATIC_TX_ALLOWED),
            ("CONFIG_ESP_WIFI_CACHE_TX_BUFFER_NUM", PRODUCT_NIMBLE_WIFI_CACHE_TX_ALLOWED),
            ("CONFIG_ESP_WIFI_MGMT_SBUF_NUM", PRODUCT_NIMBLE_WIFI_MGMT_SBUF_ALLOWED),
        ):
            _wval = defines.get(_wname, "<undefined>")
            if _wval not in _wallowed:
                failures.append(
                    f"{_wname}: expected one of {', '.join(sorted(_wallowed, key=int))}, got {_wval}"
                )
        host_stack = defines.get(
            "CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE", "<undefined>"
        )
        if host_stack not in PRODUCT_NIMBLE_HOST_STACK_ALLOWED:
            allowed = ", ".join(sorted(PRODUCT_NIMBLE_HOST_STACK_ALLOWED))
            failures.append(
                "CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE: expected one of "
                f"{allowed}, got {host_stack}"
            )
        min_cccds = 3 if product_hogp_enabled else 2
        raw_cccds = defines.get("CONFIG_BT_NIMBLE_MAX_CCCDS")
        try:
            cccds = int(raw_cccds, 0) if raw_cccds is not None else None
            if cccds is None or not min_cccds <= cccds <= 8:
                failures.append(
                    "CONFIG_BT_NIMBLE_MAX_CCCDS: expected an integer in "
                    f"range {min_cccds}..8, got {raw_cccds or '<undefined>'}"
                )
        except ValueError:
            failures.append(
                "CONFIG_BT_NIMBLE_MAX_CCCDS: expected an integer in "
                f"range {min_cccds}..8, got {raw_cccds}"
            )
    if defines.get("CONFIG_ESP_WIFI_AMPDU_RX_ENABLED") == "1":
        raw_ba = defines.get("CONFIG_ESP_WIFI_RX_BA_WIN")
        try:
            ba_win = int(raw_ba, 0) if raw_ba is not None else None
            srx = int(defines.get("CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM", "0"), 0)
            drx = int(defines.get("CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM", "0"), 0)
            if ba_win is None or not 2 <= ba_win <= 16 or ba_win > drx or ba_win > (srx * 2):
                failures.append(
                    "CONFIG_ESP_WIFI_RX_BA_WIN: expected integer in 2..16 "
                    f"(<= dynamic_rx={drx} and <= 2*static_rx={srx * 2}), got {raw_ba or '<undefined>'}"
                )
        except ValueError:
            failures.append(
                f"CONFIG_ESP_WIFI_RX_BA_WIN: invalid integer {raw_ba}"
            )
    quiet_level = defines.get("CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MAX_LEVEL")
    speech_level = defines.get("CONFIG_MOSAICO_WAKE_FOLLOWUP_ABS_LEVEL")
    if quiet_level is not None and speech_level is not None:
        try:
            if int(quiet_level, 0) >= int(speech_level, 0):
                failures.append(
                    "CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MAX_LEVEL: expected "
                    "strictly less than CONFIG_MOSAICO_WAKE_FOLLOWUP_ABS_LEVEL"
                )
        except ValueError:
            failures.append(
                "follow-up energy levels must be integer preprocessor values"
            )
    minimum_speech = defines.get(
        "CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS"
    )
    minimum_energetic = defines.get(
        "CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS"
    )
    if minimum_speech is not None and minimum_energetic is not None:
        try:
            if int(minimum_energetic, 0) > int(minimum_speech, 0):
                failures.append(
                    "CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS: expected "
                    "less than or equal to "
                    "CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS"
                )
        except ValueError:
            failures.append(
                "follow-up speech quotas must be integer preprocessor values"
            )
    failures.extend(
        f"{name}: removed TinyUSB device configuration is still present"
        for name in sorted(defines)
        if name.startswith(FORBIDDEN_PREFIXES)
    )
    return failures


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("sdkconfig_header", type=Path)
    parser.add_argument("--without-xiaozhi", action="store_true")
    parser.add_argument("--without-iris", action="store_true",
                        help="verify the direct serial USB/no-Recovery profile")
    parser.add_argument(
        "--profile",
        choices=("application",),
        default="application",
        help="configuration contract to verify (default: application)",
    )
    parser.add_argument(
        "--allow-product-nimble",
        action="store_true",
        help=(
            "allow either the Bluetooth-free baseline or the reviewed secure "
            "NimBLE product profile"
        ),
    )
    parser.add_argument(
        "--expected-usb-product",
        help=(
            "exact ESP-Iris USB product string; defaults to the selected "
            "root firmware profile"
        ),
    )
    args = parser.parse_args()
    path = args.sdkconfig_header.resolve()
    if not path.is_file():
        parser.error(f"generated sdkconfig header does not exist: {path}")

    defines = parse_defines(path)
    failures = verification_failures(
        defines,
        allow_product_nimble=args.allow_product_nimble,
        profile=args.profile,
        expected_usb_product=args.expected_usb_product,
        without_iris=args.without_iris,
        without_xiaozhi=args.without_xiaozhi,
    )
    if failures:
        raise SystemExit(
            "Mosaico Framework sdkconfig verification failed:\n- "
            + "\n- ".join(failures)
        )
    print(f"MOSAICO FRAMEWORK SDKCONFIG PASS ({args.profile}): {path}")


if __name__ == "__main__":
    main()
