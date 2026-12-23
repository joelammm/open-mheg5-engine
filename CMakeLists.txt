cmake_minimum_required(VERSION 3.16)
project(mheg5 LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(MHEG5_BUILD_EXAMPLES "Build standalone C99 CLI demo" ON)

add_library(mheg5 STATIC
    c/mheg5_asn1.c
    c/mheg5_objects.c
    c/mheg5_actions.c
    c/mheg5_events.c
    c/mheg5_engine.c
    c/mheg5_render.c
    c/mheg5_util.c
)

target_include_directories(mheg5 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/c)

if(MSVC)
    target_compile_options(mheg5 PRIVATE /W3)
else()
    target_compile_options(mheg5 PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare)
endif()

if(MHEG5_BUILD_EXAMPLES)
    add_executable(mheg5_cli_demo examples/mheg5_cli_demo.c)
    target_link_libraries(mheg5_cli_demo PRIVATE mheg5)
endif()
