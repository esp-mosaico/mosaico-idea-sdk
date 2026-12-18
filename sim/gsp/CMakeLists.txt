# The PC backend of the framework's GSP UI, on the esp-gsp package's
# tools/sim_bridge, as the esp-mosaico-utils Recovery's pc/ does. The bundle
# comes from the device's own pipeline (cmake/mosaico_gsp_bundle.cmake) with
# the same scene, profile and flags, so the simulator runs the bundle the
# firmware embeds. Three backends:
#
# - mosaico_gsp_backend: the device's UI start-up (mosaico_gsp_scene_check.c)
#   on the system scene, nothing else; tools/gsp_sim_run.py --check compares its
#   start-up frame with the store's layout (the fast test gsp_system_scene);
# - mosaico_gsp_runtime: the real runtime on the system scene, started with
#   the device's GSP entry point (mosaico_gsp_runtime_start()) and driven by a
#   script of pointer samples and key edges (runtime_driver.c;
#   tools/gsp_runtime_run.py);
# - mosaico_gsp_chrome_gate: the seam's chrome surfaces driven by the chrome
#   gate's script (chrome_gate.c; tools/gsp_chrome_gate.py), and its siblings
#   for the larger surfaces (surface_gate.c) and the voice card and activation
#   page (voice_gate.c; tools/gsp_voice_gate.py), and the control centre
#   (panel_gate.c; tools/gsp_panel_gate.py), all four on one simulator
#   harness (gate_sim.c).
cmake_minimum_required(VERSION 3.20)
project(mosaico_gsp_backend LANGUAGES C)

