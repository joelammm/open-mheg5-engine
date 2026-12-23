cmake_minimum_required(VERSION 3.22.1)
project(mheg5_android LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(MHEG5_CORE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../c)

add_library(mheg5 SHARED
    ${MHEG5_CORE_DIR}/mheg5_asn1.c
    ${MHEG5_CORE_DIR}/mheg5_objects.c
    ${MHEG5_CORE_DIR}/mheg5_actions.c
    ${MHEG5_CORE_DIR}/mheg5_events.c
    ${MHEG5_CORE_DIR}/mheg5_engine.c
    ${MHEG5_CORE_DIR}/mheg5_render.c
    ${MHEG5_CORE_DIR}/mheg5_util.c
    mheg5_jni.c
)

target_include_directories(mheg5 PRIVATE
    ${MHEG5_CORE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(mheg5 PRIVATE log)

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_compile_options(mheg5 PRIVATE -O0 -g -Wall -Wno-unused-parameter)
else()
    target_compile_definitions(mheg5 PRIVATE MHEG5_LOG_CEILING=1)
    target_compile_options(mheg5 PRIVATE
        -O2 -fvisibility=hidden
        -ffunction-sections -fdata-sections
        -fomit-frame-pointer -fno-ident
        -fstack-protector-strong -D_FORTIFY_SOURCE=2 -DNDEBUG
        -Wall -Wno-unused-parameter)
    target_link_options(mheg5 PRIVATE -Wl,-s -Wl,--gc-sections -Wl,--exclude-libs,ALL)
endif()
