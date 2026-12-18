# SPDX-License-Identifier: Apache-2.0
include_guard(GLOBAL)

# Build-local hardware and driver guards applied inside ${CMAKE_BINARY_DIR} so
# shared ESP-IDF, BSP, and managed_components trees are never modified in place:
# 1. CST9220 touch report validity (prevent false release on malformed headers).
# 2. BQ27220 fuel-gauge profile-read fail-closed guard.
# 3. ESP-Mosaico BSP audio APLL clock-source preservation.
# 4. ESP-Mosaico BSP display 48 MHz QSPI / depth 16 / burst 64 + esp_lcd
#    30,720 B (32-line, 64B-aligned) chunking + esp_display_present fused
#    rotation-0 RGB565 swap-copy, pre-TE overlapped cache writeback & on-demand
#    TE compose snapshot (mosaico_te_snap_*).
# 5. esp_driver_spi SPI3 (CO5300 LCD) TX-only AXI-GDMA RX channel release
#    (preserves S31's 3 AXI-GDMA RX channels for SPI2 NAND + DVP Camera + GSP
#    memcpy) and presynced TX range skip.
# 6. esp_system ESP32-S31 soft-reset AXI-GDMA / DMA2D abort guard.
# 7. esp_driver_i2c stale contains_read / interrupt-mask lifecycle guard.
# 8. Optional DVP camera guards (esp_driver_cam, espressif__esp_video,
#    espressif__esp_cam_sensor) when CameraBoard components are present.

set(_MOSAICO_DG_TOOLS "${MOSAICO_IDEA_SDK_ROOT}/tools/driver_guards")
set(_MOSAICO_DG_ROOT "${CMAKE_BINARY_DIR}/mosaico_driver_guards")

function(_mosaico_dg_replace_source target orig_abs new_src base_dir label)
    get_target_property(_sources ${target} SOURCES)
    set(_new_sources "")
    set(_found FALSE)
    foreach(_src IN LISTS _sources)
        get_filename_component(_abs "${_src}" ABSOLUTE BASE_DIR "${base_dir}")
        if(_abs STREQUAL orig_abs)
            list(APPEND _new_sources "${new_src}")
            set(_found TRUE)
        else()
            list(APPEND _new_sources "${_src}")
        endif()
    endforeach()
    if(NOT _found)
        message(FATAL_ERROR "mosaico_driver_guards: ${target} no longer contains ${label} (${orig_abs})")
    endif()
    set_property(TARGET ${target} PROPERTY SOURCES "${_new_sources}")
    set_property(GLOBAL APPEND PROPERTY MOSAICO_DG_TARGETS "${target}")
endfunction()

function(_mosaico_dg_register label output)
    cmake_parse_arguments(_DG "" "" "DEPENDS;COMMAND" ${ARGN})
    get_filename_component(_out_dir "${output}" DIRECTORY)
    file(MAKE_DIRECTORY "${_out_dir}")
    add_custom_command(
        OUTPUT "${output}"
        COMMAND ${_DG_COMMAND}
        DEPENDS ${_DG_DEPENDS}
        COMMENT "Mosaico guard: ${label}"
        VERBATIM
    )
    set_source_files_properties("${output}" PROPERTIES GENERATED TRUE)
    set_property(GLOBAL APPEND PROPERTY MOSAICO_DG_OUTPUTS "${output}")
endfunction()

function(_mosaico_dg_run label)
    set(_out "")
    set(_deps "")
    set(_args ${ARGN})
    list(LENGTH _args _argc)
    set(_i 0)
    while(_i LESS _argc)
        list(GET _args ${_i} _tok)
        if(_i EQUAL 1 AND _tok MATCHES "\\.py$")
            list(APPEND _deps "${_tok}")
        elseif(_tok STREQUAL "--output")
            math(EXPR _i "${_i} + 1")
            list(GET _args ${_i} _out)
        elseif(_tok STREQUAL "--source" OR _tok STREQUAL "--extension" OR _tok STREQUAL "--trace-inc")
            math(EXPR _i "${_i} + 1")
            list(GET _args ${_i} _dep)
            list(APPEND _deps "${_dep}")
        endif()
        math(EXPR _i "${_i} + 1")
    endwhile()
    if(NOT _out)
        message(FATAL_ERROR "mosaico_driver_guards: ${label} missing --output")
    endif()
    _mosaico_dg_register("${label}" "${_out}" DEPENDS ${_deps} COMMAND ${ARGN})
