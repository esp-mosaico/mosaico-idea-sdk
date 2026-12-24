# ESP-Mosaico 480 reference firmware.
# Dependency direction: product -> board integration -> shared runtime.
cmake_minimum_required(VERSION 3.22.1)
set(MOSAICO_IDEA_SDK_ROOT "${CMAKE_CURRENT_LIST_DIR}")
set(PROJECT_VER "0.9.2")
set(MOSAICO_BUILD_PROFILE "application" CACHE STRING
    "Application firmware")
string(TOLOWER "${MOSAICO_BUILD_PROFILE}" MOSAICO_BUILD_PROFILE)
if(NOT MOSAICO_BUILD_PROFILE STREQUAL "application")
    message(FATAL_ERROR
        "Unknown MOSAICO_BUILD_PROFILE='${MOSAICO_BUILD_PROFILE}'. "
        "Only application firmware is supported; the retained Recovery comes "
        "from third_party/esp-mosaico-utils.")
endif()
if(DEFINED MOSAICO_CONFIGURED_BUILD_PROFILE AND
   NOT MOSAICO_CONFIGURED_BUILD_PROFILE STREQUAL MOSAICO_BUILD_PROFILE)
    message(FATAL_ERROR
        "This build directory was configured for "
        "${MOSAICO_CONFIGURED_BUILD_PROFILE}; use a separate build directory "
        "for ${MOSAICO_BUILD_PROFILE}.")
endif()
set(MOSAICO_CONFIGURED_BUILD_PROFILE "${MOSAICO_BUILD_PROFILE}"
    CACHE INTERNAL "Mosaico profile bound to this build directory")
if(NOT DEFINED SDKCONFIG)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
endif()
# The reference release is defined only by committed defaults. Do not let an
# inherited SDKCONFIG_DEFAULTS environment variable append an external file.
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
# Development configurations add committed overlays of this directory, e.g.
# `-D MOSAICO_SDKCONFIG_OVERLAYS=sdkconfig.perf.defaults` for the gesture
# performance suite (docs/DEVELOPMENT.md). Use a separate build directory for
# each: an existing sdkconfig keeps the values it was created with.
set(MOSAICO_SDKCONFIG_OVERLAYS "" CACHE STRING
    "Committed sdkconfig overlays of the framework root, applied after sdkconfig.defaults")
foreach(_mosaico_overlay IN LISTS MOSAICO_SDKCONFIG_OVERLAYS)
    if(NOT _mosaico_overlay MATCHES "^sdkconfig\\.[A-Za-z0-9_]+\\.defaults$" OR
       NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/${_mosaico_overlay}")
        message(FATAL_ERROR
            "MOSAICO_SDKCONFIG_OVERLAYS names ${_mosaico_overlay}; an overlay is a "
            "committed sdkconfig.<name>.defaults file of the framework root")
    endif()
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/${_mosaico_overlay}")
endforeach()

# The reference firmware's MQTT handlers only publish network state and copy
# protocol data; they never call NVS, OTA, partition, or other cache-off APIs.
# Reusable products inherit the safer OFF default from mosaico_baseline.cmake.
if(NOT DEFINED MOSAICO_MQTT_TASK_STACK_IN_PSRAM)
    set(MOSAICO_MQTT_TASK_STACK_IN_PSRAM ON CACHE BOOL
        "Allocate the reviewed reference MQTT worker stack in PSRAM")
endif()

# This sample explicitly installs the optional settings surfaces.
option(MOSAICO_WITH_WIFI_SETUP_UI "Include the shared network picker and portal" ON)
option(MOSAICO_WITH_XIAOZHI_SETUP_UI "Include XiaoZhi activation" ON)
option(MOSAICO_WITH_ONBOARDING_UI "Include the optional Help tutorial" ON)
# The reference firmware carries ESP-Claw (docs/ESP-CLAW-INTEGRATION.md);
# products opt in themselves. -D MOSAICO_WITH_ESP_CLAW=OFF builds the
# reference without it, in a build directory of its own.
if(NOT DEFINED MOSAICO_WITH_ESP_CLAW)
    set(MOSAICO_WITH_ESP_CLAW ON CACHE BOOL
        "Build the ESP-Claw runtime and its management WebUI")
endif()

include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_baseline.cmake")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# main/ requires the runtime only when it is built; component requirements
# see build properties, not cache variables.
idf_build_set_property(MOSAICO_WITH_ESP_CLAW "${MOSAICO_CONFIGURED_WITH_ESP_CLAW}")
# The committed dependencies.lock is the reference firmware's, with ESP-Claw.
# A build without it resolves fewer components: it keeps its own lock.
if(NOT MOSAICO_CONFIGURED_WITH_ESP_CLAW)
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_BINARY_DIR}/dependencies.lock")
endif()
include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_retained_recovery_flash_guard.cmake")
project(esp_mosaico)
mosaico_apply_idf_compatibility()
include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_recovery_image.cmake")
mosaico_add_recovery_image()
include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_system_update.cmake")
mosaico_add_system_update_bundle()
include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_memory_check.cmake")
mosaico_add_memory_check()
