include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/mosaico_utils_paths.cmake")

# The screen capture mirrors what GSP presents (src/mosaico_iris_screen_gsp.c,
# through a linker wrapper of esp_display_presenter_submit_buffer).
idf_component_register(
    SRCS
        "src/mosaico_iris.c"
        "src/mosaico_iris_screen_gsp.c"
        "${MOSAICO_APP_RECOVERY_COMPONENT_DIR}/mosaico_shared.c"
    INCLUDE_DIRS
        "include"
        "${MOSAICO_APP_RECOVERY_COMPONENT_DIR}/include"
    PRIV_INCLUDE_DIRS
        "private"
    REQUIRES esp_common
    PRIV_REQUIRES
        app_update
        esp-mosaico-bsp
        esp_app_format
        esp_display_present
        esp_iris
        esp_mosaico_boot
        esp_partition
        esp_system
        esp_timer
        freertos
        heap
        mbedtls
        mosaico_board
        nvs_flash
        spi_flash)
target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=esp_display_presenter_submit_buffer")
if(CONFIG_MOSAICO_IRIS_DEV_PUSH_VERIFY)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_lcd_panel_draw_bitmap")
endif()
