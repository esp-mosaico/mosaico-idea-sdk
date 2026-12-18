# Final generated configuration and linked addresses are the memory contract.
# Runtime headroom and cache safety still require the hardware procedure.
function(mosaico_add_memory_check)
    set(_config_args)
    if(NOT CONFIG_MOSAICO_XIAOZHI_ENABLE)
        list(APPEND _config_args --without-xiaozhi)
    endif()
    if(NOT MOSAICO_FRAMEWORK_ENABLE_IRIS)
        list(APPEND _config_args --without-iris)
    endif()
    if(ARGV0 STREQUAL "product")
        list(APPEND _config_args --allow-product-nimble)
    endif()
    add_custom_target(mosaico_memory_check ALL
        COMMAND "${PYTHON}" "${MOSAICO_IDEA_SDK_ROOT}/tools/verify_sdkconfig.py"
            "${CMAKE_BINARY_DIR}/config/sdkconfig.h" ${_config_args}
        COMMAND "${PYTHON}" "${MOSAICO_IDEA_SDK_ROOT}/tools/report_memory.py"
            --build-dir "${CMAKE_BINARY_DIR}"
            --sdkconfig "${SDKCONFIG}"
            --output "${CMAKE_BINARY_DIR}/memory-report.json"
        DEPENDS app
        COMMENT "Checking final memory configuration and linked SRAM/PSRAM layout"
        VERBATIM)
endfunction()
