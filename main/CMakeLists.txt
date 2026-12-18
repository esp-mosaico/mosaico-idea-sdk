# Product layer: the framework entry point. Product applications provide their
# own scene and adapter in a separate application component.
set(_main_requires mosaico_board mosaico_iris esp_iris nvs_flash
                   espressif__mcp-c-sdk freertos heap)
idf_build_get_property(_main_with_esp_claw MOSAICO_WITH_ESP_CLAW)
if(_main_with_esp_claw)
    list(APPEND _main_requires esp_claw esp_claw_runtime)
endif()
idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES ${_main_requires})
if(_main_with_esp_claw)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_WITH_ESP_CLAW=1)
endif()
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_WITH_CLAW_WEB=$<BOOL:${MOSAICO_WITH_CLAW_WEB}>)
endif()
