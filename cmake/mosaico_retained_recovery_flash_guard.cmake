include_guard(GLOBAL)

# ESP-IDF v1 has no public switch that keeps application binaries while
# removing its partition-boot-default flash targets. Override the reviewed v1
# hook before project() so routine `idf.py flash` / `app-flash` can never write
# an application over the retained Recovery image. The flasher JSON remains
# metadata for tools/migrate_to_utils_recovery.py; no serial write command is
# attached.
if(DEFINED ENV{IDF_BUILD_V2} AND NOT "$ENV{IDF_BUILD_V2}" STREQUAL "")
    message(FATAL_ERROR
        "The retained-recovery flash guard has not been reviewed for "
        "IDF_BUILD_V2")
endif()
if(NOT COMMAND __idf_build_setup_flash_targets OR
   NOT COMMAND __idf_build_generate_flasher_args)
    message(FATAL_ERROR
        "The selected ESP-IDF does not expose the reviewed v1 flash hooks. "
        "This usually means the pinned framework toolchain is not active; "
        "run tools/setup_pinned_idf.py --commit "
        "188e3e55bb20505b5fa9dc49ee390bf42c58b4ee and source its export.sh")
endif()

function(__idf_build_setup_flash_targets)
    idf_build_get_property(_mosaico_build_dir BUILD_DIR)
    idf_build_get_property(_mosaico_project_bin PROJECT_BIN)
    partition_table_get_partition_info(
        _mosaico_app_offset "--partition-boot-default" "offset")
    if(NOT _mosaico_app_offset EQUAL 0x210000)
        message(FATAL_ERROR
            "Retained-recovery metadata must map the IDF default app to "
            "main_app at 0x210000")
    endif()
    if(NOT TARGET flash)
        message(FATAL_ERROR "ESP-IDF flash placeholder target is missing")
    endif()

    # Remove write-argument files from an older unguarded configure. A stale
    # file must not remain usable by merge-bin or a copied manual command.
    file(REMOVE
        "${_mosaico_build_dir}/flash_args"
        "${_mosaico_build_dir}/flash_args.in"
        "${_mosaico_build_dir}/flash_project_args"
        "${_mosaico_build_dir}/app-flash_args"
        "${_mosaico_build_dir}/app-flash_args.in"
        "${_mosaico_build_dir}/flash_app_args"
        "${_mosaico_build_dir}/encrypted_flash_args"
        "${_mosaico_build_dir}/encrypted_flash_args.in"
        "${_mosaico_build_dir}/flash_encrypted_project_args"
        "${_mosaico_build_dir}/encrypted_app-flash_args"
        "${_mosaico_build_dir}/encrypted_app-flash_args.in"
        "${_mosaico_build_dir}/flash_encrypted_app_args")

    set(_mosaico_refusal
        "Raw ESP-IDF flash is disabled: it would overwrite the retained Recovery. Use mosaico.py iris app-update / system-update, or tools/migrate_to_utils_recovery.py for first provisioning.")

    # IDF components create several partition-specific write targets in their
    # own CMake directories before this hook runs. Make every one depend on a
    # single unconditional refusal; Ninja stops at the failed dependency, so
    # none of their serial commands can run. Read-only monitor/coredump helpers
    # remain available.
    if(NOT TARGET mosaico-retained-recovery-write-refused)
        fail_target(mosaico-retained-recovery-write-refused
            "${_mosaico_refusal}")
    endif()
    set(_mosaico_existing_write_targets
        bootloader-flash
        encrypted-bootloader-flash
        partition-table-flash
        encrypted-partition-table-flash
        otadata-flash
        encrypted-otadata-flash
        erase-otadata
        erase_otadata
        switch-ota-partition
        switch_ota_partition
        dfu
        dfu-flash
        uf2
        uf2-app)
    foreach(_mosaico_target IN LISTS _mosaico_existing_write_targets)
        if(TARGET ${_mosaico_target})
            add_dependencies(${_mosaico_target}
                mosaico-retained-recovery-write-refused)
        endif()
    endforeach()

    add_custom_command(TARGET flash POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E echo "${_mosaico_refusal}"
        COMMAND ${CMAKE_COMMAND} -E false
        VERBATIM)
    fail_target(app-flash "${_mosaico_refusal}")

    if(TARGET encrypted-flash)
        add_custom_command(TARGET encrypted-flash POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E echo "${_mosaico_refusal}"
            COMMAND ${CMAKE_COMMAND} -E false
            VERBATIM)
    endif()
    if(NOT TARGET encrypted-app-flash)
        fail_target(encrypted-app-flash "${_mosaico_refusal}")
    endif()

    # Preserve the canonical IDF manifest contract for build inspection only.
    esptool_py_flash_target_image(
        flash app "${_mosaico_app_offset}"
        "${_mosaico_build_dir}/${_mosaico_project_bin}")
    __idf_build_generate_flasher_args()

    # Utility targets are created immediately after this hook. Wrap the
    # reviewed IDF implementation and make destructive whole-chip erase plus
    # merged-image generation depend on the same refusal.
    function(__esptool_py_setup_utility_targets)
        ___esptool_py_setup_utility_targets()
        foreach(_mosaico_target IN ITEMS erase-flash merge-bin)
            if(NOT TARGET ${_mosaico_target})
                message(FATAL_ERROR
                    "ESP-IDF utility target '${_mosaico_target}' is missing")
            endif()
            add_dependencies(${_mosaico_target}
                mosaico-retained-recovery-write-refused)
        endforeach()
    endfunction()
endfunction()
