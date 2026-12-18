include_guard(GLOBAL)

# Single CMake source of truth for third_party/esp-mosaico-utils paths
# (mirrors tools/mosaico_utils_paths.py).
if(NOT DEFINED MOSAICO_IDEA_SDK_ROOT OR
   "${MOSAICO_IDEA_SDK_ROOT}" STREQUAL "")
    get_filename_component(MOSAICO_IDEA_SDK_ROOT
        "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

set(MOSAICO_UTILS_ROOT
    "${MOSAICO_IDEA_SDK_ROOT}/third_party/esp-mosaico-utils")
set(MOSAICO_UTILS_TOOLS_ROOT
    "${MOSAICO_UTILS_ROOT}/mosaico-tools")
set(MOSAICO_PRODUCT_CONTRACT_JSON
    "${MOSAICO_UTILS_TOOLS_ROOT}/product_contract.json")
set(MOSAICO_RECOVERY_CONTRACT_INCLUDE_DIR
    "${MOSAICO_UTILS_TOOLS_ROOT}/include")
set(MOSAICO_RECOVERY_CONTRACT_HEADER
    "${MOSAICO_RECOVERY_CONTRACT_INCLUDE_DIR}/mosaico_recovery_contract.h")
set(MOSAICO_RECOVERY_PARTITIONS_CSV
    "${MOSAICO_UTILS_TOOLS_ROOT}/recovery/partitions.csv")
set(MOSAICO_BOOT_COMPONENT_DIR
    "${MOSAICO_UTILS_TOOLS_ROOT}/components/esp_mosaico_boot")
set(MOSAICO_APP_RECOVERY_COMPONENT_DIR
    "${MOSAICO_UTILS_TOOLS_ROOT}/components/esp_mosaico_app_recovery")
set(MOSAICO_ESP_IRIS_COMPONENT_DIR
    "${MOSAICO_UTILS_ROOT}/ESP-Iris/components/esp_iris")
set(MOSAICO_ESP_IRIS_TOOL
    "${MOSAICO_ESP_IRIS_COMPONENT_DIR}/tools/esp_iris.py")