get_filename_component(MOSAICO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
if(NOT ESP_GSP_COMPONENT_DIR AND DEFINED ENV{ESP_GSP_COMPONENT_DIR})
    set(ESP_GSP_COMPONENT_DIR "$ENV{ESP_GSP_COMPONENT_DIR}")
endif()
if(NOT ESP_GSP_COMPONENT_DIR)
    set(ESP_GSP_COMPONENT_DIR "${MOSAICO_ROOT}/managed_components/espressif__esp-gsp")
endif()
get_filename_component(ESP_GSP_COMPONENT_DIR "${ESP_GSP_COMPONENT_DIR}" ABSOLUTE)
if(NOT EXISTS "${ESP_GSP_COMPONENT_DIR}/tools/sim_bridge/CMakeLists.txt")
    message(FATAL_ERROR
        "sim/gsp: no esp-gsp package at ${ESP_GSP_COMPONENT_DIR}. Configure a firmware "
        "build once (the component manager installs espressif/esp-gsp into "
        "managed_components) or set ESP_GSP_COMPONENT_DIR.")
endif()
if(NOT MOSAICO_GSP_PYTHON)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(MOSAICO_GSP_PYTHON "${Python3_EXECUTABLE}")
endif()

set(MOSAICO_PRODUCT_MANIFEST "" CACHE FILEPATH "Product manifest composed into the real runtime")
set(_mosaico_product_scene_args)
set(_mosaico_product_manifest_sha256 "")
if(MOSAICO_PRODUCT_MANIFEST)
    get_filename_component(MOSAICO_PRODUCT_MANIFEST "${MOSAICO_PRODUCT_MANIFEST}" ABSOLUTE)
    file(SHA256 "${MOSAICO_PRODUCT_MANIFEST}" _mosaico_product_manifest_sha256)
    execute_process(COMMAND "${MOSAICO_GSP_PYTHON}"
        "${MOSAICO_ROOT}/tools/validate_product_manifest.py"
        "${MOSAICO_PRODUCT_MANIFEST}" --require-480-profile --strict-fonts
        --emit-cmake "${CMAKE_BINARY_DIR}/mosaico-sim-product-manifest.cmake"
        RESULT_VARIABLE _mosaico_manifest_result)
    if(NOT _mosaico_manifest_result EQUAL 0)
        message(FATAL_ERROR "Invalid simulator product manifest")
    endif()
    include("${CMAKE_BINARY_DIR}/mosaico-sim-product-manifest.cmake")
    list(APPEND _mosaico_product_scene_args PRODUCT_MANIFEST "${MOSAICO_PRODUCT_MANIFEST}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${MOSAICO_ROOT}/tools/validate_product_manifest.py"
        "${MOSAICO_PRODUCT_MANIFEST}" "${MOSAICO_PRODUCT_COPY_FILE}"
        "${MOSAICO_PRODUCT_LAYOUT_FILE}")
endif()

add_subdirectory("${ESP_GSP_COMPONENT_DIR}/tools/sim_bridge" sim_bridge)
include("${MOSAICO_ROOT}/cmake/mosaico_gsp_bundle.cmake")
option(MOSAICO_WITH_WIFI_SETUP_UI "Enable WIFI_SETUP_UI in the simulator" ON)
option(MOSAICO_WITH_XIAOZHI_SETUP_UI "Enable XIAOZHI_SETUP_UI in the simulator" ON)
option(MOSAICO_WITH_ONBOARDING_UI "Enable ONBOARDING_UI in the simulator" ON)
option(MOSAICO_WITH_CLAW_WEB "Enable CLAW_WEB in the simulator" ON)
include("${MOSAICO_ROOT}/cmake/mosaico_setup.cmake")
add_compile_definitions(${MOSAICO_SETUP_DEFINITIONS})
include("${MOSAICO_ROOT}/components/mosaico_core/mosaico_core_sources.cmake")
foreach(_list IN ITEMS MOSAICO_CORE_PORTABLE_SOURCE_FILES MOSAICO_CORE_UI_SOURCE_FILES)
    list(TRANSFORM ${_list} PREPEND "${MOSAICO_ROOT}/components/mosaico_core/")
endforeach()
# The boot overlay's runtime QR image (mosaico_ui_gsp_boot.c) comes from
# mosaico_qr, as on the device (mosaico_core requires it).
include("${MOSAICO_ROOT}/components/mosaico_qr/mosaico_qr_sources.cmake")
list(TRANSFORM MOSAICO_QR_SOURCE_FILES PREPEND "${MOSAICO_ROOT}/components/mosaico_qr/")
list(APPEND MOSAICO_CORE_UI_SOURCE_FILES ${MOSAICO_QR_SOURCE_FILES})
list(APPEND MOSAICO_CORE_PORTABLE_SOURCE_FILES ${MOSAICO_QR_SOURCE_FILES})
set(_mosaico_gsp_includes
    "${MOSAICO_ROOT}/components/mosaico_board/private"
    "${MOSAICO_ROOT}/components/mosaico_core/include"
    "${MOSAICO_ROOT}/components/mosaico_core/private"
    "${MOSAICO_ROOT}/components/mosaico_core/private/board"
    "${MOSAICO_ROOT}/components/mosaico_core/src/gsp"
    "${MOSAICO_ROOT}/components/mosaico_qr/include")
set(_mosaico_gsp_warnings "-Wall;-Wextra;-Werror")

# The device's UI start-up alone; sim_bridge's default main connects to the
# simulator and calls gsp_bridge_app_init() (platform_pc.c).
set(_mosaico_gsp_ui_init "${MOSAICO_ROOT}/components/mosaico_core/src/gsp/mosaico_gsp_scene_check.c")
add_executable(mosaico_gsp_backend
    "${ESP_GSP_COMPONENT_DIR}/tools/sim_bridge/src/main.c"
    "${_mosaico_gsp_ui_init}"
    platform_pc.c)
set_source_files_properties("${_mosaico_gsp_ui_init}" platform_pc.c
    PROPERTIES COMPILE_OPTIONS "${_mosaico_gsp_warnings}")
target_include_directories(mosaico_gsp_backend PRIVATE ${_mosaico_gsp_includes})
target_link_libraries(mosaico_gsp_backend PRIVATE esp_gsp::sim_bridge)

# The real runtime on the system scene: the device's GSP entry point and the
# portable runtime and seam sources, with PC stand-ins for the board's hooks.
add_executable(mosaico_gsp_runtime runtime_driver.c runtime_pc_hooks.c
    ${MOSAICO_CORE_PORTABLE_SOURCE_FILES})
set_source_files_properties(${MOSAICO_CORE_PORTABLE_SOURCE_FILES} runtime_driver.c
    runtime_pc_hooks.c PROPERTIES COMPILE_OPTIONS "${_mosaico_gsp_warnings}")
target_include_directories(mosaico_gsp_runtime PRIVATE ${_mosaico_gsp_includes})
target_link_libraries(mosaico_gsp_runtime PRIVATE esp_gsp::sim_bridge)
set_target_properties(mosaico_gsp_runtime PROPERTIES C_STANDARD 11)
if(MOSAICO_PRODUCT_MANIFEST)
    get_filename_component(_mosaico_product_dir "${MOSAICO_PRODUCT_MANIFEST}" DIRECTORY)
    target_sources(mosaico_gsp_runtime PRIVATE
        "${MOSAICO_PRODUCT_ADAPTER_SOURCE}"
        "${MOSAICO_PRODUCT_CONTRACT_SOURCE}"
        "${MOSAICO_PRODUCT_ASSET_CONTRACT_SOURCE}"
        "${MOSAICO_PRODUCT_ASSET_SIMULATOR_SOURCE}"
        "${MOSAICO_ROOT}/components/mosaico_core/src/mosaico_product_contract.c"
        "${MOSAICO_ROOT}/components/mosaico_board/src/board_product_validate.c"
        "${MOSAICO_ROOT}/sim/mosaico_board_product_sim.c"
        "${MOSAICO_ROOT}/sim/mosaico_board_subboard_sim.c"
        ${MOSAICO_PRODUCT_COMMON_SOURCES} ${MOSAICO_PRODUCT_SIMULATOR_SOURCES})
    target_include_directories(mosaico_gsp_runtime PRIVATE
        "${MOSAICO_PRODUCT_ADAPTER_INCLUDE_DIR}" "${MOSAICO_PRODUCT_CONTRACT_INCLUDE_DIR}"
        "${MOSAICO_ROOT}/components/mosaico_board/include"
        "${MOSAICO_ROOT}/components/mosaico_pixel/include"
        "${MOSAICO_ROOT}/sim"
        "${MOSAICO_ROOT}/sim/compat"
        ${MOSAICO_PRODUCT_INCLUDE_DIRS})
    # ABI v3 is GSP-only. A stale managed_components directory must not
    # silently add a second UI runtime to a migrated product.
    target_compile_definitions(mosaico_gsp_runtime PRIVATE
        MOSAICO_GSP_COMPOSED_PRODUCT=1 MOSAICO_PRODUCT_SCENE=1
        MOSAICO_PRODUCT_DESCRIPTOR_GETTER=${MOSAICO_PRODUCT_DESCRIPTOR_GETTER}
        MOSAICO_PRODUCT_ADAPTER_HEADER="${MOSAICO_PRODUCT_ADAPTER_HEADER}")
    if(MOSAICO_PRODUCT_BOARD_CONFIG_GETTER)
        target_compile_definitions(mosaico_gsp_runtime PRIVATE
            MOSAICO_PRODUCT_BOARD_CONFIG_GETTER=${MOSAICO_PRODUCT_BOARD_CONFIG_GETTER})
    endif()
endif()

# MATERIALIZE: the pinned simulator loads one bundle and has no catalog option,
# so the PC side runs the bundle with the conversation font's pack put back in.
# tools/mosaico_font_catalog.py proves it is the same glyph data the device maps
# from `font`, so a simulator frame stands for a device frame (decision O13).
mosaico_gsp_add_bundle(SYMBOL mosaico_system
    SCENE "${MOSAICO_ROOT}/components/mosaico_core/ui/system.scene.json"
    PROFILE "${MOSAICO_ROOT}/components/mosaico_core/ui/profile.yaml"
    OUTPUT_DIR "${CMAKE_BINARY_DIR}/gsp_system"
    GSP_COMPONENT_DIR "${ESP_GSP_COMPONENT_DIR}"
    PYTHON "${MOSAICO_GSP_PYTHON}"
    TARGET mosaico_gsp_backend
    ${_mosaico_product_scene_args}
    MATERIALIZE)
target_include_directories(mosaico_gsp_runtime PRIVATE
    "${mosaico_system_GEN_DIR}" "${mosaico_system_GEN_DIR}/scene0")
add_dependencies(mosaico_gsp_runtime ${mosaico_system_BUNDLE_TARGET})

set(_mosaico_system_bundle "${mosaico_system_BUNDLE}")
set(_mosaico_system_link_record "${mosaico_system_LINK_RECORD}")
set(_mosaico_system_font_catalog "${mosaico_system_FONT_CATALOG}")
set(_mosaico_system_font_catalog_report "${mosaico_system_FONT_CATALOG_REPORT}")

# The fixture gates exercise all setup pages. Trimmed product builds only
# need the interactive runtime and its matching scene.
if(NOT (MOSAICO_WITH_WIFI_SETUP_UI AND MOSAICO_WITH_ONBOARDING_UI AND
        MOSAICO_WITH_XIAOZHI_SETUP_UI AND MOSAICO_WITH_CLAW_WEB))
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/mosaico_gsp_backend-$<CONFIG>.json"
    CONTENT "{\"format\": 1, \"product_manifest_sha256\": \"${_mosaico_product_manifest_sha256}\", \"executable\": \"$<TARGET_FILE:mosaico_gsp_backend>\", \"bundle\": \"${_mosaico_system_bundle}\", \"link_record\": \"${_mosaico_system_link_record}\", \"font_catalog\": \"${_mosaico_system_font_catalog}\", \"font_catalog_report\": \"${_mosaico_system_font_catalog_report}\", \"component_dir\": \"${ESP_GSP_COMPONENT_DIR}\", \"runtime\": \"$<TARGET_FILE:mosaico_gsp_runtime>\"}\n")
    return()
