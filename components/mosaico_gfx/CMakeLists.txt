# SPDX-License-Identifier: Apache-2.0
idf_component_register(
    SRCS "src/mosaico_gfx.c"
    INCLUDE_DIRS "include"
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_options(${COMPONENT_LIB} PRIVATE -O3 -fno-math-errno)
endif()
