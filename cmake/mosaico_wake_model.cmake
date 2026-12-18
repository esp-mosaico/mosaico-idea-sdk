include_guard(GLOBAL)

function(mosaico_add_wake_model_contract component)
    if(NOT CONFIG_MOSAICO_WAKE_WORD_ENABLE)
        return()
    endif()
    if(NOT CONFIG_PARTITION_TABLE_CUSTOM)
        message(FATAL_ERROR "Wake word requires a custom partition table containing 'model'")
    endif()
    partition_table_get_partition_info(_capacity "--partition-name model" "size")
    if(NOT _capacity)
        message(FATAL_ERROR "Wake word requires the 'model' partition")
    endif()
    if(NOT TARGET srmodels_bin)
        message(FATAL_ERROR "Wake word requires ESP-SR's srmodels_bin target")
    endif()

    idf_build_get_property(_build_dir BUILD_DIR)
    idf_build_get_property(_python PYTHON)
    set(_image "${_build_dir}/srmodels/srmodels.bin")
    set(_generator "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/mosaico_wake_model.py")
    set(_seal "${CMAKE_CURRENT_BINARY_DIR}/mosaico_wake_model_seal.h")
    add_custom_command(OUTPUT "${_seal}"
        COMMAND "${_python}" "${_generator}" "${_image}" "${_seal}" --capacity "${_capacity}"
        DEPENDS srmodels_bin "${_image}" "${_generator}"
        COMMENT "Validating and sealing the packed WakeNet model"
        VERBATIM)
    add_custom_target(mosaico_wake_model_seal DEPENDS "${_seal}")
    add_dependencies(${component} mosaico_wake_model_seal)
    target_include_directories(${component} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endfunction()