endfunction()

function(_mosaico_configure_touch_report_validity)
    idf_build_get_property(_build_components BUILD_COMPONENTS)
    set(_touch_component "")
    foreach(_candidate espressif__esp_lcd_touch_cst9220 esp_lcd_touch_cst9220)
        if(_candidate IN_LIST _build_components)
            set(_touch_component "${_candidate}")
            break()
        endif()
    endforeach()
    if(NOT _touch_component)
        return()
    endif()
    idf_component_get_property(_touch_dir ${_touch_component} COMPONENT_DIR)
    idf_component_get_property(_touch_lib ${_touch_component} COMPONENT_LIB)
    set(_original "${_touch_dir}/esp_lcd_touch_cst9220.c")
    if(NOT EXISTS "${_original}")
        return()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_original}")
    file(READ "${_original}" _contents)
    set(_before [=[    if (report[0] == CST9220_REPORT_ACK || report[CST9220_REPORT_HEADER_SIZE - 1] != CST9220_REPORT_ACK) {
        ESP_LOGW(TAG, "Malformed report header: first=0x%02x marker=0x%02x",
                 report[0], report[CST9220_REPORT_HEADER_SIZE - 1]);
        *point_num = 0;
        return ESP_OK;
    }]=])
    set(_after [=[    if (report[0] == CST9220_REPORT_ACK || report[CST9220_REPORT_HEADER_SIZE - 1] != CST9220_REPORT_ACK) {
        /* No fresh valid report: preserve the caller's current contact. */
        *point_num = 0;
        return ESP_ERR_INVALID_RESPONSE;
    }]=])
    string(FIND "${_contents}" "${_before}" _found)
    if(_found LESS 0)
        return()
    endif()
    string(REPLACE "${_before}" "${_after}" _patched "${_contents}")
    set(_generated "${CMAKE_BINARY_DIR}/mosaico_touch_cst9220.c")
    set(_previous "")
    if(EXISTS "${_generated}")
        file(READ "${_generated}" _previous)
    endif()
    if(NOT _previous STREQUAL _patched)
        file(WRITE "${_generated}" "${_patched}")
    endif()
    _mosaico_dg_replace_source(${_touch_lib} "${_original}" "${_generated}" "${_touch_dir}" "esp_lcd_touch_cst9220.c")
endfunction()

function(_mosaico_configure_bq27220_profile_read_guard)
    idf_build_get_property(_build_components BUILD_COMPONENTS)
    set(_bq_component "")
    foreach(_candidate espressif__bq27220 bq27220)
        if(_candidate IN_LIST _build_components)
            set(_bq_component "${_candidate}")
            break()
        endif()
    endforeach()
    if(NOT _bq_component)
        return()
    endif()
    idf_component_get_property(_bq_dir ${_bq_component} COMPONENT_DIR)
    idf_component_get_property(_bq_lib ${_bq_component} COMPONENT_LIB)
    idf_build_get_property(_python PYTHON)
    set(_original "${_bq_dir}/bq27220.c")
    set(_transform "${MOSAICO_IDEA_SDK_ROOT}/tools/patch_bq27220_profile_read_guard.py")
    if(NOT EXISTS "${_original}" OR NOT EXISTS "${_transform}")
        return()
    endif()
    set(_generated "${CMAKE_BINARY_DIR}/mosaico_bq27220.c")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_original}" "${_transform}")
    execute_process(COMMAND "${_python}" "${_transform}"
        --source "${_original}" --output "${_generated}"
        RESULT_VARIABLE _bq_result OUTPUT_VARIABLE _bq_record
        ERROR_VARIABLE _bq_error OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _bq_result EQUAL 0)
        message(WARNING "Mosaico BQ27220 profile-read guard skipped: ${_bq_error}")
        return()
    endif()
    _mosaico_dg_replace_source(${_bq_lib} "${_original}" "${_generated}" "${_bq_dir}" "bq27220.c")
endfunction()