endif()

# The chrome gate's GSP side (chrome_gate.c, tools/gsp_chrome_gate.py): the
# GSP implementation of the seam, driven by a script of chrome seam calls, on
# the system scene linked over the gate's backdrop (gate_backdrop.json: solid
# colour bars, with the Home page's M4a wordmark and icon). Everything else starts hidden or off screen.
# gate_runtime_stubs.c answers the few state callbacks the seam's GSP files
# name.
add_executable(mosaico_gsp_chrome_gate chrome_gate.c gate_sim.c gate_runtime_stubs.c
    ${MOSAICO_CORE_UI_SOURCE_FILES})
set_source_files_properties(chrome_gate.c gate_sim.c gate_runtime_stubs.c
    PROPERTIES COMPILE_OPTIONS "${_mosaico_gsp_warnings}")
target_include_directories(mosaico_gsp_chrome_gate PRIVATE ${_mosaico_gsp_includes})
target_link_libraries(mosaico_gsp_chrome_gate PRIVATE esp_gsp::sim_bridge)
mosaico_gsp_add_bundle(SYMBOL mosaico_system
    SCENE "${MOSAICO_ROOT}/components/mosaico_core/ui/system.scene.json"
    UNDERLAY "${CMAKE_CURRENT_LIST_DIR}/gate_backdrop.json"
    PROFILE "${MOSAICO_ROOT}/components/mosaico_core/ui/profile.yaml"
    OUTPUT_DIR "${CMAKE_BINARY_DIR}/gsp_chrome_gate"
    GSP_COMPONENT_DIR "${ESP_GSP_COMPONENT_DIR}"
    PYTHON "${MOSAICO_GSP_PYTHON}"
    TARGET mosaico_gsp_chrome_gate
    BUNDLE_TARGET mosaico_chrome_gate_gsp_bundle
    MATERIALIZE)
