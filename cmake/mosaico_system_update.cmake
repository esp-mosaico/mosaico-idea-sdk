include_guard(GLOBAL)

# `system-update-bundle` builds the unsigned ESP-Iris System Update that
# `mosaico.py iris system-update` installs through the esp-mosaico-utils
# Recovery: the partition table, the application and selected resource
# partitions. First provisioning writes every resource partition through
# tools/migrate_to_utils_recovery.py.
set(MOSAICO_SYSTEM_UPDATE_DATA "" CACHE STRING
    "Extra resource partitions for system-update-bundle. \
Built-in font, wake model and product asset images are added when available.")

function(mosaico_register_system_update_data label image target)
    set_property(GLOBAL APPEND PROPERTY MOSAICO_SYSTEM_UPDATE_KNOWN_DATA "${label}")
    set_property(GLOBAL PROPERTY "MOSAICO_SYSTEM_UPDATE_DATA_${label}_IMAGE" "${image}")
    set_property(GLOBAL PROPERTY "MOSAICO_SYSTEM_UPDATE_DATA_${label}_TARGET" "${target}")
endfunction()

function(mosaico_add_system_update_bundle)
    if(TARGET system-update-bundle)
        return()
    endif()
    include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_utils_paths.cmake")
    set(_preparer "${MOSAICO_IDEA_SDK_ROOT}/tools/prepare_system_update.py")
    set(_recovery_csv "${MOSAICO_RECOVERY_PARTITIONS_CSV}")
    set(_iris_tool "${MOSAICO_ESP_IRIS_TOOL}")
    idf_build_get_property(_partition_csv PARTITION_CSV_PATH)
    if(NOT _partition_csv)
        set(_partition_csv "${CMAKE_SOURCE_DIR}/partitions.csv")
    endif()
    set(_stage "${CMAKE_BINARY_DIR}/system-update")
    set(_bundle "${CMAKE_BINARY_DIR}/${PROJECT_NAME}-system-update.irisfw")

    idf_build_get_property(_build_dir BUILD_DIR)
    if(CONFIG_MOSAICO_WAKE_WORD_ENABLE)
        mosaico_register_system_update_data(
            model "${_build_dir}/srmodels/srmodels.bin" srmodels_bin)
    endif()
    # `font` holds the conversation font's GSP catalog, built with the system
    # scene (mosaico_core, decision O13).
    get_property(_font_catalog GLOBAL PROPERTY MOSAICO_GSP_FONT_CATALOG)
    get_property(_font_catalog_target GLOBAL PROPERTY MOSAICO_GSP_FONT_CATALOG_TARGET)
    if(NOT _font_catalog)
        message(FATAL_ERROR "mosaico_core registered no GSP font catalog for `font`")
    endif()
    mosaico_register_system_update_data(font "${_font_catalog}" "${_font_catalog_target}")

    # The catalog is half of the application: the embedded app bundle finds
    # the conversation font's pack in `font` by asset id, so an application
    # without its own catalog draws no conversation text. They always travel
    # together.
    set(_labels ${MOSAICO_SYSTEM_UPDATE_DATA})
    if(CONFIG_MOSAICO_WAKE_WORD_ENABLE)
        list(APPEND _labels model)
    endif()
    list(APPEND _labels font)
    get_property(_product_assets GLOBAL PROPERTY
        MOSAICO_SYSTEM_UPDATE_DATA_product_assets_IMAGE)
    if(_product_assets)
        list(APPEND _labels product_assets)
    endif()
    list(REMOVE_DUPLICATES _labels)

    set(_args "")
    set(_depends "")
    foreach(_label IN LISTS _labels)
        get_property(_image GLOBAL PROPERTY "MOSAICO_SYSTEM_UPDATE_DATA_${_label}_IMAGE")
        get_property(_target GLOBAL PROPERTY "MOSAICO_SYSTEM_UPDATE_DATA_${_label}_TARGET")
        if(NOT _image)
            message(FATAL_ERROR
                "System Update resource '${_label}' has no registered image")
        endif()
        list(APPEND _args --data "${_label}=${_image}")
        list(APPEND _depends "${_image}")
        if(_target AND TARGET ${_target})
            list(APPEND _depends ${_target})
        endif()
    endforeach()

    # The ESP-Iris bundle builder imports Gateway dependencies, so mosaico.py
    # passes its prepared host Python explicitly.
    if(DEFINED ESP_IRIS_PYTHON AND EXISTS "${ESP_IRIS_PYTHON}")
        set(_python "${ESP_IRIS_PYTHON}")
    elseif(DEFINED ENV{ESP_IRIS_PYTHON} AND EXISTS "$ENV{ESP_IRIS_PYTHON}")
        set(_python "$ENV{ESP_IRIS_PYTHON}")
    else()
        add_custom_target(system-update-bundle
            COMMAND "${CMAKE_COMMAND}" -E echo
                "ESP-Iris host environment unavailable; use mosaico.py iris system-update"
            COMMAND "${CMAKE_COMMAND}" -E false
            VERBATIM)
        return()
    endif()

    add_custom_target(system-update-bundle
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_stage}"
        COMMAND "${_python}" "${_preparer}"
            --partition-csv "${_partition_csv}"
            --recovery-partition-csv "${_recovery_csv}"
            --partition-table
                "${CMAKE_BINARY_DIR}/partition_table/partition-table.bin"
            --application "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.bin"
            ${_args}
            --stage-dir "${_stage}"
            --release "${PROJECT_VER}"
        COMMAND "${_python}" "${_iris_tool}"
            bundle build "${_stage}/manifest.json"
            --component-root "${_stage}"
            --output "${_bundle}"
        DEPENDS "${_preparer}" "${MOSAICO_IDEA_SDK_ROOT}/tools/mosaico_wake_model.py"
                "${MOSAICO_IDEA_SDK_ROOT}/tools/mosaico_utils_paths.py"
                "${MOSAICO_PRODUCT_CONTRACT_JSON}"
                "${_partition_csv}" "${_recovery_csv}"
                "${_iris_tool}" app partition_table_bin ${_depends}
        BYPRODUCTS "${_bundle}"
        COMMENT "Building the ESP-Iris System Update bundle"
        VERBATIM)
    message(STATUS "ESP-Iris System Update bundle: ${_bundle}")
endfunction()