function(_mosaico_configure_s31_system_guards)
    idf_build_get_property(_components BUILD_COMPONENTS)
    idf_build_get_property(_python PYTHON)

    # 1. esp_driver_i2c: clear stale contains_read & interrupt mask before probe/transfer.
    if("esp_driver_i2c" IN_LIST _components)
        idf_component_get_property(_i2c_dir esp_driver_i2c COMPONENT_DIR)
        idf_component_get_property(_i2c_lib esp_driver_i2c COMPONENT_LIB)
        set(_i2c_orig "${_i2c_dir}/i2c_master.c")
        set(_i2c_gen "${_MOSAICO_DG_ROOT}/esp_driver_i2c/i2c_master.c")
        if(EXISTS "${_i2c_orig}")
            _mosaico_dg_run("i2c_master.c lifecycle"
                "${_python}" "${_MOSAICO_DG_TOOLS}/patch_i2c_lifecycle.py"
                --source "${_i2c_orig}" --output "${_i2c_gen}")
            _mosaico_dg_replace_source(${_i2c_lib} "${_i2c_orig}" "${_i2c_gen}" "${_i2c_dir}" "i2c_master.c")
            target_include_directories(${_i2c_lib} PRIVATE "${_i2c_dir}")
        endif()
    endif()

    # 2. esp_system: abort active AXI-GDMA / DMA2D channels before ESP32-S31 soft reset.
    if("esp_system" IN_LIST _components)
        idf_component_get_property(_sys_dir esp_system COMPONENT_DIR)
        idf_component_get_property(_sys_lib esp_system COMPONENT_LIB)
        set(_sys_orig "${_sys_dir}/port/soc/esp32s31/system_internal.c")
        set(_sys_gen "${_MOSAICO_DG_ROOT}/esp_system/port/soc/esp32s31/system_internal.c")
        if(EXISTS "${_sys_orig}")
            _mosaico_dg_run("system_internal.c S31 restart DMA abort"
                "${_python}" "${_MOSAICO_DG_TOOLS}/patch_restart_dma.py"
                --source "${_sys_orig}" --output "${_sys_gen}")
            _mosaico_dg_replace_source(${_sys_lib} "${_sys_orig}" "${_sys_gen}" "${_sys_dir}" "system_internal.c")
        endif()
    endif()

    # 3. esp_driver_spi: release unused AXI-GDMA RX channel on TX-only SPI3 (CO5300 LCD)
    #    and skip redundant chunk msync when caller presynced the compose buffer.
    if("esp_driver_spi" IN_LIST _components)
        idf_component_get_property(_spi_dir esp_driver_spi COMPONENT_DIR)
        idf_component_get_property(_spi_lib esp_driver_spi COMPONENT_LIB)
        set(_spi_orig "${_spi_dir}/src/gpspi/spi_common.c")
        set(_spi_gen "${_MOSAICO_DG_ROOT}/esp_driver_spi/src/gpspi/spi_common.c")
        if(EXISTS "${_spi_orig}")
            _mosaico_dg_run("spi_common.c SPI3 LCD TX-only AXI-GDMA RX release"
                "${_python}" "${_MOSAICO_DG_TOOLS}/patch_spi2_tx_only_dma.py"
                --source "${_spi_orig}" --output "${_spi_gen}")
            _mosaico_dg_replace_source(${_spi_lib} "${_spi_orig}" "${_spi_gen}" "${_spi_dir}" "src/gpspi/spi_common.c")
            target_include_directories(${_spi_lib} BEFORE PRIVATE "${_spi_dir}/src/gpspi")
        endif()
    endif()
endfunction()

