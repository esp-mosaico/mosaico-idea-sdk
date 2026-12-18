# Shared product setup. Include before ESP-IDF project.cmake.
# Product paths are relative to the calling top-level source directory.

# A standalone release always consumes its committed submodule gitlink. An
# explicit path or environment override is permitted only when the caller marks
# the build as joint baseline/product development.
option(MOSAICO_DEVELOPMENT_EXTERNAL_SDK
       "Allow a non-release mosaico-idea-sdk checkout outside the committed gitlink"
       OFF)
option(MOSAICO_DEVELOPMENT_BUILD
       "Allow pending CHANGELOG Unreleased entries in a non-release build"
       OFF)
set(MOSAICO_IDEA_SDK_ROOT "${MOSAICO_IDEA_SDK_ROOT}" CACHE PATH
    "Path to the Mosaico IDEA SDK checkout")

set(_mosaico_product_submodule
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mosaico-idea-sdk")
set(_mosaico_pinned_submodule_declared FALSE)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.gitmodules")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/.gitmodules"
        _mosaico_submodule_declaration
        REGEX "^[ \t]*path[ \t]*=[ \t]*third_party/mosaico-idea-sdk[ \t]*$")
    if(_mosaico_submodule_declaration)
        set(_mosaico_pinned_submodule_declared TRUE)
    endif()
endif()

