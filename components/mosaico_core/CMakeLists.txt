# Mosaico core system layer. Public headers live in include/, implementation
# details live in private/, and all build consumers share one source manifest.
include("${CMAKE_CURRENT_LIST_DIR}/mosaico_core_sources.cmake")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(DEFINED PYTHON AND EXISTS "${PYTHON}")
        set(_mosaico_core_python "${PYTHON}")
    else()
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        set(_mosaico_core_python "${Python3_EXECUTABLE}")
    endif()
    set(_mosaico_ui_cue_asset_generator
        "${CMAKE_CURRENT_LIST_DIR}/../../tools/generate_ui_cue_assets.py")
    set(_mosaico_ui_cue_asset_manifest
        "${CMAKE_CURRENT_LIST_DIR}/assets/ui_cues/manifest.json")
    set(_mosaico_ui_cue_asset
        "${CMAKE_CURRENT_LIST_DIR}/src/ui/mosaico_ui_cue_assets.inc")
    file(GLOB _mosaico_ui_cue_asset_sources
        "${CMAKE_CURRENT_LIST_DIR}/assets/ui_cues/kenney/*.wav"
        "${CMAKE_CURRENT_LIST_DIR}/assets/ui_cues/uisfx/*.wav")
endif()

idf_component_register(
    SRCS ${MOSAICO_CORE_SOURCE_FILES}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "private" "private/board" "src/gsp"
    REQUIRES mosaico_fonts mosaico_qr espressif__esp-gsp
    PRIV_REQUIRES mosaico_zlib)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/mosaico_setup.cmake")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC ${MOSAICO_SETUP_DEFINITIONS})
    add_custom_command(TARGET ${COMPONENT_LIB} POST_BUILD
        COMMAND "${_mosaico_core_python}"
                "${CMAKE_CURRENT_LIST_DIR}/../../tools/check_core_symbols.py"
                --nm "${CMAKE_NM}" "$<TARGET_FILE:${COMPONENT_LIB}>"
        COMMENT "Checking the framework core symbol namespace"
        VERBATIM)
    # The generated file is checked in so simulator and product builds consume
    # exactly the same pixels. Never let a direct idf.py build silently compile
    # an asset that no longer matches its deterministic PC-side generator.
    # Interaction sounds are authored offline and compiled as flash PCM. Keep
    # normal firmware builds network/FFmpeg-free while rejecting a stale or
    # locally modified asset table.
    add_custom_target(mosaico_ui_cue_assets_check ALL
        COMMAND "${_mosaico_core_python}" "${_mosaico_ui_cue_asset_generator}"
                --check --manifest "${_mosaico_ui_cue_asset_manifest}"
                --output "${_mosaico_ui_cue_asset}"
        DEPENDS "${_mosaico_ui_cue_asset_generator}"
                "${_mosaico_ui_cue_asset_manifest}"
                "${_mosaico_ui_cue_asset}"
                ${_mosaico_ui_cue_asset_sources}
        COMMENT "Checking PC-generated UI cue assets"
        VERBATIM)
    add_dependencies(${COMPONENT_LIB} mosaico_ui_cue_assets_check)
endif()

