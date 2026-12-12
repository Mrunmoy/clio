# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

cmake_minimum_required(VERSION 3.20)
project(clio_hw_stm32f407_freertos LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(CLIO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
get_filename_component(HW_COMMON "${CMAKE_CURRENT_SOURCE_DIR}/../common" ABSOLUTE)

set(FREERTOS_KERNEL_DIR
    "/home/mrumoy/sandbox/embedded/stm32f407-threadx/targets/freertos/Middlewares/Third_Party/FreeRTOS/Source"
    CACHE PATH "Path to FreeRTOS kernel Source directory"
)

if(NOT EXISTS "${FREERTOS_KERNEL_DIR}/tasks.c" OR
   NOT EXISTS "${FREERTOS_KERNEL_DIR}/portable/GCC/ARM_CM4F/port.c")
    message(FATAL_ERROR "FreeRTOS ARM_CM4F kernel sources not found at: ${FREERTOS_KERNEL_DIR}")
endif()

add_library(freertos_kernel STATIC
    ${FREERTOS_KERNEL_DIR}/list.c
    ${FREERTOS_KERNEL_DIR}/queue.c
    ${FREERTOS_KERNEL_DIR}/tasks.c
    ${FREERTOS_KERNEL_DIR}/portable/GCC/ARM_CM4F/port.c
)
target_include_directories(freertos_kernel PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${FREERTOS_KERNEL_DIR}/include
    ${FREERTOS_KERNEL_DIR}/portable/GCC/ARM_CM4F
)
target_compile_options(freertos_kernel PRIVATE
    -O2 -g
    -Wall -Wextra
    -Wno-conversion -Wno-sign-conversion -Wno-shadow -Wno-unused-parameter
)

set(CLIO_HW_SRCS
    ${HW_COMMON}/startup_stm32f407.cpp
    ${HW_COMMON}/stm32f407_bsp.cpp
    ${CLIO_ROOT}/src/core/core.cpp
    ${CLIO_ROOT}/src/core/wire.cpp
    ${CLIO_ROOT}/src/core/arch/armv6m_atomics.c
    ${CLIO_ROOT}/src/log/logger.cpp
    ${CLIO_ROOT}/src/sinks/frame_queue.cpp
    ${CLIO_ROOT}/src/sinks/stream_sink.cpp
    ${CLIO_ROOT}/src/sinks/dispatcher.cpp
    ${CLIO_ROOT}/src/trace/tracer.cpp
    ${CLIO_ROOT}/src/trace/hooks.cpp
)

set_source_files_properties(${CLIO_ROOT}/src/core/arch/armv6m_atomics.c
    PROPERTIES COMPILE_DEFINITIONS CLIO_ATOMIC64_ONLY=1)
set_source_files_properties(${HW_COMMON}/startup_stm32f407.cpp
    PROPERTIES COMPILE_OPTIONS "-Wno-missing-attributes;-Wno-pedantic")

add_executable(clio_f407_freertos_qual
    main.cpp
    ${CLIO_HW_SRCS}
)
target_include_directories(clio_f407_freertos_qual PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${HW_COMMON}
    ${CLIO_ROOT}/src/core/include
    ${CLIO_ROOT}/src/buffer/include
    ${CLIO_ROOT}/src/log/include
    ${CLIO_ROOT}/src/sinks/include
    ${CLIO_ROOT}/src/trace/include
    ${CLIO_ROOT}/src/adapters/include
)
target_include_directories(clio_f407_freertos_qual SYSTEM PRIVATE
    ${FREERTOS_KERNEL_DIR}/include
    ${FREERTOS_KERNEL_DIR}/portable/GCC/ARM_CM4F
)
target_compile_definitions(clio_f407_freertos_qual PRIVATE
    CLIO_STATS_64BIT=1
)
target_compile_options(clio_f407_freertos_qual PRIVATE
    -O2 -g
    -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror
)
target_link_libraries(clio_f407_freertos_qual PRIVATE
    freertos_kernel
)
target_link_options(clio_f407_freertos_qual PRIVATE
    -T${HW_COMMON}/stm32f407zgt6.ld
    -nostartfiles
    -Wl,--gc-sections
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/clio_f407_freertos_qual.map
    --specs=nano.specs
)
set_target_properties(clio_f407_freertos_qual PROPERTIES
    LINK_DEPENDS ${HW_COMMON}/stm32f407zgt6.ld
)