get_filename_component(_mosaico_repository_candidate
    "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
get_filename_component(_mosaico_checked_in_template
    "${_mosaico_repository_candidate}/examples/product_template" ABSOLUTE)
set(_mosaico_checked_in_template_mode FALSE)
if("${CMAKE_CURRENT_SOURCE_DIR}" STREQUAL "${_mosaico_checked_in_template}" AND
   EXISTS "${_mosaico_repository_candidate}/cmake/mosaico_baseline.cmake")
    set(_mosaico_checked_in_template_mode TRUE)
endif()

if(_mosaico_checked_in_template_mode)
    if(NOT MOSAICO_IDEA_SDK_ROOT)
        set(MOSAICO_IDEA_SDK_ROOT "${_mosaico_repository_candidate}" CACHE PATH
            "Path to the Mosaico IDEA SDK checkout" FORCE)
    endif()
elseif(NOT MOSAICO_DEVELOPMENT_EXTERNAL_SDK)
    if(NOT _mosaico_pinned_submodule_declared)
        message(FATAL_ERROR
            "No Mosaico IDEA SDK baseline was found. Commit it as "
            "third_party/mosaico-idea-sdk, or set "
            "MOSAICO_DEVELOPMENT_EXTERNAL_SDK=ON for joint development")
    endif()
    if(NOT EXISTS "${_mosaico_product_submodule}/cmake/mosaico_baseline.cmake")
        message(FATAL_ERROR
            "The pinned Mosaico IDEA SDK submodule is not initialized. "
            "Run: "
            "git submodule update --init --recursive")
    endif()
    get_filename_component(_mosaico_pinned_submodule
        "${_mosaico_product_submodule}" ABSOLUTE)
    if(MOSAICO_IDEA_SDK_ROOT)
        get_filename_component(_mosaico_requested_baseline
            "${MOSAICO_IDEA_SDK_ROOT}" ABSOLUTE)
        if(NOT "${_mosaico_requested_baseline}" STREQUAL
               "${_mosaico_pinned_submodule}")
            message(FATAL_ERROR
                "A release build cannot override the committed Mosaico IDEA SDK "
                "gitlink. Set MOSAICO_DEVELOPMENT_EXTERNAL_SDK=ON for "
                "joint development against ${_mosaico_requested_baseline}")
        endif()
    endif()
    set(MOSAICO_IDEA_SDK_ROOT "${_mosaico_pinned_submodule}" CACHE PATH
        "Path to the Mosaico IDEA SDK checkout" FORCE)
else()
    if(NOT MOSAICO_IDEA_SDK_ROOT AND
       EXISTS "${_mosaico_product_submodule}/cmake/mosaico_baseline.cmake")
        set(MOSAICO_IDEA_SDK_ROOT "${_mosaico_product_submodule}" CACHE PATH
            "Path to the Mosaico IDEA SDK checkout" FORCE)
    elseif(NOT MOSAICO_IDEA_SDK_ROOT AND
           DEFINED ENV{MOSAICO_IDEA_SDK_ROOT} AND
           NOT "$ENV{MOSAICO_IDEA_SDK_ROOT}" STREQUAL "")
        set(MOSAICO_IDEA_SDK_ROOT "$ENV{MOSAICO_IDEA_SDK_ROOT}" CACHE PATH
            "Path to the Mosaico IDEA SDK checkout" FORCE)
    endif()
    if(NOT MOSAICO_IDEA_SDK_ROOT)
        message(FATAL_ERROR
            "Joint development requires an initialized baseline submodule, "
            "-D MOSAICO_IDEA_SDK_ROOT=/absolute/path, or the development "
            "MOSAICO_IDEA_SDK_ROOT environment variable")
    endif()
    message(WARNING
        "MOSAICO_DEVELOPMENT_EXTERNAL_SDK is enabled; this build is not "
        "release baseline-pin evidence")
endif()
get_filename_component(MOSAICO_IDEA_SDK_ROOT "${MOSAICO_IDEA_SDK_ROOT}" ABSOLUTE)
if(NOT EXISTS "${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_baseline.cmake")
    message(FATAL_ERROR
        "MOSAICO_IDEA_SDK_ROOT is not a Mosaico IDEA SDK checkout: "
        "${MOSAICO_IDEA_SDK_ROOT}")
endif()

if(DEFINED PYTHON AND EXISTS "${PYTHON}")
    set(_mosaico_manifest_python "${PYTHON}")
else()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(_mosaico_manifest_python "${Python3_EXECUTABLE}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${MOSAICO_IDEA_SDK_ROOT}/tools/verify_product_baseline.py"
    "${MOSAICO_IDEA_SDK_ROOT}/tools/verify_product_version_metadata.py"
    "${MOSAICO_IDEA_SDK_ROOT}/tools/validate_product_manifest.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/product.json")
if(NOT _mosaico_checked_in_template_mode AND
   NOT MOSAICO_DEVELOPMENT_EXTERNAL_SDK)
    execute_process(
        COMMAND "${_mosaico_manifest_python}"
                "${MOSAICO_IDEA_SDK_ROOT}/tools/verify_product_baseline.py"
                "${CMAKE_CURRENT_SOURCE_DIR}"
        RESULT_VARIABLE _mosaico_baseline_verify_result
        OUTPUT_VARIABLE _mosaico_baseline_verify_output
        ERROR_VARIABLE _mosaico_baseline_verify_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE)
    if(NOT _mosaico_baseline_verify_result EQUAL 0)
        message(FATAL_ERROR
            "Mosaico IDEA SDK release baseline verification failed:\n"
            "${_mosaico_baseline_verify_error}")
    endif()
    message(STATUS "${_mosaico_baseline_verify_output}")
endif()
set(_mosaico_product_cmake
    "${CMAKE_BINARY_DIR}/mosaico-product-manifest.cmake")
set(_mosaico_product_version_arguments "${CMAKE_CURRENT_SOURCE_DIR}")
if(MOSAICO_DEVELOPMENT_BUILD OR MOSAICO_DEVELOPMENT_EXTERNAL_SDK)
    list(APPEND _mosaico_product_version_arguments --development)
    message(WARNING
        "Product development mode is enabled; pending CHANGELOG Unreleased "
        "entries are allowed and this configure is not release evidence")
elseif(NOT _mosaico_checked_in_template_mode)
    list(APPEND _mosaico_product_version_arguments --release-gate)
endif()
execute_process(
    COMMAND "${_mosaico_manifest_python}"
            "${MOSAICO_IDEA_SDK_ROOT}/tools/verify_product_version_metadata.py"
            ${_mosaico_product_version_arguments}
    RESULT_VARIABLE _mosaico_product_version_result
    OUTPUT_VARIABLE _mosaico_product_version_output
    ERROR_VARIABLE _mosaico_product_version_error
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE)
if(NOT _mosaico_product_version_result EQUAL 0)
    message(FATAL_ERROR
        "Mosaico product version metadata validation failed:\n"
        "${_mosaico_product_version_error}")
endif()
message(STATUS "${_mosaico_product_version_output}")
execute_process(
    COMMAND "${_mosaico_manifest_python}"
            "${MOSAICO_IDEA_SDK_ROOT}/tools/validate_product_manifest.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/product.json"
            --emit-cmake "${_mosaico_product_cmake}"
    RESULT_VARIABLE _mosaico_manifest_result
    OUTPUT_VARIABLE _mosaico_manifest_output
    ERROR_VARIABLE _mosaico_manifest_error
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE)
if(NOT _mosaico_manifest_result EQUAL 0)
    message(FATAL_ERROR
        "Mosaico product manifest validation failed:\n${_mosaico_manifest_error}")
endif()
message(STATUS "${_mosaico_manifest_output}")
include("${_mosaico_product_cmake}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${MOSAICO_PRODUCT_COPY_FILE}" "${MOSAICO_PRODUCT_LAYOUT_FILE}")
if(NOT MOSAICO_PRODUCT_SCAFFOLD_REVISION EQUAL
       MOSAICO_PRODUCT_SCAFFOLD_REVISION_IMPLEMENTED)
    message(FATAL_ERROR
        "This product's build scaffold revision "
        "${MOSAICO_PRODUCT_SCAFFOLD_REVISION_IMPLEMENTED} does not implement "
        "the selected baseline revision ${MOSAICO_PRODUCT_SCAFFOLD_REVISION}. "
        "Migrate CMake, sdkconfig, partitions and dependency inputs from the "
        "selected baseline template before changing product.json")
endif()

