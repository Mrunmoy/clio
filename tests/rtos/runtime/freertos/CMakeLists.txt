# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Real FreeRTOS (ARM Cortex-M3) runtime qualification test on QEMU mps2-an385.
# Links the actual FreeRTOS kernel sources (tasks.c, queue.c, list.c, timers.c,
# portable/GCC/ARM_CM3/port.c) with Clio's real clio/adapters/rtos/freertos.hpp.

cmake_minimum_required(VERSION 3.20)
project(clio_freertos_runtime C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(FREERTOS_KERNEL_DIR "" CACHE PATH "Path to FreeRTOS-Kernel root directory (containing tasks.c and include/)")
if(NOT FREERTOS_KERNEL_DIR)
    foreach(_cand
        "/home/mrumoy/sandbox/embedded/rtos/FreeRTOS/FreeRTOS/Source"
        "/home/mrumoy/sandbox/sitehive-sandbox/agy/sitehive-firmware-common/third_party/freertos")
        if(EXISTS "${_cand}/tasks.c" AND EXISTS "${_cand}/portable/GCC/ARM_CM3/port.c")
            set(FREERTOS_KERNEL_DIR "${_cand}")
            break()
        endif()
    endforeach()
endif()

if(NOT EXISTS "${FREERTOS_KERNEL_DIR}/tasks.c" OR NOT EXISTS "${FREERTOS_KERNEL_DIR}/portable/GCC/ARM_CM3/port.c")
    message(FATAL_ERROR "Real FreeRTOS kernel sources not found. Set -DFREERTOS_KERNEL_DIR=/path/to/FreeRTOS-Kernel")
endif()

message(STATUS "Using real FreeRTOS kernel at: ${FREERTOS_KERNEL_DIR}")

set(CLIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CLIO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CLIO_BUILD_HOSTED OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../.. clio)

add_library(freertos_kernel STATIC
    ${FREERTOS_KERNEL_DIR}/list.c
    ${FREERTOS_KERNEL_DIR}/queue.c
    ${FREERTOS_KERNEL_DIR}/tasks.c
    ${FREERTOS_KERNEL_DIR}/timers.c
    ${FREERTOS_KERNEL_DIR}/portable/GCC/ARM_CM3/port.c
)
target_include_directories(freertos_kernel PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${FREERTOS_KERNEL_DIR}/include
    ${FREERTOS_KERNEL_DIR}/portable/GCC/ARM_CM3
)
target_compile_options(freertos_kernel PRIVATE -Wall -Wextra -Wno-unused-parameter)

add_executable(freertos_runtime
    main.cpp
    board.cpp
)
target_compile_options(freertos_runtime PRIVATE -Wall -Wextra -Werror)
target_link_options(freertos_runtime PRIVATE
    -nostartfiles --specs=nosys.specs -Wl,--gc-sections
    -T${CMAKE_CURRENT_SOURCE_DIR}/link.ld
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/freertos_runtime.map
)
set_target_properties(freertos_runtime PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/link.ld)
target_link_libraries(freertos_runtime PRIVATE
    freertos_kernel
    clio::adapters_rtos
    clio::buffer
    clio::log
    clio::trace
    clio::flight_recorder
)
