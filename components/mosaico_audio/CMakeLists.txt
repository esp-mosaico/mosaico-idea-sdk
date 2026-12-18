# SPDX-License-Identifier: Apache-2.0
idf_component_register(
    SRCS "src/mosaico_audio.c"
    INCLUDE_DIRS "include"
    REQUIRES mosaico_gfx freertos
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_options(${COMPONENT_LIB} PRIVATE -O3 -fno-math-errno)
endif()