function(_mosaico_configure_bsp_and_display_guards)
    idf_build_get_property(_components BUILD_COMPONENTS)
    idf_build_get_property(_python PYTHON)
    set(_disp_tool "${_MOSAICO_DG_TOOLS}/patch_display_perf.py")

    if("esp-mosaico-bsp" IN_LIST _components)
        idf_component_get_property(_bsp_dir esp-mosaico-bsp COMPONENT_DIR)
        idf_component_get_property(_bsp_lib esp-mosaico-bsp COMPONENT_LIB)

        set(_bsp_audio_orig "${_bsp_dir}/onboard/audio.c")
        set(_bsp_audio_gen "${_MOSAICO_DG_ROOT}/esp-mosaico-bsp/onboard/audio.c")
        if(EXISTS "${_bsp_audio_orig}")
            _mosaico_dg_run("esp-mosaico-bsp audio.c APLL clk_src"
                "${_python}" "${_MOSAICO_DG_TOOLS}/patch_bsp_audio_apll.py"
                --source "${_bsp_audio_orig}" --output "${_bsp_audio_gen}")
            _mosaico_dg_replace_source(${_bsp_lib} "${_bsp_audio_orig}" "${_bsp_audio_gen}" "${_bsp_dir}" "onboard/audio.c")
            target_include_directories(${_bsp_lib} BEFORE PRIVATE "${_bsp_dir}/onboard")
        endif()

        set(_bsp_disp_orig "${_bsp_dir}/onboard/display.c")
        set(_bsp_disp_gen "${_MOSAICO_DG_ROOT}/esp-mosaico-bsp/onboard/display.c")
        if(EXISTS "${_bsp_disp_orig}")
            _mosaico_dg_run("esp-mosaico-bsp display.c 48MHz QSPI depth 16"
                "${_python}" "${_disp_tool}" --kind bsp_display
                --source "${_bsp_disp_orig}" --output "${_bsp_disp_gen}")
            _mosaico_dg_replace_source(${_bsp_lib} "${_bsp_disp_orig}" "${_bsp_disp_gen}" "${_bsp_dir}" "onboard/display.c")
        endif()
    endif()

    if("esp_lcd" IN_LIST _components)
        idf_component_get_property(_lcd_dir esp_lcd COMPONENT_DIR)
        idf_component_get_property(_lcd_lib esp_lcd COMPONENT_LIB)
        set(_lcd_orig "${_lcd_dir}/spi/esp_lcd_panel_io_spi.c")
        set(_lcd_gen "${_MOSAICO_DG_ROOT}/esp_lcd/spi/esp_lcd_panel_io_spi.c")
        if(EXISTS "${_lcd_orig}")
            _mosaico_dg_run("esp_lcd 30720B aligned chunk"
                "${_python}" "${_disp_tool}" --kind lcd_io_spi
                --source "${_lcd_orig}" --output "${_lcd_gen}")
            _mosaico_dg_replace_source(${_lcd_lib} "${_lcd_orig}" "${_lcd_gen}" "${_lcd_dir}" "spi/esp_lcd_panel_io_spi.c")
            target_include_directories(${_lcd_lib} BEFORE PRIVATE "${_lcd_dir}/spi")
        endif()
    endif()

    if("espressif__esp_display_present" IN_LIST _components)
        idf_component_get_property(_pres_dir espressif__esp_display_present COMPONENT_DIR)
        idf_component_get_property(_pres_lib espressif__esp_display_present COMPONENT_LIB)

        set(_te_render_orig "${_pres_dir}/src/producer/present_te_render.c")
        set(_te_render_gen "${_MOSAICO_DG_ROOT}/esp_display_present/src/producer/present_te_render.c")
        set(_te_tx_orig "${_pres_dir}/src/producer/stage/present_te_transport.c")
        set(_te_tx_gen "${_MOSAICO_DG_ROOT}/esp_display_present/src/producer/stage/present_te_transport.c")
        if(EXISTS "${_te_render_orig}" AND EXISTS "${_te_tx_orig}")
            _mosaico_dg_run("esp_display_present fused RGB565 swap-copy"
                "${_python}" "${_disp_tool}" --kind present_te_render
                --source "${_te_render_orig}" --output "${_te_render_gen}")
            _mosaico_dg_run("esp_display_present pre-TE msync & on-demand snap"
                "${_python}" "${_disp_tool}" --kind present_te_transport
                --source "${_te_tx_orig}" --output "${_te_tx_gen}")
            _mosaico_dg_replace_source(${_pres_lib} "${_te_render_orig}" "${_te_render_gen}" "${_pres_dir}" "present_te_render.c")
            _mosaico_dg_replace_source(${_pres_lib} "${_te_tx_orig}" "${_te_tx_gen}" "${_pres_dir}" "present_te_transport.c")
            target_include_directories(${_pres_lib} PRIVATE "${_pres_dir}/private_include" "${_pres_dir}/src")
            set_source_files_properties("${_te_render_gen}" "${_te_tx_gen}"
                TARGET_DIRECTORY ${_pres_lib} PROPERTIES COMPILE_OPTIONS "-O3")
        endif()
    endif()
