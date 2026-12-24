# The framework's host tests: the runtime's, the board's, the voice and wake
# owners' and the GSP port's native tests against the firmware's own sources,
# the tooling suites, and the GSP simulator's backends (sim/gsp, built by
# tools/gsp_sim_run.py into gsp_backend/) with the gates that drive them.
cmake_minimum_required(VERSION 3.16)
project(mosaico_sim C CXX)
enable_testing()

# Record native test ownership at registration, including before executables
# exist. The development runner can then build precisely the selected targets.
function(mosaico_add_test)
    add_test(${ARGV})
    cmake_parse_arguments(TEST_ENTRY "" "NAME" "COMMAND" ${ARGV})
    list(GET TEST_ENTRY_COMMAND 0 _test_command)
    if(TARGET "${_test_command}")
        set_property(DIRECTORY APPEND PROPERTY MOSAICO_NATIVE_TEST_TARGETS
            "${TEST_ENTRY_NAME}|${_test_command}")
    endif()
endfunction()
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-O2 -g -Wall)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
include("${ROOT}/cmake/mosaico_utils_paths.cmake")
# This harness plays the board owner as well as products. The production
# board gets this path only through its PRIV_INCLUDE_DIRS.
include_directories("${ROOT}/components/mosaico_core/private/board")
find_package(Python3 COMPONENTS Interpreter REQUIRED)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)

# The GSP port's rendering models as frozen vectors. Each test checks the
# module's output over its domain against the reviewed digest recorded during
# the framework's renderer migration. These tests compile no UI toolkit and
# are not a simulator; the live UI simulator is sim/gsp.
function(mosaico_frozen_vector_test name)
    cmake_parse_arguments(FV "" "" "SOURCES;INCLUDES;DEFINITIONS" ${ARGN})
    add_executable(mosaico_${name}_test test_${name}.c ${FV_SOURCES})
    target_include_directories(mosaico_${name}_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${FV_INCLUDES})
    target_compile_definitions(mosaico_${name}_test PRIVATE ${FV_DEFINITIONS})
    target_compile_options(mosaico_${name}_test PRIVATE -Wextra -UNDEBUG)
    target_link_libraries(mosaico_${name}_test PRIVATE m)
endfunction()
# mosaico_opa: the reviewed opacity and blend mapping used by GSP.
mosaico_frozen_vector_test(opa
    SOURCES ${ROOT}/components/mosaico_core/src/port/mosaico_opa.c
    INCLUDES ${ROOT}/components/mosaico_core/private)
mosaico_add_test(NAME opa_parity COMMAND mosaico_opa_test)
# mosaico_text_layout, the port's label text layout, in every font of the
# glyph store and the conversation font with its fallback.
mosaico_frozen_vector_test(text_layout
    SOURCES ${ROOT}/components/mosaico_core/src/port/mosaico_text_layout.c
            ${ROOT}/components/mosaico_core/src/port/mosaico_opa.c
            ${CMAKE_CURRENT_SOURCE_DIR}/glyph_store_font.c
    INCLUDES ${ROOT}/components/mosaico_core/private
    DEFINITIONS MOSAICO_GLYPH_DIR="${ROOT}/components/mosaico_fonts/glyphs")
mosaico_add_test(NAME text_layout_parity COMMAND mosaico_text_layout_test)
# mosaico_qr: module maps and displayed pixels for runtime QR images.
include(${ROOT}/components/mosaico_qr/mosaico_qr_sources.cmake)
list(TRANSFORM MOSAICO_QR_SOURCE_FILES
     PREPEND "${ROOT}/components/mosaico_qr/")
mosaico_frozen_vector_test(qr
    SOURCES ${MOSAICO_QR_SOURCE_FILES}
    INCLUDES ${ROOT}/components/mosaico_qr/include ${ROOT}/components/mosaico_qr/src
             ${ROOT}/components/mosaico_core/include)
mosaico_add_test(NAME qr_parity COMMAND mosaico_qr_test)
# The activation page's QR code as a precompiled image of the GSP system scene
# (components/mosaico_core/ui/assets/activation_qr.png): mosaico_qr's pixels for
# the console URL used by the GSP activation page (tools/gsp_activation_qr.py).
add_executable(mosaico_activation_qr activation_qr.c ${MOSAICO_QR_SOURCE_FILES})
target_include_directories(mosaico_activation_qr PRIVATE
    ${ROOT}/components/mosaico_qr/include
    ${ROOT}/components/mosaico_core/include)
mosaico_add_test(NAME gsp_activation_qr
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/gsp_activation_qr.py
            --tool $<TARGET_FILE:mosaico_activation_qr>)
set_property(DIRECTORY APPEND PROPERTY MOSAICO_NATIVE_TEST_TARGETS
    "gsp_activation_qr|mosaico_activation_qr")
# mosaico_qr's QOI encoder, the runtime QR image's format on GSP: what it
# writes decodes, by an independent decoder, to exactly the pixels given.
add_executable(mosaico_qr_qoi_test test_qr_qoi.c ${MOSAICO_QR_SOURCE_FILES})
target_include_directories(mosaico_qr_qoi_test PRIVATE
    ${ROOT}/components/mosaico_qr/include
    ${ROOT}/components/mosaico_core/include)
target_compile_options(mosaico_qr_qoi_test PRIVATE -Wall -Wextra -Werror)
mosaico_add_test(NAME qr_qoi COMMAND mosaico_qr_qoi_test)
# Zero-copy GFB1/GSPB font pack reader exposed by mosaico_fonts for custom Canvas products.
add_executable(mosaico_gfb_reader_test test_gfb_reader.c
    ${ROOT}/components/mosaico_fonts/src/mosaico_gfb_reader.c)
target_include_directories(mosaico_gfb_reader_test PRIVATE
    ${ROOT}/components/mosaico_fonts/include)
target_compile_options(mosaico_gfb_reader_test PRIVATE -Wall -Wextra -Werror)
mosaico_add_test(NAME gfb_reader COMMAND mosaico_gfb_reader_test)
# Reusable PSRAM-friendly FreeType OTF/TTF glyph cache exposed by mosaico_fonts.
find_path(MOSAICO_HOST_FREETYPE_INC ft2build.h
    HINTS /opt/homebrew/opt/freetype/include/freetype2 /usr/local/opt/freetype/include/freetype2 /usr/include/freetype2
    PATH_SUFFIXES freetype2)
find_library(MOSAICO_HOST_FREETYPE_LIB freetype
    HINTS /opt/homebrew/opt/freetype/lib /usr/local/opt/freetype/lib)
add_executable(mosaico_otf_cache_test test_otf_cache.c
    ${ROOT}/components/mosaico_fonts/src/mosaico_otf_cache.c)
target_include_directories(mosaico_otf_cache_test PRIVATE
    ${ROOT}/components/mosaico_fonts/include)
target_compile_options(mosaico_otf_cache_test PRIVATE -Wall -Wextra -Werror)
if(MOSAICO_HOST_FREETYPE_INC AND MOSAICO_HOST_FREETYPE_LIB)
    target_include_directories(mosaico_otf_cache_test PRIVATE "${MOSAICO_HOST_FREETYPE_INC}")
    target_compile_definitions(mosaico_otf_cache_test PRIVATE
        MOSAICO_OTF_CACHE_HAS_FREETYPE=1
        MOSAICO_TEST_OTF_PATH="${ROOT}/components/mosaico_fonts/assets/mosaico_conversation_subset.otf")
    target_link_libraries(mosaico_otf_cache_test PRIVATE "${MOSAICO_HOST_FREETYPE_LIB}")
