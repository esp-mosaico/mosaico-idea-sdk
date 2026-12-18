# Production security gate

The checked-in configuration is a development-board profile. ESP-Iris Gateway
diagnostics, controlled ROM provisioning, and unencrypted NVS are intentionally
retained for lab bring-up. Raw serial is not a parallel routine path while
Gateway owns USB. This profile must not be shipped with user Wi-Fi credentials
or XiaoZhi tokens.

Before production, create a separately reviewed release configuration and
manufacturing flow that enables:

- secure boot using the scheme supported by ESP32-S31;
- flash encryption in release mode;
- encrypted NVS with a correctly provisioned key partition;
- unique device keys/eFuses and protected debug/download settings;
- signed images and a documented recovery/update policy.

The normal application and the retained Recovery in `vibe_mode` (`app/test`)
are one boot chain and must use the same reviewed secure-boot and
flash-encryption posture.
The pinned esp-mosaico-utils Recovery bundle (bootloader and Recovery image) is
a development-board artifact and is never a production Recovery;
`tools/migrate_to_utils_recovery.py` refuses a secure-boot or flash-encryption
build or Recovery bundle.

Before any irreversible eFuse change, obtain a bootloader and Recovery built,
signed and, where the flash-encryption flow requires it, encrypted for the
production posture inside the same controlled manufacturing process as the
application. Compare their generated configuration and signed/encrypted
artifacts with the application's explicitly in the manufacturing gate, then
provision and verify that matched set before locking secure-boot, encryption,
debug, or download-mode eFuses.

Provisioning intentionally uses an open, single-client SoftAP for a one-scan
setup flow. Traffic on that local wireless link, including submitted station
credentials and a possible XiaoZhi activation code, is not encrypted at the
Wi-Fi layer. Production deployment must explicitly accept or mitigate that
exposure; station passwords are never logged. The voice integration also
rejects XiaoZhi WebSocket endpoints whose stored URL is not `wss://`.

A product built with `MOSAICO_WITH_ESP_CLAW` also keeps ESP-Claw's secrets
(the LLM key, the messaging secrets and tokens, the search keys) in the
`claw_app` NVS namespace, and the agent's memory, sessions and files on the
SPI NAND (`/nand/claw`), which flash and NVS encryption do not cover. Its
management server is plain HTTP on the local network, behind the on-device
pairing (`ESP-CLAW-INTEGRATION.md`). A production release must encrypt that
data or keep it off the device, and must decide whether the management
server is served at all.

The production flow must be rehearsed on sacrificial hardware. Enabling secure
boot or release-mode flash encryption changes eFuses and can be irreversible;
do not copy development keys or run those commands as part of the normal lab
flash script.
