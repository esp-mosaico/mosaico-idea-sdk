# SPDX-License-Identifier: Apache-2.0
# Deterministic build-time compression & binary embedding helper for product
# HTTP portals and compact read-only assets.
#
# Usage inside a product component CMakeLists.txt:
#   include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_web_assets.cmake")
#   mosaico_embed_compressed_assets(${COMPONENT_LIB}
#       TARGET_NAME my_web_assets
#       GZIP
#           "hw/portal.html:portal_html_gz"
#       ZLIB_HDR
#           "assets/blob.bin:blob_z"
#   )
#
# Each entry is `<input_path>:<symbol_name>` (relative paths resolve from
# `CMAKE_CURRENT_LIST_DIR`). Emits `_binary_<symbol_name>_start` / `_end` via
# ESP-IDF's `target_add_binary_data(..., BINARY RENAME_TO <symbol_name>)`.

include_guard(GLOBAL)

function(mosaico_embed_compressed_assets target)
    if(CMAKE_BUILD_EARLY_EXPANSION)
        return()
    endif()
    cmake_parse_arguments(_MWA "" "TARGET_NAME" "GZIP;ZLIB_HDR" ${ARGN})
    if(NOT _MWA_TARGET_NAME)
        set(_MWA_TARGET_NAME "${target}_compressed_assets")
    endif()

    idf_build_get_property(_mwa_py PYTHON)
    set(_mwa_tool "${MOSAICO_IDEA_SDK_ROOT}/tools/mosaico_compress_asset.py")
    if(NOT EXISTS "${_mwa_tool}")
        message(FATAL_ERROR "mosaico_web_assets: missing compressor tool ${_mwa_tool}")
    endif()

    set(_mwa_outputs "")

    foreach(_mode IN ITEMS GZIP ZLIB_HDR)
        if(_mode STREQUAL "GZIP")
            set(_entries ${_MWA_GZIP})
            set(_flag "--gzip")
            set(_ext ".gz")
        else()
            set(_entries ${_MWA_ZLIB_HDR})
            set(_flag "--zlib-hdr")
            set(_ext ".zlib")
        endif()

        foreach(_spec IN LISTS _entries)
            string(REPLACE ":" ";" _parts "${_spec}")
            list(LENGTH _parts _plen)
            if(NOT _plen EQUAL 2)
                message(FATAL_ERROR
                    "mosaico_embed_compressed_assets: expected '<path>:<symbol>', got '${_spec}'")
            endif()
            list(GET _parts 0 _rel_in)
            list(GET _parts 1 _symbol)
            get_filename_component(_abs_in "${_rel_in}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_LIST_DIR}")
            if(NOT EXISTS "${_abs_in}")
                message(FATAL_ERROR
                    "mosaico_embed_compressed_assets: missing input file ${_abs_in}")
            endif()
            set(_abs_out "${CMAKE_CURRENT_BINARY_DIR}/mosaico_assets/${_symbol}${_ext}")
            add_custom_command(
                OUTPUT "${_abs_out}"
                COMMAND "${_mwa_py}" "${_mwa_tool}" "${_flag}" "${_abs_in}" "${_abs_out}"
                DEPENDS "${_mwa_tool}" "${_abs_in}"
                COMMENT "Compressing ${_symbol} (${_mode})"
                VERBATIM)
            list(APPEND _mwa_outputs "${_abs_out}")
            target_add_binary_data(${target} "${_abs_out}" BINARY RENAME_TO "${_symbol}")
        endforeach()
    endforeach()

    if(_mwa_outputs)
        add_custom_target(${_MWA_TARGET_NAME} DEPENDS ${_mwa_outputs})
        add_dependencies(${target} ${_MWA_TARGET_NAME})
    endif()
endfunction()
