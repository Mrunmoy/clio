# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

cmake_minimum_required(VERSION 3.20)
project(clio_hw_stm32f407_threadx LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(CLIO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
get_filename_component(HW_COMMON "${CMAKE_CURRENT_SOURCE_DIR}/../common" ABSOLUTE)

set(THREADX_ROOT "/home/mrumoy/sandbox/embedded/rtos/threadx" CACHE PATH
    "Path to Eclipse ThreadX source tree")

if(NOT EXISTS "${THREADX_ROOT}/common/inc/tx_api.h")
    message(FATAL_ERROR "Eclipse ThreadX not found at THREADX_ROOT=${THREADX_ROOT}")
endif()

# Eclipse ThreadX kernel + Cortex-M4 GNU port (compiled without Clio strict C++ conversion warnings).
file(GLOB THREADX_COMMON_SRCS "${THREADX_ROOT}/common/src/*.c")
file(GLOB THREADX_PORT_ASM_SRCS "${THREADX_ROOT}/ports/cortex_m4/gnu/src/*.S")

add_library(threadx_cortex_m4 STATIC
    ${THREADX_COMMON_SRCS}
    ${THREADX_PORT_ASM_SRCS}
)
target_include_directories(threadx_cortex_m4 PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${THREADX_ROOT}/common/inc
    ${THREADX_ROOT}/ports/cortex_m4/gnu/inc
)
target_compile_definitions(threadx_cortex_m4 PUBLIC
    TX_INCLUDE_USER_DEFINE_FILE
    TX_SINGLE_MODE_NON_SECURE=1
)
target_compile_options(threadx_cortex_m4 PRIVATE
    -O2 -g
    -Wno-conversion -Wno-sign-conversion -Wno-unused-parameter -Wno-shadow
)

set(CLIO_HW_COMMON_SRCS
    ${HW_COMMON}/startup_stm32f407.cpp
    ${HW_COMMON}/stm32f407_bsp.cpp
    ${CLIO_ROOT}/src/core/core.cpp
    ${CLIO_ROOT}/src/core/wire.cpp
    ${CLIO_ROOT}/src/core/arch/armv6m_atomics.c
    ${CLIO_ROOT}/src/log/logger.cpp
    ${CLIO_ROOT}/src/sinks/frame_queue.cpp
    ${CLIO_ROOT}/src/sinks/stream_sink.cpp
    ${CLIO_ROOT}/src/sinks/dispatcher.cpp
)

set_source_files_properties(${CLIO_ROOT}/src/core/arch/armv6m_atomics.c
    PROPERTIES COMPILE_DEFINITIONS CLIO_ATOMIC64_ONLY=1)
set_source_files_properties(${HW_COMMON}/startup_stm32f407.cpp
    PROPERTIES COMPILE_OPTIONS "-Wno-missing-attributes;-Wno-pedantic")

add_executable(clio_f407_threadx_qual
    main.cpp
    tx_initialize_low_level.S
    ${CLIO_HW_COMMON_SRCS}
)
target_include_directories(clio_f407_threadx_qual PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${HW_COMMON}
    ${CLIO_ROOT}/src/core/include
    ${CLIO_ROOT}/src/buffer/include
    ${CLIO_ROOT}/src/log/include
    ${CLIO_ROOT}/src/sinks/include
    ${CLIO_ROOT}/src/adapters/include
    ${CLIO_ROOT}/src/trace/include
)
target_include_directories(clio_f407_threadx_qual SYSTEM PRIVATE
    ${THREADX_ROOT}/common/inc
    ${THREADX_ROOT}/ports/cortex_m4/gnu/inc
)
target_compile_definitions(clio_f407_threadx_qual PRIVATE
    CLIO_STATS_64BIT=1
    TX_INCLUDE_USER_DEFINE_FILE
    TX_SINGLE_MODE_NON_SECURE=1
)
target_compile_options(clio_f407_threadx_qual PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-O2 -g -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror>
    $<$<COMPILE_LANGUAGE:C>:-O2 -g -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror>
    $<$<COMPILE_LANGUAGE:ASM>:-O2 -g>
)
target_link_libraries(clio_f407_threadx_qual PRIVATE threadx_cortex_m4)
target_link_options(clio_f407_threadx_qual PRIVATE
    -T${HW_COMMON}/stm32f407zgt6.ld
    -nostartfiles
    -Wl,--gc-sections
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/clio_f407_threadx_qual.map
    --specs=nano.specs
)
