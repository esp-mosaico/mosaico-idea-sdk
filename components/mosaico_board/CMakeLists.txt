# Board integration layer. Public API is in include/, internal contracts are in
# private/, and hardware services are separate translation units under src/.
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/mosaico_utils_paths.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/mosaico_board_sources.cmake")

if(NOT CMAKE_BUILD_EARLY_EXPANSION AND MOSAICO_WITH_WIFI_SETUP_UI)
    if(DEFINED PYTHON AND EXISTS "${PYTHON}")
        set(_mosaico_board_python "${PYTHON}")
    else()
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        set(_mosaico_board_python "${Python3_EXECUTABLE}")
    endif()

    set(_mosaico_board_portal_html
        "${CMAKE_CURRENT_LIST_DIR}/assets/provisioning/portal.html")
    set(_mosaico_board_portal_generator
        "${CMAKE_CURRENT_LIST_DIR}/tools/generate_portal_asset.py")
    set(_mosaico_board_generated_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated")
    set(_mosaico_board_portal_source
        "${_mosaico_board_generated_dir}/board_prov_portal_gzip.c")
    add_custom_command(
        OUTPUT "${_mosaico_board_portal_source}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory
                "${_mosaico_board_generated_dir}"
        COMMAND "${_mosaico_board_python}" "${_mosaico_board_portal_generator}"
                --input "${_mosaico_board_portal_html}"
                --output "${_mosaico_board_portal_source}"
        DEPENDS "${_mosaico_board_portal_html}"
                "${_mosaico_board_portal_generator}"
        COMMENT "Compressing the default Mosaico provisioning portal"
        VERBATIM)
    set_source_files_properties(
        "${_mosaico_board_portal_source}" PROPERTIES GENERATED TRUE)
    list(APPEND MOSAICO_BOARD_SOURCE_FILES "${_mosaico_board_portal_source}")
endif()

# The provisioning and system prompts.
set(MOSAICO_BOARD_EMBED_FILES
    "assets/provisioning/zh_scan.vop"
    "assets/provisioning/zh_phone_connected.vop"
    "assets/provisioning/zh_connecting.vop"
    "assets/provisioning/zh_success.vop"
    "assets/provisioning/zh_failure.vop"
    "assets/provisioning/en_scan.vop"
    "assets/provisioning/en_phone_connected.vop"
    "assets/provisioning/en_connecting.vop"
    "assets/provisioning/en_success.vop"
    "assets/provisioning/en_failure.vop"
    "assets/system/zh_reset_hold.vop"
    "assets/system/zh_reset_cancelled.vop"
    "assets/system/zh_xiaozhi_bound.vop"
    "assets/system/en_reset_hold.vop"
    "assets/system/en_reset_cancelled.vop"
    "assets/system/en_xiaozhi_bound.vop")

if(NOT MOSAICO_WITH_WIFI_SETUP_UI)
    list(FILTER MOSAICO_BOARD_EMBED_FILES EXCLUDE REGEX "/provisioning/")
    list(REMOVE_ITEM MOSAICO_BOARD_SOURCE_FILES "src/board_prov_portal.c")
endif()
if(NOT MOSAICO_WITH_XIAOZHI_SETUP_UI)
    list(FILTER MOSAICO_BOARD_EMBED_FILES EXCLUDE REGEX "_xiaozhi_bound")
endif()

set(MOSAICO_BOARD_PRIVATE_REQUIRES
    esp-mosaico-bsp esp_driver_gpio esp_driver_i2c esp_hw_support esp_system nvs_flash esp_timer
    espressif__esp_codec_dev espressif__esp_new_jpeg
    espressif__esp_flash_dispatcher
    esp_lcd espressif__esp_tinyusb
    esp_http_client mbedtls cjson
    esp_wifi esp_netif esp_http_server esp_event lwip
    espressif__mdns esp_driver_usb_serial_jtag
    spi_flash esp_hal_wdt)   # board_supply.c arms the RTC watchdog for its restart

idf_component_register(
    SRCS ${MOSAICO_BOARD_SOURCE_FILES}
    INCLUDE_DIRS
        "include"
        "${MOSAICO_APP_RECOVERY_COMPONENT_DIR}/include"
    PRIV_INCLUDE_DIRS "private" "../mosaico_core/private/board"
    REQUIRES mosaico_core mosaico_voice espressif__mcp-c-sdk
    PRIV_REQUIRES ${MOSAICO_BOARD_PRIVATE_REQUIRES} mosaico_task mosaico_wake
                  esp_audio_codec
    EMBED_FILES ${MOSAICO_BOARD_EMBED_FILES})
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(CONFIG_MOSAICO_CAMERA_MCP AND (NOT CONFIG_IDF_TARGET_ESP32S31 OR
       NOT CONFIG_MOSAICO_XIAOZHI_ENABLE OR NOT CONFIG_XIAOZHI_VISION_ENABLE OR
       CONFIG_USJ_ENABLE_USB_SERIAL_JTAG OR CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG OR
       CONFIG_ESP_IRIS_TRANSPORT_USB_SERIAL_JTAG))
        message(FATAL_ERROR "CameraBoard needs S31 XiaoZhi vision and GPIO33 free of USB Serial/JTAG")
    endif()
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/mosaico_setup.cmake")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC ${MOSAICO_SETUP_DEFINITIONS})
    if(MOSAICO_FRAMEWORK_ENABLE_IRIS)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_BOARD_HAS_RETAINED_RECOVERY=1)
    else()
        target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_BOARD_HAS_RETAINED_RECOVERY=0)
    endif()
    # ESP-GSP's headers come from a link made only here.
    idf_component_get_property(_mosaico_board_gsp_lib espressif__esp-gsp COMPONENT_LIB)
    target_link_libraries(${COMPONENT_LIB} PRIVATE ${_mosaico_board_gsp_lib})
    # mosaico_core references the mosaico_hw_* hooks (mosaico_hw_hooks.c),
    # which sit before it on the link line. ESP-GSP's ESP-IDF adapter sources
    # are compiled into this archive and the application both, so the archive
    # cannot be linked whole; one symbol per translation unit is named
    # instead.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u mosaico_hw_set_backlight"
                          "-u board_supply_include")
endif()
# board_supply.c hands the core regulator back to the PMU before a restart.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_restart_noos")
if(CONFIG_MOSAICO_BOARD_DEV_UDP_DROP)
    target_sources(${COMPONENT_LIB} PRIVATE "src/board_udp_test.c")
    target_link_options(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=lwip_send" "-Wl,--wrap=lwip_recv" "-Wl,--wrap=lwip_shutdown"
        "-Wl,-u,__wrap_lwip_send" "-Wl,-u,__wrap_lwip_recv" "-Wl,-u,__wrap_lwip_shutdown")
endif()
