# ESP-IDF executes component CMake files once in an isolated dependency-scan
# process. Top-level variables are not inherited there, but BUILD_DIR is. Load
# the validated manifest output explicitly so both CMake passes select exactly
# the same source and entry point.
if(DEFINED BUILD_DIR)
    set(_mosaico_product_manifest_cmake
        "${BUILD_DIR}/mosaico-product-manifest.cmake")
else()
    set(_mosaico_product_manifest_cmake
        "${CMAKE_BINARY_DIR}/mosaico-product-manifest.cmake")
endif()
if(NOT EXISTS "${_mosaico_product_manifest_cmake}")
    message(FATAL_ERROR
        "Missing validated product manifest output: ${_mosaico_product_manifest_cmake}")
endif()
include("${_mosaico_product_manifest_cmake}")

foreach(_required_product_value IN ITEMS
        MOSAICO_PRODUCT_ADAPTER_SOURCE
        MOSAICO_PRODUCT_ADAPTER_INCLUDE_DIR
        MOSAICO_PRODUCT_DESCRIPTOR_GETTER
        MOSAICO_PRODUCT_CONTRACT_SOURCE
        MOSAICO_PRODUCT_CONTRACT_INCLUDE_DIR)
    if(NOT DEFINED ${_required_product_value} OR
       "${${_required_product_value}}" STREQUAL "")
        message(FATAL_ERROR
            "Missing ${_required_product_value}; configure through product.json")
    endif()
endforeach()
foreach(_required_product_list IN ITEMS
        MOSAICO_PRODUCT_COMMON_SOURCES
        MOSAICO_PRODUCT_FIRMWARE_SOURCES
        MOSAICO_PRODUCT_INCLUDE_DIRS
        MOSAICO_PRODUCT_PRIVATE_REQUIRES
        MOSAICO_PRODUCT_ASSET_COUNT)
    if(NOT DEFINED ${_required_product_list})
        message(FATAL_ERROR
            "Missing ${_required_product_list}; configure through product.json")
    endif()
endforeach()

set(_mosaico_product_private_requires ${MOSAICO_PRODUCT_PRIVATE_REQUIRES})
if(MOSAICO_PRODUCT_ASSET_COUNT GREATER 0)
    list(APPEND _mosaico_product_private_requires espressif__esp_mmap_assets)
endif()

idf_component_register(
    SRCS
        "main.c"
        "${MOSAICO_PRODUCT_ADAPTER_SOURCE}"
        "${MOSAICO_PRODUCT_CONTRACT_SOURCE}"
        ${MOSAICO_PRODUCT_COMMON_SOURCES}
        ${MOSAICO_PRODUCT_FIRMWARE_SOURCES}
    INCLUDE_DIRS
        "."
        "${MOSAICO_PRODUCT_ADAPTER_INCLUDE_DIR}"
        "${MOSAICO_PRODUCT_CONTRACT_INCLUDE_DIR}"
        ${MOSAICO_PRODUCT_INCLUDE_DIRS}
    PRIV_REQUIRES
        mosaico_board
        mosaico_iris
        esp_iris
        nvs_flash
        ${_mosaico_product_private_requires})

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    MOSAICO_PRODUCT_DESCRIPTOR_GETTER=${MOSAICO_PRODUCT_DESCRIPTOR_GETTER})
if(MOSAICO_PRODUCT_BOARD_CONFIG_GETTER)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        MOSAICO_PRODUCT_BOARD_CONFIG_GETTER=${MOSAICO_PRODUCT_BOARD_CONFIG_GETTER})
endif()

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # The core and product share the one generated composed scene.
    idf_component_get_property(_mosaico_core_binary mosaico_core COMPONENT_LIB)
    get_target_property(_mosaico_core_binary_dir ${_mosaico_core_binary} BINARY_DIR)
    target_include_directories(${COMPONENT_LIB} PRIVATE
        "${_mosaico_core_binary_dir}/gsp_system/gen"
        "${_mosaico_core_binary_dir}/gsp_system/gen/scene0")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_PRODUCT_SCENE=1)
    add_dependencies(${COMPONENT_LIB} mosaico_system_gsp_bundle)
endif()
