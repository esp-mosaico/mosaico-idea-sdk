cmake_minimum_required(VERSION 3.16)
project(mosaico_product_adapter_tests C)
enable_testing()

get_filename_component(PRODUCT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
if(NOT MOSAICO_IDEA_SDK_ROOT)
    set(MOSAICO_IDEA_SDK_ROOT "${PRODUCT_ROOT}/third_party/mosaico-idea-sdk")
    if(NOT EXISTS "${MOSAICO_IDEA_SDK_ROOT}/tools/validate_product_manifest.py")
        # The authored template also runs directly inside the framework.
        get_filename_component(MOSAICO_IDEA_SDK_ROOT "${PRODUCT_ROOT}/../.." ABSOLUTE)
    endif()
endif()
if(NOT EXISTS "${MOSAICO_IDEA_SDK_ROOT}/tools/validate_product_manifest.py")
    message(FATAL_ERROR "Set MOSAICO_IDEA_SDK_ROOT to the selected framework checkout")
endif()

find_package(Python3 COMPONENTS Interpreter REQUIRED)
execute_process(
    COMMAND "${Python3_EXECUTABLE}"
        "${MOSAICO_IDEA_SDK_ROOT}/tools/validate_product_manifest.py"
        "${PRODUCT_ROOT}/product.json" --require-480-profile --strict-fonts
        --emit-cmake "${CMAKE_CURRENT_BINARY_DIR}/mosaico-product-manifest.cmake"
    RESULT_VARIABLE manifest_result)
if(NOT manifest_result EQUAL 0)
    message(FATAL_ERROR "Product manifest validation failed")
endif()
include("${CMAKE_CURRENT_BINARY_DIR}/mosaico-product-manifest.cmake")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${PRODUCT_ROOT}/product.json"
    "${MOSAICO_PRODUCT_COPY_FILE}"
    "${MOSAICO_PRODUCT_LAYOUT_FILE}"
    "${MOSAICO_IDEA_SDK_ROOT}/tools/validate_product_manifest.py")

set(CORE "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_core")
add_executable(product_adapter_test
    test_product_adapter.c
    "${MOSAICO_PRODUCT_ADAPTER_SOURCE}"
    ${MOSAICO_PRODUCT_COMMON_SOURCES}
    "${MOSAICO_PRODUCT_CONTRACT_SOURCE}"
    "${CORE}/src/mosaico_content_adapter.c"
    "${CORE}/src/mosaico_product.c"
    "${CORE}/src/mosaico_product_contract.c")
set_property(TARGET product_adapter_test PROPERTY C_STANDARD 11)
target_compile_options(product_adapter_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_include_directories(product_adapter_test PRIVATE
    "${MOSAICO_PRODUCT_ADAPTER_INCLUDE_DIR}"
    "${MOSAICO_PRODUCT_CONTRACT_INCLUDE_DIR}"
    "${CORE}/include"
    "${MOSAICO_IDEA_SDK_ROOT}/components/mosaico_board/include"
    "${MOSAICO_IDEA_SDK_ROOT}/sim/compat")
add_test(NAME product_adapter COMMAND product_adapter_test)
