# SPDX-License-Identifier: Apache-2.0
include("${CMAKE_CURRENT_LIST_DIR}/mosaico_jpeg_sources.cmake")
idf_component_register(
    SRCS ${MOSAICO_JPEG_SOURCE_FILES}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_rom
)
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fno-math-errno)
endif()