set(_mosaico_chrome_gate_bundle "${mosaico_system_BUNDLE}")
set(_mosaico_chrome_gate_link_record "${mosaico_system_LINK_RECORD}")

# The surface gate's GSP side (surface_gate.c, tools/gsp_surface_gate.py): the
# GSP implementation of the seam's larger surfaces (the status bar, the boot
# overlay and the guide), driven by a script of seam calls and GSP-routed taps,
# on the same system scene over the gate's backdrop as the chrome gate.
add_executable(mosaico_gsp_surface_gate surface_gate.c gate_sim.c gate_runtime_stubs.c
    ${MOSAICO_CORE_UI_SOURCE_FILES})
set_source_files_properties(surface_gate.c PROPERTIES COMPILE_OPTIONS "${_mosaico_gsp_warnings}")
target_include_directories(mosaico_gsp_surface_gate PRIVATE ${_mosaico_gsp_includes})
target_link_libraries(mosaico_gsp_surface_gate PRIVATE esp_gsp::sim_bridge)
mosaico_gsp_add_bundle(SYMBOL mosaico_system
    SCENE "${MOSAICO_ROOT}/components/mosaico_core/ui/system.scene.json"
    UNDERLAY "${CMAKE_CURRENT_LIST_DIR}/gate_backdrop.json"
    PROFILE "${MOSAICO_ROOT}/components/mosaico_core/ui/profile.yaml"
    OUTPUT_DIR "${CMAKE_BINARY_DIR}/gsp_surface_gate"
    GSP_COMPONENT_DIR "${ESP_GSP_COMPONENT_DIR}"
    PYTHON "${MOSAICO_GSP_PYTHON}"
    TARGET mosaico_gsp_surface_gate
    BUNDLE_TARGET mosaico_surface_gate_gsp_bundle
    MATERIALIZE)
set(_mosaico_surface_gate_bundle "${mosaico_system_BUNDLE}")

