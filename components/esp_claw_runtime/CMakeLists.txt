# The ESP-Claw runtime; in the build only with MOSAICO_WITH_ESP_CLAW
# (cmake/mosaico_baseline.cmake).
set(_web_sources)
if(MOSAICO_WITH_CLAW_WEB)
    list(APPEND _web_sources "src/esp_claw_http_auth.c" "src/claw_channels.c")
endif()
idf_component_register(
    SRCS "src/esp_claw_runtime.c" "src/claw_channel_store.c" "src/claw_storage.c" ${_web_sources}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    PRIV_REQUIRES espressif__cjson esp_claw app_config app_claw http_server claw_core esp_http_server
                  mosaico_board mosaico_task cap_im_platform
                  esp-mosaico-bsp mosaico_nand_storage esp_timer esp_system
                  heap log lwip nvs_flash)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_WITH_CLAW_WEB=$<BOOL:${MOSAICO_WITH_CLAW_WEB}>)
endif()
