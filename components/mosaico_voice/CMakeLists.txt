# XiaoZhi protocol and Opus pipeline. Hardware access is injected through the
# public ops table so this component never depends on a board or on the UI.
include("${CMAKE_CURRENT_LIST_DIR}/mosaico_voice_sources.cmake")

idf_component_register(
    SRCS ${MOSAICO_VOICE_SOURCE_FILES}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "private"
    REQUIRES esp_xiaozhi esp_audio_codec
    PRIV_REQUIRES esp_event esp_http_client esp_hw_support esp_timer
                  freertos mbedtls nvs_flash mosaico_task)

# XiaoZhi's bounded WebSocket timeouts, its Device-Id (base MAC + 1) and its
# official activation headers are changes in vendor/espressif__esp_xiaozhi
# (mosaico.patch); this component interposes no library call.

# mcp-c-sdk 2.2.0 triggers GCC 14's conservative strncpy truncation warning
# in a fixed-size, explicitly terminated task-id copy. Scope the compatibility
# exception to the pinned third-party component so consumers of this reusable
# component build with the same warning policy as the main firmware.
idf_component_get_property(_mosaico_mcp_lib espressif__mcp-c-sdk COMPONENT_LIB)
target_compile_options(${_mosaico_mcp_lib} PRIVATE -Wno-error=stringop-truncation)