# The voice gate's GSP side (voice_gate.c, tools/gsp_voice_gate.py): the GSP
# implementation of the voice card and the activation page, driven by a script
# of seam calls, on the same system scene over the gate's backdrop.
add_executable(mosaico_gsp_voice_gate voice_gate.c gate_sim.c gate_runtime_stubs.c
    ${MOSAICO_CORE_UI_SOURCE_FILES})
set_source_files_properties(voice_gate.c PROPERTIES COMPILE_OPTIONS "${_mosaico_gsp_warnings}")
target_include_directories(mosaico_gsp_voice_gate PRIVATE ${_mosaico_gsp_includes})
target_link_libraries(mosaico_gsp_voice_gate PRIVATE esp_gsp::sim_bridge)
mosaico_gsp_add_bundle(SYMBOL mosaico_system
    SCENE "${MOSAICO_ROOT}/components/mosaico_core/ui/system.scene.json"
    UNDERLAY "${CMAKE_CURRENT_LIST_DIR}/gate_backdrop.json"
    PROFILE "${MOSAICO_ROOT}/components/mosaico_core/ui/profile.yaml"
    OUTPUT_DIR "${CMAKE_BINARY_DIR}/gsp_voice_gate"
    GSP_COMPONENT_DIR "${ESP_GSP_COMPONENT_DIR}"
    PYTHON "${MOSAICO_GSP_PYTHON}"
    TARGET mosaico_gsp_voice_gate
    BUNDLE_TARGET mosaico_voice_gate_gsp_bundle
    MATERIALIZE)
set(_mosaico_voice_gate_bundle "${mosaico_system_BUNDLE}")
set(_mosaico_voice_gate_link_record "${mosaico_system_LINK_RECORD}")
set(_mosaico_voice_gate_gen_dir "${mosaico_system_GEN_DIR}")

# The panel gate's GSP side (panel_gate.c, tools/gsp_panel_gate.py): the GSP
# implementation of the control centre, driven by a script of seam calls and
# GSP-routed taps, on the same system scene over the gate's backdrop. It runs
# the voice gate's bundle: the same scene, underlay and profile.
add_executable(mosaico_gsp_panel_gate panel_gate.c gate_sim.c gate_runtime_stubs.c
    ${MOSAICO_CORE_UI_SOURCE_FILES})
set_source_files_properties(panel_gate.c PROPERTIES COMPILE_OPTIONS "${_mosaico_gsp_warnings}")
target_include_directories(mosaico_gsp_panel_gate PRIVATE ${_mosaico_gsp_includes}
    "${_mosaico_voice_gate_gen_dir}" "${_mosaico_voice_gate_gen_dir}/scene0")
target_link_libraries(mosaico_gsp_panel_gate PRIVATE esp_gsp::sim_bridge)
add_dependencies(mosaico_gsp_panel_gate mosaico_voice_gate_gsp_bundle)

# What the runners need, per configuration.
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/mosaico_gsp_backend-$<CONFIG>.json"
    CONTENT "{\"format\": 1, \"product_manifest_sha256\": \"${_mosaico_product_manifest_sha256}\", \"executable\": \"$<TARGET_FILE:mosaico_gsp_backend>\", \"bundle\": \"${_mosaico_system_bundle}\", \"link_record\": \"${_mosaico_system_link_record}\", \"font_catalog\": \"${_mosaico_system_font_catalog}\", \"font_catalog_report\": \"${_mosaico_system_font_catalog_report}\", \"component_dir\": \"${ESP_GSP_COMPONENT_DIR}\", \"runtime\": \"$<TARGET_FILE:mosaico_gsp_runtime>\", \"chrome_gate\": \"$<TARGET_FILE:mosaico_gsp_chrome_gate>\", \"chrome_gate_bundle\": \"${_mosaico_chrome_gate_bundle}\", \"chrome_gate_link_record\": \"${_mosaico_chrome_gate_link_record}\", \"surface_gate\": \"$<TARGET_FILE:mosaico_gsp_surface_gate>\", \"surface_gate_bundle\": \"${_mosaico_surface_gate_bundle}\", \"voice_gate\": \"$<TARGET_FILE:mosaico_gsp_voice_gate>\", \"voice_gate_bundle\": \"${_mosaico_voice_gate_bundle}\", \"voice_gate_link_record\": \"${_mosaico_voice_gate_link_record}\", \"panel_gate\": \"$<TARGET_FILE:mosaico_gsp_panel_gate>\", \"panel_gate_bundle\": \"${_mosaico_voice_gate_bundle}\", \"panel_gate_link_record\": \"${_mosaico_voice_gate_link_record}\"}\n")
