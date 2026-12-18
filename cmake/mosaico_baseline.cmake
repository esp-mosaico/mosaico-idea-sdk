# Canonical Mosaico IDEA SDK component import helper.
#
# Consumers set MOSAICO_IDEA_SDK_ROOT, optionally MOSAICO_BSP_ROOT for an
# external development checkout, then include this file before project.cmake.
# Release builds use the bundled reviewed BSP component.
#
# The deprecated 2.x input aliases were removed in 4.0.0 together with the
# two-way cache mirroring that carried them. Every variable below is read and
# written under its canonical name only.

include_guard(GLOBAL)

if(NOT DEFINED MOSAICO_IDEA_SDK_ROOT OR
   "${MOSAICO_IDEA_SDK_ROOT}" STREQUAL "")
    get_filename_component(MOSAICO_IDEA_SDK_ROOT
        "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()
get_filename_component(MOSAICO_IDEA_SDK_ROOT
    "${MOSAICO_IDEA_SDK_ROOT}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_utils_paths.cmake")

# ── Framework defaults, BSP selection and component import ──

option(MOSAICO_FRAMEWORK_ENABLE_IRIS
       "Compile the ESP-Iris and retained-recovery integration" ON)

# Reusable hardware/performance defaults are applied first. A consumer may set
# SDKCONFIG_DEFAULTS before including this helper; its project defaults remain
# later in the list and can intentionally override the framework.
set(MOSAICO_FRAMEWORK_SDKCONFIG_DEFAULTS
    "${MOSAICO_IDEA_SDK_ROOT}/sdkconfig.mosaico.defaults")
if(NOT EXISTS "${MOSAICO_FRAMEWORK_SDKCONFIG_DEFAULTS}")
    message(FATAL_ERROR
        "Missing Mosaico sdkconfig defaults: "
        "${MOSAICO_FRAMEWORK_SDKCONFIG_DEFAULTS}")
endif()
if(NOT DEFINED SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "")
    if(DEFINED ENV{SDKCONFIG_DEFAULTS} AND
       NOT "$ENV{SDKCONFIG_DEFAULTS}" STREQUAL "")
        separate_arguments(_mosaico_environment_defaults NATIVE_COMMAND
                           "$ENV{SDKCONFIG_DEFAULTS}")
        list(APPEND SDKCONFIG_DEFAULTS ${_mosaico_environment_defaults})
    elseif(EXISTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")
        list(APPEND SDKCONFIG_DEFAULTS
             "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")
    endif()
endif()
option(MOSAICO_WITH_WIFI_SETUP_UI "Include network setup" OFF)
option(MOSAICO_WITH_XIAOZHI_SETUP_UI "Include XiaoZhi activation" OFF)
option(MOSAICO_WITH_ONBOARDING_UI "Include Help" OFF)
# ESP-Claw is opt-in: a product sets MOSAICO_WITH_ESP_CLAW before including
# this file. Its configuration applies after the framework's and before the
# product's own defaults. An existing sdkconfig keeps the values it was
# created with, so a build directory stays bound to one choice.
option(MOSAICO_WITH_ESP_CLAW "Build the ESP-Claw runtime and its management WebUI" OFF)
if(MOSAICO_WITH_ESP_CLAW)
    set(_mosaico_with_esp_claw ON)
else()
    set(_mosaico_with_esp_claw OFF)
endif()
option(MOSAICO_WITH_CLAW_WEB "Include management web and pairing" ${MOSAICO_WITH_ESP_CLAW})
if(MOSAICO_WITH_CLAW_WEB AND NOT MOSAICO_WITH_ESP_CLAW)
    message(FATAL_ERROR "MOSAICO_WITH_CLAW_WEB requires MOSAICO_WITH_ESP_CLAW")
endif()
if(DEFINED MOSAICO_CONFIGURED_WITH_ESP_CLAW)
    if(NOT MOSAICO_CONFIGURED_WITH_ESP_CLAW STREQUAL _mosaico_with_esp_claw)
        message(FATAL_ERROR
            "This build directory was configured with MOSAICO_WITH_ESP_CLAW="
            "${MOSAICO_CONFIGURED_WITH_ESP_CLAW}; use a separate build directory for "
            "MOSAICO_WITH_ESP_CLAW=${_mosaico_with_esp_claw}.")
    endif()
elseif(_mosaico_with_esp_claw AND EXISTS "${CMAKE_BINARY_DIR}/sdkconfig")
    message(FATAL_ERROR
        "This build directory predates MOSAICO_WITH_ESP_CLAW and its sdkconfig "
        "has no ESP-Claw configuration; use a fresh build directory.")
endif()
set(MOSAICO_CONFIGURED_WITH_ESP_CLAW "${_mosaico_with_esp_claw}" CACHE INTERNAL
    "MOSAICO_WITH_ESP_CLAW bound to this build directory")
if(MOSAICO_WITH_ESP_CLAW)
    list(PREPEND SDKCONFIG_DEFAULTS "${MOSAICO_IDEA_SDK_ROOT}/sdkconfig.claw.defaults")
endif()
list(PREPEND SDKCONFIG_DEFAULTS "${MOSAICO_FRAMEWORK_SDKCONFIG_DEFAULTS}")
list(REMOVE_DUPLICATES SDKCONFIG_DEFAULTS)

# MQTT dispatches application handlers from its worker. Keep its stack
# internal unless a product has audited every handler for cache-off flash use.
# Qualified products may opt in before including this file.
if(NOT DEFINED MOSAICO_MQTT_TASK_STACK_IN_PSRAM)
    set(MOSAICO_MQTT_TASK_STACK_IN_PSRAM OFF CACHE BOOL
        "Allocate the ESP-MQTT worker stack in PSRAM")
endif()

# Compress the embedded GSP system bundle (.app.gspb -> .app.gspz, zlib) in
# flash and inflate it bit-for-bit into 64-byte-aligned PSRAM via ROM miniz
# (tinfl) at UI start-up. Opt in before including this file.
if(NOT DEFINED MOSAICO_GSP_COMPRESS_BUNDLE)
    set(MOSAICO_GSP_COMPRESS_BUNDLE OFF CACHE BOOL
        "Compress the embedded GSP system bundle in flash and inflate into PSRAM at boot")
endif()

# Store a subsetted OTF/TTF outline font in the `font` partition (rasterized on
# demand via FreeType over zero-copy flash mmap) and embed only the tiny trimmed
# GFB1 fallback catalog for codepoints absent from the outline font. Opt in
# before including this file.
if(NOT DEFINED MOSAICO_GSP_DYNAMIC_FONT)
    set(MOSAICO_GSP_DYNAMIC_FONT OFF CACHE BOOL
        "Use a subsetted FreeType OTF/TTF in the font partition with a tiny GFB1 fallback")
endif()
if(NOT DEFINED MOSAICO_GSP_DYNAMIC_FONT_FILE)
    set(MOSAICO_GSP_DYNAMIC_FONT_FILE "" CACHE FILEPATH
        "Path to the subsetted OTF/TTF for MOSAICO_GSP_DYNAMIC_FONT (defaults to bundled 6,653-cp subset)")
endif()

# ── Mosaico BSP (ESP32-S31) ──
# Release builds consume only the reviewed source bundle committed inside the
# selected baseline. A separate checkout is a joint-development override and
# must be opted into explicitly; naming an external path is not itself enough.
set(_mosaico_bundled_bsp_root
    "${MOSAICO_IDEA_SDK_ROOT}/third_party/esp-mosaico")
get_filename_component(_mosaico_bundled_bsp_root
    "${_mosaico_bundled_bsp_root}" ABSOLUTE)

if(NOT DEFINED MOSAICO_REQUIRE_BUNDLED_BSP)
    set(MOSAICO_REQUIRE_BUNDLED_BSP ON CACHE BOOL
        "Require the reviewed BSP bundle committed inside the baseline")
endif()
if(NOT DEFINED MOSAICO_DEVELOPMENT_EXTERNAL_BSP)
    set(MOSAICO_DEVELOPMENT_EXTERNAL_BSP OFF CACHE BOOL
        "Use a separately reviewed ESP-Mosaico checkout (development only)")
endif()
if(NOT DEFINED MOSAICO_ALLOW_UNVERIFIED_BSP)
    set(MOSAICO_ALLOW_UNVERIFIED_BSP OFF CACHE BOOL
        "Allow an unanchored external BSP checkout (development only)")
endif()

if(MOSAICO_DEVELOPMENT_EXTERNAL_BSP)
    if(MOSAICO_REQUIRE_BUNDLED_BSP)
        message(FATAL_ERROR
            "MOSAICO_REQUIRE_BUNDLED_BSP rejects the external Mosaico BSP. "
            "External BSP work is non-release only; explicitly set "
            "MOSAICO_REQUIRE_BUNDLED_BSP=OFF together with "
            "MOSAICO_DEVELOPMENT_EXTERNAL_BSP=ON.")
    endif()
    if(NOT DEFINED MOSAICO_BSP_ROOT OR
       "${MOSAICO_BSP_ROOT}" STREQUAL "")
        message(FATAL_ERROR
            "MOSAICO_DEVELOPMENT_EXTERNAL_BSP requires an explicit "
            "MOSAICO_BSP_ROOT checkout path.")
    endif()
    get_filename_component(MOSAICO_BSP_ROOT
        "${MOSAICO_BSP_ROOT}" ABSOLUTE)
    if("${MOSAICO_BSP_ROOT}" STREQUAL
       "${_mosaico_bundled_bsp_root}")
        message(FATAL_ERROR
            "The external-Mosaico development override points at the bundled "
            "BSP. Remove the override and use the release-safe default.")
    endif()
else()
    if(DEFINED MOSAICO_BSP_ROOT AND
       NOT "${MOSAICO_BSP_ROOT}" STREQUAL "")
        get_filename_component(_mosaico_requested_bsp_root
            "${MOSAICO_BSP_ROOT}" ABSOLUTE)
        if(NOT "${_mosaico_requested_bsp_root}" STREQUAL
           "${_mosaico_bundled_bsp_root}")
            message(FATAL_ERROR
                "An external MOSAICO_BSP_ROOT is development-only. Set "
                "MOSAICO_DEVELOPMENT_EXTERNAL_BSP=ON and "
                "MOSAICO_REQUIRE_BUNDLED_BSP=OFF explicitly, or remove the "
                "external path for a release build.")
        endif()
    endif()
    if(MOSAICO_ALLOW_UNVERIFIED_BSP)
        message(FATAL_ERROR
            "MOSAICO_ALLOW_UNVERIFIED_BSP is valid only with the explicit "
            "external-Mosaico development override.")
    endif()
    set(MOSAICO_BSP_ROOT "${_mosaico_bundled_bsp_root}")
endif()

# The reviewed github.com/esp-mosaico/esp-mosaico-bsp commit and the five
# component trees the SDK ships (tools/sync_mosaico_bsp.py pins the same).
set(MOSAICO_BSP_REQUIRED_REVISION
    "92216013548b15d39ee760a7fe7cd3d86a55f2f3")
set(MOSAICO_BSP_REQUIRED_BSP_TREE
    "97b2022359c80d15d62b7e07e0f456e992682e6e")
set(MOSAICO_BSP_REQUIRED_SPI_NAND_TREE
    "7bf076b157a4135d842934235671b361b07a76a2")
set(MOSAICO_BSP_REQUIRED_DHARA_TREE
    "176a4ae799e07831e611cc5c57c8fef403eef10a")
set(MOSAICO_BSP_REQUIRED_NAND_STORAGE_TREE
    "8abf9083c7857674af2240fad0def4f4446b4f79")
set(MOSAICO_BSP_REQUIRED_LITTLEFS_TREE
    "c8e582c42aa8c8b65b68beae713181bd635474e4")

foreach(_required_path
        "components/esp-mosaico-bsp/CMakeLists.txt"
        "components/esp-mosaico-bsp/idf_component.yml"
        "components/espressif__spi_nand_flash/CMakeLists.txt"
        "components/espressif__spi_nand_flash/idf_component.yml"
        "components/espressif__dhara/CMakeLists.txt"
        "components/espressif__dhara/idf_component.yml"
        "components/mosaico_nand_storage/CMakeLists.txt"
        "components/mosaico_nand_storage/idf_component.yml"
        "components/joltwallet__littlefs/CMakeLists.txt"
        "components/joltwallet__littlefs/idf_component.yml")
    if(NOT EXISTS "${MOSAICO_BSP_ROOT}/${_required_path}")
        message(FATAL_ERROR
            "Required Mosaico BSP path is missing: "
            "${MOSAICO_BSP_ROOT}/${_required_path}. Set "
            "MOSAICO_BSP_ROOT to the esp-mosaico-bsp repository root.")
    endif()
endforeach()

if(MOSAICO_DEVELOPMENT_EXTERNAL_BSP AND
   NOT MOSAICO_ALLOW_UNVERIFIED_BSP)
    if(NOT EXISTS "${MOSAICO_BSP_ROOT}/.git")
        message(FATAL_ERROR
            "esp-mosaico-bsp must be a Git checkout so its reviewed source tree "
            "can be verified. Set MOSAICO_ALLOW_UNVERIFIED_BSP=ON only for "
            "a separately reviewed source archive.")
    endif()

    find_package(Git REQUIRED)
    foreach(_anchor
            "components/esp-mosaico-bsp;${MOSAICO_BSP_REQUIRED_BSP_TREE}"
            "components/espressif__spi_nand_flash;${MOSAICO_BSP_REQUIRED_SPI_NAND_TREE}"
            "components/espressif__dhara;${MOSAICO_BSP_REQUIRED_DHARA_TREE}"
            "components/mosaico_nand_storage;${MOSAICO_BSP_REQUIRED_NAND_STORAGE_TREE}"
            "components/joltwallet__littlefs;${MOSAICO_BSP_REQUIRED_LITTLEFS_TREE}")
        list(GET _anchor 0 _anchor_path)
        list(GET _anchor 1 _anchor_tree)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${MOSAICO_BSP_ROOT}"
                    rev-parse "HEAD:${_anchor_path}"
            RESULT_VARIABLE _mosaico_bsp_tree_result
            OUTPUT_VARIABLE _mosaico_bsp_actual_tree
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        if(NOT _mosaico_bsp_tree_result EQUAL 0 OR
           NOT _mosaico_bsp_actual_tree STREQUAL _anchor_tree)
            message(FATAL_ERROR
                "esp-mosaico-bsp ${_anchor_path}/ is not the reviewed Mosaico "
                "anchor. Expected tree ${_anchor_tree} (canonical revision "
                "${MOSAICO_BSP_REQUIRED_REVISION}), got "
                "'${_mosaico_bsp_actual_tree}'. Check out the anchored "
                "revision or explicitly set MOSAICO_ALLOW_UNVERIFIED_BSP=ON "
                "for a reviewed equivalent.")
        endif()

        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${MOSAICO_BSP_ROOT}"
                    status --porcelain --untracked-files=all -- "${_anchor_path}"
            RESULT_VARIABLE _mosaico_bsp_status_result
            OUTPUT_VARIABLE _mosaico_bsp_status
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        if(NOT _mosaico_bsp_status_result EQUAL 0 OR
           NOT _mosaico_bsp_status STREQUAL "")
            message(FATAL_ERROR
                "esp-mosaico-bsp ${_anchor_path}/ has tracked working-tree "
                "changes, so its compiled sources cannot be verified. "
                "Commit/revert them or set MOSAICO_ALLOW_UNVERIFIED_BSP=ON "
                "after review.")
        endif()
    endforeach()
elseif(NOT MOSAICO_DEVELOPMENT_EXTERNAL_BSP)
    set(_mosaico_bsp_bundle_verifier
        "${MOSAICO_IDEA_SDK_ROOT}/tools/sync_mosaico_bsp.py")
    if(DEFINED PYTHON AND EXISTS "${PYTHON}")
        set(_mosaico_bsp_verify_python "${PYTHON}")
    else()
        # Standalone checks need an executable from PATH, without probing
        # obsolete Python installations outside the active environment.
        find_program(_mosaico_bsp_verify_python NAMES python3 python REQUIRED)
    endif()
    execute_process(
        COMMAND "${_mosaico_bsp_verify_python}"
                "${_mosaico_bsp_bundle_verifier}" --verify
                --output "${MOSAICO_BSP_ROOT}"
        RESULT_VARIABLE _mosaico_bsp_verify_result
        OUTPUT_VARIABLE _mosaico_bsp_verify_output
        ERROR_VARIABLE _mosaico_bsp_verify_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE)
    if(NOT _mosaico_bsp_verify_result EQUAL 0)
        message(FATAL_ERROR
            "Bundled ESP-Mosaico verification failed:\n"
            "${_mosaico_bsp_verify_output}\n"
            "${_mosaico_bsp_verify_error}")
    endif()
    message(STATUS "${_mosaico_bsp_verify_output}")
endif()

list(APPEND EXTRA_COMPONENT_DIRS
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_pixel"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_gfx"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_fonts"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_canvas_font"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_jpeg"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_zlib"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_tz"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_calendar"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_dsp"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_audio"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_qr"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_core"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_task"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_voice"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_wake"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_board"
    # Upstream components the framework carries with its changes (vendor/README.md).
    # EXTRA_COMPONENT_DIRS outrank managed components, so the component manager
    # uses these copies instead of downloading the registry or git releases.
    "${MOSAICO_IDEA_SDK_ROOT}/vendor/espressif__esp_xiaozhi"
    "${MOSAICO_IDEA_SDK_ROOT}/vendor/espressif__mcp-c-sdk"
    "${MOSAICO_IDEA_SDK_ROOT}/vendor/espressif__mqtt"
    # The BSP's manifest brings in ../espressif__spi_nand_flash -> ../espressif__dhara (override_path);
    # mosaico_nand_storage is opt-in via CONFIG_MOSAICO_NAND_STORAGE_ENABLE=y and resolves
    # ../joltwallet__littlefs (1.23.0) from the same reviewed BSP tree.
    "${MOSAICO_BSP_ROOT}/components/esp-mosaico-bsp"
    "${MOSAICO_BSP_ROOT}/components/mosaico_nand_storage")
if(MOSAICO_FRAMEWORK_ENABLE_IRIS)
    list(APPEND EXTRA_COMPONENT_DIRS
        "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_iris"
        "${MOSAICO_ESP_IRIS_COMPONENT_DIR}"
        "${MOSAICO_BOOT_COMPONENT_DIR}")
else()
    # Root builds also discover components/ automatically. Keep direct serial
    # products free of RPC and Recovery without changing the default profile.
    list(APPEND EXCLUDE_COMPONENTS mosaico_iris esp_iris esp_mosaico_boot
         esp_mosaico_app_recovery)
endif()
list(REMOVE_DUPLICATES EXTRA_COMPONENT_DIRS)

# ── ESP-Claw (opt-in) ──
# The ESP-Claw runtime: its provider selection and pairing (components/
# esp_claw), the framework glue (components/esp_claw_runtime) and the upstream
# portable components behind its management WebUI (vendor/esp_claw_runtime,
# vendor/README.md). ESP-IDF builds every component it finds, so none of
# these directories is visible unless the product opts in; the Claw
# configuration comes from sdkconfig.claw.defaults above. The MCP client and
# server capabilities stay out.
# The framework's own build discovers every directory under components/, so
# without the option the ESP-Claw components are excluded there too.
if(NOT MOSAICO_WITH_ESP_CLAW)
    list(APPEND EXCLUDE_COMPONENTS esp_claw esp_claw_runtime)
endif()
if(MOSAICO_WITH_ESP_CLAW)
    foreach(_mosaico_claw_dir
            "components/esp_claw"
            "components/esp_claw_runtime"
            "vendor/esp_claw_runtime/application/edge_agent/components/app_config"
            "vendor/esp_claw_runtime/application/edge_agent/components/http_server"
            "vendor/esp_claw_runtime/components/common/app_claw"
            "vendor/esp_claw_runtime/components/common/claw_hw_registry"
            "vendor/esp_claw_runtime/components/common/settings"
            "vendor/esp_claw_runtime/components/common/http_reuse"
            "vendor/esp_claw_runtime/components/common/skill_builder"
            "vendor/esp_claw_runtime/components/common/lua_module_builder"
            "vendor/esp_claw_runtime/components/claw_modules/claw_utils"
            "vendor/esp_claw_runtime/components/claw_modules/claw_core"
            "vendor/esp_claw_runtime/components/claw_modules/claw_cap"
            "vendor/esp_claw_runtime/components/claw_modules/claw_event_router"
            "vendor/esp_claw_runtime/components/claw_modules/claw_manager"
            "vendor/esp_claw_runtime/components/claw_modules/claw_memory"
            "vendor/esp_claw_runtime/components/claw_modules/claw_skill"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_agent_mgr"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_files"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_http_request"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_im_local"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_im_platform"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_llm_config"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_llm_inspect"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_lua"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_router_mgr"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_scheduler"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_session_mgr"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_skill_mgr"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_system"
            "vendor/esp_claw_runtime/components/claw_capabilities/cap_web_search"
            "vendor/esp_claw_runtime/components/lua_modules/lua_module_call_capability"
            "vendor/esp_claw_runtime/components/lua_modules/lua_module_delay"
            "vendor/esp_claw_runtime/components/lua_modules/lua_module_event_publisher"
            "vendor/esp_claw_runtime/components/lua_modules/lua_module_http_server"
            "vendor/esp_claw_runtime/components/lua_modules/lua_module_json"
            "vendor/esp_claw_runtime/components/lua_modules/lua_module_storage"
            "vendor/esp_claw_runtime/components/lua_modules/lua_module_system"
            "vendor/esp_claw_runtime/components/lua_modules/lua_module_thread"
            )
        list(APPEND EXTRA_COMPONENT_DIRS "${MOSAICO_IDEA_SDK_ROOT}/${_mosaico_claw_dir}")
    endforeach()
endif()

# Persist the resolved selection so a later configure of the same build
# directory sees what this one decided. MOSAICO_BSP_ROOT is deliberately not
# persisted: the bundled path is derived from MOSAICO_IDEA_SDK_ROOT every
# configure, and the same build directory may legitimately move to another
# framework checkout whose bundled BSP must move with it.
set(MOSAICO_REQUIRE_BUNDLED_BSP "${MOSAICO_REQUIRE_BUNDLED_BSP}" CACHE BOOL
    "Require the reviewed BSP bundle committed inside the framework" FORCE)
set(MOSAICO_DEVELOPMENT_EXTERNAL_BSP "${MOSAICO_DEVELOPMENT_EXTERNAL_BSP}"
    CACHE BOOL
    "Use a separately reviewed ESP-Mosaico checkout (development only)" FORCE)
set(MOSAICO_ALLOW_UNVERIFIED_BSP "${MOSAICO_ALLOW_UNVERIFIED_BSP}" CACHE BOOL
    "Allow an unanchored external BSP checkout (development only)" FORCE)
if(MOSAICO_DEVELOPMENT_EXTERNAL_BSP)
    set(MOSAICO_BSP_ROOT "${MOSAICO_BSP_ROOT}" CACHE PATH
        "Path to the selected ESP-Mosaico BSP checkout" FORCE)
else()
    unset(MOSAICO_BSP_ROOT CACHE)
endif()

include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_idf_compat.cmake")
