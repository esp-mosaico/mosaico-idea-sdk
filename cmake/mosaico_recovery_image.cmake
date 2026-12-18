include_guard(GLOBAL)

# The retained Recovery is no longer built or staged here: esp-mosaico-utils
# owns its contract and distributes reviewed Vibe Mode bundles through its
# multi-source Recovery feed (`mosaico.py recover` or
# tools/migrate_to_utils_recovery.py). The public function name is kept because
# every product's CMakeLists.txt calls it; it now checks that this application
# can live under that Recovery.
include("${CMAKE_CURRENT_LIST_DIR}/mosaico_utils_paths.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/mosaico_driver_guards.cmake")
set(MOSAICO_RECOVERY_LAYOUT_ID "mosaico-retained-test-2m-v2")
# The ESP-IDF commit applications are built and verified with. It is also
# tools/verify_release_environment.py's ESP_IDF_MASTER_COMMIT (a test keeps the
# two equal), and tools/setup_pinned_idf.py materialises it.
set(MOSAICO_ESP_IDF_COMMIT "188e3e55bb20505b5fa9dc49ee390bf42c58b4ee")
option(MOSAICO_ALLOW_IDF_MISMATCH
    "Build with an ESP-IDF other than the pinned one (never install it through the Recovery)"
    OFF)

# board_supply.c follows ESP-IDF's S31 supply and restart code, and a board is
# verified with one ESP-IDF, so the build refuses another. The Recovery's own
# ESP-IDF is not compared (docs/DEVELOPMENT.md, "Toolchain"). Shallow clean CI
# checkouts have no tags and IDF_VER can be a bare abbreviation. Verify the
# actual checkout's full commit instead of parsing that display string.
function(_mosaico_require_pinned_idf)
    idf_build_get_property(_app_idf IDF_VER)
    idf_build_get_property(_app_idf_path IDF_PATH)
    execute_process(COMMAND git -C "${_app_idf_path}" rev-parse HEAD
        RESULT_VARIABLE _git_result OUTPUT_VARIABLE _app_commit
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_git_result EQUAL 0 AND _app_commit STREQUAL MOSAICO_ESP_IDF_COMMIT)
        return()
    endif()
    string(CONCAT _message
        "This application uses ESP-IDF ${_app_idf}, but the framework is pinned "
        "to ${MOSAICO_ESP_IDF_COMMIT}. Build with the pinned ESP-IDF: python3 "
        "tools/setup_pinned_idf.py --commit ${MOSAICO_ESP_IDF_COMMIT}, then "
        "source that checkout's export.sh.")
    if(MOSAICO_ALLOW_IDF_MISMATCH)
        message(WARNING "${_message} (MOSAICO_ALLOW_IDF_MISMATCH=ON: never "
            "install this build through the Recovery)")
    else()
        message(FATAL_ERROR "${_message}")
    endif()
endfunction()