endif()
mosaico_add_test(NAME otf_cache COMMAND mosaico_otf_cache_test)
# Baseline JFIF RGB565 JPEG encoder + cross-platform decoder exposed by mosaico_jpeg.
add_executable(mosaico_jpeg_enc_test test_jpeg_enc.c
    ${ROOT}/components/mosaico_jpeg/src/mosaico_jpeg_enc.c
    ${ROOT}/components/mosaico_jpeg/src/mosaico_jpeg_dec.c)
target_include_directories(mosaico_jpeg_enc_test PRIVATE
    ${ROOT}/components/mosaico_jpeg/include)
target_compile_options(mosaico_jpeg_enc_test PRIVATE -Wall -Wextra -Werror)
mosaico_add_test(NAME jpeg_enc COMMAND mosaico_jpeg_enc_test)
# Cross-platform PSRAM-first allocator & zero-SRAM zlib inflate exposed by mosaico_zlib.
add_executable(mosaico_zlib_test test_zlib.c
    ${ROOT}/components/mosaico_zlib/src/mosaico_zlib.c)
target_include_directories(mosaico_zlib_test PRIVATE
    ${ROOT}/components/mosaico_zlib/include)
target_compile_options(mosaico_zlib_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(mosaico_zlib_test PRIVATE ZLIB::ZLIB)
mosaico_add_test(NAME zlib_inflate COMMAND mosaico_zlib_test)
# Allocation-free JSON helpers exposed by mosaico_core.
add_executable(mosaico_json_test test_json.c)
target_include_directories(mosaico_json_test PRIVATE
    ${ROOT}/components/mosaico_core/include)
target_compile_options(mosaico_json_test PRIVATE -Wall -Wextra -Werror)
mosaico_add_test(NAME json_helpers COMMAND mosaico_json_test)
# Reusable timezone catalog, POSIX TZ, IP-geo parser, and async worker exposed by mosaico_tz.
add_executable(mosaico_tz_test test_tz.c
    ${ROOT}/components/mosaico_tz/src/mosaico_tz.c
    ${ROOT}/components/mosaico_tz/src/mosaico_tz_net.c)
target_include_directories(mosaico_tz_test PRIVATE
    ${ROOT}/components/mosaico_tz/include)
target_compile_options(mosaico_tz_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(mosaico_tz_test PRIVATE Threads::Threads m)
mosaico_add_test(NAME tz_catalog COMMAND mosaico_tz_test)
# Offline 1901-2099 Chinese lunar calendar & solar terms exposed by mosaico_calendar.
add_executable(mosaico_lunar_test test_lunar.c
    ${ROOT}/components/mosaico_calendar/src/mosaico_lunar.c)
target_include_directories(mosaico_lunar_test PRIVATE
    ${ROOT}/components/mosaico_calendar/include)
target_compile_options(mosaico_lunar_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
mosaico_add_test(NAME lunar_calendar COMMAND mosaico_lunar_test)
# Real-time 16 kHz FFT / A-weighted dB(A) / YIN pitch engine exposed by mosaico_dsp.
add_executable(mosaico_dsp_test test_dsp.c
    ${ROOT}/components/mosaico_dsp/src/mosaico_dsp.c)
target_include_directories(mosaico_dsp_test PRIVATE
    ${ROOT}/components/mosaico_dsp/include)
target_compile_options(mosaico_dsp_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(mosaico_dsp_test PRIVATE m)
mosaico_add_test(NAME audio_dsp COMMAND mosaico_dsp_test)
# High-speed RGB565 anti-aliased 2D rasterizer exposed by mosaico_gfx.
add_executable(mosaico_gfx_test test_gfx.c
    ${ROOT}/components/mosaico_gfx/src/mosaico_gfx.c)
target_include_directories(mosaico_gfx_test PRIVATE
    ${ROOT}/components/mosaico_gfx/include
    ${ROOT}/components/mosaico_core/include)
target_compile_options(mosaico_gfx_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(mosaico_gfx_test PRIVATE m)
mosaico_add_test(NAME gfx_2d COMMAND mosaico_gfx_test)
# 16 kHz synth, ambient noise, resampling stream & voice recorder exposed by mosaico_audio.
add_executable(mosaico_audio_test test_audio.c
    ${ROOT}/components/mosaico_audio/src/mosaico_audio.c
    ${ROOT}/components/mosaico_gfx/src/mosaico_gfx.c)
target_include_directories(mosaico_audio_test PRIVATE
    ${ROOT}/components/mosaico_audio/include
    ${ROOT}/components/mosaico_gfx/include)
target_compile_options(mosaico_audio_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(mosaico_audio_test PRIVATE m)
mosaico_add_test(NAME audio_synth COMMAND mosaico_audio_test)
# Reentrant UTF-8 2D canvas font renderer & layout engine exposed by mosaico_canvas_font.
add_executable(mosaico_canvas_font_test test_canvas_font.c
    ${ROOT}/components/mosaico_canvas_font/src/mosaico_canvas_font.c
    ${ROOT}/components/mosaico_gfx/src/mosaico_gfx.c
    ${ROOT}/components/mosaico_fonts/src/mosaico_gfb_reader.c
    ${ROOT}/components/mosaico_fonts/src/mosaico_otf_cache.c
    ${ROOT}/components/mosaico_zlib/src/mosaico_zlib.c)
target_include_directories(mosaico_canvas_font_test PRIVATE
    ${ROOT}/components/mosaico_canvas_font/include
    ${ROOT}/components/mosaico_gfx/include
    ${ROOT}/components/mosaico_fonts/include
    ${ROOT}/components/mosaico_zlib/include)
target_compile_options(mosaico_canvas_font_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(mosaico_canvas_font_test PRIVATE ZLIB::ZLIB m)
if(MOSAICO_HOST_FREETYPE_INC AND MOSAICO_HOST_FREETYPE_LIB)
    target_include_directories(mosaico_canvas_font_test PRIVATE "${MOSAICO_HOST_FREETYPE_INC}")
    target_compile_definitions(mosaico_canvas_font_test PRIVATE
        MOSAICO_OTF_CACHE_HAS_FREETYPE=1
        MOSAICO_TEST_OTF_PATH="${ROOT}/components/mosaico_fonts/assets/mosaico_conversation_subset.otf")
    target_link_libraries(mosaico_canvas_font_test PRIVATE "${MOSAICO_HOST_FREETYPE_LIB}")
endif()
mosaico_add_test(NAME canvas_font COMMAND mosaico_canvas_font_test)
# End-to-end reusable host components integration example (via cmake/mosaico_host_components.cmake).
set(MOSAICO_IDEA_SDK_ROOT "${ROOT}")
include("${ROOT}/cmake/mosaico_host_components.cmake")
add_executable(mosaico_canvas_app_demo_test
    ${ROOT}/examples/canvas_app_demo/demo.c)
target_compile_options(mosaico_canvas_app_demo_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(mosaico_canvas_app_demo_test PRIVATE mosaico::sdk_host)
if(EXISTS "${MOSAICO_HOST_SYSTEM_FONT_OTF}")
    target_compile_definitions(mosaico_canvas_app_demo_test PRIVATE
        MOSAICO_DEMO_OTF_PATH="${MOSAICO_HOST_SYSTEM_FONT_OTF}")
endif()
mosaico_add_test(NAME example_canvas_app_demo COMMAND mosaico_canvas_app_demo_test)
# A quick subset of the font gate (the full run is `tools/gsp_font_grid.py`).
# It needs the pinned gspc and simulator and skips (77) where they are absent.
mosaico_add_test(NAME font_grid_quick
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/gsp_font_grid.py --quick
            --work-dir ${CMAKE_CURRENT_BINARY_DIR}/font_grid/quick)
set_tests_properties(font_grid_quick PROPERTIES SKIP_RETURN_CODE 77)
# The conversation font's gate (decision O13): the 6,651 glyphs GSP draws from
# the `font` partition's catalog. A quick subset here; the full run is
# `python3 tools/gsp_conversation_font.py`, which also proves O14's 2/3/2 bound
# over every overlapping pair of the font. Skips (77) without the pinned tools.
mosaico_add_test(NAME conversation_font_quick
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/gsp_conversation_font.py --quick
            --work-dir ${CMAKE_CURRENT_BINARY_DIR}/font_grid/conversation)
set_tests_properties(conversation_font_quick PROPERTIES SKIP_RETURN_CODE 77)
# A quick subset of the gate (the full run is `tools/gsp_icon_grid.py`); it
# skips (77) where the pinned gspc and simulator are absent.
mosaico_add_test(NAME icon_grid_quick
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/gsp_icon_grid.py --quick
            --work-dir ${CMAKE_CURRENT_BINARY_DIR}/icon_grid/quick)
set_tests_properties(icon_grid_quick PROPERTIES SKIP_RETURN_CODE 77)
# Icon fades: the icons' reference pixels (the glyph store's masks) and the
# status pulse's pre-blended GSP colours, within 1/2/1 (sim/test_icon_fade.c).
# The thorough run also sweeps every colour level, opacity and coverage.
mosaico_frozen_vector_test(icon_fade
    SOURCES ${ROOT}/components/mosaico_core/src/port/mosaico_opa.c
            ${CMAKE_CURRENT_SOURCE_DIR}/glyph_store_font.c
    INCLUDES ${ROOT}/components/mosaico_core/private
    DEFINITIONS MOSAICO_ICON_MASK_DIR="${ROOT}/components/mosaico_core/assets/icons/masks")
mosaico_add_test(NAME icon_fade_parity COMMAND mosaico_icon_fade_test)
mosaico_add_test(NAME icon_fade_parity_thorough COMMAND mosaico_icon_fade_test --thorough)
# The frozen-vector tests fail on a one-level change of what they check.
mosaico_add_test(NAME frozen_vector_controls
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_frozen_vectors.py --cc ${CMAKE_C_COMPILER})
# The runtime's screen, navigation and tick owner (mosaico_runtime.c) against
# stubs of the other owners and the UI seam.
add_executable(mosaico_runtime_core_test test_runtime_core.c
    ${ROOT}/components/mosaico_core/src/mosaico_runtime.c)
target_include_directories(mosaico_runtime_core_test PRIVATE
    ${ROOT}/components/mosaico_core/include
    ${ROOT}/components/mosaico_core/private
    ${ROOT}/components/mosaico_fonts/include)
mosaico_add_test(NAME runtime_core_behavior COMMAND mosaico_runtime_core_test)

add_executable(mosaico_system_scheduler_test test_system_scheduler.c
    ${ROOT}/components/mosaico_core/src/mosaico_countdown.c
    ${ROOT}/components/mosaico_core/src/mosaico_reminders.c
    ${ROOT}/components/mosaico_core/src/mosaico_runtime_scheduler.c)
target_include_directories(mosaico_system_scheduler_test PRIVATE
    ${ROOT}/components/mosaico_core/include
    ${ROOT}/components/mosaico_core/private
    ${ROOT}/components/mosaico_core/private/board
    ${ROOT}/components/mosaico_fonts/include)
target_compile_options(mosaico_system_scheduler_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
mosaico_add_test(NAME system_scheduler COMMAND mosaico_system_scheduler_test)
mosaico_add_test(NAME system_scheduler_mcp
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_system_mcp.py)

# Exercise the exact cJSON sources managed by IDF when available. A host-only
# checkout can still build the simulator without resolving firmware packages.
if(EXISTS "${ROOT}/managed_components/espressif__cjson/cJSON/cJSON.c")
    mosaico_add_test(NAME voice_mcp_arguments
        COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_mcp_tool_arguments.py)
    mosaico_add_test(NAME voice_xiaozhi_upgrade
        COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_xiaozhi_upgrade.py)
    mosaico_add_test(NAME voice_xiaozhi_wire
        COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_xiaozhi_wire.py)
    set_tests_properties(voice_mcp_arguments voice_xiaozhi_upgrade voice_xiaozhi_wire PROPERTIES LABELS "fast")
endif()

add_executable(mosaico_reminder_model_test test_reminder_model.c
    ${ROOT}/components/mosaico_core/src/mosaico_countdown.c
    ${ROOT}/components/mosaico_core/src/mosaico_reminders.c)
target_include_directories(mosaico_reminder_model_test PRIVATE ${ROOT}/components/mosaico_core/include)
target_compile_options(mosaico_reminder_model_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
mosaico_add_test(NAME reminder_model COMMAND mosaico_reminder_model_test)
# The real GSP entry defers product startup and initial rendering to the
# render thread, before boot, queued keys and board product events.
add_executable(mosaico_board_key_admission_test test_board_key_admission.c)
target_include_directories(mosaico_board_key_admission_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
target_compile_options(mosaico_board_key_admission_test PRIVATE -Wextra -UNDEBUG)
mosaico_add_test(NAME board_key_admission COMMAND mosaico_board_key_admission_test)

add_executable(mosaico_runtime_capture_policy_test test_runtime_capture_policy.c)
target_compile_options(mosaico_runtime_capture_policy_test PRIVATE -Wextra -UNDEBUG)
mosaico_add_test(NAME runtime_capture_policy COMMAND mosaico_runtime_capture_policy_test)
set_tests_properties(runtime_capture_policy PROPERTIES LABELS "fast")

add_executable(mosaico_gsp_runtime_entry_test test_gsp_runtime_entry.c
    ${ROOT}/components/mosaico_core/src/gsp/mosaico_gsp_runtime_entry.c
    ${ROOT}/components/mosaico_core/src/gsp/mosaico_gsp_placeholder_product.c
    ${ROOT}/components/mosaico_core/src/mosaico_runtime_init.c
    ${ROOT}/components/mosaico_core/src/mosaico_runtime_product.c
    ${ROOT}/components/mosaico_core/src/mosaico_product.c
    ${ROOT}/components/mosaico_core/src/mosaico_product_contract.c
    ${ROOT}/components/mosaico_core/src/mosaico_content_adapter.c)
target_include_directories(mosaico_gsp_runtime_entry_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/gsp_entry_test
    ${ROOT}/components/mosaico_core/include
    ${ROOT}/components/mosaico_core/private
    ${ROOT}/components/mosaico_core/src/gsp)
target_compile_options(mosaico_gsp_runtime_entry_test PRIVATE -Wextra -UNDEBUG)
target_link_libraries(mosaico_gsp_runtime_entry_test PRIVATE Threads::Threads)
mosaico_add_test(NAME gsp_runtime_entry_lifecycle COMMAND mosaico_gsp_runtime_entry_test)
mosaico_add_test(NAME gsp_runtime_evidence_contract
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_gsp_runtime_evidence.py)
add_executable(mosaico_board_store_test test_board_store.c
    ${ROOT}/components/mosaico_board/src/board_store.c
    ${ROOT}/components/mosaico_board/src/board_rules.c
    ${ROOT}/components/mosaico_board/src/board_vibe_shared.c
    ${ROOT}/components/mosaico_core/src/mosaico_state_blob.c
    ${MOSAICO_APP_RECOVERY_COMPONENT_DIR}/mosaico_shared.c)
target_include_directories(mosaico_board_store_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/board_store_host
    ${ROOT}/components/mosaico_board/private
    ${CMAKE_CURRENT_SOURCE_DIR}/esp_claw_host
    ${ROOT}/components/mosaico_board/include
    ${ROOT}/components/mosaico_core/include
    ${MOSAICO_APP_RECOVERY_COMPONENT_DIR}/include)
target_compile_options(mosaico_board_store_test PRIVATE -Wextra -UNDEBUG)
target_link_libraries(mosaico_board_store_test PRIVATE Threads::Threads)
mosaico_add_test(NAME board_product_store_reboot COMMAND mosaico_board_store_test)
set_tests_properties(gsp_runtime_entry_lifecycle board_product_store_reboot PROPERTIES TIMEOUT 10)
mosaico_add_test(NAME product_runtime_boundary
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_product_runtime_boundary.py)

add_executable(mosaico_adapter_test
    test_adapter_validation.c
    ${ROOT}/components/mosaico_core/src/mosaico_content_adapter.c
    ${ROOT}/components/mosaico_core/src/mosaico_product.c
    ${ROOT}/components/mosaico_core/src/mosaico_product_contract.c)
target_include_directories(mosaico_adapter_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${ROOT}/components/mosaico_core/include)
mosaico_add_test(NAME adapter_validation COMMAND mosaico_adapter_test)

add_executable(mosaico_time_test test_time.c)
target_include_directories(mosaico_time_test PRIVATE
    ${ROOT}/components/mosaico_core/private)
mosaico_add_test(NAME runtime_time_wrap COMMAND mosaico_time_test)

add_executable(mosaico_key_cancel_guard_test test_key_cancel_guard.c)
target_include_directories(mosaico_key_cancel_guard_test PRIVATE
    ${ROOT}/components/mosaico_core/private)
mosaico_add_test(NAME key_cancel_guard COMMAND mosaico_key_cancel_guard_test)

add_executable(mosaico_interaction_test test_interaction.c)
target_include_directories(mosaico_interaction_test PRIVATE
    ${ROOT}/components/mosaico_core/private ${ROOT}/components/mosaico_core/include)
mosaico_add_test(NAME interaction_policy COMMAND mosaico_interaction_test)

add_executable(mosaico_touch_test test_touch.c)
target_include_directories(mosaico_touch_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${ROOT}/components/mosaico_core/include)
mosaico_add_test(NAME touch_helpers COMMAND mosaico_touch_test)

add_executable(mosaico_runtime_keys_test test_runtime_keys.c)
target_compile_definitions(mosaico_runtime_keys_test PRIVATE MOSAICO_WITH_WIFI_SETUP_UI=1)
target_include_directories(mosaico_runtime_keys_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime_input_test
    ${ROOT}/components/mosaico_core/private ${ROOT}/components/mosaico_core/include)
mosaico_add_test(NAME runtime_key_interaction COMMAND mosaico_runtime_keys_test)

add_executable(mosaico_runtime_gesture_test test_runtime_gesture.c)
target_include_directories(mosaico_runtime_gesture_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime_gesture_test
    ${ROOT}/components/mosaico_core/private ${ROOT}/components/mosaico_core/include)
mosaico_add_test(NAME runtime_gesture_interaction COMMAND mosaico_runtime_gesture_test)

add_executable(mosaico_text_test test_text.c)
target_include_directories(mosaico_text_test PRIVATE
    ${ROOT}/components/mosaico_core/private)
mosaico_add_test(NAME bounded_text_append COMMAND mosaico_text_test)

add_executable(mosaico_state_store_test
    test_state_store.c
    ${ROOT}/components/mosaico_core/src/mosaico_state_blob.c)
target_include_directories(mosaico_state_store_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${ROOT}/components/mosaico_core/include)
mosaico_add_test(NAME state_store_codec COMMAND mosaico_state_store_test)

add_executable(mosaico_ui_cues_test
    test_ui_cues.c
    ${ROOT}/components/mosaico_core/src/ui/mosaico_ui_cues.c)
target_include_directories(mosaico_ui_cues_test PRIVATE
    ${ROOT}/components/mosaico_core/include)

# Keep checked-in PCM assets honest even when a developer builds the tests
# without invoking ctest.
add_custom_target(mosaico_ui_cue_assets_check
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/generate_ui_cue_assets.py
            --check
    WORKING_DIRECTORY ${ROOT}
    COMMENT "Checking generated UI cue assets"
    VERBATIM)
add_dependencies(mosaico_ui_cues_test mosaico_ui_cue_assets_check)

mosaico_add_test(NAME ui_cue_renderer COMMAND mosaico_ui_cues_test)
mosaico_add_test(NAME ui_cue_assets_current
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/generate_ui_cue_assets.py
            --check)
mosaico_add_test(NAME ui_cue_asset_generator
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_ui_cue_assets.py)

add_executable(mosaico_prov_dns_test
    test_prov_dns.c
    ${ROOT}/components/mosaico_board/src/board_prov_dns_reply.c)
target_include_directories(mosaico_prov_dns_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME captive_dns_reply COMMAND mosaico_prov_dns_test)

# The portal's form, JSON and UTF-8 codec, compiled from the firmware source.
add_executable(mosaico_prov_codec_test
    test_prov_codec.c
    ${ROOT}/components/mosaico_board/src/board_prov_codec.c)
target_include_directories(mosaico_prov_codec_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME provisioning_codec COMMAND mosaico_prov_codec_test)

add_executable(mosaico_charge_tracker_test test_charge_tracker.c)
target_include_directories(mosaico_charge_tracker_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME charge_trend_filter COMMAND mosaico_charge_tracker_test)

# The station credential change (board_station_change.c) against a fake radio.
add_executable(mosaico_station_change_test test_station_change.c
    ${ROOT}/components/mosaico_board/src/board_station_change.c)
target_include_directories(mosaico_station_change_test PRIVATE
    ${ROOT}/components/mosaico_board/private
    ${ROOT}/components/mosaico_core/include)
target_compile_options(mosaico_station_change_test PRIVATE -Wextra -Werror)
mosaico_add_test(NAME station_change COMMAND mosaico_station_change_test)

# The real Wi-Fi owner (board_network.c): provisioning and the station change
# against a fake radio, event loop, timer and tasks (network_host/).
add_executable(mosaico_network_owner_test test_network_owner.c
    ${ROOT}/components/mosaico_board/src/board_network.c
    ${ROOT}/components/mosaico_board/src/board_network_lease.c
    ${ROOT}/components/mosaico_board/src/board_network_power.c
    ${ROOT}/components/mosaico_board/src/board_network_state.c
    ${ROOT}/components/mosaico_board/src/board_session_ap.c
    ${ROOT}/components/mosaico_board/src/board_station_change.c
    ${ROOT}/components/mosaico_board/src/board_prov_codec.c)
target_include_directories(mosaico_network_owner_test BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/network_host
    ${ROOT}/components/mosaico_board/private
    ${ROOT}/components/mosaico_board/include
    ${ROOT}/components/mosaico_core/include
    ${ROOT}/components/mosaico_fonts/include)
target_compile_definitions(mosaico_network_owner_test PRIVATE
    CONFIG_MOSAICO_WIFI_REALTIME_POWER_POLICY=1
    CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=16 CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=32)
target_compile_options(mosaico_network_owner_test PRIVATE -Werror)
find_package(Threads REQUIRED)
target_link_libraries(mosaico_network_owner_test PRIVATE Threads::Threads)
mosaico_add_test(NAME network_owner COMMAND mosaico_network_owner_test)

# The NAND owner fails closed on unreadable data and directory corruption.
add_executable(mosaico_claw_storage_test test_claw_storage.c)
target_include_directories(mosaico_claw_storage_test BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/claw_storage_host
    ${CMAKE_CURRENT_SOURCE_DIR}/esp_claw_host)
target_compile_options(mosaico_claw_storage_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
mosaico_add_test(NAME claw_storage_safety COMMAND mosaico_claw_storage_test)
set_tests_properties(claw_storage_safety PROPERTIES LABELS "fast")

# The ESP-Claw provider and pairing service (components/esp_claw) against
# host stand-ins of the ESP-IDF headers it includes (esp_claw_host/). cJSON comes from the
# component manager's copy, present once a firmware build has configured.
set(_mosaico_cjson_dir "${ROOT}/managed_components/espressif__cjson/cJSON")
if(EXISTS "${_mosaico_cjson_dir}/cJSON.c")
    add_executable(mosaico_esp_claw_test test_esp_claw.c
        ${ROOT}/components/esp_claw/src/esp_claw.c
        ${_mosaico_cjson_dir}/cJSON.c)
    target_include_directories(mosaico_esp_claw_test BEFORE PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/esp_claw_host
        ${ROOT}/components/esp_claw/include
        ${_mosaico_cjson_dir})
    mosaico_add_test(NAME esp_claw_pairing COMMAND mosaico_esp_claw_test)
    set(_claw_vendor ${ROOT}/vendor/esp_claw_runtime)
    add_executable(mosaico_channels_test test_claw_channels.c
        ${ROOT}/components/esp_claw_runtime/src/claw_channels.c
        ${ROOT}/components/esp_claw_runtime/src/claw_channel_store.c
        ${_mosaico_cjson_dir}/cJSON.c)
    target_include_directories(mosaico_channels_test BEFORE PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/esp_claw_host
        ${ROOT}/components/esp_claw_runtime/src
        ${_claw_vendor}/components/claw_capabilities/cap_im_platform/include
        ${_claw_vendor}/components/common/app_claw/include
        ${_claw_vendor}/application/edge_agent/components/app_config/include
        ${_mosaico_cjson_dir})
    mosaico_add_test(NAME claw_channels COMMAND mosaico_channels_test)
    set_tests_properties(claw_channels PROPERTIES LABELS "fast")
    set_tests_properties(esp_claw_pairing PROPERTIES LABELS "fast")
endif()

add_executable(mosaico_microphone_features_test
    test_microphone_features.c
    ${ROOT}/components/mosaico_board/src/board_microphone_features.c)
target_include_directories(mosaico_microphone_features_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME microphone_feature_extraction
    COMMAND mosaico_microphone_features_test)

add_executable(mosaico_product_audio_admission_test
    test_product_audio_admission.c)
target_include_directories(mosaico_product_audio_admission_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME product_audio_admission
    COMMAND mosaico_product_audio_admission_test)

add_executable(mosaico_product_audio_cleanup_test
    test_product_audio_cleanup.c)
target_include_directories(mosaico_product_audio_cleanup_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME product_audio_cleanup
    COMMAND mosaico_product_audio_cleanup_test)

add_executable(mosaico_board_audio_playback_tail_test
    test_board_audio_playback_tail.c)
target_include_directories(mosaico_board_audio_playback_tail_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME board_audio_playback_tail
    COMMAND mosaico_board_audio_playback_tail_test)

add_executable(mosaico_board_audio_playback_epoch_test
    test_board_audio_playback_epoch.c)
target_include_directories(mosaico_board_audio_playback_epoch_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME board_audio_playback_epoch
    COMMAND mosaico_board_audio_playback_epoch_test)

add_executable(mosaico_board_audio_volume_mailbox_test
    test_board_audio_volume_mailbox.c)
target_include_directories(mosaico_board_audio_volume_mailbox_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME board_audio_volume_mailbox
    COMMAND mosaico_board_audio_volume_mailbox_test)

add_executable(mosaico_board_audio_output_gate_test
    test_board_audio_output_gate.c)
target_include_directories(mosaico_board_audio_output_gate_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME board_audio_output_gate
    COMMAND mosaico_board_audio_output_gate_test)

add_executable(mosaico_board_product_stream_playback_admission_test
    test_board_product_stream_playback_admission.c)
target_include_directories(
    mosaico_board_product_stream_playback_admission_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME board_product_stream_playback_admission
    COMMAND mosaico_board_product_stream_playback_admission_test)

add_executable(mosaico_board_voice_playback_test
    test_board_voice_playback.c)
target_include_directories(mosaico_board_voice_playback_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME board_voice_playback_ownership
    COMMAND mosaico_board_voice_playback_test)

add_executable(mosaico_board_voice_conversation_test
    test_board_voice_conversation.c
    ${ROOT}/components/mosaico_board/src/board_voice_conversation.c)
target_include_directories(mosaico_board_voice_conversation_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME board_voice_conversation
    COMMAND mosaico_board_voice_conversation_test)

add_executable(mosaico_wake_followup_gate_test
    test_wake_followup_gate.c
    ${ROOT}/components/mosaico_wake/src/mosaico_wake_followup_gate.c)
target_include_directories(mosaico_wake_followup_gate_test PRIVATE
    ${ROOT}/components/mosaico_wake/private)
mosaico_add_test(NAME wake_followup_gate
    COMMAND mosaico_wake_followup_gate_test)

add_executable(mosaico_wake_barge_gate_test
    test_wake_barge_gate.c
    ${ROOT}/components/mosaico_wake/src/mosaico_wake_barge_gate.c
    ${ROOT}/components/mosaico_wake/src/mosaico_wake_reference_envelope.c)
target_include_directories(mosaico_wake_barge_gate_test PRIVATE
    ${ROOT}/components/mosaico_wake/private)
mosaico_add_test(NAME wake_barge_gate
    COMMAND mosaico_wake_barge_gate_test)

add_executable(mosaico_wake_model_image_test test_wake_model_image.c)
target_include_directories(mosaico_wake_model_image_test PRIVATE
    ${ROOT}/components/mosaico_wake/private)
mosaico_add_test(NAME wake_model_image COMMAND mosaico_wake_model_image_test)

add_executable(mosaico_wake_sr_alloc_test
    test_wake_sr_alloc.c
    ${ROOT}/components/mosaico_wake/src/mosaico_wake_sr_alloc.c)
target_include_directories(mosaico_wake_sr_alloc_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/wake_sr_alloc_test
    ${ROOT}/components/mosaico_wake/private)
mosaico_add_test(NAME wake_sr_alloc
    COMMAND mosaico_wake_sr_alloc_test)

mosaico_add_test(NAME wake_endpoint_owner
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_wake_endpoint.py)
mosaico_add_test(NAME wake_followup_idle_owner
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_wake_followup_idle.py)

add_executable(mosaico_wake_echo_correlation_test
    test_wake_echo_correlation.c
    ${ROOT}/components/mosaico_wake/src/mosaico_wake_echo_correlation.c)
target_include_directories(mosaico_wake_echo_correlation_test PRIVATE
    ${ROOT}/components/mosaico_wake/private)
mosaico_add_test(NAME wake_echo_correlation
    COMMAND mosaico_wake_echo_correlation_test)

add_executable(mosaico_wake_reference_queue_test
    test_wake_reference_queue.c
    ${ROOT}/components/mosaico_wake/src/mosaico_wake_reference_queue.c
    ${ROOT}/components/mosaico_wake/src/mosaico_wake_reference_envelope.c)
target_include_directories(mosaico_wake_reference_queue_test PRIVATE
    ${ROOT}/components/mosaico_wake/private)
mosaico_add_test(NAME wake_reference_queue
    COMMAND mosaico_wake_reference_queue_test)

add_executable(mosaico_wake_turn_gate_test test_wake_turn_gate.c)
target_include_directories(mosaico_wake_turn_gate_test PRIVATE
    ${ROOT}/components/mosaico_wake/private)
mosaico_add_test(NAME wake_turn_gate
    COMMAND mosaico_wake_turn_gate_test)

add_executable(mosaico_board_voice_wake_admission_test
    test_board_voice_wake_admission.c)
target_include_directories(mosaico_board_voice_wake_admission_test PRIVATE
    ${ROOT}/components/mosaico_board/private)
mosaico_add_test(NAME board_voice_wake_admission
    COMMAND mosaico_board_voice_wake_admission_test)

# The real board voice owner against stubbed ESP-IDF, FreeRTOS, voice, wake
# and audio services (board_voice_test/): the lock-key hands-free turn follows
# the product's manual permission, survives policy refreshes that deny the
# wake word, and never opens WakeNet.
add_executable(mosaico_board_voice_manual_turn_test
    test_board_voice_manual_turn.c
    ${ROOT}/components/mosaico_board/src/board_voice.c
    ${ROOT}/components/mosaico_board/src/board_voice_turn.c
    ${ROOT}/components/mosaico_board/src/board_voice_status.c
    ${ROOT}/components/mosaico_board/src/board_voice_playback.c
    ${ROOT}/components/mosaico_board/src/board_voice_conversation.c)
target_include_directories(mosaico_board_voice_manual_turn_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/board_voice_test
    ${CMAKE_CURRENT_SOURCE_DIR}/compat
    ${ROOT}/components/mosaico_board/include
    ${ROOT}/components/mosaico_board/private
    ${ROOT}/components/mosaico_core/include
    ${ROOT}/components/mosaico_fonts/include
    ${ROOT}/components/mosaico_voice/include
    ${ROOT}/components/mosaico_wake/include)
mosaico_add_test(NAME board_voice_manual_turn
    COMMAND mosaico_board_voice_manual_turn_test)

add_executable(mosaico_voice_realtime_guard_test
    test_voice_realtime_guard.c
    ${ROOT}/components/mosaico_voice/src/mosaico_voice_realtime_guard.c)
target_include_directories(mosaico_voice_realtime_guard_test PRIVATE
    ${ROOT}/components/mosaico_voice/private)
mosaico_add_test(NAME voice_realtime_guard
    COMMAND mosaico_voice_realtime_guard_test)

# The RGB565 property tests call mosaico_pixel's real inline functions; the
# header is all they need.
add_executable(mosaico_pixel_test test_mosaico_pixel.c)
target_include_directories(mosaico_pixel_test PRIVATE
    ${ROOT}/components/mosaico_pixel/include)
mosaico_add_test(NAME pixel_properties COMMAND mosaico_pixel_test)

add_executable(mosaico_board_product_sim_test
    test_board_product_sim.c
    mosaico_board_product_sim.c
    mosaico_board_subboard_sim.c
    ${ROOT}/components/mosaico_board/src/board_product_validate.c
    ${ROOT}/components/mosaico_core/src/mosaico_content_adapter.c
    ${ROOT}/components/mosaico_core/src/mosaico_product.c)
target_include_directories(mosaico_board_product_sim_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/compat
    ${ROOT}/components/mosaico_board/include
    ${ROOT}/components/mosaico_core/include)
target_link_libraries(mosaico_board_product_sim_test Threads::Threads)
mosaico_add_test(NAME board_product_sim_services COMMAND mosaico_board_product_sim_test)

add_executable(mosaico_board_subboard_test
    test_board_subboard.c
    mosaico_board_subboard_sim.c)
target_include_directories(mosaico_board_subboard_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/compat
    ${ROOT}/components/mosaico_board/include)
target_link_libraries(mosaico_board_subboard_test Threads::Threads)
mosaico_add_test(NAME board_subboard_services COMMAND mosaico_board_subboard_test)

foreach(_mosaico_tooling_suite IN ITEMS fast integration release)
    mosaico_add_test(NAME product_tooling_${_mosaico_tooling_suite}
        COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/run_product_tooling.py
                --suite ${_mosaico_tooling_suite})
    set_tests_properties(product_tooling_${_mosaico_tooling_suite} PROPERTIES
        LABELS "${_mosaico_tooling_suite};tooling")
endforeach()
mosaico_add_test(NAME development_workflow
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_development_workflow.py)
mosaico_add_test(NAME agent_entrypoints
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_agent_entrypoints.py)
mosaico_add_test(NAME animation_converter
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_animation_converter.py)
mosaico_add_test(NAME product_budget
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_product_budget.py)
mosaico_add_test(NAME product_content_import
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_product_content_import.py)
# The pinned ESP-GSP host tools (tools/gsp_tools.lock.json).
mosaico_add_test(NAME gsp_tools_lock
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_gsp_tools.py)
# The GSP font tools: the glyph store and its importer, proxies, gspc's
# containers, GFB substitution, kerned pairs and the font gate's planning
# (components/mosaico_fonts/tools).
mosaico_add_test(NAME gsp_font_tools
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_gsp_fonts.py)
# The GSP icon font: the store's masks, icon font metrics and placement rule, proxy
# check, and the icon gate's planning (components/mosaico_fonts/tools/icon_font.py).
mosaico_add_test(NAME gsp_icon_tools
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_gsp_icons.py)
# The GSP scene linker and the committed system scene (tools/mosaico_scene_link.py).
mosaico_add_test(NAME gsp_scene_link
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_mosaico_scene_link.py)
mosaico_add_test(NAME gsp_shared_scene_budget
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/check_shared_scene_budget.py
            --out ${CMAKE_BINARY_DIR}/shared_scene_budget)
set_tests_properties(gsp_shared_scene_budget PROPERTIES SKIP_RETURN_CODE 77)
# The GSP UI's PC skeleton (sim/gsp): the system scene bundle in the pinned
# GSP simulator with the device's UI start-up attached must equal the store's
# layout blended as GSP blends, pixel for pixel. Skips (77) without the pinned GSP
# tools or the esp-gsp package.
mosaico_add_test(NAME gsp_system_scene
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/gsp_sim_run.py --check
            --build-dir ${CMAKE_CURRENT_BINARY_DIR}/gsp_backend)
set_tests_properties(gsp_system_scene PROPERTIES SKIP_RETURN_CODE 77
    RESOURCE_LOCK mosaico_gsp_backend_build)
# The GSP port's four surface gates, quick subsets: the chrome
# (tools/gsp_chrome_gate.py), the larger surfaces (gsp_surface_gate.py), the
# voice card and activation page (gsp_voice_gate.py) and the control centre
# (gsp_panel_gate.py), each driven by seam calls into its sim/gsp backend in the
# pinned simulator and held to its pinned frames (parity/*_baseline.json); the
# voice gate also to its pinned answers, the surface and panel gates to the
# events the scene's calls raise, and the panel gate to the view GSP shows, the
# order of C's view writes and every frame of its page transitions. They share
# gsp_system_scene's sim/gsp build and skip (77) without the pinned GSP tools or
# the esp-gsp package.
foreach(_mosaico_gate chrome surface voice panel)
    mosaico_add_test(NAME ui_gsp_${_mosaico_gate}_quick
        COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/gsp_${_mosaico_gate}_gate.py --quick
                --build-dir ${CMAKE_CURRENT_BINARY_DIR}/gsp_backend)
    set_tests_properties(ui_gsp_${_mosaico_gate}_quick PROPERTIES SKIP_RETURN_CODE 77
        RESOURCE_LOCK mosaico_gsp_backend_build)
endforeach()
# Baseline rewrites must explain their source without changing recorded pixels.
mosaico_add_test(NAME gsp_baseline_provenance
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_gsp_baseline.py)
set_tests_properties(gsp_baseline_provenance PROPERTIES LABELS "fast" TIMEOUT 20)
mosaico_add_test(NAME vendor_source_consistency
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/verify_vendor_sources.py)
mosaico_add_test(NAME vendor_source_controls
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_vendor_sources.py)
set_tests_properties(vendor_source_consistency vendor_source_controls PROPERTIES LABELS "fast" TIMEOUT 30)
mosaico_add_test(NAME iris_source_pin
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/verify_iris_source_pin.py)
mosaico_add_test(NAME iris_source_controls
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_iris_source_pin.py)
set_tests_properties(iris_source_pin iris_source_controls PROPERTIES LABELS "fast" TIMEOUT 20)
mosaico_add_test(NAME iris_host_compat
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_iris_host_compat.py)
mosaico_add_test(NAME idf_cmake_pin
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_idf_cmake_pin.py)
set_tests_properties(iris_host_compat idf_cmake_pin PROPERTIES LABELS "fast" TIMEOUT 30)
# The voice owners' production sources against checked fakes of ESP-IDF,
# FreeRTOS and the XiaoZhi SDK. Each owner needs its own fake (fake_*.h in
# sim/voice_owner_test/); every other header there includes the one its target
# names. Strict C11 with -Wextra -Werror, at each owner's own optimization
# level, and a bounded run.
function(mosaico_add_voice_owner_test test_name fake)
    cmake_parse_arguments(VOICE "" "" "SOURCES;OPTIONS;DEFINITIONS" ${ARGN})
    set(_target mosaico_${test_name}_test)
    add_executable(${_target} ${VOICE_SOURCES})
    set_target_properties(${_target} PROPERTIES C_EXTENSIONS OFF)
    target_include_directories(${_target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/voice_owner_test
        ${ROOT}/components/mosaico_voice/include
        ${ROOT}/components/mosaico_voice/private)
    target_compile_definitions(${_target} PRIVATE
        MOSAICO_VOICE_TEST_FAKE="${fake}"
        CONFIG_MOSAICO_XIAOZHI_ENABLE=1
        ${VOICE_DEFINITIONS})
    target_compile_options(${_target} PRIVATE -Wextra -Werror ${VOICE_OPTIONS})
    mosaico_add_test(NAME ${test_name} COMMAND ${_target})
    set_tests_properties(${test_name} PROPERTIES TIMEOUT 60)
endfunction()
set(_mosaico_voice_src ${ROOT}/components/mosaico_voice/src)
mosaico_add_voice_owner_test(voice_storage_owners fake_owners.h
    SOURCES test_voice_owners.c
            ${_mosaico_voice_src}/mosaico_voice_pcm.c
            ${_mosaico_voice_src}/mosaico_voice_downlink.c
    OPTIONS -O0 -Wno-unused-parameter -Wno-unused-variable
    DEFINITIONS CONFIG_MOSAICO_VOICE_RX_QUEUE_PACKETS=4
                CONFIG_MOSAICO_VOICE_FEEDER_TASK_STACK_SIZE=40960
                CONFIG_MOSAICO_VOICE_FEEDER_TASK_PRIORITY=8
                CONFIG_MOSAICO_VOICE_FEEDER_TASK_CORE=1)
mosaico_add_voice_owner_test(voice_uplink_owner fake_uplink.h
    SOURCES test_voice_uplink.c ${_mosaico_voice_src}/mosaico_voice_uplink.c
    OPTIONS -O0 -Wno-unused-parameter -Wno-unused-variable)
mosaico_add_voice_owner_test(voice_turn_owner fake_turn.h
    SOURCES test_voice_turn.c ${_mosaico_voice_src}/mosaico_voice_turn.c)
mosaico_add_voice_owner_test(voice_tts_owner fake_tts.h
    SOURCES test_voice_tts_owner.c ${_mosaico_voice_src}/mosaico_voice_tts.c
    OPTIONS -O0)
mosaico_add_voice_owner_test(voice_realtime_owner fake_realtime.h
    SOURCES test_voice_realtime_owner.c
            ${_mosaico_voice_src}/mosaico_voice_realtime.c
            ${_mosaico_voice_src}/mosaico_voice_realtime_guard.c)
mosaico_add_voice_owner_test(voice_transport_owner fake_transport.h
    SOURCES test_voice_transport_owner.c
            ${_mosaico_voice_src}/mosaico_voice_transport.c
    OPTIONS -O0)
mosaico_add_voice_owner_test(voice_events_owner fake_events.h
    SOURCES test_voice_events_owner.c ${_mosaico_voice_src}/mosaico_voice_events.c)
target_link_libraries(mosaico_voice_events_owner_test Threads::Threads)
mosaico_add_voice_owner_test(voice_response_owner fake_response.h
    SOURCES test_voice_response_owner.c
            ${_mosaico_voice_src}/mosaico_voice_response.c
    OPTIONS -O0)
mosaico_add_test(NAME network_realtime_lease
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_network_realtime_lease.py)
mosaico_add_test(NAME provisioning_portal_asset
    COMMAND ${Python3_EXECUTABLE}
            ${ROOT}/tools/test_provisioning_portal_asset.py)
# The by-name C lookups the compiled C-extraction tests read sources through.
mosaico_add_test(NAME source_text_helpers
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_source_text.py)
# Release-source and gate-script shape. Left in the integration tier, which
# docs/DEVELOPMENT.md names as release coverage together with
# sim/run/test_baseline.sh; it is not part of the daily fast loop.
mosaico_add_test(NAME release_source_gates
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_release_source.py)
mosaico_add_test(NAME release_metadata_tags
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_release_metadata_tags.py)
mosaico_add_test(NAME task_delete_wrap
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_task_delete_wrap.py)
mosaico_add_test(NAME memory_policy
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_memory_policy.py)
# Voice owner/turn-slot model. Named voice_* so the change map's
# `--tests '^voice_'` selection covers it.
mosaico_add_test(NAME voice_lifecycle_model
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_voice_lifecycle.py)
mosaico_add_test(NAME voice_realtime_followup_state
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_realtime_followup_state.py)
# Retained esp-mosaico-utils Recovery: the idf.py flash guard (and that the
# bundled BSP adds no idf.py extension), the board migration tool and the
# System Update bundle preparer.
mosaico_add_test(NAME idf_ext_flash_guard
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_idf_ext_flash_guard.py)
mosaico_add_test(NAME recovery_migration
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_migrate_to_utils_recovery.py)
mosaico_add_test(NAME recovery_system_update
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_prepare_system_update.py)
# ESP-Iris gateway/OTA and remaining tooling suites.
mosaico_add_test(NAME iris_sdkconfig
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_iris_sdkconfig.py)
mosaico_add_test(NAME iris_ota_health
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_iris_ota_health.py)
set_tests_properties(iris_ota_health PROPERTIES LABELS "fast" TIMEOUT 30)
mosaico_add_test(NAME iris_ota_deadline
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_iris_ota_deadline.py)
set_tests_properties(iris_ota_deadline PROPERTIES LABELS "fast" TIMEOUT 30)

mosaico_add_test(NAME voice_keyword_arm
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_voice_keyword_arm.py)
mosaico_add_test(NAME idf_low_noise_build
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_idf_low_noise_build.py)
# The pinned ESP-IDF checkout (the Recovery's commit) from local objects.
mosaico_add_test(NAME pinned_idf_setup
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/test_setup_pinned_idf.py)

# Fast checks are explicit: new integration tests never silently expand the
# daily loop. Unfiltered CTest still runs every test, including release suites.
set_tests_properties(
    gsp_tools_lock
    opa_parity
    text_layout_parity
    qr_parity gsp_activation_qr qr_qoi
    gfb_reader otf_cache jpeg_enc zlib_inflate json_helpers tz_catalog lunar_calendar audio_dsp gfx_2d audio_synth canvas_font example_canvas_app_demo
    icon_grid_quick icon_fade_parity gsp_icon_tools
    font_grid_quick gsp_font_tools
    conversation_font_quick
    gsp_scene_link gsp_shared_scene_budget gsp_system_scene gsp_runtime_evidence_contract
    product_runtime_boundary product_budget
    ui_gsp_chrome_quick
    ui_gsp_surface_quick
    ui_gsp_voice_quick
    ui_gsp_panel_quick
    adapter_validation runtime_time_wrap key_cancel_guard bounded_text_append
    interaction_policy runtime_key_interaction runtime_gesture_interaction
    touch_helpers runtime_core_behavior system_scheduler system_scheduler_mcp reminder_model gsp_runtime_entry_lifecycle board_product_store_reboot
    voice_storage_owners voice_uplink_owner voice_turn_owner voice_tts_owner
    voice_realtime_owner voice_transport_owner voice_events_owner voice_response_owner
    state_store_codec captive_dns_reply charge_trend_filter station_change network_owner
    provisioning_codec
    microphone_feature_extraction product_audio_admission product_audio_cleanup
    board_audio_playback_tail board_audio_playback_epoch board_audio_volume_mailbox
    board_audio_output_gate board_product_stream_playback_admission
    board_voice_playback_ownership board_voice_conversation wake_followup_gate
    wake_barge_gate wake_echo_correlation wake_reference_queue wake_turn_gate wake_sr_alloc wake_model_image wake_endpoint_owner wake_followup_idle_owner
    board_voice_wake_admission board_voice_manual_turn voice_realtime_guard
    pixel_properties
    board_product_sim_services board_subboard_services development_workflow release_metadata_tags
    agent_entrypoints source_text_helpers memory_policy idf_low_noise_build
    voice_lifecycle_model voice_realtime_followup_state
    idf_ext_flash_guard recovery_migration recovery_system_update
    PROPERTIES LABELS "fast")
get_property(_mosaico_registered_tests DIRECTORY PROPERTY TESTS)
foreach(_mosaico_test IN LISTS _mosaico_registered_tests)
    get_property(_mosaico_test_labels TEST ${_mosaico_test} PROPERTY LABELS)
    if(NOT _mosaico_test_labels)
        set_tests_properties(${_mosaico_test} PROPERTIES LABELS "integration")
        set(_mosaico_test_labels "integration")
    endif()
    # Plain enable_testing() gives CTest no default timeout, so a hung
    # toolchain call would stall a bare `ctest` (sim/run/test_baseline.sh)
    # forever. The slowest non-release test measured 386 s on 2026-09-21.
    # Release suites drive full firmware builds and keep their own bound.
    get_property(_mosaico_test_timeout TEST ${_mosaico_test} PROPERTY TIMEOUT)
    if(NOT _mosaico_test_timeout AND NOT "release" IN_LIST _mosaico_test_labels)
        set_tests_properties(${_mosaico_test} PROPERTIES TIMEOUT 1800)
    endif()
endforeach()

# A no-op native build still performs CMake's dependency-driven regeneration.
# The catalog remains valid in cold and multi-configuration build directories.
add_custom_target(mosaico_test_catalog)
get_property(_mosaico_test_entries DIRECTORY PROPERTY MOSAICO_NATIVE_TEST_TARGETS)
set(_mosaico_target_catalog "{\n")
set(_mosaico_separator "")
set(_mosaico_fast_build_targets "")
foreach(_mosaico_entry IN LISTS _mosaico_test_entries)
    string(REPLACE "|" ";" _mosaico_pair "${_mosaico_entry}")
    list(GET _mosaico_pair 0 _mosaico_test_name)
    list(GET _mosaico_pair 1 _mosaico_test_target)
    get_property(_mosaico_labels TEST ${_mosaico_test_name} PROPERTY LABELS)
    if("fast" IN_LIST _mosaico_labels)
        list(APPEND _mosaico_fast_build_targets ${_mosaico_test_target})
    endif()
    string(APPEND _mosaico_target_catalog
        "${_mosaico_separator}  \"${_mosaico_test_name}\": \"${_mosaico_test_target}\"")
    set(_mosaico_separator ",\n")
endforeach()
string(APPEND _mosaico_target_catalog "\n}\n")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/mosaico-test-targets.json"
    CONTENT "${_mosaico_target_catalog}")
# One aggregate avoids restarting Make's graph for each of many CLI targets.
add_custom_target(mosaico_fast_build DEPENDS ${_mosaico_fast_build_targets})

# Native test executables use assert() as their test oracle. Keep assertions
# active even when a caller configures the simulator with Release flags;
# otherwise CTest would report success after compiling the checks away. The
# list comes from mosaico_add_test() so a new native test cannot be missed.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set(_mosaico_assert_targets "")
    foreach(_mosaico_entry IN LISTS _mosaico_test_entries)
        string(REPLACE "|" ";" _mosaico_pair "${_mosaico_entry}")
        list(GET _mosaico_pair 1 _mosaico_test_target)
        list(APPEND _mosaico_assert_targets ${_mosaico_test_target})
    endforeach()
    list(REMOVE_DUPLICATES _mosaico_assert_targets)
    foreach(_mosaico_assert_test IN LISTS _mosaico_assert_targets)
        target_compile_options(${_mosaico_assert_test} PRIVATE -UNDEBUG)
    endforeach()
endif()
