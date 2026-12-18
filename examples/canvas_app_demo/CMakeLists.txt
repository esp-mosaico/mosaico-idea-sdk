# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.16)
project(mosaico_canvas_app_demo C)
enable_testing()

if(NOT DEFINED MOSAICO_IDEA_SDK_ROOT OR "${MOSAICO_IDEA_SDK_ROOT}" STREQUAL "")
    get_filename_component(MOSAICO_IDEA_SDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
endif()

include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_host_components.cmake")

add_executable(mosaico_canvas_app_demo demo.c)
set_target_properties(mosaico_canvas_app_demo PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(mosaico_canvas_app_demo PRIVATE -Wall -Wextra -Werror -UNDEBUG)
endif()
target_link_libraries(mosaico_canvas_app_demo PRIVATE mosaico::sdk_host)
if(EXISTS "${MOSAICO_HOST_SYSTEM_FONT_OTF}")
    target_compile_definitions(mosaico_canvas_app_demo PRIVATE
        MOSAICO_DEMO_OTF_PATH="${MOSAICO_HOST_SYSTEM_FONT_OTF}")
endif()

add_test(NAME canvas_app_demo_smoke COMMAND mosaico_canvas_app_demo)