endfunction()

function(_mosaico_configure_s31_camera_guards)
    idf_build_get_property(_components BUILD_COMPONENTS)
    idf_build_get_property(_python PYTHON)

    if("esp_driver_cam" IN_LIST _components)
        idf_component_get_property(_cam_dir esp_driver_cam COMPONENT_DIR)
        idf_component_get_property(_cam_lib esp_driver_cam COMPONENT_LIB)
        set(_dvp_dma_h_orig "${_cam_dir}/dvp/private_include/esp_cam_ctlr_dvp_dma.h")
        if(EXISTS "${_dvp_dma_h_orig}")
            target_compile_definitions(${_cam_lib} PRIVATE FACTORY_CAMERA_SIGNAL_TRACE=0)
            set(_dvp_stab "${_MOSAICO_DG_TOOLS}/patch_dvp_stability.py")
            set(_dvp_dma "${_MOSAICO_DG_TOOLS}/patch_camera_dma.py")
            set(_dvp_priv "${_MOSAICO_DG_ROOT}/esp_driver_cam/dvp/private_include")
            set(_dvp_dma_h_gen "${_dvp_priv}/esp_cam_ctlr_dvp_dma.h")
            set(_dvp_cam_h_orig "${_cam_dir}/dvp/private_include/esp_cam_ctlr_dvp_cam.h")
            set(_dvp_cam_h_copy "${_dvp_priv}/esp_cam_ctlr_dvp_cam.h")
            set(_dvp_gdma_orig "${_cam_dir}/dvp/src/esp_cam_ctlr_dvp_gdma.c")
            set(_dvp_gdma_s1 "${_MOSAICO_DG_ROOT}/esp_driver_cam/stage1/esp_cam_ctlr_dvp_gdma.c")
            set(_dvp_gdma_gen "${_MOSAICO_DG_ROOT}/esp_driver_cam/esp_cam_ctlr_dvp_gdma.c")
            set(_dvp_cam_orig "${_cam_dir}/dvp/src/esp_cam_ctlr_dvp_cam.c")
            set(_dvp_cam_s1 "${_MOSAICO_DG_ROOT}/esp_driver_cam/stage1/esp_cam_ctlr_dvp_cam.c")
            set(_dvp_cam_gen "${_MOSAICO_DG_ROOT}/esp_driver_cam/esp_cam_ctlr_dvp_cam.c")

            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_dvp_cam_h_orig}")
            set_property(GLOBAL APPEND PROPERTY MOSAICO_DG_TARGETS "${_cam_lib}")
            _mosaico_dg_run("esp_cam_ctlr_dvp_dma.h stability"
                "${_python}" "${_dvp_stab}" --kind header
                --source "${_dvp_dma_h_orig}" --output "${_dvp_dma_h_gen}")
            configure_file("${_dvp_cam_h_orig}" "${_dvp_cam_h_copy}" COPYONLY)
            target_include_directories(${_cam_lib} BEFORE PRIVATE "${_dvp_priv}")

            _mosaico_dg_run("esp_cam_ctlr_dvp_gdma.c stability"
                "${_python}" "${_dvp_stab}" --kind gdma
                --source "${_dvp_gdma_orig}" --output "${_dvp_gdma_s1}")
            _mosaico_dg_run("esp_cam_ctlr_dvp_gdma.c S31 DMA"
                "${_python}" "${_dvp_dma}"
                --source "${_dvp_gdma_s1}" --output "${_dvp_gdma_gen}")
            _mosaico_dg_replace_source(${_cam_lib} "${_dvp_gdma_orig}" "${_dvp_gdma_gen}" "${_cam_dir}" "esp_cam_ctlr_dvp_gdma.c")

            _mosaico_dg_run("esp_cam_ctlr_dvp_cam.c stability"
                "${_python}" "${_dvp_stab}" --kind controller
                --source "${_dvp_cam_orig}" --output "${_dvp_cam_s1}")
            _mosaico_dg_run("esp_cam_ctlr_dvp_cam.c S31 controller"
                "${_python}" "${_dvp_dma}" --controller
                --source "${_dvp_cam_s1}" --output "${_dvp_cam_gen}")
            _mosaico_dg_replace_source(${_cam_lib} "${_dvp_cam_orig}" "${_dvp_cam_gen}" "${_cam_dir}" "esp_cam_ctlr_dvp_cam.c")
        endif()
    endif()

    if("espressif__esp_video" IN_LIST _components)
        idf_component_get_property(_vid_dir espressif__esp_video COMPONENT_DIR)
        idf_component_get_property(_vid_lib espressif__esp_video COMPONENT_LIB)
        set(_vid_orig "${_vid_dir}/src/device/esp_video_device_common.c")
        if(EXISTS "${_vid_orig}")
            target_compile_definitions(${_vid_lib} PRIVATE FACTORY_CAMERA_SIGNAL_TRACE=0)
            set(_vid_gen "${_MOSAICO_DG_ROOT}/esp_video/esp_video_device_common.c")
            _mosaico_dg_run("esp_video_device_common.c hot-unplug guard"
                "${_python}" "${_MOSAICO_DG_TOOLS}/patch_camera_dma.py" --video
                --trace-inc "${_MOSAICO_DG_TOOLS}/camera_sensor_trace.inc"
                --source "${_vid_orig}" --output "${_vid_gen}")
            _mosaico_dg_replace_source(${_vid_lib} "${_vid_orig}" "${_vid_gen}" "${_vid_dir}" "esp_video_device_common.c")
        endif()
    endif()

    if("espressif__esp_cam_sensor" IN_LIST _components)
        idf_component_get_property(_sen_dir espressif__esp_cam_sensor COMPONENT_DIR)
        idf_component_get_property(_sen_lib espressif__esp_cam_sensor COMPONENT_LIB)
        set(_sc101_orig "${_sen_dir}/sensors/sc101iot/sc101iot.c")
        set(_ov3640_orig "${_sen_dir}/sensors/ov3640/ov3640.c")
        if(EXISTS "${_sc101_orig}")
            set(_sc101_gen "${_MOSAICO_DG_ROOT}/esp_cam_sensor/sc101iot.c")
            _mosaico_dg_run("sc101iot.c CameraBoard power sequence"
                "${_python}" "${_MOSAICO_DG_TOOLS}/patch_camera_power.py"
                --source "${_sc101_orig}" --extension "${_MOSAICO_DG_TOOLS}/camera_power.inc"
                --output "${_sc101_gen}")
            _mosaico_dg_replace_source(${_sen_lib} "${_sc101_orig}" "${_sc101_gen}" "${_sen_dir}" "sc101iot.c")
        endif()
        if(EXISTS "${_ov3640_orig}")
            set(_ov3640_gen "${_MOSAICO_DG_ROOT}/esp_cam_sensor/ov3640.c")
            _mosaico_dg_run("ov3640.c stream-start ordering"
                "${_python}" "${_MOSAICO_DG_TOOLS}/patch_camera_power.py" --ov3640
                --source "${_ov3640_orig}" --output "${_ov3640_gen}")
            _mosaico_dg_replace_source(${_sen_lib} "${_ov3640_orig}" "${_ov3640_gen}" "${_sen_dir}" "ov3640.c")
        endif()
    endif()
endfunction()

function(mosaico_apply_driver_guards)
    set_property(GLOBAL PROPERTY MOSAICO_DG_OUTPUTS "")
    set_property(GLOBAL PROPERTY MOSAICO_DG_TARGETS "")
    _mosaico_configure_touch_report_validity()
    _mosaico_configure_bq27220_profile_read_guard()
    _mosaico_configure_s31_system_guards()
    _mosaico_configure_bsp_and_display_guards()
    _mosaico_configure_s31_camera_guards()
    get_property(_dg_outputs GLOBAL PROPERTY MOSAICO_DG_OUTPUTS)
    get_property(_dg_targets GLOBAL PROPERTY MOSAICO_DG_TARGETS)
    if(_dg_outputs)
        add_custom_target(mosaico_apply_driver_guards_gen DEPENDS ${_dg_outputs})
        list(REMOVE_DUPLICATES _dg_targets)
        foreach(_t IN LISTS _dg_targets)
            add_dependencies(${_t} mosaico_apply_driver_guards_gen)
        endforeach()
    endif()
endfunction()