# The system scene: linked from ui/, compiled with the pinned gspc, given the
# glyph store's coverage and embedded (cmake/mosaico_gsp_bundle.cmake). The
# conversation font's 3.7 MB pack leaves the image for the `font` partition's
# catalog (decision O13).
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/mosaico_gsp_bundle.cmake")
    idf_component_get_property(_mosaico_gsp_dir espressif__esp-gsp COMPONENT_DIR)
    partition_table_get_partition_info(_mosaico_font_size "--partition-name font" "size")
    if(NOT _mosaico_font_size)
        message(FATAL_ERROR "The custom partition table must contain a 'font' partition")
    endif()
    set(_mosaico_product_scene_args)
    # The product setup emits this before ESP-IDF enters component expansion.
    if(EXISTS "${CMAKE_BINARY_DIR}/mosaico-product-manifest.cmake")
        include("${CMAKE_BINARY_DIR}/mosaico-product-manifest.cmake")
        list(APPEND _mosaico_product_scene_args PRODUCT_MANIFEST "${MOSAICO_PRODUCT_MANIFEST}")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_GSP_COMPOSED_PRODUCT=1)
    endif()
    set(_mosaico_bundle_compress_args)
    if(MOSAICO_GSP_COMPRESS_BUNDLE)
        if(NOT CONFIG_SPIRAM)
            message(FATAL_ERROR "MOSAICO_GSP_COMPRESS_BUNDLE requires CONFIG_SPIRAM")
        endif()
        list(APPEND _mosaico_bundle_compress_args COMPRESS)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_GSP_COMPRESSED_BUNDLE=1)
    endif()
    set(_mosaico_catalog_cap_args CATALOG_CAPACITY "${_mosaico_font_size}")
    if(MOSAICO_GSP_DYNAMIC_FONT)
        if(NOT CONFIG_SPIRAM)
            message(FATAL_ERROR "MOSAICO_GSP_DYNAMIC_FONT requires CONFIG_SPIRAM")
        endif()
        set(_mosaico_catalog_cap_args)
    endif()
    mosaico_gsp_add_bundle(SYMBOL mosaico_system
        SCENE "${CMAKE_CURRENT_LIST_DIR}/ui/system.scene.json"
        PROFILE "${CMAKE_CURRENT_LIST_DIR}/ui/profile.yaml"
        OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/gsp_system"
        GSP_COMPONENT_DIR "${_mosaico_gsp_dir}"
        PYTHON "${_mosaico_core_python}"
        ${_mosaico_catalog_cap_args}
        TARGET ${COMPONENT_LIB}
        ${_mosaico_product_scene_args}
        ${_mosaico_bundle_compress_args}
        EMBED)
    set_property(GLOBAL PROPERTY MOSAICO_GSP_PRODUCT_INCLUDE_DIR "${mosaico_system_GEN_DIR}")
    if(MOSAICO_GSP_DYNAMIC_FONT)
        set(_mosaico_dyn_font "${MOSAICO_GSP_DYNAMIC_FONT_FILE}")
        if("${_mosaico_dyn_font}" STREQUAL "")
            set(_mosaico_dyn_font
                "${CMAKE_CURRENT_LIST_DIR}/../mosaico_fonts/assets/mosaico_conversation_subset.otf")
        endif()
        get_filename_component(_mosaico_dyn_font "${_mosaico_dyn_font}" ABSOLUTE)
        if(NOT EXISTS "${_mosaico_dyn_font}")
            message(FATAL_ERROR
                "MOSAICO_GSP_DYNAMIC_FONT: missing font file ${_mosaico_dyn_font}")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_mosaico_dyn_font}")
        file(SIZE "${_mosaico_dyn_font}" _mosaico_dyn_font_bytes)
        math(EXPR _mosaico_font_cap_bytes "${_mosaico_font_size}")
        if(_mosaico_dyn_font_bytes GREATER _mosaico_font_cap_bytes)
            message(FATAL_ERROR
                "MOSAICO_GSP_DYNAMIC_FONT: ${_mosaico_dyn_font} (${_mosaico_dyn_font_bytes} B) "
                "exceeds `font` partition (${_mosaico_font_cap_bytes} B)")
        endif()
        include("${_mosaico_gsp_dir}/cmake/gsp_bundle.cmake")
        gsp_enable_freetype()
        if(TARGET freetype)
            get_filename_component(_mosaico_dyn_ext "${_mosaico_dyn_font}" LAST_EXT)
            string(TOLOWER "${_mosaico_dyn_ext}" _mosaico_dyn_ext)
            if(_mosaico_dyn_ext STREQUAL ".otf")
                set(_mosaico_ft_cfg_dir "${CMAKE_CURRENT_LIST_DIR}/../mosaico_fonts/private_ft_cff")
            else()
                set(_mosaico_ft_cfg_dir "${CMAKE_CURRENT_LIST_DIR}/../mosaico_fonts/private_ft_ttf")
            endif()
            target_include_directories(freetype BEFORE PRIVATE "${_mosaico_ft_cfg_dir}")
            target_compile_definitions(freetype PRIVATE MOSAICO_FT_PSRAM_ALLOC=1)
            target_compile_options(freetype PRIVATE -Os)
        endif()
        set(_mosaico_fb_raw "${CMAKE_CURRENT_BINARY_DIR}/gsp_system/mosaico_system_fonts_fallback.gspb")
        set(_mosaico_fb_report "${CMAKE_CURRENT_BINARY_DIR}/gsp_system/mosaico_system_fonts_fallback.json")
        set(_mosaico_trim_tool "${CMAKE_CURRENT_LIST_DIR}/../../tools/mosaico_trim_font_catalog.py")
        add_custom_command(
            OUTPUT "${_mosaico_fb_raw}" "${_mosaico_fb_report}"
            COMMAND "${_mosaico_core_python}" "${_mosaico_trim_tool}"
                    "${mosaico_system_FONT_CATALOG}"
                    --font "${_mosaico_dyn_font}"
                    -o "${_mosaico_fb_raw}"
                    --report "${_mosaico_fb_report}"
            DEPENDS "${mosaico_system_FONT_CATALOG}" "${_mosaico_dyn_font}" "${_mosaico_trim_tool}"
                    "${CMAKE_CURRENT_LIST_DIR}/../mosaico_fonts/tools/gspc_format.py"
            COMMENT "Trimming fallback GFB1 font catalog for dynamic FreeType"
            VERBATIM)
        set(_mosaico_fb_embed_in "${_mosaico_fb_raw}")
        if(MOSAICO_GSP_COMPRESS_BUNDLE)
            set(_mosaico_fb_z "${CMAKE_CURRENT_BINARY_DIR}/gsp_system/mosaico_system_fonts_fallback.gspz")
            set(_mosaico_cmp_tool "${CMAKE_CURRENT_LIST_DIR}/../../tools/mosaico_compress_gsp_bundle.py")
            add_custom_command(
                OUTPUT "${_mosaico_fb_z}"
                COMMAND "${_mosaico_core_python}" "${_mosaico_cmp_tool}"
                        "${_mosaico_fb_raw}" "${_mosaico_fb_z}"
                DEPENDS "${_mosaico_fb_raw}" "${_mosaico_cmp_tool}"
                COMMENT "Compressing fallback GFB1 font catalog"
                VERBATIM)
            set(_mosaico_fb_embed_in "${_mosaico_fb_z}")
        endif()
        set(GSP_BUNDLE_SYMBOL "mosaico_system_font_fallback")
        set(GSP_BUNDLE_PATH "${_mosaico_fb_embed_in}")
        set(_mosaico_fb_asm "${CMAKE_CURRENT_BINARY_DIR}/gsp_system/mosaico_system_font_fallback_embed.S")
        configure_file("${_mosaico_gsp_dir}/cmake/gsp_embed.S.in" "${_mosaico_fb_asm}" @ONLY)
        set_property(SOURCE "${_mosaico_fb_asm}" APPEND PROPERTY OBJECT_DEPENDS "${_mosaico_fb_embed_in}")
        target_sources(${COMPONENT_LIB} PRIVATE "${_mosaico_fb_asm}")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_GSP_DYNAMIC_FONT=1)
        set_property(GLOBAL PROPERTY MOSAICO_GSP_FONT_CATALOG "${_mosaico_dyn_font}")
        set_property(GLOBAL PROPERTY MOSAICO_GSP_FONT_CATALOG_TARGET "")
        esptool_py_flash_to_partition(flash "font" "${_mosaico_dyn_font}")
    else()
        # The catalog is the `font` partition's image, and it is what a System
        # Update carries (cmake/mosaico_system_update.cmake reads these).
        set_property(GLOBAL PROPERTY MOSAICO_GSP_FONT_CATALOG "${mosaico_system_FONT_CATALOG}")
        set_property(GLOBAL PROPERTY MOSAICO_GSP_FONT_CATALOG_TARGET
            "${mosaico_system_BUNDLE_TARGET}")
        add_dependencies(flash ${mosaico_system_BUNDLE_TARGET})
        esptool_py_flash_to_partition(flash "font" "${mosaico_system_FONT_CATALOG}")
    endif()
    # A device check: -D MOSAICO_GSP_DEVICE_TEST_SCENE=<scene index> embeds
    # that static scene as well, and the start-up shows it instead of the
    # system scene, so the device's frame can be compared with the
    # simulator's frame of the same bundle (tools/gsp_device_test); OFF
    # for none.
    set(MOSAICO_GSP_DEVICE_TEST_SCENE "" CACHE FILEPATH
        "GSP device-test scene shown instead of the system scene")
    if(MOSAICO_GSP_DEVICE_TEST_SCENE)
        mosaico_gsp_add_bundle(SYMBOL mosaico_devtest
            SCENE "${MOSAICO_GSP_DEVICE_TEST_SCENE}"
            PROFILE "${CMAKE_CURRENT_LIST_DIR}/ui/profile.yaml"
            OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/gsp_devtest"
            GSP_COMPONENT_DIR "${_mosaico_gsp_dir}"
            PYTHON "${_mosaico_core_python}"
            TARGET ${COMPONENT_LIB}
            EMBED)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_GSP_DEVICE_TEST=1)
    endif()
endif()
