# Product asset packaging and link-budget gates.
#
# Call mosaico_configure_product_artifacts(product.json) after project(). The
# validated manifest CMake output must already be included by the caller.

include_guard(GLOBAL)

include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_idf_compat.cmake")

function(mosaico_configure_product_artifacts manifest_path)
    # Product projects already call this function after project(), when the
    # ESP-IDF imported-library targets exist. Keep compatible baseline fixes
    # transparent to existing scaffold-revision-2 consumers.
    mosaico_apply_idf_compatibility()

    get_filename_component(_mosaico_manifest "${manifest_path}" ABSOLUTE)
    if(NOT EXISTS "${_mosaico_manifest}")
        message(FATAL_ERROR "Product manifest does not exist: ${_mosaico_manifest}")
    endif()
    get_filename_component(_mosaico_product_root "${_mosaico_manifest}" DIRECTORY)
    foreach(_required IN ITEMS
            MOSAICO_PRODUCT_ASSET_FILES
            MOSAICO_PRODUCT_ASSET_PACKAGED_FILES
            MOSAICO_PRODUCT_ASSET_IDS
            MOSAICO_PRODUCT_ASSET_TYPES
            MOSAICO_PRODUCT_ASSET_STORAGE
            MOSAICO_PRODUCT_ASSET_SOURCE_SIZES
            MOSAICO_PRODUCT_ASSET_WORKING_SIZES
            MOSAICO_PRODUCT_ASSET_COUNT
            MOSAICO_PRODUCT_ASSET_TOTAL_BYTES
            MOSAICO_PRODUCT_ASSET_CONTRACT_SOURCE
            MOSAICO_PRODUCT_ASSET_CONTRACT_INCLUDE_DIR
            MOSAICO_PRODUCT_COPY_FILE
            MOSAICO_PRODUCT_LAYOUT_FILE
            MOSAICO_PRODUCT_ASSET_FLASH_BUDGET_BYTES)
        if(NOT DEFINED ${_required})
            message(FATAL_ERROR
                "Missing ${_required}; include validated product manifest output first")
        endif()
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_mosaico_manifest}"
        "${MOSAICO_PRODUCT_COPY_FILE}"
        "${MOSAICO_PRODUCT_LAYOUT_FILE}"
        ${MOSAICO_PRODUCT_ASSET_FILES})

    if(MOSAICO_PRODUCT_MIGRATION_480_GATES)
    # Native-480 products bind the exact panel profile, immutable simulator
    # evidence names and declared baseline-font strings at configure time. A
    # product font cannot repair a missing glyph in baseline-rendered text.
    execute_process(
        COMMAND "${PYTHON}"
                "${MOSAICO_IDEA_SDK_ROOT}/tools/validate_product_manifest.py"
                "${_mosaico_manifest}"
                --require-480-profile
                --require-versioned-sim-evidence
                --strict-fonts
        RESULT_VARIABLE _mosaico_strict_manifest_result
        OUTPUT_VARIABLE _mosaico_strict_manifest_output
        ERROR_VARIABLE _mosaico_strict_manifest_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE)
    if(NOT _mosaico_strict_manifest_result EQUAL 0)
        message(FATAL_ERROR
            "Native-480 product manifest validation failed:\n"
            "${_mosaico_strict_manifest_error}")
    endif()
    if(_mosaico_strict_manifest_output)
        message(STATUS "${_mosaico_strict_manifest_output}")
    endif()

    # Generated product fonts are optional. Once a product checks in a font
    # manifest or a glyph store file (fonts/glyphs/*.mgf), the complete
    # provenance, glyph and UI-source classification contract becomes
    # mandatory. Development builds may carry input drift while regenerating;
    # isolated release builds may not.
    file(GLOB _mosaico_product_glyph_files
        "${_mosaico_product_root}/fonts/glyphs/*.mgf")
    set(_mosaico_declares_product_font FALSE)
    if(_mosaico_product_glyph_files)
        set(_mosaico_declares_product_font TRUE)
    endif()
    set(_mosaico_font_manifest
        "${_mosaico_product_root}/fonts/font_manifest.json")
    if(_mosaico_declares_product_font OR EXISTS "${_mosaico_font_manifest}")
        foreach(_mosaico_font_contract IN ITEMS
                font_manifest.json tiers.json extra_chars.txt ui_sources.json)
            if(NOT EXISTS
               "${_mosaico_product_root}/fonts/${_mosaico_font_contract}")
                message(FATAL_ERROR
                    "Product font source is declared but fonts/"
                    "${_mosaico_font_contract} is missing")
            endif()
        endforeach()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${_mosaico_product_root}/fonts/font_manifest.json"
            "${_mosaico_product_root}/fonts/tiers.json"
            "${_mosaico_product_root}/fonts/extra_chars.txt"
            "${_mosaico_product_root}/fonts/ui_sources.json")
        set(_mosaico_font_release_arguments)
        if(NOT MOSAICO_DEVELOPMENT_BUILD AND
           NOT MOSAICO_DEVELOPMENT_EXTERNAL_SDK)
            list(APPEND _mosaico_font_release_arguments --release-gate)
        endif()
        set(_mosaico_font_manifest_command
            "${CMAKE_COMMAND}" -E env
            "MOSAICO_IDEA_SDK_ROOT=${MOSAICO_IDEA_SDK_ROOT}"
            "${PYTHON}"
            "${MOSAICO_IDEA_SDK_ROOT}/tools/verify_product_font_manifest.py"
            --product-root "${_mosaico_product_root}"
            ${_mosaico_font_release_arguments})
        execute_process(
            COMMAND ${_mosaico_font_manifest_command}
            RESULT_VARIABLE _mosaico_font_manifest_result
            OUTPUT_VARIABLE _mosaico_font_manifest_output
            ERROR_VARIABLE _mosaico_font_manifest_error
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_STRIP_TRAILING_WHITESPACE)
        if(NOT _mosaico_font_manifest_result EQUAL 0)
            message(FATAL_ERROR
                "Product font-manifest validation failed:\n"
                "${_mosaico_font_manifest_error}")
        endif()
        if(_mosaico_font_manifest_output)
            message(STATUS "${_mosaico_font_manifest_output}")
        endif()

        execute_process(
            COMMAND "${PYTHON}"
                    "${MOSAICO_IDEA_SDK_ROOT}/tools/verify_product_ui_font_coverage.py"
                    --product-root "${_mosaico_product_root}"
            RESULT_VARIABLE _mosaico_ui_font_result
            OUTPUT_VARIABLE _mosaico_ui_font_output
            ERROR_VARIABLE _mosaico_ui_font_error
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_STRIP_TRAILING_WHITESPACE)
        if(NOT _mosaico_ui_font_result EQUAL 0)
            message(FATAL_ERROR
                "Product UI-font coverage failed:\n${_mosaico_ui_font_error}")
        endif()
        if(_mosaico_ui_font_output)
            message(STATUS "${_mosaico_ui_font_output}")
        endif()
        if(NOT TARGET mosaico_product_ui_font_gate)
            add_custom_target(mosaico_product_ui_font_gate ALL
                COMMAND ${_mosaico_font_manifest_command}
                COMMAND "${PYTHON}"
                        "${MOSAICO_IDEA_SDK_ROOT}/tools/verify_product_ui_font_coverage.py"
                        --product-root "${_mosaico_product_root}"
                COMMENT "Checking product font manifest and UI-font source coverage"
                VERBATIM)
        endif()
    endif()
    endif()

    # Logical IDs and metadata are target-neutral. Link their generated table
    # for every product, including products without packaged assets, so common
    # adapter sources compile identically for firmware and the simulator.
    idf_component_get_property(_mosaico_main_lib main COMPONENT_LIB)
    target_include_directories(${_mosaico_main_lib} PRIVATE
        "${MOSAICO_PRODUCT_ASSET_CONTRACT_INCLUDE_DIR}")
    target_sources(${_mosaico_main_lib} PRIVATE
        "${MOSAICO_PRODUCT_ASSET_CONTRACT_SOURCE}")
    partition_table_get_partition_info(MOSAICO_PRODUCT_APP_PARTITION_BYTES
        "--partition-name main_app" "size")
    if(NOT MOSAICO_PRODUCT_APP_PARTITION_BYTES)
        message(FATAL_ERROR "Product partition table must contain main_app")
    endif()
    if(DEFINED MOSAICO_PRODUCT_FIRMWARE_FLASH_BUDGET_BYTES AND
       MOSAICO_PRODUCT_FIRMWARE_FLASH_BUDGET_BYTES GREATER
       MOSAICO_PRODUCT_APP_PARTITION_BYTES)
        message(FATAL_ERROR
            "Product firmware budget ${MOSAICO_PRODUCT_FIRMWARE_FLASH_BUDGET_BYTES} "
            "exceeds main_app partition ${MOSAICO_PRODUCT_APP_PARTITION_BYTES}")
    endif()
    partition_table_get_partition_info(MOSAICO_PRODUCT_ASSET_PARTITION_BYTES
        "--partition-name product_assets" "size")
    if(NOT MOSAICO_PRODUCT_ASSET_PARTITION_BYTES)
        message(FATAL_ERROR "Product partition table must contain product_assets")
    endif()
    if(MOSAICO_PRODUCT_ASSET_FLASH_BUDGET_BYTES GREATER
       MOSAICO_PRODUCT_ASSET_PARTITION_BYTES)
        message(FATAL_ERROR
            "Product asset budget ${MOSAICO_PRODUCT_ASSET_FLASH_BUDGET_BYTES} "
            "exceeds product_assets partition ${MOSAICO_PRODUCT_ASSET_PARTITION_BYTES}")
    endif()

    set(_mosaico_asset_target "")
    set(_mosaico_asset_bin "")
    set(MOSAICO_PRODUCT_ASSET_PSRAM_WORKING_BYTES 0)
    set(MOSAICO_PRODUCT_ASSET_INTERNAL_RAM_WORKING_BYTES 0)
    if(MOSAICO_PRODUCT_ASSET_COUNT GREATER 0)
        if(MOSAICO_PRODUCT_ASSET_COUNT GREATER 256)
            message(FATAL_ERROR "At most 256 product assets are supported")
        endif()
        list(LENGTH MOSAICO_PRODUCT_ASSET_FILES _mosaico_file_count)
        list(LENGTH MOSAICO_PRODUCT_ASSET_PACKAGED_FILES _mosaico_packaged_file_count)
        list(LENGTH MOSAICO_PRODUCT_ASSET_IDS _mosaico_id_count)
        list(LENGTH MOSAICO_PRODUCT_ASSET_TYPES _mosaico_type_count)
        list(LENGTH MOSAICO_PRODUCT_ASSET_STORAGE _mosaico_storage_count)
        list(LENGTH MOSAICO_PRODUCT_ASSET_SOURCE_SIZES _mosaico_size_count)
        list(LENGTH MOSAICO_PRODUCT_ASSET_WORKING_SIZES _mosaico_working_size_count)
        if(NOT _mosaico_file_count EQUAL MOSAICO_PRODUCT_ASSET_COUNT OR
           NOT _mosaico_packaged_file_count EQUAL MOSAICO_PRODUCT_ASSET_COUNT OR
           NOT _mosaico_id_count EQUAL MOSAICO_PRODUCT_ASSET_COUNT OR
           NOT _mosaico_type_count EQUAL MOSAICO_PRODUCT_ASSET_COUNT OR
           NOT _mosaico_storage_count EQUAL MOSAICO_PRODUCT_ASSET_COUNT OR
           NOT _mosaico_size_count EQUAL MOSAICO_PRODUCT_ASSET_COUNT OR
           NOT _mosaico_working_size_count EQUAL MOSAICO_PRODUCT_ASSET_COUNT)
            message(FATAL_ERROR "Product asset manifest lists are inconsistent")
        endif()

        set(_mosaico_stage "${CMAKE_BINARY_DIR}/mosaico-product-assets")
        set(_mosaico_include "${CMAKE_BINARY_DIR}/mosaico-product-generated")
        file(REMOVE_RECURSE "${_mosaico_stage}")
        file(MAKE_DIRECTORY "${_mosaico_stage}" "${_mosaico_include}")
        math(EXPR _mosaico_last "${MOSAICO_PRODUCT_ASSET_COUNT} - 1")
        foreach(_index RANGE 0 ${_mosaico_last})
            list(GET MOSAICO_PRODUCT_ASSET_FILES ${_index} _source)
            list(GET MOSAICO_PRODUCT_ASSET_PACKAGED_FILES ${_index} _packaged_file)
            list(GET MOSAICO_PRODUCT_ASSET_IDS ${_index} _id)
            list(GET MOSAICO_PRODUCT_ASSET_TYPES ${_index} _type)
            list(GET MOSAICO_PRODUCT_ASSET_STORAGE ${_index} _storage)
            list(GET MOSAICO_PRODUCT_ASSET_SOURCE_SIZES ${_index} _source_size)
            list(GET MOSAICO_PRODUCT_ASSET_WORKING_SIZES ${_index} _working_size)
            # esp_mmap_assets sorts by extension and then basename. The
            # generated uniform suffix plus zero-padded slot keeps its physical
            # indexes identical to manifest order even when source extensions
            # differ.
            configure_file(
                "${_source}" "${_mosaico_stage}/${_packaged_file}" COPYONLY)
            if(_storage STREQUAL "psram")
                math(EXPR MOSAICO_PRODUCT_ASSET_PSRAM_WORKING_BYTES
                    "${MOSAICO_PRODUCT_ASSET_PSRAM_WORKING_BYTES} + ${_working_size}")
            elseif(_storage STREQUAL "internal_ram")
                math(EXPR MOSAICO_PRODUCT_ASSET_INTERNAL_RAM_WORKING_BYTES
                    "${MOSAICO_PRODUCT_ASSET_INTERNAL_RAM_WORKING_BYTES} + ${_working_size}")
            endif()
        endforeach()
        configure_file(
            "${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_product_assets.h.in"
            "${_mosaico_include}/mosaico_product_assets.h"
            @ONLY)
        configure_file(
            "${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_product_assets.c.in"
            "${_mosaico_include}/mosaico_product_assets.c"
            @ONLY)
        spiffs_create_partition_assets(
            product_assets
            "${_mosaico_stage}"
            FLASH_IN_PROJECT
            MMAP_FILE_SUPPORT_FORMAT ".mosaico"
            IMPORT_INC_PATH "${_mosaico_include}"
            DEPENDS ${MOSAICO_PRODUCT_ASSET_FILES})
        set(_mosaico_asset_target assets_product_assets_bin)
        set(_mosaico_asset_bin
            "${CMAKE_BINARY_DIR}/mmap_build/mosaico-product-assets/product_assets/product_assets.bin")
        # Travels with the application in every System Update bundle.
        set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_DATA_product_assets_IMAGE
            "${_mosaico_asset_bin}")
        set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_DATA_product_assets_TARGET
            "${_mosaico_asset_target}")

        target_include_directories(${_mosaico_main_lib} PRIVATE "${_mosaico_include}")
        target_sources(${_mosaico_main_lib} PRIVATE
            "${_mosaico_include}/mosaico_product_assets.c")
        add_dependencies(${_mosaico_main_lib} ${_mosaico_asset_target})
    endif()

    set(_mosaico_budget_command
        "${PYTHON}"
        "${MOSAICO_IDEA_SDK_ROOT}/tools/check_product_budget.py"
        --manifest "${_mosaico_manifest}"
        --app-bin "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin"
        --map "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.map"
        --asset-psram-working-bytes
            "${MOSAICO_PRODUCT_ASSET_PSRAM_WORKING_BYTES}"
        --asset-internal-ram-working-bytes
            "${MOSAICO_PRODUCT_ASSET_INTERNAL_RAM_WORKING_BYTES}")
    if(_mosaico_asset_bin)
        list(APPEND _mosaico_budget_command --asset-bin "${_mosaico_asset_bin}")
    endif()
    add_custom_target(mosaico_product_budget_gate ALL
        COMMAND ${_mosaico_budget_command}
        DEPENDS app ${_mosaico_asset_target}
        COMMENT "Checking product Flash and static internal-RAM budgets"
        VERBATIM)
    include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_memory_check.cmake")
    mosaico_add_memory_check(product)
endfunction()
