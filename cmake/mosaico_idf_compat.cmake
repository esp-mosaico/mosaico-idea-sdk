# ESP-IDF compatibility gates qualified by the Mosaico hardware baseline.
#
# Include this file before project(), then call
# mosaico_apply_idf_compatibility() immediately after project(), once ESP-IDF
# has created its component targets.

include_guard(GLOBAL)

if(NOT DEFINED MOSAICO_IDEA_SDK_ROOT OR
   "${MOSAICO_IDEA_SDK_ROOT}" STREQUAL "")
    get_filename_component(MOSAICO_IDEA_SDK_ROOT
        "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

function(_mosaico_apply_managed_task_compatibility)
    get_property(_mosaico_managed_tasks_applied GLOBAL
                 PROPERTY MOSAICO_MANAGED_TASK_COMPATIBILITY_APPLIED)
    if(_mosaico_managed_tasks_applied)
        return()
    endif()

    if(MOSAICO_MQTT_TASK_STACK_IN_PSRAM AND
       (NOT CONFIG_SPIRAM OR
        NOT CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM))
        message(FATAL_ERROR
            "MOSAICO_MQTT_TASK_STACK_IN_PSRAM requires CONFIG_SPIRAM and "
            "CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM")
    endif()

    # The vendored XiaoZhi, MCP and MQTT components (vendor/) carry the
    # framework's changes in their sources and link mosaico_task themselves.
    # The MQTT worker's PSRAM stack stays a per-product choice.
    idf_component_get_property(_mosaico_mqtt_lib espressif__mqtt COMPONENT_LIB)
    if(NOT TARGET ${_mosaico_mqtt_lib})
        message(FATAL_ERROR "The vendored espressif__mqtt component is missing")
    endif()
    if(MOSAICO_MQTT_TASK_STACK_IN_PSRAM)
        target_compile_definitions(${_mosaico_mqtt_lib} PRIVATE
            MOSAICO_MQTT_TASK_STACK_IN_PSRAM=1)
    endif()

    set_property(GLOBAL PROPERTY
                 MOSAICO_MANAGED_TASK_COMPATIBILITY_APPLIED TRUE)
endfunction()

function(mosaico_apply_idf_compatibility)
    _mosaico_apply_managed_task_compatibility()
endfunction()
