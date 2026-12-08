# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Real Eclipse ThreadX (Linux simulator port: ports/linux/gnu) runtime qualification test.
# Links the actual ThreadX kernel sources with Clio's real clio/adapters/rtos/threadx.hpp.

cmake_minimum_required(VERSION 3.20)
project(clio_threadx_runtime C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(THREADX_DIR "/home/mrumoy/sandbox/embedded/rtos/threadx" CACHE PATH "Path to ThreadX repository root")
if(NOT EXISTS "${THREADX_DIR}/common/inc/tx_api.h" OR NOT EXISTS "${THREADX_DIR}/ports/linux/gnu/inc/tx_port.h")
    message(FATAL_ERROR "Real ThreadX kernel sources not found at ${THREADX_DIR}")
endif()

message(STATUS "Using real ThreadX kernel at: ${THREADX_DIR}")

set(THREADX_ARCH "linux" CACHE STRING "" FORCE)
set(THREADX_TOOLCHAIN "gnu" CACHE STRING "" FORCE)
add_subdirectory(${THREADX_DIR} threadx)
target_compile_definitions(threadx PUBLIC _GNU_SOURCE TX_LINUX_MULTI_CORE)

set(CLIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CLIO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../.. clio)

add_executable(threadx_runtime main.cpp)
target_compile_options(threadx_runtime PRIVATE -Wall -Wextra -Werror)
target_link_libraries(threadx_runtime PRIVATE
    azrtos::threadx
    pthread
    rt
    clio::adapters_rtos
    clio::buffer
    clio::log
    clio::trace
    clio::flight_recorder
)
