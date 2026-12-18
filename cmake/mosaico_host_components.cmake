# SPDX-License-Identifier: Apache-2.0
# Reusable native host CMake targets for Mosaico IDEA SDK components.
#
# Include this file from any host unit-test suite, desktop simulator, or
# standalone example to link the exact firmware C sources on macOS/Linux without
# hand-maintaining component file lists:
#
#   include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_host_components.cmake")
#   target_link_libraries(my_host_app PRIVATE
#       mosaico::gfx
#       mosaico::canvas_font
#       mosaico::audio
#       mosaico::jpeg
#       mosaico::zlib
#       mosaico::tz
#       mosaico::calendar
#       mosaico::dsp
#       mosaico::qr
#       mosaico::pixel
#       mosaico::json)
#
# Or link `mosaico::sdk_host` to pull in all reusable host components at once.

include_guard(GLOBAL)

if(NOT DEFINED MOSAICO_IDEA_SDK_ROOT OR "${MOSAICO_IDEA_SDK_ROOT}" STREQUAL "")
    get_filename_component(MOSAICO_IDEA_SDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()
set(_mosaico_sdk_root "${MOSAICO_IDEA_SDK_ROOT}")

option(MOSAICO_HOST_ENABLE_FREETYPE
    "Link host FreeType into mosaico::fonts / mosaico::canvas_font when available" ON)
option(MOSAICO_HOST_REQUIRE_FREETYPE
    "Fail CMake configure if host FreeType is unavailable" OFF)
set(MOSAICO_HOST_EXTRA_COMPILE_OPTIONS "" CACHE STRING
    "Optional extra C compile options applied to mosaico_sdk_host_* static targets")

set(MOSAICO_HOST_SYSTEM_FONT_OTF
    "${_mosaico_sdk_root}/components/mosaico_fonts/assets/mosaico_conversation_subset.otf")

find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)
find_library(_mosaico_math_lib m)
if(_mosaico_math_lib)
    set(_mosaico_math_link "${_mosaico_math_lib}")
else()
    set(_mosaico_math_link "")
endif()

set(MOSAICO_HOST_HAS_FREETYPE OFF)
if(MOSAICO_HOST_ENABLE_FREETYPE)
    find_path(MOSAICO_HOST_FREETYPE_INCLUDE_DIR ft2build.h
        HINTS
            /opt/homebrew/opt/freetype/include/freetype2
            /usr/local/opt/freetype/include/freetype2
            /usr/include/freetype2
        PATH_SUFFIXES freetype2)
    find_library(MOSAICO_HOST_FREETYPE_LIBRARY freetype
        HINTS
            /opt/homebrew/opt/freetype/lib
            /usr/local/opt/freetype/lib)
    if(MOSAICO_HOST_FREETYPE_INCLUDE_DIR AND MOSAICO_HOST_FREETYPE_LIBRARY)
        set(MOSAICO_HOST_HAS_FREETYPE ON)
    elseif(MOSAICO_HOST_REQUIRE_FREETYPE)
        message(FATAL_ERROR
            "mosaico_host_components: FreeType required but not found (install freetype)")
    endif()
endif()

set(_mosaico_warn_flags "")
set(_mosaico_hot_flags "")
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set(_mosaico_warn_flags -Wall -Wextra -Werror)
    set(_mosaico_hot_flags -O3 -fno-math-errno)
endif()

function(_mosaico_host_config_target target)
    set_target_properties(${target} PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        POSITION_INDEPENDENT_CODE ON)
    if(_mosaico_warn_flags)
        target_compile_options(${target} PRIVATE ${_mosaico_warn_flags})
    endif()
    if(MOSAICO_HOST_EXTRA_COMPILE_OPTIONS)
        target_compile_options(${target} PRIVATE ${MOSAICO_HOST_EXTRA_COMPILE_OPTIONS})
    endif()
endfunction()

# 1. Header-only utilities
add_library(mosaico_sdk_host_pixel INTERFACE)
target_include_directories(mosaico_sdk_host_pixel INTERFACE
    "${_mosaico_sdk_root}/components/mosaico_pixel/include")
add_library(mosaico::pixel ALIAS mosaico_sdk_host_pixel)

add_library(mosaico_sdk_host_json INTERFACE)
target_include_directories(mosaico_sdk_host_json INTERFACE
    "${_mosaico_sdk_root}/components/mosaico_core/include")
add_library(mosaico::json ALIAS mosaico_sdk_host_json)