function(mosaico_add_recovery_image)
    if(NOT EXISTS "${MOSAICO_RECOVERY_CONTRACT_HEADER}")
        message(FATAL_ERROR
            "esp-mosaico-utils is missing at ${MOSAICO_UTILS_ROOT}; run "
            "`git submodule update --init --recursive`")
    endif()
    _mosaico_require_pinned_idf()

    if(NOT CONFIG_ESP_IRIS_ENABLE OR NOT CONFIG_ESP_IRIS_TRANSPORT_USB)
        message(FATAL_ERROR
            "Normal Mosaico firmware requires the ESP-Iris USB Gateway")
    endif()
    if(NOT CONFIG_ESP_IRIS_FIRMWARE_ROLE EQUAL 1)
        message(FATAL_ERROR
            "Normal Mosaico firmware must declare ESP-Iris application role 1")
    endif()
    # sdkconfig defaults never replace a value an existing sdkconfig already
    # holds, so a build directory configured for the former 1m-v1 layout
    # keeps its old identity until that sdkconfig is removed.
    string(CONCAT _stale_hint
        "A build directory configured before the move to the esp-mosaico-utils "
        "Recovery keeps its old values: delete the sdkconfig files in "
        "${CMAKE_BINARY_DIR} (or that directory) and reconfigure.")
    if(NOT CONFIG_ESP_IRIS_LAYOUT_ID STREQUAL MOSAICO_RECOVERY_LAYOUT_ID)
        message(FATAL_ERROR
            "Mosaico firmware must declare CONFIG_ESP_IRIS_LAYOUT_ID="
            "\"${MOSAICO_RECOVERY_LAYOUT_ID}\" for the esp-mosaico-utils "
            "Recovery, got \"${CONFIG_ESP_IRIS_LAYOUT_ID}\". ${_stale_hint}")
    endif()
    if(NOT CONFIG_ESP_IRIS_NVS_PARTITION_NAME STREQUAL "sysmeta" OR
       NOT CONFIG_ESP_IRIS_SYSTEM_INVENTORY)
        message(FATAL_ERROR
            "Mosaico firmware must keep ESP-Iris state in sysmeta and report "
            "system inventory to the Recovery. ${_stale_hint}")
    endif()
    if(CONFIG_ESP_IRIS_TRANSPORT_USB_SERIAL_JTAG OR
       CONFIG_ESP_IRIS_TRANSPORT_TCP)
        message(FATAL_ERROR
            "Normal Mosaico firmware permits only ESP-Iris USB CDC0")
    endif()
    if(CONFIG_BSP_USB_CONSOLE OR CONFIG_BSP_USB_CONSOLE_AUTO_INIT OR
       CONFIG_BSP_USB_AUTO_DOWNLOAD)
        message(FATAL_ERROR
            "ESP-Iris owns TinyUSB CDC0; disable all BSP USB console paths")
    endif()
    if(NOT CONFIG_ESP_IRIS_OTA_DEFAULT_VIA_RECOVERY)
        message(FATAL_ERROR
            "Normal Mosaico firmware must use recovery-assisted ESP-Iris OTA")
    endif()
    if(CONFIG_ESP_IRIS_OTA OR CONFIG_ESP_IRIS_OTA_ALLOW_APPLICATION_FALLBACK)
        message(FATAL_ERROR
            "The ESP-Iris OTA writer belongs only in the retained Recovery")
    endif()
    if(NOT CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
        message(FATAL_ERROR "Mosaico recovery requires bootloader rollback")
    endif()
    if(NOT CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH)
        message(FATAL_ERROR "Mosaico recovery requires flash coredumps")
    endif()

    # The first 2 MiB belongs to the Recovery and must match its table
    # exactly; `nvs` stays fixed at 0x200000 so device credentials survive
    # System Updates. `main_app` begins at 0x210000 and may occupy any
    # 64 KiB-aligned span within the 16 MiB flash (0x210000..0x1000000).
    foreach(_mosaico_row IN ITEMS
            "otadata:0x9000:0x2000"
            "phy_init:0xb000:0x1000"
            "sysmeta:0xc000:0x14000"
            "vibe_mode:0x20000:0x1c0000"
            "coredump:0x1e0000:0x20000"
            "nvs:0x200000:0x10000")
        string(REPLACE ":" ";" _mosaico_fields "${_mosaico_row}")
        list(GET _mosaico_fields 0 _mosaico_name)
        list(GET _mosaico_fields 1 _mosaico_expected_offset)
        list(GET _mosaico_fields 2 _mosaico_expected_size)
        partition_table_get_partition_info(
            _mosaico_offset "--partition-name ${_mosaico_name}" "offset")
        partition_table_get_partition_info(
            _mosaico_size "--partition-name ${_mosaico_name}" "size")
        if(NOT _mosaico_offset EQUAL _mosaico_expected_offset OR
           NOT _mosaico_size EQUAL _mosaico_expected_size)
            message(FATAL_ERROR
                "${_mosaico_name} must be at ${_mosaico_expected_offset} with "
                "size ${_mosaico_expected_size} (${MOSAICO_RECOVERY_LAYOUT_ID})")
        endif()
    endforeach()
    partition_table_get_partition_info(
        _mosaico_app_offset "--partition-name main_app" "offset")
    partition_table_get_partition_info(
        _mosaico_app_size "--partition-name main_app" "size")
    if(NOT _mosaico_app_offset EQUAL 0x210000)
        message(FATAL_ERROR
            "main_app must start at 0x210000, got ${_mosaico_app_offset} (${MOSAICO_RECOVERY_LAYOUT_ID})")
    endif()
    math(EXPR _mosaico_app_rem "${_mosaico_app_size} % 0x10000")
    math(EXPR _mosaico_app_end "${_mosaico_app_offset} + ${_mosaico_app_size}")
    if(NOT _mosaico_app_size GREATER 0 OR NOT _mosaico_app_rem EQUAL 0 OR
       _mosaico_app_end GREATER 0x1000000)
        message(FATAL_ERROR
            "main_app size ${_mosaico_app_size} must be a positive multiple of "
            "0x10000 fitting within 0x1000000 (${MOSAICO_RECOVERY_LAYOUT_ID})")
    endif()
    mosaico_apply_driver_guards()
endfunction()
