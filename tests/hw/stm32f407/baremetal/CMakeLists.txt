# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

cmake_minimum_required(VERSION 3.20)
project(clio_hw_stm32f407_baremetal LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(CLIO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
get_filename_component(HW_COMMON "${CMAKE_CURRENT_SOURCE_DIR}/../common" ABSOLUTE)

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

function(add_f407_firmware target_name endurance_mode)
    add_executable(${target_name}
        main.cpp
        ${CLIO_HW_COMMON_SRCS}
    )
    target_include_directories(${target_name} PRIVATE
        ${HW_COMMON}
        ${CLIO_ROOT}/src/core/include
        ${CLIO_ROOT}/src/buffer/include
        ${CLIO_ROOT}/src/log/include
        ${CLIO_ROOT}/src/sinks/include
    )
    target_compile_definitions(${target_name} PRIVATE
        CLIO_HW_MODE_ENDURANCE=${endurance_mode}
        CLIO_STATS_64BIT=1
    )
    target_compile_options(${target_name} PRIVATE
        -O2 -g
        -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror
    )
    target_link_options(${target_name} PRIVATE
        -T${HW_COMMON}/stm32f407zgt6.ld
        -nostartfiles
        -Wl,--gc-sections
        -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${target_name}.map
        --specs=nano.specs
    )
endfunction()

add_f407_firmware(clio_f407_baremetal_qual 0)
add_f407_firmware(clio_f407_baremetal_endurance 1)