# 2. PSRAM-first allocator & zero-internal-SRAM zlib inflate
add_library(mosaico_sdk_host_zlib STATIC
    "${_mosaico_sdk_root}/components/mosaico_zlib/src/mosaico_zlib.c")
_mosaico_host_config_target(mosaico_sdk_host_zlib)
target_include_directories(mosaico_sdk_host_zlib PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_zlib/include")
target_link_libraries(mosaico_sdk_host_zlib PUBLIC ZLIB::ZLIB)
add_library(mosaico::zlib ALIAS mosaico_sdk_host_zlib)

# 3. High-speed RGB565 2D canvas rasterizer, design tokens & UI primitives
add_library(mosaico_sdk_host_gfx STATIC
    "${_mosaico_sdk_root}/components/mosaico_gfx/src/mosaico_gfx.c")
_mosaico_host_config_target(mosaico_sdk_host_gfx)
if(_mosaico_hot_flags)
    target_compile_options(mosaico_sdk_host_gfx PRIVATE ${_mosaico_hot_flags})
endif()
target_include_directories(mosaico_sdk_host_gfx PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_gfx/include")
target_link_libraries(mosaico_sdk_host_gfx PUBLIC ${_mosaico_math_link})
add_library(mosaico::gfx ALIAS mosaico_sdk_host_gfx)

# 4. GFB1 reader & FreeType OTF PSRAM LRU glyph cache
add_library(mosaico_sdk_host_fonts STATIC
    "${_mosaico_sdk_root}/components/mosaico_fonts/src/mosaico_gfb_reader.c"
    "${_mosaico_sdk_root}/components/mosaico_fonts/src/mosaico_otf_cache.c")
_mosaico_host_config_target(mosaico_sdk_host_fonts)
target_include_directories(mosaico_sdk_host_fonts PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_fonts/include")
if(MOSAICO_HOST_HAS_FREETYPE)
    target_include_directories(mosaico_sdk_host_fonts PUBLIC "${MOSAICO_HOST_FREETYPE_INCLUDE_DIR}")
    target_compile_definitions(mosaico_sdk_host_fonts PUBLIC MOSAICO_OTF_CACHE_HAS_FREETYPE=1)
    target_link_libraries(mosaico_sdk_host_fonts PUBLIC "${MOSAICO_HOST_FREETYPE_LIBRARY}")
endif()
add_library(mosaico::fonts ALIAS mosaico_sdk_host_fonts)

# 5. Reentrant UTF-8 2D canvas font renderer & typography layout engine
add_library(mosaico_sdk_host_canvas_font STATIC
    "${_mosaico_sdk_root}/components/mosaico_canvas_font/src/mosaico_canvas_font.c")
_mosaico_host_config_target(mosaico_sdk_host_canvas_font)
if(_mosaico_hot_flags)
    target_compile_options(mosaico_sdk_host_canvas_font PRIVATE ${_mosaico_hot_flags})
endif()
target_include_directories(mosaico_sdk_host_canvas_font PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_canvas_font/include")
target_link_libraries(mosaico_sdk_host_canvas_font PUBLIC
    mosaico::gfx mosaico::fonts mosaico::zlib)
add_library(mosaico::canvas_font ALIAS mosaico_sdk_host_canvas_font)

# 6. 16 kHz pure-float synth, ambient noise, resampling stream & voice recorder
add_library(mosaico_sdk_host_audio STATIC
    "${_mosaico_sdk_root}/components/mosaico_audio/src/mosaico_audio.c")
_mosaico_host_config_target(mosaico_sdk_host_audio)
if(_mosaico_hot_flags)
    target_compile_options(mosaico_sdk_host_audio PRIVATE ${_mosaico_hot_flags})
endif()
target_include_directories(mosaico_sdk_host_audio PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_audio/include")
target_link_libraries(mosaico_sdk_host_audio PUBLIC mosaico::gfx ${_mosaico_math_link})
add_library(mosaico::audio ALIAS mosaico_sdk_host_audio)

# 7. Baseline JFIF RGB565 JPEG encoder + zero-dependency pure-C11 SOF0 decoder
add_library(mosaico_sdk_host_jpeg STATIC
    "${_mosaico_sdk_root}/components/mosaico_jpeg/src/mosaico_jpeg_enc.c"
    "${_mosaico_sdk_root}/components/mosaico_jpeg/src/mosaico_jpeg_dec.c")
_mosaico_host_config_target(mosaico_sdk_host_jpeg)
if(_mosaico_hot_flags)
    target_compile_options(mosaico_sdk_host_jpeg PRIVATE ${_mosaico_hot_flags})
endif()
target_include_directories(mosaico_sdk_host_jpeg PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_jpeg/include")
add_library(mosaico::jpeg ALIAS mosaico_sdk_host_jpeg)

# 8. Timezone catalog, POSIX TZ, IP-geo parser & async host worker
add_library(mosaico_sdk_host_tz STATIC
    "${_mosaico_sdk_root}/components/mosaico_tz/src/mosaico_tz.c"
    "${_mosaico_sdk_root}/components/mosaico_tz/src/mosaico_tz_net.c")
_mosaico_host_config_target(mosaico_sdk_host_tz)
target_include_directories(mosaico_sdk_host_tz PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_tz/include")
target_link_libraries(mosaico_sdk_host_tz PUBLIC Threads::Threads ${_mosaico_math_link})
add_library(mosaico::tz ALIAS mosaico_sdk_host_tz)

# 9. Offline 1901-2099 Chinese lunar calendar & 24 solar terms
add_library(mosaico_sdk_host_calendar STATIC
    "${_mosaico_sdk_root}/components/mosaico_calendar/src/mosaico_lunar.c")
_mosaico_host_config_target(mosaico_sdk_host_calendar)
target_include_directories(mosaico_sdk_host_calendar PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_calendar/include")
add_library(mosaico::calendar ALIAS mosaico_sdk_host_calendar)

# 10. Real-time 16 kHz FFT / A-weighted dB(A) / YIN pitch DSP engine
add_library(mosaico_sdk_host_dsp STATIC
    "${_mosaico_sdk_root}/components/mosaico_dsp/src/mosaico_dsp.c")
_mosaico_host_config_target(mosaico_sdk_host_dsp)
if(_mosaico_hot_flags)
    target_compile_options(mosaico_sdk_host_dsp PRIVATE ${_mosaico_hot_flags})
endif()
target_include_directories(mosaico_sdk_host_dsp PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_dsp/include")
target_link_libraries(mosaico_sdk_host_dsp PUBLIC ${_mosaico_math_link})
add_library(mosaico::dsp ALIAS mosaico_sdk_host_dsp)

# 11. ISO/IEC 18004 QR code renderer + QOI encoder
include("${_mosaico_sdk_root}/components/mosaico_qr/mosaico_qr_sources.cmake")
set(_mosaico_qr_srcs ${MOSAICO_QR_SOURCE_FILES})
list(TRANSFORM _mosaico_qr_srcs PREPEND "${_mosaico_sdk_root}/components/mosaico_qr/")
add_library(mosaico_sdk_host_qr STATIC ${_mosaico_qr_srcs})
_mosaico_host_config_target(mosaico_sdk_host_qr)
target_include_directories(mosaico_sdk_host_qr
    PUBLIC "${_mosaico_sdk_root}/components/mosaico_qr/include"
    PRIVATE
        "${_mosaico_sdk_root}/components/mosaico_qr/src"
        "${_mosaico_sdk_root}/components/mosaico_core/include")
add_library(mosaico::qr ALIAS mosaico_sdk_host_qr)

# 12. Product ABI v3 descriptor & manifest contract helpers
add_library(mosaico_sdk_host_product_contract STATIC
    "${_mosaico_sdk_root}/components/mosaico_core/src/mosaico_content_adapter.c"
    "${_mosaico_sdk_root}/components/mosaico_core/src/mosaico_product.c"
    "${_mosaico_sdk_root}/components/mosaico_core/src/mosaico_product_contract.c")
_mosaico_host_config_target(mosaico_sdk_host_product_contract)
target_include_directories(mosaico_sdk_host_product_contract PUBLIC
    "${_mosaico_sdk_root}/components/mosaico_core/include"
    "${_mosaico_sdk_root}/components/mosaico_board/include"
    "${_mosaico_sdk_root}/sim/compat")
add_library(mosaico::product_contract ALIAS mosaico_sdk_host_product_contract)

# Convenience aggregate of all reusable app-level SDK components
add_library(mosaico_sdk_host INTERFACE)
target_link_libraries(mosaico_sdk_host INTERFACE
    mosaico::zlib
    mosaico::pixel
    mosaico::json
    mosaico::gfx
    mosaico::fonts
    mosaico::canvas_font
    mosaico::audio
    mosaico::jpeg
    mosaico::tz
    mosaico::calendar
    mosaico::dsp
    mosaico::qr)
add_library(mosaico::sdk_host ALIAS mosaico_sdk_host)
